#define _POSIX_C_SOURCE 200809L

#include "pgc.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "serd/serd.h"

typedef struct {
  char *key;
  int n;
} hent;

typedef struct {
  pgc *c;
  SerdEnv *env;
  hent *tab;
  int cap, cnt;
  buf terms, quads;
  int nterms;
  long long graph;
  int load_id;
  int nb;
  hent *btab;
  int bcap, bcnt;
  char err[1024];
} ld;

static unsigned hstr(const char *s) {
  unsigned h = 2166136261u;
  while (*s) h = (h ^ (unsigned char)*s++) * 16777619u;
  return h;
}

static int hget(hent **tab, int *cap, int *cnt, const char *key, int newval, int *isnew) {
  if ((*cnt + 1) * 2 > *cap) {
    int nc = *cap ? *cap * 2 : 1024;
    hent *nt = calloc((size_t)nc, sizeof *nt);
    for (int i = 0; i < *cap; i++)
      if ((*tab)[i].key) {
        unsigned h = hstr((*tab)[i].key) & (unsigned)(nc - 1);
        while (nt[h].key) h = (h + 1) & (unsigned)(nc - 1);
        nt[h] = (*tab)[i];
      }
    free(*tab);
    *tab = nt;
    *cap = nc;
  }
  unsigned h = hstr(key) & (unsigned)(*cap - 1);
  while ((*tab)[h].key) {
    if (!strcmp((*tab)[h].key, key)) {
      *isnew = 0;
      return (*tab)[h].n;
    }
    h = (h + 1) & (unsigned)(*cap - 1);
  }
  (*tab)[h].key = strdup(key);
  (*tab)[h].n = newval;
  (*cnt)++;
  *isnew = 1;
  return newval;
}

static void hfree(hent *tab, int cap) {
  for (int i = 0; i < cap; i++) free(tab[i].key);
  free(tab);
}

static void copyesc(buf *b, const char *s) {
  for (; *s; s++) {
    switch (*s) {
    case '\\': bput(b, "\\\\"); break;
    case '\t': bput(b, "\\t"); break;
    case '\n': bput(b, "\\n"); break;
    case '\r': bput(b, "\\r"); break;
    default: bputc(b, *s);
    }
  }
}

static int term(ld *l, int k, const char *v, const char *dt, const char *lang) {
  buf key = {0};
  bprintf(&key, "%d", k);
  bputc(&key, 1);
  bput(&key, v);
  bputc(&key, 1);
  bput(&key, dt);
  bputc(&key, 1);
  bput(&key, lang);
  int isnew;
  int n = hget(&l->tab, &l->cap, &l->cnt, key.p, l->nterms, &isnew);
  bfree(&key);
  if (!isnew) return n;
  l->nterms++;
  bprintf(&l->terms, "%d\t%d\t", n, k);
  copyesc(&l->terms, v);
  bputc(&l->terms, '\t');
  copyesc(&l->terms, dt);
  bputc(&l->terms, '\t');
  copyesc(&l->terms, lang);
  bputc(&l->terms, '\n');
  return n;
}

static int absolute(const char *s) {
  if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z'))) return 0;
  for (s++; *s; s++) {
    if (*s == ':') return 1;
    if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '+' || *s == '-' || *s == '.')) return 0;
  }
  return 0;
}

static int iri_term(ld *l, const SerdNode *nd, int *out) {
  if (nd->type == SERD_BLANK) {
    int isnew;
    int n = hget(&l->btab, &l->bcap, &l->bcnt, (const char *)nd->buf, l->nb, &isnew);
    if (isnew) l->nb++;
    char lbl[64];
    snprintf(lbl, sizeof lbl, "b%dx%d", l->load_id, n);
    *out = term(l, 2, lbl, "", "");
    return 1;
  }
  if (nd->type == SERD_URI && absolute((const char *)nd->buf)) {
    *out = term(l, 1, (const char *)nd->buf, "", "");
    return 1;
  }
  SerdNode e = serd_env_expand_node(l->env, nd);
  if (!e.buf) {
    snprintf(l->err, sizeof l->err, "cannot expand <%s>", (const char *)nd->buf);
    return 0;
  }
  *out = term(l, 1, (const char *)e.buf, "", "");
  serd_node_free(&e);
  return 1;
}

static SerdStatus on_base(void *h, const SerdNode *uri) {
  ld *l = h;
  return serd_env_set_base_uri(l->env, uri);
}

static SerdStatus on_prefix(void *h, const SerdNode *name, const SerdNode *uri) {
  ld *l = h;
  return serd_env_set_prefix(l->env, name, uri);
}

static SerdStatus on_error(void *h, const SerdError *e) {
  ld *l = h;
  if (l->err[0]) return SERD_SUCCESS;
  char m[512];
  va_list ap;
  va_copy(ap, *e->args);
  vsnprintf(m, sizeof m, e->fmt, ap);
  va_end(ap);
  size_t n = strlen(m);
  while (n && (m[n - 1] == '\n' || m[n - 1] == '\r')) m[--n] = 0;
  snprintf(l->err, sizeof l->err, "%s:%u:%u: %s", (const char *)e->filename, e->line, e->col, m);
  return SERD_SUCCESS;
}

static SerdStatus on_statement(void *h, SerdStatementFlags flags, const SerdNode *g, const SerdNode *s, const SerdNode *p,
                               const SerdNode *o, const SerdNode *dt, const SerdNode *lang) {
  (void)flags;
  ld *l = h;
  int ts, tp, to, tg = -1;
  if (!iri_term(l, s, &ts) || !iri_term(l, p, &tp)) return SERD_ERR_UNKNOWN;
  if (g && !iri_term(l, g, &tg)) return SERD_ERR_UNKNOWN;
  if (o->type == SERD_LITERAL) {
    if (lang) {
      to = term(l, 3, (const char *)o->buf, RDFNS "langString", (const char *)lang->buf);
    } else if (dt) {
      SerdNode e = serd_env_expand_node(l->env, dt);
      if (!e.buf) {
        snprintf(l->err, sizeof l->err, "cannot expand datatype %s", (const char *)dt->buf);
        return SERD_ERR_UNKNOWN;
      }
      to = term(l, 3, (const char *)o->buf, (const char *)e.buf, "");
      serd_node_free(&e);
    } else {
      to = term(l, 3, (const char *)o->buf, XSD "string", "");
    }
  } else if (!iri_term(l, o, &to)) {
    return SERD_ERR_UNKNOWN;
  }
  if (tg >= 0) bprintf(&l->quads, "\\N\t%d\t%d\t%d\t%d\n", tg, ts, tp, to);
  else bprintf(&l->quads, "%lld\t\\N\t%d\t%d\t%d\n", l->graph, ts, tp, to);
  return SERD_SUCCESS;
}

char *file_uri(const char *path) {
  buf b = {0};
  char cwd[4096];
  bput(&b, "file://");
  if (path[0] != '/' && getcwd(cwd, sizeof cwd)) {
    bput(&b, cwd);
    bputc(&b, '/');
  }
  for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
    if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("-._~/!$&'()*+,;=:@", *p))
      bputc(&b, (char)*p);
    else
      bprintf(&b, "%%%02X", *p);
  }
  return b.p;
}

static int copy_in(pgc *c, const char *sql, buf *data) {
  PGresult *r = PQexec(c->db, sql);
  if (PQresultStatus(r) != PGRES_COPY_IN) {
    cerr(c, "postgres: %s", PQresultErrorMessage(r));
    PQclear(r);
    return 0;
  }
  PQclear(r);
  if (data->n && PQputCopyData(c->db, data->p, (int)data->n) != 1) return cerr(c, "postgres: %s", PQerrorMessage(c->db));
  if (PQputCopyEnd(c->db, 0) != 1) return cerr(c, "postgres: %s", PQerrorMessage(c->db));
  r = PQgetResult(c->db);
  int ok = PQresultStatus(r) == PGRES_COMMAND_OK;
  if (!ok) cerr(c, "postgres: %s", PQresultErrorMessage(r));
  PQclear(r);
  while ((r = PQgetResult(c->db))) PQclear(r);
  return ok;
}

static const char *load_sql =
    "update ld_term set h = sp_hash(k, lex, dt, lang);"
    "insert into term (id, kind, lex, dt, lang, h) select nextval('term_seq'), 1, x.dt, null, '', x.dh from "
    "(select distinct dt, sp_hash(1, dt, '', '') dh from ld_term where k = 3) x "
    "where not exists (select 1 from term t where t.h = x.dh) on conflict (h) do nothing;"
    "insert into term (id, kind, lex, dt, lang, h, num, dbl, ts) select nextval('term_seq'), l.k, l.lex, d.id, l.lang, l.h, "
    "case when sp_ntype(l.r) in (1, 2) then l.lex::numeric end, "
    "case when sp_ntype(l.r) in (1, 2) then l.lex::numeric::float8 when sp_ntype(l.r) > 2 then sp_dbl(l.r) end, "
    "case when l.k = 3 then sp_ts(l.r) end "
    "from (select distinct on (h) *, row(k, lex, dt, lang)::rt r from ld_term) l "
    "left join term d on l.k = 3 and d.h = sp_hash(1, l.dt, '', '') "
    "where not exists (select 1 from term t where t.h = l.h) on conflict (h) do nothing;"
    "update ld_term l set id = t.id from term t where t.h = l.h;"
    "update ld_quad q set g = t.id from ld_term t where q.g is null and t.n = q.gn;"
    "insert into graph (id, added_in) select distinct g, %lld from ld_quad where g <> 0 "
    "on conflict (id) do update set retired_in = " VMAX ", added_in = excluded.added_in where graph.retired_in <> " VMAX ";"
    "with x as (select distinct q.g, s.id s, p.id p, o.id o from ld_quad q join ld_term s on s.n = q.s "
    "join ld_term p on p.n = q.p join ld_term o on o.n = q.o), "
    "ins as (insert into quad_head (id, g, s, p, o, added_in) select nextval('quad_seq'), g, s, p, o, %lld from x "
    "on conflict do nothing returning id, g, s, p, o) "
    "insert into edit (changeset, version, op, quad, g, s, p, o) select %lld, %lld, 1, id, g, s, p, o from ins;";

int rdf_load(pgc *c, const char *path, const char *base, long long graph, long long version, int syntax_hint) {
  ld l;
  memset(&l, 0, sizeof l);
  l.c = c;
  l.graph = graph;
  size_t pn = strlen(path);
  SerdSyntax syn = SERD_TURTLE;
  if (syntax_hint) syn = (SerdSyntax)syntax_hint;
  else if (pn > 3 && !strcmp(path + pn - 3, ".nt")) syn = SERD_NTRIPLES;
  else if (pn > 3 && !strcmp(path + pn - 3, ".nq")) syn = SERD_NQUADS;
  else if (pn > 5 && !strcmp(path + pn - 5, ".trig")) syn = SERD_TRIG;
  FILE *f = fopen(path, "rb");
  if (!f) return cerr(c, "cannot open %s", path);
  PGresult *r = dbq(c, "select nextval('load_seq')");
  if (!r) {
    fclose(f);
    return 0;
  }
  l.load_id = atoi(PQgetvalue(r, 0, 0));
  PQclear(r);
  char *fu = base ? 0 : file_uri(path);
  SerdNode bn = serd_node_from_string(SERD_URI, (const uint8_t *)(base ? base : fu));
  l.env = serd_env_new(&bn);
  SerdReader *rd = serd_reader_new(syn, &l, 0, on_base, on_prefix, on_statement, 0);
  serd_reader_set_strict(rd, 1);
  serd_reader_set_error_sink(rd, on_error, &l);
  SerdStatus st = serd_reader_read_file_handle(rd, f, (const uint8_t *)path);
  serd_reader_free(rd);
  serd_env_free(l.env);
  fclose(f);
  free(fu);
  int ok = 0;
  if (l.err[0] || st > SERD_FAILURE) {
    cerr(c, "syntax error loading %s: %s", path, l.err[0] ? l.err : (const char *)serd_strerror(st));
    goto done;
  }
  if (!dbx(c, "create temp table if not exists ld_term (n int primary key, k int2, lex text, dt text, lang text, h bytea, id bigint);"
              "create temp table if not exists ld_quad (g bigint, gn int, s int, p int, o int);"
              "truncate ld_term, ld_quad"))
    goto done;
  if (!copy_in(c, "copy ld_term (n, k, lex, dt, lang) from stdin", &l.terms)) goto done;
  if (!copy_in(c, "copy ld_quad (g, gn, s, p, o) from stdin", &l.quads)) goto done;
  if (!dbx(c, "analyze ld_term; analyze ld_quad")) goto done;
  char *sql = pfmt(c, load_sql, version, version, version, version);
  ok = dbx(c, sql);
done:
  bfree(&l.terms);
  bfree(&l.quads);
  hfree(l.tab, l.cap);
  hfree(l.btab, l.bcap);
  return ok;
}
