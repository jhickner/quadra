#include "validate.h"

#include <stdio.h>
#include <string.h>

#include "store.h"
#include "terms.h"

#ifdef QUADRA_SHACL
#include "quadra_shacl.h"

static const char *SHAPE_TRIPLES =
    "with recursive shp as (select id from term where kind = 1 and starts_with(lex, 'http://www.w3.org/ns/shacl#')), "
    "ty as (select id from term where h = sp_hash(1, 'http://www.w3.org/1999/02/22-rdf-syntax-ns#type', '', '')), "
    "seed as (select distinct q.s from quad_head q where q.p in (select id from shp) or (q.p in (select id from ty) and q.o in (select id from shp))), "
    "r(n) as (select s from seed union select q.o from quad_head q join r on q.s = r.n join term t on t.id = q.o where t.kind = 2) "
    "select distinct sp_ntid(q.s), sp_ntid(q.p), sp_ntid(q.o) from quad_head q where q.s in (select n from r)";

static const char *kind_of(quadra_arena *a, const char *component) {
  const char *iri = component && component[0] == '<' ? quadra_iri_of(a, component) : component;
  if (!iri) return "shacl";
  const char *l = quadra_local_name(a, iri);
  size_t n = strlen(l);
  const char *suf = "ConstraintComponent";
  size_t sn = strlen(suf);
  char *k = quadra_strndup(a, l, n > sn && !strcmp(l + n - sn, suf) ? n - sn : n);
  if (k[0] >= 'A' && k[0] <= 'Z') k[0] = (char)(k[0] + 32);
  return k;
}

static const char *find_obj(const qshacl_triple *t, int n, const char *s, const char *p) {
  for (int i = 0; i < n; i++)
    if (!strcmp(t[i].s, s) && !strcmp(t[i].p, p)) return t[i].o;
  return 0;
}

static const char *find_subj(const qshacl_triple *t, int n, const char *p, const char *o) {
  for (int i = 0; i < n; i++)
    if (!strcmp(t[i].p, p) && !strcmp(t[i].o, o)) return t[i].s;
  return 0;
}

static int qs_check(void *self, PGconn *db, const quadra_validate_req *r, quadra_arena *a, qj **viol, int *nshapes, quadra_err *e) {
  (void)self;
  *viol = qj_arr(a);
  *nshapes = 0;
  qshacl_triple *t = 0;
  int n = 0;
  if (r->shapes_ttl) {
    const char *p = r->shapes_ttl;
    int cap = 1024;
    t = quadra_alloc(a, sizeof *t * (size_t)cap);
    while (*p) {
      const char *e = strchr(p, '\n');
      size_t len = e ? (size_t)(e - p) : strlen(p);
      const char *s1 = memchr(p, ' ', len);
      const char *s2 = s1 ? memchr(s1 + 1, ' ', len - (size_t)(s1 + 1 - p)) : 0;
      if (s2 && len >= 2 && p[len - 1] == '.') {
        size_t ol = len - (size_t)(s2 + 1 - p) - 1;
        while (ol && s2[1 + ol - 1] == ' ') ol--;
        if (n == cap) {
          qshacl_triple *nt = quadra_alloc(a, sizeof *nt * (size_t)cap * 2);
          memcpy(nt, t, sizeof *t * (size_t)cap);
          t = nt;
          cap *= 2;
        }
        t[n++] = (qshacl_triple){quadra_strndup(a, p, (size_t)(s1 - p)), quadra_strndup(a, s1 + 1, (size_t)(s2 - s1 - 1)), quadra_strndup(a, s2 + 1, ol)};
      }
      p = e ? e + 1 : p + len;
    }
  } else {
    PGresult *res = PQexec(db, SHAPE_TRIPLES);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
      quadra_fail(e, 500, "shapes: %s", PQresultErrorMessage(res));
      PQclear(res);
      return -1;
    }
    n = PQntuples(res);
    t = quadra_alloc(a, sizeof *t * (size_t)(n + 1));
    for (int i = 0; i < n; i++) t[i] = (qshacl_triple){quadra_strdup(a, PQgetvalue(res, i, 0)), quadra_strdup(a, PQgetvalue(res, i, 1)), quadra_strdup(a, PQgetvalue(res, i, 2))};
    PQclear(res);
  }
  int has_shape = 0;
  for (int i = 0; i < n && !has_shape; i++)
    if (quadra_starts(t[i].p, "<" Q_SH) || quadra_starts(t[i].o, "<" Q_SH)) has_shape = 1;
  if (!n || !has_shape) return 0;
  qshacl_shapes_opts so = {0};
  so.triples = t;
  so.ntriples = n;
  qshacl_shapes *sh = 0;
  qshacl_err qe = {0};
  if (qshacl_shapes_compile(&so, &sh, &qe)) return quadra_fail(e, qe.status ? qe.status : 400, "shapes: %s", qe.msg);
  *nshapes = qshacl_shapes_count(sh);
  qshacl_check_opts co;
  qshacl_check_opts_init(&co);
  co.focus_sql = r->focus_sql;
  co.shapes_graph = r->shapes_graph;
  co.limit = r->limit > 0 ? r->limit : 1000;
  qshacl_report *rep = 0;
  int rc = qshacl_check(sh, db, &co, quadra_arena_alloc_cb, a, &rep, &qe);
  qshacl_shapes_free(sh);
  if (rc && qe.status != 422) return quadra_fail(e, qe.status ? qe.status : 500, "%s", qe.msg);
  for (int i = 0; rep && i < rep->n; i++) {
    const qshacl_result *x = &rep->results[i];
    qj *v = qj_obj(a);
    qj_set(v, "focus", qj_sorn(a, x->focus));
    qj_set(v, "focus_iri", x->focus && x->focus[0] == '<' ? qj_str(a, quadra_iri_of(a, x->focus)) : qj_sorn(a, x->focus));
    qj_set(v, "shape", qj_sorn(a, x->shape));
    const char *path = x->path;
    qj_set(v, "path", qj_sorn(a, path));
    qj_set(v, "path_iri", path && path[0] == '<' ? qj_str(a, quadra_iri_of(a, path)) : qj_null(a));
    qj_set(v, "kind", qj_str(a, kind_of(a, x->component)));
    qj_set(v, "component", qj_sorn(a, x->component));
    qj_set(v, "severity", qj_sorn(a, x->severity));
    qj_set(v, "constraint", qj_sorn(a, x->constraint));
    qj_set(v, "message", qj_str(a, x->nmessages ? x->messages[0] : x->constraint ? x->constraint : "shape violation"));
    qj_set(v, "value", qj_sorn(a, x->value));
    const char *kind = kind_of(a, x->component);
    const char *pv = x->shape ? find_obj(t, n, x->shape, quadra_printf(a, "<" Q_SH "%s>", kind)) : 0;
    qj_set(v, "param", qj_strf(a, "sh:%s", kind));
    qj_set(v, "param_value", qj_sorn(a, pv));
    const char *node = x->shape ? find_subj(t, n, "<" Q_SH "property>", x->shape) : 0;
    const char *lab = node ? find_obj(t, n, node, "<" Q_RDFS "label>") : 0;
    if (!lab && x->shape) lab = find_obj(t, n, x->shape, "<" Q_RDFS "label>");
    qj_set(v, "node_shape", qj_sorn(a, node));
    const char *sm = x->shape ? find_obj(t, n, x->shape, "<" Q_SH "message>") : 0;
    qj_set(v, "shape_message", sm ? qj_str(a, quadra_term_value(a, sm)) : qj_null(a));
    qj_set(v, "shape_label", lab ? qj_str(a, quadra_term_value(a, lab)) : qj_null(a));
    qj_push(*viol, v);
  }
  return 0;
}

quadra_validator quadra_validator_default(void) {
  quadra_validator v = {0, qs_check, 0};
  return v;
}
#else
quadra_validator quadra_validator_default(void) {
  quadra_validator v = {0, 0, 0};
  return v;
}
#endif

int quadra_validate(const quadra_validator *v, PGconn *db, const quadra_validate_req *r, quadra_arena *a, qj **violations, int *shapes, quadra_err *e) {
  *violations = qj_arr(a);
  *shapes = 0;
  if (!v || !v->check) return 0;
  return v->check(v->self, db, r, a, violations, shapes, e);
}
