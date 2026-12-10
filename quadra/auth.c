#include "auth.h"

#include <argon2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#elif !defined(__APPLE__)
#include <errno.h>
#include <sys/random.h>
#endif
#ifndef _WIN32
#include <termios.h>
#endif

#define CFG (x->app->cfg)
#define AU (x->au)

const char *const QUADRA_ADMIN_CAN[] = {"users", "propose", "approve", "comment", "release", 0};

enum { A2_T = 2, A2_M = 19456, A2_P = 1, A2_SALT = 16, A2_LEN = 32 };

static const char *S(const qj *o, const char *k) {
  const char *s = qj_gs(o, k);
  return s ? s : "";
}

void quadra_auth_random(unsigned char *b, size_t n) {
#if defined(_WIN32)
  if (BCryptGenRandom(0, b, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG)) abort();
#elif defined(__APPLE__)
  arc4random_buf(b, n);
#else
  while (n) {
    ssize_t k = getrandom(b, n, 0);
    if (k < 0) {
      if (errno == EINTR) continue;
      abort();
    }
    b += k;
    n -= (size_t)k;
  }
#endif
}

char *quadra_auth_secret(quadra_arena *a, const char *prefix) {
  unsigned char b[32];
  quadra_auth_random(b, sizeof b);
  return quadra_printf(a, "%s%s", prefix ? prefix : "", quadra_b64url_enc(a, (const char *)b, sizeof b));
}

const char *quadra_auth_sha(quadra_arena *a, const char *s) {
  char h[65];
  quadra_sha256_hex(s, strlen(s), h);
  return quadra_strdup(a, h);
}

const char *quadra_auth_csrf_for(quadra_arena *a, const char *tok) { return quadra_auth_sha(a, quadra_printf(a, "quadra-csrf:%s", tok)); }

int quadra_auth_ct_eq(const char *a, const char *b) {
  size_t na = strlen(a), nb = strlen(b);
  unsigned char d = (unsigned char)(na != nb);
  for (size_t i = 0; i < nb; i++) d |= (unsigned char)((i < na ? (unsigned char)a[i] : 0) ^ (unsigned char)b[i]);
  return d == 0;
}

char *quadra_auth_hash(quadra_arena *a, const char *pw) {
  unsigned char salt[A2_SALT];
  quadra_auth_random(salt, sizeof salt);
  size_t n = argon2_encodedlen(A2_T, A2_M, A2_P, A2_SALT, A2_LEN, Argon2_id);
  char *out = quadra_alloc(a, n);
  if (argon2id_hash_encoded(A2_T, A2_M, A2_P, pw, strlen(pw), salt, sizeof salt, A2_LEN, out, n) != ARGON2_OK) abort();
  return out;
}

int quadra_auth_verify(quadra_ctx *x, const char *hash, const char *pw) {
  int real = hash && *hash;
  int ok = argon2id_verify(real ? hash : x->app->auth.dummy, pw, strlen(pw)) == ARGON2_OK;
  return ok && real;
}

static size_t chars(const char *s) {
  size_t n = 0;
  for (; *s; s++)
    if (((unsigned char)*s & 0xC0) != 0x80) n++;
  return n;
}

static int id_ok(const char *s) {
  size_t n = strlen(s);
  if (!n || n > 64) return 0;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    int al = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    if (!al && (i == 0 || (c != '.' && c != '_' && c != '-'))) return 0;
  }
  return 1;
}

static const char *kind_of_role(const qj *rc) {
  const char *k = qj_gs(rc, "kind");
  return k ? k : "human";
}

static const char *secs(quadra_ctx *x, long long s) { return quadra_printf(A_, "%lld seconds", s); }

static const char *hex_id(quadra_ctx *x) {
  unsigned char b[QUADRA_SESSION_ID];
  quadra_auth_random(b, sizeof b);
  char *o = quadra_alloc(A_, 2 * sizeof b + 1);
  for (size_t i = 0; i < sizeof b; i++) snprintf(o + 2 * i, 3, "%02x", b[i]);
  return o;
}

const char *quadra_auth_agent(quadra_ctx *x, const char *ua) {
  if (!ua) return "";
  size_t n = 0;
  char *o = quadra_alloc(A_, QUADRA_MAX_AGENT + 1);
  for (const unsigned char *p = (const unsigned char *)ua; *p && n < QUADRA_MAX_AGENT; p++) {
    o[n++] = *p >= 0x20 && *p <= 0x7e ? (char)*p : '?';
  }
  o[n] = 0;
  return o;
}

static const struct {
  const char *k;
  long long lo, hi, def;
} POLICY[] = {{"min_password", 8, 128, 12},          {"lock_failures", 3, 50, 5},          {"lock_minutes", 1, 1440, 15},
              {"session_idle_minutes", 5, 10080, 480}, {"session_max_hours", 1, 2160, 168}, {0, 0, 0, 0}};

static void pol_set(quadra_auth_set *a, int i, long long v) {
  switch (i) {
  case 0: a->min_pw = (int)v; break;
  case 1: a->lock_n = (int)v; break;
  case 2: a->lock_win_s = v * 60; break;
  case 3: a->idle_s = v * 60; break;
  default: a->max_s = v * 3600; break;
  }
}

static long long pol_get(const quadra_auth_set *a, int i) {
  switch (i) {
  case 0: return a->min_pw;
  case 1: return a->lock_n;
  case 2: return a->lock_win_s / 60;
  case 3: return a->idle_s / 60;
  default: return a->max_s / 3600;
  }
}

static int policy_key(const char *k) {
  for (int i = 0; POLICY[i].k; i++)
    if (!strcmp(POLICY[i].k, k)) return i;
  return -1;
}

void quadra_auth_conf(quadra_app *app) {
  qj *c = qj_get(app->cfg->raw, "auth");
  for (int i = 0; POLICY[i].k; i++) pol_set(&app->auth.d, i, qj_gi(c, POLICY[i].k, POLICY[i].def));
  app->auth.d.ip_n = (int)qj_gi(c, "ip_failures", 50);
  if (!app->auth.listen_host) app->auth.listen_host = "127.0.0.1";
  app->auth.secure = qj_get(c, "cookie_secure") && qj_get(c, "cookie_secure")->t == QJ_BOOL && qj_gb(c, "cookie_secure");
  if (!app->auth.dummy) app->auth.dummy = quadra_auth_hash(&app->perm, "quadra-dummy-password-for-timing");
}

void quadra_auth_load(quadra_ctx *x) {
  long long gen;
  if (quadra_auth_cached(x->app, &x->au, &gen)) return;
  x->au = x->app->auth.d;
  qj *st = Q10(x, "select mode, policy from auth_setting where id = 1");
  qj *pol = qj_get(st, "policy");
  for (int i = 0; POLICY[i].k; i++) {
    qj *v = qj_get(pol, POLICY[i].k);
    if (qj_is(v, QJ_INT)) pol_set(&x->au, i, v->i);
  }
  if (!x->app->auth.pinned) {
    const char *m = qj_gs(st, "mode");
    if (m && (!strcmp(m, "none") || !strcmp(m, "users"))) {
      x->au.none = !strcmp(m, "none");
      x->au.mode = x->au.none ? "none" : "users";
      x->au.source = "db";
    } else {
      x->au.none = 1;
      x->au.mode = "none";
      x->au.source = "default";
    }
  }
  quadra_auth_cache_put(x->app, &x->au, gen);
}

static int fixtures(quadra_ctx *x) { return qj_gb(CFG->dev, "fixture_logins"); }

static qj *merged_mcp(quadra_ctx *x, const qj *rs, const char *kind) {
  qj *ms = qj_arr(A_), *v;
  QJ_EACH(i, v, rs) {
    qj *m = qj_get(CFG->mcp, qj_s(v));
    if (qj_truthy(m)) qj_push(ms, m);
  }
  if (!ms->n) {
    qj *m = qj_get(CFG->mcp, kind);
    if (qj_truthy(m)) return m;
    m = qj_obj(A_);
    qj_set(m, "tools", qj_arr(A_));
    qj_set(m, "sparql_update", qj_bool(A_, 0));
    return m;
  }
  if (ms->n == 1) return ms->v[0];
  qj *tools = qj_arr(A_), *star = qj_arr(A_), *m, *t;
  int upd = 0;
  QJ_EACH(i, m, ms) {
    QJ_EACH(k, t, qj_get(m, "tools")) if (qj_s(t) && !qj_has_str(tools, qj_s(t))) qj_push(tools, t);
    if (qj_truthy(qj_get(m, "sparql_update"))) upd = 1;
    if (qj_has_str(qj_get(m, "tools"), "*")) qj_push(star, m);
  }
  qj *out = qj_obj(A_);
  qj_set(out, "sparql_update", qj_bool(A_, upd));
  if (star->n) {
    qj *deny = qj_arr(A_), *d;
    QJ_EACH(i, d, qj_get(star->v[0], "deny")) {
      if (!qj_s(d)) continue;
      int all = 1;
      for (int k = 1; k < star->n; k++)
        if (!qj_has_str(qj_get(star->v[k], "deny"), qj_s(d))) all = 0;
      if (all && (!strcmp(qj_s(d), "*") || !qj_has_str(tools, qj_s(d)))) qj_push(deny, d);
    }
    qj *st = qj_arr(A_);
    qj_push(st, qj_str(A_, "*"));
    qj_set(out, "tools", st);
    if (deny->n) qj_set(out, "deny", deny);
  } else qj_set(out, "tools", tools);
  return out;
}

static qj *finish(quadra_ctx *x, qj *p, const char *kind) {
  qj *roles = qj_get(p, "roles"), *rs = qj_arr(A_), *can = qj_arr(A_), *v, *c;
  QJ_EACH(i, v, roles) if (qj_s(v) && strcmp(qj_s(v), QUADRA_ADMIN_ROLE) && qj_get(CFG->roles, qj_s(v))) qj_push(rs, v);
  QJ_EACH(i, v, rs) QJ_EACH(k, c, qj_get(qj_get(CFG->roles, qj_s(v)), "can")) if (qj_s(c) && !qj_has_str(can, qj_s(c))) qj_push(can, c);
  int admin = qj_has_str(roles, QUADRA_ADMIN_ROLE);
  if (admin) {
    for (int i = 0; QUADRA_ADMIN_CAN[i]; i++)
      if (!qj_has_str(can, QUADRA_ADMIN_CAN[i])) qj_push(can, qj_str(A_, QUADRA_ADMIN_CAN[i]));
    qj *gs = qj_get(p, "groups");
    if (!qj_has_str(gs, CFG->board)) {
      qj *ng = qj_copy(A_, qj_is(gs, QJ_ARR) ? gs : qj_arr(A_));
      qj_push(ng, qj_str(A_, CFG->board));
      qj_set(p, "groups", ng);
    }
  }
  qj_set(p, "role", rs->n ? rs->v[0] : qj_null(A_));
  qj_set(p, "admin", qj_bool(A_, admin));
  qj *r = qj_obj(A_);
  qj_set(r, "kind", qj_str(A_, kind));
  qj_set(r, "can", can);
  qj_set(p, "_role", r);
  qj_set(p, "_mcp", merged_mcp(x, rs, kind));
  return p;
}

qj *quadra_auth_roles_of(quadra_ctx *x, const qj *p) {
  qj *rs = qj_get(p, "roles");
  if (qj_is(rs, QJ_ARR)) return rs;
  rs = qj_arr(A_);
  if (qj_gs(p, "role")) qj_push(rs, qj_get(p, "role"));
  return rs;
}

static qj *none_person(quadra_ctx *x) {
  qj *p = qj_obj(A_), *roles = qj_arr(A_), *groups = qj_arr(A_);
  for (int i = 0; i < qj_len(CFG->roles); i++)
    if (!strcmp(kind_of_role(CFG->roles->v[i]), "human")) qj_push(roles, qj_str(A_, CFG->roles->k[i]));
  qj_push(roles, qj_str(A_, QUADRA_ADMIN_ROLE));
  for (int i = 0; i < qj_len(CFG->groups); i++) qj_push(groups, qj_str(A_, CFG->groups->k[i]));
  qj_set(p, "id", qj_str(A_, "admin"));
  qj_set(p, "name", qj_str(A_, "Admin"));
  qj_set(p, "title", qj_str(A_, ""));
  qj_set(p, "roles", roles);
  qj_set(p, "groups", groups);
  qj_set(p, "_via", qj_str(A_, "none"));
  return finish(x, p, "human");
}

static qj *user_person(quadra_ctx *x, const qj *u, const qj *roles, const char *via) {
  qj *have = qj_get(u, "roles"), *rs = qj_arr(A_), *v;
  if (roles) {
    QJ_EACH(i, v, roles) if (qj_s(v) && qj_has_str(have, qj_s(v))) qj_push(rs, v);
  } else
    QJ_EACH(i, v, have) qj_push(rs, v);
  qj *p = qj_obj(A_);
  qj_set(p, "id", qj_get(u, "id"));
  qj_set(p, "name", qj_str(A_, *S(u, "name") ? S(u, "name") : S(u, "id")));
  qj_set(p, "title", qj_str(A_, S(u, "title")));
  qj_set(p, "roles", rs);
  qj_set(p, "groups", qj_is(qj_get(u, "groups"), QJ_ARR) ? qj_get(u, "groups") : qj_arr(A_));
  qj_set(p, "_via", qj_str(A_, via));
  qj_set(p, "_user", qj_bool(A_, 1));
  return finish(x, p, S(u, "kind"));
}

static const char *cookie(quadra_ctx *x, quadra_req *r, const char *name) {
  const char *ck = quadra_req_header(r, "cookie");
  if (!ck) return 0;
  size_t nl = strlen(name);
  const char *p = ck;
  while (*p) {
    while (*p == ' ' || *p == ';') p++;
    const char *e = strchr(p, ';');
    size_t n = e ? (size_t)(e - p) : strlen(p);
    if (n > nl && !strncmp(p, name, nl) && p[nl] == '=') {
      const char *v = quadra_strndup(A_, p + nl + 1, n - nl - 1);
      size_t vl = strlen(v);
      if (vl >= 2 && v[0] == '"' && v[vl - 1] == '"') v = quadra_strndup(A_, v + 1, vl - 2);
      return v;
    }
    p += n;
  }
  return 0;
}

static qj *from_token(quadra_ctx *x, const char *tok) {
  const char *now = quadra_now(x);
  qj *r = Q1(x,
             "select t.id as token_id, t.roles as token_roles, (t.expires is not null and t.expires <= $2::timestamptz) as expired, t.revoked, "
             "(t.last_used is null or $2::timestamptz - t.last_used > interval '60 seconds') as stale, u.* "
             "from auth_token t join auth_user u on u.id = t.user_id where t.hash = $1",
             quadra_auth_sha(A_, tok), now);
  if (!r || qj_truthy(qj_get(r, "revoked")) || qj_gb(r, "disabled") || qj_gb(r, "expired")) return 0;
  const char *tid = quadra_i(x, qj_gi(r, "token_id", 0));
  if (qj_gb(r, "stale")) X(x, "update auth_token set last_used = $1::timestamptz where id = $2::bigint", now, tid);
  qj *p = user_person(x, r, qj_is(qj_get(r, "token_roles"), QJ_ARR) ? qj_get(r, "token_roles") : qj_arr(A_), "token");
  qj_set(p, "_token", qj_get(r, "token_id"));
  return p;
}

static qj *from_session(quadra_ctx *x, const char *tok) {
  const char *now = quadra_now(x), *h = quadra_auth_sha(A_, tok);
  qj *r = Q1(x,
             "select s.expires as s_expires, (s.expires <= $2::timestamptz or s.seen + $3::interval <= $2::timestamptz) as expired, "
             "($2::timestamptz - s.seen > interval '60 seconds') as stale, u.* from auth_session s join auth_user u on u.id = s.user_id where s.hash = $1",
             h, now, secs(x, AU.idle_s));
  if (!r) return 0;
  if (qj_gb(r, "disabled") || strcmp(S(r, "kind"), "human") || qj_gb(r, "expired")) {
    X(x, "delete from auth_session where hash = $1", h);
    return 0;
  }
  if (qj_gb(r, "stale")) X(x, "update auth_session set seen = $1::timestamptz where hash = $2", now, h);
  qj *p = user_person(x, r, 0, "session");
  qj_set(p, "_session", qj_str(A_, h));
  qj_set(p, "_session_expires", qj_get(r, "s_expires"));
  return p;
}

qj *quadra_auth_identify(quadra_ctx *x, quadra_req *r, const char **ck) {
  *ck = 0;
  quadra_auth_load(x);
  if (AU.none) return none_person(x);
  const char *h = quadra_req_header(r, "authorization");
  const char *bearer = h && !strncasecmp(h, "bearer ", 7) ? quadra_trim(A_, h + 7) : "";
  if (*bearer) {
    if (quadra_starts(bearer, QUADRA_TOKEN_PREFIX)) return from_token(x, bearer);
    qj *p = fixtures(x) ? qj_get(CFG->tokens, bearer) : 0;
    if (!p) return 0;
    p = qj_copy(A_, p);
    qj_set(p, "_via", qj_str(A_, "fixture"));
    return p;
  }
  const char *st = cookie(x, r, QUADRA_SESSION_COOKIE);
  if (st && *st) {
    qj *p = from_session(x, st);
    if (p) {
      *ck = st;
      return p;
    }
  }
  const char *ft = cookie(x, r, QUADRA_FIXTURE_COOKIE);
  if (ft && *ft && fixtures(x)) {
    qj *p = qj_get(CFG->tokens, ft);
    if (p && !strcmp(quadra_cfg_kind_of(CFG, p), "human")) {
      p = qj_copy(A_, p);
      qj_set(p, "_via", qj_str(A_, "fixture"));
      *ck = ft;
      return p;
    }
  }
  return 0;
}

int quadra_auth_csrf_ok(quadra_ctx *x, quadra_req *r, const char *tok) {
  if (!strcmp(r->method, "GET") || !strcmp(r->method, "HEAD") || !strcmp(r->method, "OPTIONS")) return 1;
  const char *got = quadra_req_header(r, "x-csrf-token");
  return quadra_auth_ct_eq(got ? got : "", quadra_auth_csrf_for(A_, tok));
}

int quadra_auth_secure(quadra_ctx *x, quadra_req *r) {
  const char *fp = quadra_req_header(r, "x-forwarded-proto");
  if (fp && !strcasecmp(fp, "https")) return 1;
  if (x->app->auth.secure) return 1;
  return quadra_starts(S(CFG->instance, "url"), "https://");
}

long long quadra_auth_admin_count(quadra_ctx *x, const char *exclude) {
  return qj_gi(Q1(x, "select count(*) as n from auth_user where not disabled and kind = 'human' and $1 = any(roles) and id <> $2", QUADRA_ADMIN_ROLE,
                  exclude ? exclude : ""),
               "n", 0);
}

static void bootstrap_env(quadra_ctx *x) {
  const char *uid = getenv("QUADRA_ADMIN_USER"), *pw = getenv("QUADRA_ADMIN_PASSWORD");
  if (!uid || !pw || !*pw) return;
  uid = quadra_lower(A_, quadra_trim(A_, uid));
  if (!*uid) return;
  if (quadra_auth_admin_count(x, 0) > 0 || Q1(x, "select 1 as x from auth_user where id = $1", uid)) return;
  qj *b = qj_obj(A_), *rs = qj_arr(A_);
  qj_push(rs, qj_str(A_, QUADRA_ADMIN_ROLE));
  qj_set(b, "id", qj_str(A_, uid));
  qj_set(b, "name", qj_str(A_, uid));
  qj_set(b, "roles", rs);
  qj_set(b, "password", qj_str(A_, pw));
  quadra_auth_create(x, b, "QUADRA_ADMIN_USER");
  fprintf(stderr, "created admin user %s from QUADRA_ADMIN_USER\n", uid);
}

void quadra_auth_start(quadra_ctx *x) {
  quadra_app *app = x->app;
  quadra_auth_conf(app);
  const char *want = getenv("QUADRA_AUTH"), *src = "env", *label = "QUADRA_AUTH";
  want = want ? quadra_trim(&app->perm, want) : "";
  if (!*want) {
    qj *m = qj_get(qj_get(CFG->raw, "auth"), "mode");
    want = qj_truthy(m) && qj_s(m) ? quadra_trim(&app->perm, qj_s(m)) : "";
    src = label = "config";
  }
  if (*want && strcmp(want, "none") && strcmp(want, "users")) quadra_raise(x, 500, "auth mode '%s' from %s: use none or users", want, label);
  app->auth.pinned = *want != 0;
  if (*want) {
    app->auth.d.none = !strcmp(want, "none");
    app->auth.d.mode = app->auth.d.none ? "none" : "users";
    app->auth.d.source = src;
  } else {
    app->auth.d.none = 1;
    app->auth.d.mode = "none";
    app->auth.d.source = "default";
  }
  quadra_auth_load(x);
  bootstrap_env(x);
  if (AU.none && app->do_register) fprintf(stderr, "WARNING auth mode none: no sign-in, every request acts as admin\n");
}

int quadra_auth_locked(quadra_ctx *x, const char *user, const char *ip) {
  const char *now = quadra_now(x), *win = secs(x, AU.lock_win_s);
  qj *r = Q1(x,
             "select count(*) as n from auth_attempt a where username = $1 and not ok and at > greatest($2::timestamptz - $3::interval, "
             "coalesce((select max(at) from auth_attempt b where b.username = $1 and b.ok), '-infinity'), "
             "coalesce((select unlocked from auth_user u where u.id = $1), '-infinity'))",
             user, now, win);
  if (qj_gi(r, "n", 0) >= AU.lock_n) return 1;
  if (ip && *ip) {
    r = Q1(x, "select count(*) as n from auth_attempt where ip = $1 and not ok and at > $2::timestamptz - $3::interval", ip, now, win);
    if (qj_gi(r, "n", 0) >= AU.ip_n) return 1;
  }
  return 0;
}

static void attempt(quadra_ctx *x, const char *user, const char *ip, int ok) {
  X(x, "insert into auth_attempt (at, username, ip, ok) values ($1::timestamptz, $2, $3, $4::boolean)", quadra_now(x), user, ip ? ip : "", ok ? "true" : "false");
}

qj *quadra_auth_login(quadra_ctx *x, const char *user, const char *pw, const char *ip, const char *agent, const char **tok, const char **why) {
  const char *now = quadra_now(x);
  *tok = 0;
  *why = 0;
  X(x, "delete from auth_attempt where at < $1::timestamptz - interval '1 day'", now);
  if (quadra_auth_locked(x, user, ip)) {
    attempt(x, user, ip, 0);
    *why = "locked";
    return 0;
  }
  qj *u = Q1(x, "select * from auth_user where id = $1", user);
  int good = u && !qj_gb(u, "disabled") && !strcmp(S(u, "kind"), "human") && *S(u, "password");
  int ok = quadra_auth_verify(x, good ? S(u, "password") : 0, strlen(pw) <= QUADRA_MAX_PASSWORD ? pw : "") && good;
  attempt(x, user, ip, ok);
  if (!ok) {
    *why = "wrong";
    return 0;
  }
  return quadra_auth_open_session(x, u, ip, agent, tok);
}

qj *quadra_auth_open_session(quadra_ctx *x, const qj *u, const char *ip, const char *agent, const char **tok) {
  const char *now = quadra_now(x);
  const char *t = quadra_auth_secret(A_, 0), *h = quadra_auth_sha(A_, t);
  qj *s = Q1(x,
             "insert into auth_session (hash, id, user_id, created, seen, expires, ip, user_agent) values ($1, $2, $3, $4::timestamptz, $4::timestamptz, "
             "$4::timestamptz + $5::interval, $6, $7) returning expires",
             h, hex_id(x), S(u, "id"), now, secs(x, AU.max_s), ip ? ip : "", quadra_auth_agent(x, agent));
  X(x, "update auth_user set last_login = $1::timestamptz where id = $2", now, S(u, "id"));
  qj *p = user_person(x, u, 0, "session");
  qj_set(p, "_session", qj_str(A_, h));
  qj_set(p, "_session_expires", qj_get(s, "expires"));
  *tok = t;
  return p;
}

int quadra_auth_setup_open(quadra_ctx *x) { return !AU.none && !fixtures(x) && quadra_auth_admin_count(x, 0) == 0; }

static void tx_begin(quadra_ctx *x) {
  quadra_begin(x);
  Q10(x, "select 1 as l from pg_advisory_xact_lock(7275617761)");
}

static qj *first_admin(quadra_ctx *x, const qj *b, const char *by) {
  qj *uv = qj_get(b, "username"), *pw = qj_get(b, "password");
  if (!uv) uv = qj_get(b, "id");
  if (!qj_is(b, QJ_OBJ) || !qj_is(uv, QJ_STR) || !pw || pw->t == QJ_NULL) quadra_raise(x, 400, "username and password required");
  qj *want = qj_obj(A_), *roles = qj_arr(A_), *groups = qj_arr(A_);
  for (int i = 0; i < qj_len(CFG->roles); i++)
    if (!strcmp(kind_of_role(CFG->roles->v[i]), "human")) qj_push(roles, qj_str(A_, CFG->roles->k[i]));
  qj_push(roles, qj_str(A_, QUADRA_ADMIN_ROLE));
  for (int i = 0; i < qj_len(CFG->groups); i++) qj_push(groups, qj_str(A_, CFG->groups->k[i]));
  qj_set(want, "id", qj_str(A_, quadra_lower(A_, quadra_trim(A_, qj_s(uv)))));
  qj_set(want, "name", qj_truthy(qj_get(b, "name")) ? qj_get(b, "name") : qj_str(A_, ""));
  qj_set(want, "title", qj_truthy(qj_get(b, "title")) ? qj_get(b, "title") : qj_str(A_, ""));
  qj_set(want, "roles", roles);
  qj_set(want, "groups", groups);
  qj_set(want, "password", pw);
  return quadra_auth_create(x, want, by);
}

qj *quadra_auth_setup(quadra_ctx *x, const qj *b, const char *ip, const char *agent, const char **tok) {
  if (AU.none) quadra_raise(x, 400, "sign-in is off: auth mode is none");
  jmp_buf jb, *old = x->jb;
  x->jb = &jb;
  if (setjmp(jb)) {
    x->jb = old;
    quadra_rollback(x);
    quadra_reraise(x);
  }
  tx_begin(x);
  if (quadra_auth_admin_count(x, 0) > 0) quadra_raise(x, 409, "setup is done: an admin exists");
  qj *u = first_admin(x, b, "setup");
  quadra_commit(x);
  x->jb = old;
  return quadra_auth_open_session(x, u, ip, agent, tok);
}

qj *quadra_auth_policy(quadra_ctx *x) {
  qj *o = qj_obj(A_);
  for (int i = 0; POLICY[i].k; i++) qj_set(o, POLICY[i].k, qj_int(A_, pol_get(&AU, i)));
  return o;
}

int quadra_auth_switchable(quadra_ctx *x) { return !x->app->auth.pinned; }

qj *quadra_auth_set_policy(quadra_ctx *x, const qj *b, const char **detail) {
  if (!qj_is(b, QJ_OBJ) || !qj_len(b)) {
    quadra_buf kb = {0};
    for (int i = 0; POLICY[i].k; i++) quadra_buf_printf(&kb, "%s%s", i ? ", " : "", POLICY[i].k);
    quadra_raise(x, 400, "policy fields required: %s", quadra_buf_take(&kb, A_));
  }
  for (int i = 0; i < qj_len(b); i++) {
    int k = policy_key(b->k[i]);
    if (k < 0) quadra_raise(x, 400, "unknown policy field %s", b->k[i]);
    const qj *v = b->v[i];
    if (!qj_is(v, QJ_INT) || v->i < POLICY[k].lo || v->i > POLICY[k].hi) {
      qj *ex = qj_obj(A_);
      qj_set(ex, "field", qj_str(A_, POLICY[k].k));
      quadra_raise_extra(x, 400, ex, "%s must be a whole number from %lld to %lld", POLICY[k].k, POLICY[k].lo, POLICY[k].hi);
    }
  }
  quadra_auth_load(x);
  quadra_auth_set was = AU;
  X(x, "insert into auth_setting (id, policy, updated) values (1, $1::jsonb, $2::timestamptz) on conflict (id) do update set policy = auth_setting.policy || excluded.policy, "
       "updated = excluded.updated",
    qj_text(A_, b), quadra_now(x));
  quadra_auth_changed(x->app);
  quadra_auth_load(x);
  quadra_buf d = {0};
  int any = 0;
  for (int i = 0; i < qj_len(b); i++) {
    int k = policy_key(b->k[i]);
    if (pol_get(&was, k) != b->v[i]->i) quadra_buf_printf(&d, "%s%s: %lld -> %lld", any++ ? "; " : "", POLICY[k].k, pol_get(&was, k), b->v[i]->i);
  }
  *detail = d.p ? quadra_buf_take(&d, A_) : "";
  return quadra_auth_policy(x);
}

qj *quadra_auth_set_mode(quadra_ctx *x, const qj *mv, const qj *admin, const char *by, const char **was, long long *ended) {
  const char *mode = qj_is(mv, QJ_STR) ? qj_s(mv) : 0;
  if (!mode || (strcmp(mode, "none") && strcmp(mode, "users"))) quadra_raise(x, 400, "mode must be none or users");
  jmp_buf jb, *old = x->jb;
  x->jb = &jb;
  if (setjmp(jb)) {
    x->jb = old;
    quadra_rollback(x);
    quadra_reraise(x);
  }
  tx_begin(x);
  quadra_auth_load(x);
  if (x->app->auth.pinned) {
    qj *ex = qj_obj(A_);
    qj_set(ex, "source", qj_str(A_, AU.source));
    quadra_raise_extra(x, 409, ex, "auth mode is set by %s", strcmp(AU.source, "env") ? "the config file" : "QUADRA_AUTH");
  }
  *was = AU.mode;
  *ended = 0;
  qj *u = 0;
  int has_admin = admin && admin->t != QJ_NULL;
  if (!strcmp(mode, "users")) {
    long long n = quadra_auth_admin_count(x, 0);
    if (has_admin && n > 0) quadra_raise(x, 409, "setup is done: an admin exists");
    if (!n) {
      if (!has_admin) quadra_raise(x, 400, "switching to users needs an admin: give admin {username, password}");
      u = first_admin(x, admin, by);
    }
  } else
    *ended = X0(x, "delete from auth_session");
  X(x, "insert into auth_setting (id, mode, updated) values (1, $1, $2::timestamptz) on conflict (id) do update set mode = excluded.mode, updated = excluded.updated", mode,
    quadra_now(x));
  quadra_commit(x);
  x->jb = old;
  quadra_auth_changed(x->app);
  quadra_auth_load(x);
  return u;
}

int quadra_auth_failures(quadra_ctx *x, const char *user, const char *ip, const char **until) {
  qj *r = Q1(x,
             "with c as (select greatest($2::timestamptz - $3::interval, coalesce((select max(at) from auth_attempt b where b.username = $1 and b.ok), '-infinity'), "
             "coalesce((select unlocked from auth_user u where u.id = $1), '-infinity')) as t), "
             "f as (select at from auth_attempt, c where username = $1 and not ok and at > c.t order by at desc limit $4::int), "
             "g as (select at from auth_attempt where $5 <> '' and ip = $5 and not ok and at > $2::timestamptz - $3::interval order by at desc limit $6::int) "
             "select (select count(*) from f) as fu, (select count(*) from g) as fi, "
             "greatest((select at from f order by at desc offset $4::int - 1 limit 1), (select at from g order by at desc offset $6::int - 1 limit 1)) + $3::interval as until",
             user, quadra_now(x), secs(x, AU.lock_win_s), quadra_i(x, AU.lock_n), ip ? ip : "", quadra_i(x, AU.ip_n));
  long long lu = AU.lock_n - qj_gi(r, "fu", 0), li = AU.ip_n - qj_gi(r, "fi", 0);
  *until = qj_gs(r, "until");
  long long left = lu < li ? lu : li;
  return left < 0 ? 0 : (int)left;
}

void quadra_auth_unlock(quadra_ctx *x, const char *uid) {
  quadra_auth_get(x, uid);
  X(x, "update auth_user set unlocked = $1::timestamptz, updated = $1::timestamptz where id = $2", quadra_now(x), uid);
}

const char *quadra_auth_live_sql(quadra_ctx *x, quadra_params *pr) {
  const char *now = quadra_param(pr, quadra_now(x));
  return quadra_printf(A_, "expires > %s::timestamptz and seen > %s::timestamptz - %s::interval", now, now, quadra_param(pr, secs(x, AU.idle_s)));
}

qj *quadra_auth_sessions(quadra_ctx *x, const char *uid, const char *current, long long size, long long off, long long *total) {
  quadra_params pr = {.a = A_};
  const char *u = quadra_param(&pr, uid);
  const char *live = quadra_auth_live_sql(x, &pr);
  *total = qj_gi(qj_at(quadra_qp(x, quadra_printf(A_, "select count(*) as n from auth_session where user_id = %s and %s", u, live), &pr), 0), "n", 0);
  const char *cur = quadra_param(&pr, current ? current : ""), *idle = quadra_param(&pr, secs(x, AU.idle_s));
  const char *lim = quadra_param(&pr, quadra_i(x, size)), *of = quadra_param(&pr, quadra_i(x, off));
  qj *rows = quadra_qp(x,
                       quadra_printf(A_,
                                     "select id, user_id as user, created, seen, least(expires, seen + %s::interval) as expires, ip, user_agent, hash = %s as current "
                                     "from auth_session where user_id = %s and %s order by seen desc, id limit %s::bigint offset %s::bigint",
                                     idle, cur, u, live, lim, of),
                       &pr);
  return rows ? rows : qj_arr(A_);
}

long long quadra_auth_end_sessions(quadra_ctx *x, const char *uid, const char *keep) {
  return X(x, "delete from auth_session where user_id = $1 and hash <> $2", uid, keep ? keep : "");
}

const char *quadra_auth_end_session(quadra_ctx *x, const char *sid, const char *owner, const char **hash) {
  int ok = sid && strlen(sid) == 2 * QUADRA_SESSION_ID;
  for (const char *p = sid; ok && *p; p++)
    if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) ok = 0;
  if (!ok) quadra_raise(x, 404, "unknown session %s", sid ? sid : "");
  qj *r = Q1(x, "select user_id, hash from auth_session where id = $1", sid);
  if (!r || (owner && strcmp(S(r, "user_id"), owner))) quadra_raise(x, 404, "unknown session %s", sid);
  X(x, "delete from auth_session where id = $1", sid);
  *hash = S(r, "hash");
  return S(r, "user_id");
}

void quadra_auth_logout(quadra_ctx *x, const qj *p) {
  if (p && qj_gs(p, "_session")) X(x, "delete from auth_session where hash = $1", qj_gs(p, "_session"));
}

static int str_list(const qj *v) {
  if (!qj_is(v, QJ_ARR)) return 0;
  qj *e;
  QJ_EACH(i, e, v) if (!qj_is(e, QJ_STR)) return 0;
  return 1;
}

static qj *uniq(quadra_ctx *x, const qj *v) {
  qj *out = qj_arr(A_), *e;
  QJ_EACH(i, e, v) if (!qj_has_str(out, qj_s(e))) qj_push(out, e);
  return out;
}

static qj *check_roles(quadra_ctx *x, const char *kind, const qj *roles) {
  if (!str_list(roles)) quadra_raise(x, 400, "roles must be a list of role names");
  qj *r;
  QJ_EACH(i, r, roles) {
    const char *n = qj_s(r);
    if (!strcmp(n, QUADRA_ADMIN_ROLE)) {
      if (strcmp(kind, "human")) quadra_raise(x, 400, "only human users can hold the admin role");
      continue;
    }
    qj *rc = qj_get(CFG->roles, n);
    if (!rc) quadra_raise(x, 400, "unknown role %s", n);
    if (strcmp(kind_of_role(rc), kind)) quadra_raise(x, 400, "role %s is for %s accounts, not %s", n, kind_of_role(rc), kind);
  }
  return uniq(x, roles);
}

static qj *check_groups(quadra_ctx *x, const qj *groups) {
  if (!str_list(groups)) quadra_raise(x, 400, "groups must be a list of group names");
  qj *g;
  QJ_EACH(i, g, groups) if (!qj_get(CFG->groups, qj_s(g))) quadra_raise(x, 400, "unknown group %s", qj_s(g));
  return uniq(x, groups);
}

void quadra_auth_check_password(quadra_ctx *x, const qj *pw) {
  if (!qj_is(pw, QJ_STR) || chars(qj_s(pw)) < (size_t)AU.min_pw) quadra_raise(x, 400, "password must be at least %d characters", AU.min_pw);
  if (chars(qj_s(pw)) > QUADRA_MAX_PASSWORD) quadra_raise(x, 400, "password must be at most %d characters", QUADRA_MAX_PASSWORD);
}

static const char *text_field(quadra_ctx *x, const qj *b, const char *k, const char *msg) {
  qj *v = qj_get(b, k);
  if (!qj_truthy(v)) return "";
  if (!qj_is(v, QJ_STR) || chars(qj_s(v)) > 200) quadra_raise(x, 400, "%s", msg);
  return qj_s(v);
}

qj *quadra_auth_get(quadra_ctx *x, const char *uid) {
  qj *u = Q1(x, "select * from auth_user where id = $1", uid);
  if (!u) quadra_raise(x, 404, "unknown user %s", uid);
  return u;
}

qj *quadra_auth_create(quadra_ctx *x, const qj *b, const char *by) {
  qj *idv = qj_get(b, "id");
  if (!qj_is(idv, QJ_STR) || !id_ok(qj_s(idv)))
    quadra_raise(x, 400, "id must be 1-64 lowercase letters, digits, '.', '_' or '-', starting with a letter or digit");
  const char *uid = qj_s(idv);
  qj *kv = qj_get(b, "kind");
  const char *kind = qj_truthy(kv) ? (qj_is(kv, QJ_STR) ? qj_s(kv) : "") : "human";
  if (strcmp(kind, "human") && strcmp(kind, "service") && strcmp(kind, "agent")) quadra_raise(x, 400, "kind must be human, service or agent");
  if (qj_get(CFG->people, uid)) quadra_raise(x, 409, "id %s is taken by a configured identity", uid);
  qj *rv = qj_get(b, "roles"), *gv = qj_get(b, "groups");
  qj *roles = check_roles(x, kind, qj_truthy(rv) ? rv : qj_arr(A_));
  qj *groups = check_groups(x, qj_truthy(gv) ? gv : qj_arr(A_));
  qj *pw = qj_get(b, "password");
  int has_pw = pw && pw->t != QJ_NULL;
  if (has_pw && strcmp(kind, "human")) quadra_raise(x, 400, "%s accounts sign in with API tokens, not passwords", kind);
  if (qj_has_str(roles, QUADRA_ADMIN_ROLE) && !qj_truthy(pw)) quadra_raise(x, 400, "an admin needs a password");
  if (has_pw) quadra_auth_check_password(x, pw);
  const char *msg = "name and title must be text of at most 200 characters";
  const char *name = text_field(x, b, "name", msg), *title = text_field(x, b, "title", msg);
  if (Q1(x, "select 1 as x from auth_user where id = $1", uid)) quadra_raise(x, 409, "user %s exists", uid);
  const char *now = quadra_now(x);
  X(x,
    "insert into auth_user (id, name, title, kind, roles, groups, password, created, updated, created_by) "
    "values ($1, $2, $3, $4, $5::text[], $6::text[], $7, $8::timestamptz, $8::timestamptz, $9)",
    uid, name, title, kind, quadra_pg_array(A_, roles), quadra_pg_array(A_, groups), qj_truthy(pw) ? quadra_auth_hash(A_, qj_s(pw)) : 0, now, by);
  return quadra_auth_get(x, uid);
}

static const char *joined(quadra_ctx *x, const qj *v) {
  quadra_buf b = {0};
  qj *e;
  QJ_EACH(i, e, v) quadra_buf_printf(&b, "%s%s", i ? "," : "", qj_s(e) ? qj_s(e) : "");
  return b.p ? quadra_buf_take(&b, A_) : "";
}

static int same_list(const qj *a, const qj *b) {
  if (qj_len(a) != qj_len(b)) return 0;
  for (int i = 0; i < qj_len(a); i++)
    if (strcmp(qj_s(qj_at(a, i)) ? qj_s(qj_at(a, i)) : "", qj_s(qj_at(b, i)) ? qj_s(qj_at(b, i)) : "")) return 0;
  return 1;
}

qj *quadra_auth_update(quadra_ctx *x, const char *uid, const qj *b, const char **detail) {
  qj *u = quadra_auth_get(x, uid);
  quadra_buf ch = {0};
  int any = 0;
  const char *name = S(u, "name"), *title = S(u, "title");
  qj *roles = qj_get(u, "roles"), *groups = qj_get(u, "groups");
  int disabled = qj_gb(u, "disabled");
  static const char *tk[] = {"name", "title"};
  for (int i = 0; i < 2; i++) {
    qj *v = qj_get(b, tk[i]);
    if (!v) continue;
    if (!qj_is(v, QJ_STR) || chars(qj_s(v)) > 200) quadra_raise(x, 400, "%s must be text of at most 200 characters", tk[i]);
    if (strcmp(qj_s(v), S(u, tk[i]))) {
      if (i == 0) name = qj_s(v);
      else title = qj_s(v);
      quadra_buf_printf(&ch, "%s%s: %s -> %s", any++ ? "; " : "", tk[i], S(u, tk[i]), qj_s(v));
    }
  }
  qj *rv = qj_get(b, "roles");
  if (rv) {
    qj *rs = check_roles(x, S(u, "kind"), rv);
    if (!same_list(rs, roles)) {
      if (qj_has_str(rs, QUADRA_ADMIN_ROLE) && !*S(u, "password")) quadra_raise(x, 400, "an admin needs a password");
      quadra_buf_printf(&ch, "%sroles: %s -> %s", any++ ? "; " : "", joined(x, roles), joined(x, rs));
      roles = rs;
    }
  }
  qj *gv = qj_get(b, "groups");
  if (gv) {
    qj *gs = check_groups(x, gv);
    if (!same_list(gs, groups)) {
      quadra_buf_printf(&ch, "%sgroups: %s -> %s", any++ ? "; " : "", joined(x, groups), joined(x, gs));
      groups = gs;
    }
  }
  qj *dv = qj_get(b, "disabled");
  if (dv) {
    if (!qj_is(dv, QJ_BOOL)) quadra_raise(x, 400, "disabled must be true or false");
    if (dv->b != disabled) {
      quadra_buf_printf(&ch, "%sdisabled: %s -> %s", any++ ? "; " : "", disabled ? "true" : "false", dv->b ? "true" : "false");
      disabled = dv->b;
    }
  }
  *detail = "";
  if (!any) {
    quadra_buf_free(&ch);
    return u;
  }
  int was = qj_has_str(qj_get(u, "roles"), QUADRA_ADMIN_ROLE) && !qj_gb(u, "disabled") && !strcmp(S(u, "kind"), "human");
  int still = qj_has_str(roles, QUADRA_ADMIN_ROLE) && !disabled;
  if (was && !still && quadra_auth_admin_count(x, uid) == 0) {
    quadra_buf_free(&ch);
    quadra_raise(x, 409, "this change would leave no admin");
  }
  *detail = quadra_buf_take(&ch, A_);
  X(x, "update auth_user set name = $2, title = $3, roles = $4::text[], groups = $5::text[], disabled = $6::boolean, updated = $7::timestamptz where id = $1", uid,
    name, title, quadra_pg_array(A_, roles), quadra_pg_array(A_, groups), disabled ? "true" : "false", quadra_now(x));
  if (disabled && !qj_gb(u, "disabled")) X(x, "delete from auth_session where user_id = $1", uid);
  return quadra_auth_get(x, uid);
}

void quadra_auth_set_password(quadra_ctx *x, const char *uid, const qj *pw, const char *keep) {
  qj *u = quadra_auth_get(x, uid);
  if (strcmp(S(u, "kind"), "human")) quadra_raise(x, 400, "%s accounts sign in with API tokens, not passwords", S(u, "kind"));
  quadra_auth_check_password(x, pw);
  const char *now = quadra_now(x);
  X(x, "update auth_user set password = $1, unlocked = $2::timestamptz, updated = $2::timestamptz where id = $3", quadra_auth_hash(A_, qj_s(pw)), now, uid);
  X(x, "delete from auth_session where user_id = $1 and hash <> $2", uid, keep ? keep : "");
}

qj *quadra_auth_issue_token(quadra_ctx *x, const char *owner, const qj *name, const qj *roles, const qj *days, const char *by, const char **tok) {
  if (!qj_is(name, QJ_STR) || !*quadra_trim(A_, qj_s(name)) || chars(qj_s(name)) > 200) quadra_raise(x, 400, "name must be text of 1-200 characters");
  const char *now = quadra_now(x), *exp = 0;
  if (days && days->t != QJ_NULL) {
    if (!qj_is(days, QJ_INT) || days->i < 1 || days->i > 3650) quadra_raise(x, 400, "expires_days must be a whole number from 1 to 3650");
    exp = quadra_printf(A_, "%lld days", days->i);
  }
  const char *t = quadra_auth_secret(A_, QUADRA_TOKEN_PREFIX);
  qj *r = Q1(x,
             "insert into auth_token (hash, user_id, name, roles, created, expires, created_by) "
             "values ($1, $2, $3, $4::text[], $5::timestamptz, $5::timestamptz + $6::interval, $7) returning *",
             quadra_auth_sha(A_, t), owner, quadra_trim(A_, qj_s(name)), quadra_pg_array(A_, roles), now, exp, by);
  *tok = t;
  return r;
}

qj *quadra_auth_user_view(quadra_ctx *x, const qj *u, int locked) {
  qj *o = qj_obj(A_);
  qj_set(o, "id", qj_get(u, "id"));
  qj_set(o, "name", qj_str(A_, *S(u, "name") ? S(u, "name") : S(u, "id")));
  qj_set(o, "title", qj_str(A_, S(u, "title")));
  qj_set(o, "kind", qj_get(u, "kind"));
  qj_set(o, "roles", qj_is(qj_get(u, "roles"), QJ_ARR) ? qj_get(u, "roles") : qj_arr(A_));
  qj_set(o, "groups", qj_is(qj_get(u, "groups"), QJ_ARR) ? qj_get(u, "groups") : qj_arr(A_));
  qj_set(o, "disabled", qj_bool(A_, qj_gb(u, "disabled")));
  qj_set(o, "has_password", qj_bool(A_, *S(u, "password") != 0));
  qj_set(o, "last_login", qj_get(u, "last_login"));
  qj_set(o, "created", qj_get(u, "created"));
  qj_set(o, "updated", qj_get(u, "updated"));
  if (locked >= 0) qj_set(o, "locked", qj_bool(A_, locked));
  return o;
}

qj *quadra_auth_token_view(quadra_ctx *x, const qj *t) {
  qj *o = qj_obj(A_);
  qj_set(o, "id", qj_get(t, "id"));
  qj_set(o, "user", qj_get(t, "user_id"));
  qj_set(o, "name", qj_get(t, "name"));
  qj_set(o, "roles", qj_is(qj_get(t, "roles"), QJ_ARR) ? qj_get(t, "roles") : qj_arr(A_));
  qj_set(o, "created", qj_get(t, "created"));
  qj_set(o, "expires", qj_get(t, "expires"));
  qj_set(o, "last_used", qj_get(t, "last_used"));
  qj_set(o, "revoked", qj_get(t, "revoked"));
  qj_set(o, "created_by", qj_get(t, "created_by"));
  return o;
}

static const char *arg(int argc, char **argv, const char *name) {
  for (int i = 0; i < argc - 1; i++)
    if (!strcmp(argv[i], name)) return argv[i + 1];
  return 0;
}

static int has(int argc, char **argv, const char *name) {
  for (int i = 0; i < argc; i++)
    if (!strcmp(argv[i], name)) return 1;
  return 0;
}

static qj *args_of(quadra_ctx *x, int argc, char **argv, const char *name) {
  qj *o = qj_arr(A_);
  for (int i = 0; i < argc - 1; i++)
    if (!strcmp(argv[i], name)) qj_push(o, qj_str(A_, argv[++i]));
  return o;
}

static char *read_line(quadra_ctx *x, FILE *f) {
  quadra_buf b = {0};
  int c;
  while ((c = fgetc(f)) != EOF && c != '\n') {
    if (b.n > QUADRA_MAX_PASSWORD * 4) break;
    quadra_buf_putc(&b, (char)c);
  }
  if (c == EOF && !b.n) return 0;
  if (b.n && b.p[b.n - 1] == '\r') b.p[--b.n] = 0;
  return b.p ? quadra_buf_take(&b, A_) : quadra_strdup(A_, "");
}

static char *prompt(quadra_ctx *x, const char *label) {
#ifndef _WIN32
  struct termios old, quiet;
  if (tcgetattr(0, &old)) return 0;
  quiet = old;
  quiet.c_lflag &= (tcflag_t)~ECHO;
  fprintf(stderr, "%s", label);
  fflush(stderr);
  tcsetattr(0, TCSAFLUSH, &quiet);
  char *s = read_line(x, stdin);
  tcsetattr(0, TCSAFLUSH, &old);
  fprintf(stderr, "\n");
  return s;
#else
  (void)x;
  (void)label;
  return 0;
#endif
}

static qj *password_arg(quadra_ctx *x, int argc, char **argv) {
  char *pw = 0;
  if (has(argc, argv, "--password-stdin")) pw = read_line(x, stdin);
  else if (isatty(0)) {
    pw = prompt(x, "Password: ");
    char *again = pw ? prompt(x, "Repeat password: ") : 0;
    if (!again || strcmp(pw, again)) quadra_raise(x, 400, "passwords do not match");
  }
  if (!pw) quadra_raise(x, 400, "a password is required: use --password-stdin or run in a terminal");
  return qj_str(A_, pw);
}

static void put(quadra_ctx *x, const qj *v) { puts(qj_text(A_, v)); }

int quadra_user_main(quadra_ctx *x, int argc, char **argv) {
  const char *act = argc ? argv[0] : "";
  const char *id = argc > 1 && argv[1][0] != '-' ? argv[1] : 0;
  if (!strcmp(act, "list")) {
    qj *rows = Q0(x, "select * from auth_user order by id"), *u, *out = qj_arr(A_);
    QJ_EACH(i, u, rows) qj_push(out, quadra_auth_user_view(x, u, -1));
    put(x, out);
    return 0;
  }
  if (!id) {
    fputs("usage: quadra user add ID [--name N] [--title T] [--kind human|service|agent] [--admin] [--role R]... [--group G]... [--password-stdin]\n"
          "       quadra user passwd ID [--password-stdin]\n"
          "       quadra user token ID --name N [--role R]... [--days N]\n"
          "       quadra user list\n",
          stderr);
    return 2;
  }
  if (!strcmp(act, "add")) {
    qj *b = qj_obj(A_), *roles = args_of(x, argc, argv, "--role");
    if (has(argc, argv, "--admin") && !qj_has_str(roles, QUADRA_ADMIN_ROLE)) qj_push(roles, qj_str(A_, QUADRA_ADMIN_ROLE));
    const char *kind = arg(argc, argv, "--kind") ? arg(argc, argv, "--kind") : "human";
    qj_set(b, "id", qj_str(A_, quadra_lower(A_, id)));
    qj_set(b, "kind", qj_str(A_, kind));
    qj_set(b, "name", qj_str(A_, arg(argc, argv, "--name") ? arg(argc, argv, "--name") : ""));
    qj_set(b, "title", qj_str(A_, arg(argc, argv, "--title") ? arg(argc, argv, "--title") : ""));
    qj_set(b, "roles", roles);
    qj_set(b, "groups", args_of(x, argc, argv, "--group"));
    if (!strcmp(kind, "human")) qj_set(b, "password", password_arg(x, argc, argv));
    put(x, quadra_auth_user_view(x, quadra_auth_create(x, b, "cli"), -1));
    return 0;
  }
  if (!strcmp(act, "passwd")) {
    quadra_auth_set_password(x, quadra_lower(A_, id), password_arg(x, argc, argv), 0);
    puts("{\"ok\": true}");
    return 0;
  }
  if (!strcmp(act, "token")) {
    qj *u = quadra_auth_get(x, quadra_lower(A_, id));
    qj *roles = args_of(x, argc, argv, "--role"), *r;
    if (!roles->n) QJ_EACH(i, r, qj_get(u, "roles")) if (strcmp(qj_s(r), QUADRA_ADMIN_ROLE)) qj_push(roles, r);
    QJ_EACH(i, r, roles) if (!qj_has_str(qj_get(u, "roles"), qj_s(r))) quadra_raise(x, 400, "role %s is not held by %s", qj_s(r), S(u, "id"));
    const char *d = arg(argc, argv, "--days");
    const char *tok;
    qj *t = quadra_auth_issue_token(x, S(u, "id"), qj_str(A_, arg(argc, argv, "--name") ? arg(argc, argv, "--name") : ""), uniq(x, roles),
                                    d ? qj_int(A_, atoll(d)) : 0, "cli", &tok);
    qj *o = quadra_auth_token_view(x, t);
    qj_set(o, "token", qj_str(A_, tok));
    put(x, o);
    return 0;
  }
  fprintf(stderr, "unknown user command %s\n", act);
  return 2;
}
