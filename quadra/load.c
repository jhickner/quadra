#include "load.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "serd/serd.h"

#define BL_CACHE (1 << 16)
#define BL_FLUSH (1 << 20)
#define XSD_STRING "http://www.w3.org/2001/XMLSchema#string"
#define RDF_LANGSTRING "http://www.w3.org/1999/02/22-rdf-syntax-ns#langString"

typedef struct {
  SerdEnv *env;
  quadra_buf out, tmp;
  quadra_sha256 all;
  long long load_id, nst;
  int file;
  unsigned char (*cache)[32];
  PGconn *pg;
  char err[1024];
} bl;

static void bl_hex(quadra_buf *b, const unsigned char *h) {
  static const char *x = "0123456789abcdef";
  char s[67];
  s[0] = '\\';
  s[1] = '\\';
  s[2] = 'x';
  for (int i = 0; i < 32; i++) {
    s[3 + 2 * i] = x[h[i] >> 4];
    s[4 + 2 * i] = x[h[i] & 15];
  }
  quadra_buf_putn(b, s, sizeof s);
}

static void bl_esc(quadra_buf *b, const char *s, size_t n) {
  size_t from = 0;
  for (size_t i = 0; i < n; i++) {
    const char *rep = s[i] == '\\' ? "\\\\" : s[i] == '\t' ? "\\t" : s[i] == '\n' ? "\\n" : s[i] == '\r' ? "\\r" : 0;
    if (!rep) continue;
    quadra_buf_putn(b, s + from, i - from);
    quadra_buf_put(b, rep);
    from = i + 1;
  }
  quadra_buf_putn(b, s + from, n - from);
}

static void bl_term(bl *l, int k, const char *v, size_t vn, const char *dt, const char *lang, unsigned char h[32]) {
  quadra_term_hash(k, v, vn, dt, lang, h);
  uint32_t slot = ((uint32_t)h[0] | (uint32_t)h[1] << 8 | (uint32_t)h[2] << 16) & (BL_CACHE - 1);
  if (!memcmp(l->cache[slot], h, 32)) return;
  memcpy(l->cache[slot], h, 32);
  quadra_buf_put(&l->out, "1\t");
  bl_hex(&l->out, h);
  quadra_buf_printf(&l->out, "\t\\N\t\\N\t\\N\t%d\t", k);
  bl_esc(&l->out, v, vn);
  quadra_buf_putc(&l->out, '\t');
  bl_esc(&l->out, dt, strlen(dt));
  quadra_buf_putc(&l->out, '\t');
  bl_esc(&l->out, lang, strlen(lang));
  quadra_buf_putc(&l->out, '\n');
}

static int bl_absolute(const char *s) {
  if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z'))) return 0;
  for (s++; *s; s++) {
    if (*s == ':') return 1;
    if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '+' || *s == '-' || *s == '.')) return 0;
  }
  return 0;
}

static int bl_node(bl *l, const SerdNode *nd, unsigned char h[32]) {
  if (nd->type == SERD_BLANK) {
    l->tmp.n = 0;
    quadra_buf_printf(&l->tmp, "b%lldx%dx", l->load_id, l->file);
    quadra_buf_putn(&l->tmp, (const char *)nd->buf, nd->n_bytes);
    bl_term(l, 2, l->tmp.p, l->tmp.n, "", "", h);
    return 1;
  }
  if (nd->type == SERD_URI && bl_absolute((const char *)nd->buf)) {
    bl_term(l, 1, (const char *)nd->buf, nd->n_bytes, "", "", h);
    return 1;
  }
  SerdNode e = serd_env_expand_node(l->env, nd);
  if (!e.buf) {
    snprintf(l->err, sizeof l->err, "cannot expand <%s>", (const char *)nd->buf);
    return 0;
  }
  bl_term(l, 1, (const char *)e.buf, e.n_bytes, "", "", h);
  serd_node_free(&e);
  return 1;
}

static SerdStatus bl_base(void *hd, const SerdNode *uri) { return serd_env_set_base_uri(((bl *)hd)->env, uri); }

static SerdStatus bl_prefix(void *hd, const SerdNode *name, const SerdNode *uri) { return serd_env_set_prefix(((bl *)hd)->env, name, uri); }

static SerdStatus bl_error(void *hd, const SerdError *e) {
  bl *l = hd;
  if (l->err[0]) return SERD_SUCCESS;
  char m[512];
  va_list ap;
  va_copy(ap, *e->args);
  vsnprintf(m, sizeof m, e->fmt, ap);
  va_end(ap);
  size_t n = strlen(m);
  while (n && (m[n - 1] == '\n' || m[n - 1] == '\r')) m[--n] = 0;
  snprintf(l->err, sizeof l->err, "%s:%u:%u: %s", e->filename ? (const char *)e->filename : "", e->line, e->col, m);
  return SERD_SUCCESS;
}

static SerdStatus bl_stmt(void *hd, SerdStatementFlags fl, const SerdNode *g, const SerdNode *s, const SerdNode *p, const SerdNode *o,
                          const SerdNode *dt, const SerdNode *lang) {
  (void)fl;
  bl *l = hd;
  static const unsigned char zero[32];
  unsigned char hg[32], hs[32], hp[32], ho[32];
  if (g && !g->buf) g = 0;
  if (!bl_node(l, s, hs) || !bl_node(l, p, hp) || (g && !bl_node(l, g, hg))) return SERD_ERR_UNKNOWN;
  if (o->type == SERD_LITERAL) {
    if (lang && lang->buf) {
      bl_term(l, 3, (const char *)o->buf, o->n_bytes, RDF_LANGSTRING, (const char *)lang->buf, ho);
    } else if (dt && dt->buf) {
      SerdNode e = serd_env_expand_node(l->env, dt);
      if (!e.buf) {
        snprintf(l->err, sizeof l->err, "cannot expand datatype %s", (const char *)dt->buf);
        return SERD_ERR_UNKNOWN;
      }
      bl_term(l, 3, (const char *)o->buf, o->n_bytes, (const char *)e.buf, "", ho);
      serd_node_free(&e);
    } else {
      bl_term(l, 3, (const char *)o->buf, o->n_bytes, XSD_STRING, "", ho);
    }
  } else if (!bl_node(l, o, ho)) {
    return SERD_ERR_UNKNOWN;
  }
  quadra_buf_put(&l->out, "2\t");
  if (g) bl_hex(&l->out, hg);
  else quadra_buf_put(&l->out, "\\N");
  quadra_buf_putc(&l->out, '\t');
  bl_hex(&l->out, hs);
  quadra_buf_putc(&l->out, '\t');
  bl_hex(&l->out, hp);
  quadra_buf_putc(&l->out, '\t');
  bl_hex(&l->out, ho);
  quadra_buf_put(&l->out, "\t\\N\t\\N\t\\N\t\\N\n");
  quadra_sha256_add(&l->all, g ? hg : zero, 32);
  quadra_sha256_add(&l->all, hs, 32);
  quadra_sha256_add(&l->all, hp, 32);
  quadra_sha256_add(&l->all, ho, 32);
  l->nst++;
  if (l->out.n >= BL_FLUSH) {
    if (PQputCopyData(l->pg, l->out.p, (int)l->out.n) != 1) {
      snprintf(l->err, sizeof l->err, "postgres: %s", PQerrorMessage(l->pg));
      return SERD_ERR_UNKNOWN;
    }
    l->out.n = 0;
  }
  return SERD_SUCCESS;
}

static SerdSyntax bl_syntax(const char *hint, const char *path) {
  const char *x = hint && *hint ? hint : strrchr(path, '.') ? strrchr(path, '.') + 1 : "";
  if (!strcmp(x, "nt")) return SERD_NTRIPLES;
  if (!strcmp(x, "nq")) return SERD_NQUADS;
  if (!strcmp(x, "trig")) return SERD_TRIG;
  return SERD_TURTLE;
}

static int bl_file(bl *l, const char *path, const char *base, const char *hint, quadra_err *e) {
  FILE *f = fopen(path, "rb");
  if (!f) return quadra_fail(e, 400, "cannot open %s", path);
  PGresult *r = PQexec(l->pg, "copy ld_in (t, h1, h2, h3, h4, k, lex, dt, lang) from stdin");
  if (PQresultStatus(r) != PGRES_COPY_IN) {
    quadra_fail(e, 400, "postgres: %s", PQresultErrorMessage(r));
    PQclear(r);
    fclose(f);
    return -1;
  }
  PQclear(r);
  quadra_buf u = {0};
  if (!base) {
    char cwd[4096];
    quadra_buf_put(&u, "file://");
    if (path[0] != '/' && getcwd(cwd, sizeof cwd)) {
      quadra_buf_put(&u, cwd);
      quadra_buf_putc(&u, '/');
    }
    quadra_buf_put(&u, path);
  }
  SerdNode bn = serd_node_from_string(SERD_URI, (const uint8_t *)(base ? base : u.p));
  l->env = serd_env_new(&bn);
  SerdReader *rd = serd_reader_new(bl_syntax(hint, path), l, 0, bl_base, bl_prefix, bl_stmt, 0);
  serd_reader_set_strict(rd, 1);
  serd_reader_set_error_sink(rd, bl_error, l);
  SerdStatus st = serd_reader_read_file_handle(rd, f, (const uint8_t *)path);
  serd_reader_free(rd);
  serd_env_free(l->env);
  l->env = 0;
  fclose(f);
  quadra_buf_free(&u);
  int bad = l->err[0] || st > SERD_FAILURE;
  if (bad) quadra_fail(e, 400, "syntax error loading %s: %s", path, l->err[0] ? l->err : (const char *)serd_strerror(st));
  if (!bad && l->out.n && PQputCopyData(l->pg, l->out.p, (int)l->out.n) != 1) bad = 1, quadra_fail(e, 400, "postgres: %s", PQerrorMessage(l->pg));
  l->out.n = 0;
  PQputCopyEnd(l->pg, bad ? "load aborted" : 0);
  int ok = !bad;
  while ((r = PQgetResult(l->pg))) {
    if (PQresultStatus(r) != PGRES_COMMAND_OK && ok) {
      quadra_fail(e, 400, "postgres: %s", PQresultErrorMessage(r));
      ok = 0;
    }
    PQclear(r);
  }
  return ok ? 0 : -1;
}

static int lx(quadra_conn *c, const char *sql, quadra_err *e) { return quadra_exec_cmd(c->pg, sql, 0, 0, 0, e); }

static long long lcount(quadra_conn *c, const char *sql, quadra_err *e) {
  long long n = 0;
  return quadra_exec_cmd(c->pg, sql, 0, 0, &n, e) ? -1 : n;
}

static const char *terms_sql =
    "insert into term (id, kind, lex, dt, lang, h) select nextval('term_seq'), 1, x.dt, null, '', x.dh from "
    "(select distinct dt, sp_hash(1, dt, '', '') dh from ld_t where k = 3) x "
    "where not exists (select 1 from term t where t.h = x.dh) on conflict (h) do nothing";

static const char *terms2_sql =
    "insert into term (id, kind, lex, dt, lang, h, num, dbl, ts) select nextval('term_seq'), l.k, l.lex, d.id, l.lang, l.h, "
    "case when sp_ntype(l.r) in (1, 2) then l.lex::numeric end, "
    "case when sp_ntype(l.r) in (1, 2) then l.lex::numeric::float8 when sp_ntype(l.r) > 2 then sp_dbl(l.r) end, "
    "case when l.k = 3 then sp_ts(l.r) end "
    "from (select *, row(k, lex, dt, lang)::rt r from ld_t) l "
    "left join term d on l.k = 3 and d.h = sp_hash(1, l.dt, '', '') "
    "where not exists (select 1 from term t where t.h = l.h) on conflict (h) do nothing";

qj *quadra_load(quadra_conn *c, const quadra_load_req *r, quadra_arena *a, quadra_err *e) {
  spg_reset(c->g);
  if (r->nfiles < 1) {
    quadra_fail(e, 400, "load needs at least one file");
    return 0;
  }
  double t0 = quadra_now_ms(), t1 = t0, t2 = t0, t3 = t0;
  bl l;
  memset(&l, 0, sizeof l);
  l.pg = c->pg;
  l.cache = calloc(BL_CACHE, 32);
  if (!l.cache) abort();
  quadra_sha256_init(&l.all);
  int applied = 0;
  long long v = -1, adds = 0, rets = 0, nterms = 0;
  char hex[65] = "";
  qj *out = 0, *check = qj_null(a);
  if (lx(c, "begin", e) ||
      lx(c, "create temp table ld_in (t int2, h1 bytea, h2 bytea, h3 bytea, h4 bytea, k int2, lex text, dt text, lang text) on commit drop", e))
    goto bad;
  qj *idr = quadra_exec(a, c->pg, "select nextval('load_seq') as n", 0, 0, e);
  if (!idr) goto bad;
  l.load_id = qj_gi(qj_at(idr, 0), "n", 0);
  for (int i = 0; i < r->nfiles; i++) {
    l.file = i;
    if (bl_file(&l, r->files[i], r->base, r->syntax, e)) goto bad;
  }
  unsigned char dg[32];
  quadra_sha256_end(&l.all, dg);
  quadra_hex(dg, 32, hex);
  t1 = quadra_now_ms();
  long long G = 0;
  if (r->graph && *r->graph && (G = spg_iri_id(c->g, r->graph, 1)) < 0) {
    quadra_conn_fail(c, e);
    goto bad;
  }
  if (lx(c, "analyze ld_in", e) || lx(c, "create temp table ld_t on commit drop as select distinct on (h1) h1 as h, k, lex, dt, lang from ld_in where t = 1", e))
    goto bad;
  long long n1 = lcount(c, terms_sql, e), n2 = n1 < 0 ? -1 : lcount(c, terms2_sql, e);
  if (n2 < 0) goto bad;
  nterms = n1 + n2;
  if (lx(c, quadra_printf(a, "create temp table ld_q on commit drop as select distinct coalesce(tg.id, %lld) as g, ts.id as s, tp.id as p, tob.id as o "
                             "from ld_in q join term ts on ts.h = q.h2 join term tp on tp.h = q.h3 join term tob on tob.h = q.h4 "
                             "left join term tg on tg.h = q.h1 where q.t = 2", G), e) ||
      lx(c, "analyze ld_q", e))
    goto bad;
  if (r->graphs || r->nprefixes) {
    quadra_buf b = {0}, pf = {0};
    quadra_buf_put(&pf, "false");
    for (int i = 0; i < r->nprefixes; i++) {
      quadra_buf_put(&pf, " or starts_with(t.lex, ");
      quadra_buf_sqlstr(&pf, r->graph_prefixes[i]);
      quadra_buf_put(&pf, ")");
    }
    for (int i = 0; i < r->ngraphs; i++) {
      if (b.n) quadra_buf_putc(&b, ',');
      quadra_buf_put(&b, "sp_hash(1, ");
      quadra_buf_sqlstr(&b, r->graphs[i]);
      quadra_buf_put(&b, ", '', '')");
    }
    qj *bad_g = quadra_exec(a, c->pg, quadra_printf(a, "select coalesce(string_agg(case when x.g = 0 then 'the default graph' else sp_ntid(x.g) end, ', '), '') as s "
                                                       "from (select distinct g from ld_q) x where x.g not in (select id from term where h in (%s)) "
                                                       "and not exists (select 1 from term t where t.id = x.g and t.kind = 1 and (%s))", b.n ? b.p : "null", pf.p), 0, 0, e);
    quadra_buf_free(&b);
    quadra_buf_free(&pf);
    if (!bad_g) goto bad;
    const char *s = qj_gs(qj_at(bad_g, 0), "s");
    if (s && *s) {
      quadra_fail(e, 400, "load writes outside its target graphs: %s", s);
      goto bad;
    }
  }
  v = spg_version_begin(c->g, r->action ? r->action : "bulkLoad", r->params);
  if (v < 0) {
    quadra_conn_fail(c, e);
    goto bad;
  }
  if (lx(c, quadra_printf(a, "insert into graph (id, added_in) select distinct g, %lld from ld_q where g <> 0 on conflict (id) do update "
                             "set retired_in = " QUADRA_VMAX ", added_in = excluded.added_in where graph.retired_in <> " QUADRA_VMAX, v), e) ||
      lx(c, "create temp table ld_focus (id bigint primary key) on commit drop; insert into ld_focus select distinct s from ld_q", e))
    goto bad;
  if (r->replace) {
    rets = lcount(c, quadra_printf(a, "with d as (delete from quad_head q where q.g in (select distinct g from ld_q) and not exists "
                                      "(select 1 from ld_q x where x.g = q.g and x.s = q.s and x.p = q.p and x.o = q.o) returning q.*), "
                                      "h as (insert into quad_hist (id, g, s, p, o, added_in, retired_in) select id, g, s, p, o, added_in, %lld from d), "
                                      "f as (insert into ld_focus select distinct s from d on conflict do nothing) "
                                      "insert into edit (changeset, version, op, quad, g, s, p, o) select %lld, %lld, 2, id, g, s, p, o from d", v, v, v), e);
    if (rets < 0) goto bad;
  }
  adds = lcount(c, quadra_printf(a, "with ins as (insert into quad_head (id, g, s, p, o, added_in) select nextval('quad_seq'), g, s, p, o, %lld from ld_q "
                                    "on conflict do nothing returning id, g, s, p, o) "
                                    "insert into edit (changeset, version, op, quad, g, s, p, o) select %lld, %lld, 1, id, g, s, p, o from ins", v, v, v), e);
  if (adds < 0 || lx(c, "analyze ld_focus", e)) goto bad;
  t2 = quadra_now_ms();
  int pass = 1;
  if (r->validator && r->validator->check) {
    quadra_validate_req vr = r->vreq;
    if (!vr.focus_sql) vr.focus_sql = "select id from ld_focus";
    qj *viol = 0;
    int shapes = 0;
    quadra_err ve = {0};
    if (quadra_exec_cmd(c->pg, "savepoint vchk", 0, 0, 0, e)) goto bad;
    int vr_rc = quadra_validate(r->validator, c->pg, &vr, a, &viol, &shapes, &ve);
    check = qj_obj(a);
    if (vr_rc) {
      qj_set(check, "error", qj_str(a, ve.msg));
      pass = 0;
      PQclear(PQexec(c->pg, "rollback to savepoint vchk"));
    } else {
      qj_set(check, "violations", viol ? viol : qj_arr(a));
      qj_set(check, "shapes", qj_int(a, shapes));
      pass = qj_len(viol) == 0;
      PQclear(PQexec(c->pg, "release savepoint vchk"));
    }
  }
  t3 = quadra_now_ms();
  if (pass) {
    if (lx(c, quadra_printf(a, "select sp_closure_refresh(x.g, x.p, %lld) from (select distinct e.g, e.p from edit e join closure_pred cp on cp.p = e.p "
                               "where e.version = %lld) x", v, v), e) ||
        lx(c, quadra_printf(a, "create temp table ld_p on commit drop as select distinct p from edit where version = %lld; "
                               "insert into pred_stats (p, part_group, n, ns, no) select q.p, 0, count(*), count(distinct q.s), count(distinct q.o) "
                               "from quad_head q where q.p in (select p from ld_p) group by q.p "
                               "on conflict (p, part_group) do update set n = excluded.n, ns = excluded.ns, no = excluded.no; "
                               "delete from pred_stats ps where ps.p in (select p from ld_p) and not exists (select 1 from quad_head q where q.p = ps.p)", v), e) ||
        lx(c, quadra_printf(a, "update version set adds = %lld, retires = %lld where id = %lld", adds, rets, v), e) ||
        lx(c, quadra_printf(a, "update changeset set edit_hash = decode('%s', 'hex') where id = %lld", hex, v), e) ||
        lx(c, quadra_printf(a, "insert into feed (version, first_seq, last_seq) select %lld, min(seq), max(seq) from edit where version = %lld", v, v), e))
      goto bad;
    if (r->post && r->post(r->post_ctx, c->pg, v, adds, rets, hex, l.nst, e)) goto bad;
    if (lx(c, "commit", e)) goto bad;
    applied = 1;
    qj *st = quadra_exec(a, c->pg, quadra_printf(a, "select %lld > 50 + 0.1 * greatest(reltuples, 0) as s from pg_class where oid = 'quad_head'::regclass", adds + rets), 0, 0, e);
    if (st && qj_gb(qj_at(st, 0), "s")) lx(c, "analyze quad_head; analyze term", e);
  } else if (lx(c, "rollback", e)) goto bad;
  out = qj_obj(a);
  qj_set(out, "version", qj_int(a, applied ? v : -1));
  qj_set(out, "hash", qj_str(a, hex));
  qj_set(out, "statements", qj_int(a, l.nst));
  qj_set(out, "adds", qj_int(a, adds));
  qj_set(out, "retires", qj_int(a, rets));
  qj_set(out, "terms", qj_int(a, nterms));
  qj_set(out, "applied", qj_bool(a, applied));
  qj_set(out, "check", check);
  qj *ms = qj_obj(a);
  qj_set(ms, "parse", qj_int(a, (long long)(t1 - t0 + 0.5)));
  qj_set(ms, "write", qj_int(a, (long long)(t2 - t1 + 0.5)));
  qj_set(ms, "check", qj_int(a, (long long)(t3 - t2 + 0.5)));
  qj_set(ms, "total", qj_int(a, (long long)(quadra_now_ms() - t0 + 0.5)));
  qj_set(out, "ms", ms);
bad:
  if (!out && PQtransactionStatus(c->pg) != PQTRANS_IDLE) PQclear(PQexec(c->pg, "rollback"));
  if (!out) spg_reset(c->g);
  quadra_buf_free(&l.out);
  quadra_buf_free(&l.tmp);
  free(l.cache);
  return out;
}
