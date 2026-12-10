#include "store.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WORK_MEM "select set_config('work_mem', '64MB', false) from pg_settings where name = 'work_mem' and setting::bigint < 65536"

static char *with_opts(quadra_arena *a, const char *url, const char *options) {
  if (!options || !*options) return (char *)url;
  if (strstr(url, "://")) return quadra_printf(a, "%s%soptions=%s", url, strchr(url, '?') ? "&" : "?", quadra_urlenc(a, options));
  quadra_buf b = {0};
  quadra_buf_put(&b, url);
  quadra_buf_put(&b, " options='");
  for (const char *p = options; *p; p++) {
    if (*p == '\'' || *p == '\\') quadra_buf_putc(&b, '\\');
    quadra_buf_putc(&b, *p);
  }
  quadra_buf_putc(&b, '\'');
  return quadra_buf_take(&b, a);
}

int quadra_conn_fail(quadra_conn *c, quadra_err *e) {
  const char *m = c && c->g ? spg_errmsg(c->g) : 0;
  if (!m && c && c->pg) m = PQerrorMessage(c->pg);
  quadra_fail(e, 400, "%s", m && *m ? m : "database error");
  if (c && c->g) spg_reset(c->g);
  if (c && c->pg && PQtransactionStatus(c->pg) == PQTRANS_INERROR) PQclear(PQexec(c->pg, "rollback"));
  return -1;
}

quadra_conn *quadra_conn_open(const quadra_conn_opts *o, const char **lib, quadra_err *e) {
  quadra_arena a = {0};
  quadra_conn *c = calloc(1, sizeof *c);
  if (!c) abort();
  c->read_only = o->read_only;
  c->pg = PQconnectdb(with_opts(&a, o->url, o->options));
  quadra_arena_reset(&a);
  if (PQstatus(c->pg) != CONNECTION_OK) {
    quadra_fail(e, 503, "postgres: cannot connect: %s", PQerrorMessage(c->pg));
    quadra_conn_close(c);
    return 0;
  }
  PQclear(PQexec(c->pg, o->read_only ? "set client_min_messages = warning; set timezone = 'UTC'; set application_name = 'quadra-ro'; " WORK_MEM
                                      : "set client_min_messages = warning; set timezone = 'UTC'; set application_name = 'quadra-rw'; " WORK_MEM));
  c->g = spg_open(c->pg);
  const char *l = 0;
  if (!c->g || !spg_install(c->g, &l)) {
    quadra_conn_fail(c, e);
    quadra_conn_close(c);
    return 0;
  }
  if (lib) *lib = l;
  if (o->schema) {
    int ex = 0;
    if (!spg_store_exists(c->g, o->schema, &ex)) {
      quadra_conn_fail(c, e);
      quadra_conn_close(c);
      return 0;
    }
    if (ex && !spg_store_use(c->g, o->schema)) {
      quadra_conn_fail(c, e);
      quadra_conn_close(c);
      return 0;
    }
  }
  return c;
}

int quadra_conn_use(quadra_conn *c, const char *schema, const char *fns, const char *knn_iri, const char *knn_sql, quadra_err *e) {
  if (!spg_store_use(c->g, schema)) return quadra_conn_fail(c, e);
  if (fns && *fns && (!c->fns || strcmp(c->fns, fns))) {
    for (const char *p = fns; *p;) {
      const char *end = strchr(p, '\n');
      if (!end) end = p + strlen(p);
      char ent[1024], *eq, *col;
      snprintf(ent, sizeof ent, "%.*s", (int)(end - p), p);
      p = *end ? end + 1 : end;
      if (!(eq = strchr(ent, '='))) continue;
      *eq++ = 0;
      if ((col = strchr(eq, '='))) *col = 0;
      if (!spg_register_function(c->g, ent, eq, -1)) return quadra_conn_fail(c, e);
    }
    c->fns = fns;
  }
  if (knn_iri && knn_sql && (!c->knn_sql || strcmp(c->knn_sql, knn_sql))) {
    if (!spg_register_knn(c->g, knn_iri, knn_sql) || !spg_register_knn_score(c->g, knn_iri, "urn:quadra:similar")) return quadra_conn_fail(c, e);
    for (const char *p = fns ? fns : ""; *p;) {
      const char *end = strchr(p, '\n');
      if (!end) end = p + strlen(p);
      char ent[1024], *eq, *col;
      snprintf(ent, sizeof ent, "%.*s", (int)(end - p), p);
      p = *end ? end + 1 : end;
      if (!(eq = strchr(ent, '=')) || !(col = strchr(eq + 1, '='))) continue;
      *eq = 0;
      if (!spg_register_knn_column(c->g, knn_iri, ent, col + 1)) return quadra_conn_fail(c, e);
    }
    c->knn_iri = knn_iri;
    c->knn_sql = knn_sql;
  }
  if (c->read_only && !c->ro_ready) {
    PGresult *r = PQexec(c->pg, "begin read write; select sp_ro_session(); commit");
    int ok = PQresultStatus(r) == PGRES_COMMAND_OK || PQresultStatus(r) == PGRES_TUPLES_OK;
    PQclear(r);
    if (!ok) return quadra_conn_fail(c, e);
    c->ro_ready = 1;
  }
  return 0;
}

int quadra_conn_ok(quadra_conn *c) { return c && c->pg && PQstatus(c->pg) == CONNECTION_OK; }

void quadra_conn_close(quadra_conn *c) {
  if (!c) return;
  free(c->pre);
  if (c->g) spg_close(c->g);
  if (c->pg) PQfinish(c->pg);
  free(c);
}

static qj *pg_array(quadra_arena *a, const char *s, int elem) {
  qj *out = qj_arr(a);
  if (*s != '{') return out;
  s++;
  while (*s && *s != '}') {
    quadra_buf b = {0};
    int quoted = 0;
    if (*s == '"') {
      quoted = 1;
      s++;
      while (*s && *s != '"') {
        if (*s == '\\' && s[1]) s++;
        quadra_buf_putc(&b, *s++);
      }
      if (*s) s++;
    } else {
      while (*s && *s != ',' && *s != '}') quadra_buf_putc(&b, *s++);
    }
    const char *t = b.p ? b.p : "";
    if (!quoted && !strcmp(t, "NULL")) qj_push(out, qj_null(a));
    else if (elem == 1) qj_push(out, qj_int(a, atoll(t)));
    else if (elem == 2) qj_push(out, qj_bool(a, t[0] == 't'));
    else if (elem == 3) qj_push(out, qj_num(a, atof(t)));
    else qj_push(out, qj_strn(a, t, b.n));
    quadra_buf_free(&b);
    if (*s == ',') s++;
  }
  return out;
}

static char *pg_ts(quadra_arena *a, const char *s) {
  long long us;
  char t[64];
  snprintf(t, sizeof t, "%s", s);
  size_t n = strlen(t);
  if (n >= 3 && (t[n - 3] == '+' || t[n - 3] == '-') && t[n - 2] >= '0') {
    if (n + 3 < sizeof t) {
      t[n] = ':';
      t[n + 1] = '0';
      t[n + 2] = '0';
      t[n + 3] = 0;
    }
  }
  if (quadra_parse_iso(t, &us) == 0) return quadra_iso_us(a, us);
  return quadra_strdup(a, s);
}

qj *quadra_pg_value(quadra_arena *a, PGresult *r, int i, int j) {
  if (PQgetisnull(r, i, j)) return qj_null(a);
  const char *v = PQgetvalue(r, i, j);
  switch (PQftype(r, j)) {
    case 16: return qj_bool(a, v[0] == 't');
    case 20:
    case 21:
    case 23:
    case 26: return qj_int(a, atoll(v));
    case 700:
    case 701: return qj_num(a, atof(v));
    case 1700: return strchr(v, '.') ? qj_num(a, atof(v)) : qj_int(a, atoll(v));
    case 114:
    case 3802: {
      quadra_err e;
      qj *x = qj_parse(a, v, strlen(v), &e);
      return x ? x : qj_str(a, v);
    }
    case 1184:
    case 1114: return qj_str(a, pg_ts(a, v));
    case 1000: return pg_array(a, v, 2);
    case 1005:
    case 1007:
    case 1016: return pg_array(a, v, 1);
    case 1021:
    case 1022: return pg_array(a, v, 3);
    case 1009:
    case 1015:
    case 1014: return pg_array(a, v, 0);
    case 199:
    case 3807: {
      qj *out = qj_arr(a);
      qj *x = pg_array(a, v, 0), *el;
      QJ_EACH(k, el, x) {
        quadra_err e;
        qj *p = qj_s(el) ? qj_parse(a, qj_s(el), strlen(qj_s(el)), &e) : 0;
        qj_push(out, p ? p : el);
      }
      return out;
    }
  }
  return qj_strn(a, v, (size_t)PQgetlength(r, i, j));
}

qj *quadra_pg_rows(quadra_arena *a, PGresult *r) {
  qj *out = qj_arr(a);
  int nr = PQntuples(r), nf = PQnfields(r);
  for (int i = 0; i < nr; i++) {
    qj *row = qj_obj(a);
    for (int j = 0; j < nf; j++) qj_set(row, PQfname(r, j), quadra_pg_value(a, r, i, j));
    qj_push(out, row);
  }
  return out;
}

static double slow_ms(void) {
  static double v = -1;
  if (v < 0) {
    const char *s = getenv("QUADRA_SLOW_MS");
    v = s && *s ? atof(s) : 200;
  }
  return v;
}

typedef struct {
  PGconn *c;
  int pid, seen;
  uint64_t h;
} prep_slot;

#define PREP_SLOTS 4096
#define PREP_MAX 3072

static __thread prep_slot *preps;
static __thread int nprep;

static PGresult *run_params(PGconn *c, const char *sql, int n, const char *const *params) {
  uint64_t h = 1469598103934665603ULL;
  for (const unsigned char *s = (const unsigned char *)sql; *s; s++) h = (h ^ *s) * 1099511628211ULL;
  int pid = PQbackendPID(c);
  if (!preps) preps = calloc(PREP_SLOTS, sizeof *preps);
  uint64_t k = (h ^ (uint64_t)(uintptr_t)c * 0x9e3779b97f4a7c15ULL ^ (uint64_t)pid) % PREP_SLOTS;
  prep_slot *sl = 0;
  for (int i = 0; i < PREP_SLOTS; i++, k = (k + 1) % PREP_SLOTS) {
    prep_slot *q = &preps[k];
    if (q->c == c && q->pid == pid && q->h == h) {
      sl = q;
      break;
    }
    if (!q->c) {
      if (nprep >= PREP_MAX) return PQexecParams(c, sql, n, 0, params, 0, 0, 0);
      *q = (prep_slot){c, pid, 0, h};
      nprep++;
      sl = q;
      break;
    }
  }
  if (!sl) return PQexecParams(c, sql, n, 0, params, 0, 0, 0);
  char name[24];
  snprintf(name, sizeof name, "q%016llx", (unsigned long long)h);
  if (sl->seen == 1) {
    PGresult *p = PQprepare(c, name, sql, n, 0);
    if (PQresultStatus(p) != PGRES_COMMAND_OK) return p;
    PQclear(p);
    sl->seen = 2;
  }
  if (sl->seen == 2) return PQexecPrepared(c, name, n, params, 0, 0, 0);
  sl->seen = 1;
  return PQexecParams(c, sql, n, 0, params, 0, 0, 0);
}

static PGresult *timed(PGconn *c, const char *sql, int n, const char *const *params) {
  double t0 = quadra_now_ms();
  PGresult *r = n ? run_params(c, sql, n, params) : PQexec(c, sql);
  double ms = quadra_now_ms() - t0;
  if (ms >= slow_ms()) {
    char b[304];
    size_t k = 0;
    int sp = 0;
    for (const char *s = sql; *s && k < 300; s++) {
      if (*s == ' ' || *s == '\n' || *s == '\t' || *s == '\r') {
        sp = k > 0;
        continue;
      }
      if (sp) b[k++] = ' ';
      sp = 0;
      if (k < 300) b[k++] = *s;
    }
    b[k] = 0;
    quadra_log(QUADRA_INFO, "slow sql %.0fms %s", ms, b);
  }
  return r;
}

qj *quadra_exec(quadra_arena *a, PGconn *c, const char *sql, int n, const char *const *params, quadra_err *e) {
  PGresult *r = timed(c, sql, n, params);
  ExecStatusType st = PQresultStatus(r);
  if (st != PGRES_TUPLES_OK && st != PGRES_COMMAND_OK) {
    quadra_fail(e, 400, "%s", PQresultErrorMessage(r));
    PQclear(r);
    return 0;
  }
  qj *out = quadra_pg_rows(a, r);
  PQclear(r);
  return out;
}

int quadra_exec_cmd(PGconn *c, const char *sql, int n, const char *const *params, long long *rows, quadra_err *e) {
  PGresult *r = timed(c, sql, n, params);
  ExecStatusType st = PQresultStatus(r);
  if (st != PGRES_TUPLES_OK && st != PGRES_COMMAND_OK) {
    quadra_fail(e, 400, "%s", PQresultErrorMessage(r));
    PQclear(r);
    return -1;
  }
  if (rows) *rows = atoll(PQcmdTuples(r));
  PQclear(r);
  return 0;
}

char *quadra_pg_array(quadra_arena *a, const qj *arr) {
  quadra_buf b = {0};
  quadra_buf_putc(&b, '{');
  for (int i = 0; i < qj_len(arr); i++) {
    if (i) quadra_buf_putc(&b, ',');
    qj *v = arr->v[i];
    if (!v || v->t == QJ_NULL) {
      quadra_buf_put(&b, "NULL");
      continue;
    }
    const char *s = qj_s(v);
    char tmp[64];
    if (!s) s = v->t == QJ_INT ? (snprintf(tmp, sizeof tmp, "%lld", v->i), tmp) : qj_text(a, v);
    quadra_buf_putc(&b, '"');
    for (; *s; s++) {
      if (*s == '"' || *s == '\\') quadra_buf_putc(&b, '\\');
      quadra_buf_putc(&b, *s);
    }
    quadra_buf_putc(&b, '"');
  }
  quadra_buf_putc(&b, '}');
  return quadra_buf_take(&b, a);
}

char *quadra_pg_int_array(quadra_arena *a, const qj *arr) {
  quadra_buf b = {0};
  quadra_buf_putc(&b, '{');
  for (int i = 0; i < qj_len(arr); i++) quadra_buf_printf(&b, "%s%lld", i ? "," : "", qj_i(arr->v[i]));
  quadra_buf_putc(&b, '}');
  return quadra_buf_take(&b, a);
}

typedef struct tid_ent {
  char *iri;
  long long id;
  struct tid_ent *next;
} tid_ent;

struct quadra_tids {
  pthread_mutex_t mu;
  tid_ent *b[4096];
  int n;
};

quadra_tids *quadra_tids_new(void) {
  quadra_tids *t = calloc(1, sizeof *t);
  if (!t) abort();
  pthread_mutex_init(&t->mu, 0);
  return t;
}

static unsigned hstr(const char *s) {
  unsigned h = 2166136261u;
  while (*s) h = (h ^ (unsigned char)*s++) * 16777619u;
  return h;
}

void quadra_tids_clear(quadra_tids *t) {
  pthread_mutex_lock(&t->mu);
  for (int i = 0; i < 4096; i++) {
    tid_ent *e = t->b[i];
    while (e) {
      tid_ent *n = e->next;
      free(e->iri);
      free(e);
      e = n;
    }
    t->b[i] = 0;
  }
  t->n = 0;
  pthread_mutex_unlock(&t->mu);
}

int quadra_tids_get(quadra_tids *t, const char *iri, long long *id) {
  pthread_mutex_lock(&t->mu);
  for (tid_ent *e = t->b[hstr(iri) & 4095]; e; e = e->next)
    if (!strcmp(e->iri, iri)) {
      *id = e->id;
      pthread_mutex_unlock(&t->mu);
      return 1;
    }
  pthread_mutex_unlock(&t->mu);
  return 0;
}

void quadra_tids_put(quadra_tids *t, const char *iri, long long id) {
  if (t->n > 200000) quadra_tids_clear(t);
  pthread_mutex_lock(&t->mu);
  tid_ent *e = malloc(sizeof *e);
  if (!e) abort();
  e->iri = strdup(iri);
  e->id = id;
  unsigned h = hstr(iri) & 4095;
  e->next = t->b[h];
  t->b[h] = e;
  t->n++;
  pthread_mutex_unlock(&t->mu);
}

static size_t u8len(const char *s, size_t n) {
  size_t c = 0;
  for (size_t i = 0; i < n; i++)
    if (((unsigned char)s[i] & 0xC0) != 0x80) c++;
  return c;
}

void quadra_term_hash(int k, const char *v, size_t vn, const char *dt, const char *lang, unsigned char out[32]) {
  quadra_sha256 s;
  char t[64];
  quadra_sha256_init(&s);
  int n = snprintf(t, sizeof t, "%d:%zu:", k, u8len(v, vn));
  quadra_sha256_add(&s, t, (size_t)n);
  quadra_sha256_add(&s, v, vn);
  size_t dn = strlen(dt);
  n = snprintf(t, sizeof t, "%zu:", u8len(dt, dn));
  quadra_sha256_add(&s, t, (size_t)n);
  quadra_sha256_add(&s, dt, dn);
  quadra_sha256_add(&s, "@", 1);
  for (const char *p = lang; *p; p++) {
    char ch = (*p >= 'A' && *p <= 'Z') ? (char)(*p + 32) : *p;
    quadra_sha256_add(&s, &ch, 1);
  }
  quadra_sha256_end(&s, out);
}

static void be16(quadra_buf *b, int v) {
  char t[2] = {(char)((v >> 8) & 0xff), (char)(v & 0xff)};
  quadra_buf_putn(b, t, 2);
}

static void be32(quadra_buf *b, uint32_t v) {
  char t[4] = {(char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v};
  quadra_buf_putn(b, t, 4);
}

void quadra_copy_start(quadra_buf *b) {
  quadra_buf_putn(b, "PGCOPY\n\377\r\n\0", 11);
  be32(b, 0);
  be32(b, 0);
}

void quadra_copy_row(quadra_buf *b, int nfields) { be16(b, nfields); }

void quadra_copy_int8(quadra_buf *b, long long v) {
  be32(b, 8);
  uint64_t u = (uint64_t)v;
  be32(b, (uint32_t)(u >> 32));
  be32(b, (uint32_t)u);
}

void quadra_copy_text(quadra_buf *b, const char *s, size_t n) {
  be32(b, (uint32_t)n);
  quadra_buf_putn(b, s, n);
}

void quadra_copy_vec(quadra_buf *b, const float *v, int dim) {
  be32(b, (uint32_t)(4 + 4 * dim));
  be16(b, dim);
  be16(b, 0);
  for (int i = 0; i < dim; i++) {
    uint32_t u;
    memcpy(&u, &v[i], 4);
    be32(b, u);
  }
}

int quadra_copy_send(PGconn *c, const char *sql, quadra_buf *b, quadra_err *e) {
  be16(b, -1);
  PGresult *r = PQexec(c, sql);
  if (PQresultStatus(r) != PGRES_COPY_IN) {
    quadra_fail(e, 500, "%s", PQresultErrorMessage(r));
    PQclear(r);
    return -1;
  }
  PQclear(r);
  int bad = 0;
  for (size_t off = 0; off < b->n && !bad;) {
    size_t k = b->n - off > (1 << 20) ? (1 << 20) : b->n - off;
    if (PQputCopyData(c, b->p + off, (int)k) != 1) bad = 1;
    off += k;
  }
  if (PQputCopyEnd(c, bad ? "copy aborted" : 0) != 1) bad = 1;
  int rc = bad ? quadra_fail(e, 500, "%s", PQerrorMessage(c)) : 0;
  while ((r = PQgetResult(c))) {
    if (!rc && PQresultStatus(r) != PGRES_COMMAND_OK) rc = quadra_fail(e, 500, "%s", PQresultErrorMessage(r));
    PQclear(r);
  }
  return rc;
}
