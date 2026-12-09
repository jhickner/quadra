#include "ontology.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "changes.h"
#include "ix.h"
#include "query.h"
#include "serd/serd.h"
#include "yaml.h"
#include <unistd.h>

#define CFG (x->app->cfg)
#define MANIFEST "ontology.yaml"

typedef struct {
  char **v;
  size_t cap, n;
} termset;

static unsigned long long fnv(const char *s) {
  unsigned long long h = 1469598103934665603ull;
  while (*s) h = (h ^ (unsigned char)*s++) * 1099511628211ull;
  return h;
}

static int ss_has(const termset *s, const char *k) {
  if (!s->cap) return 0;
  for (size_t i = fnv(k) & (s->cap - 1);; i = (i + 1) & (s->cap - 1)) {
    if (!s->v[i]) return 0;
    if (!strcmp(s->v[i], k)) return 1;
  }
}

static int ss_add(termset *s, quadra_arena *a, const char *k) {
  if ((s->n + 1) * 2 > s->cap) {
    size_t nc = s->cap ? s->cap * 2 : 256;
    char **nv = quadra_zalloc(a, sizeof *nv * nc);
    for (size_t i = 0; i < s->cap; i++)
      if (s->v[i])
        for (size_t j = fnv(s->v[i]) & (nc - 1);; j = (j + 1) & (nc - 1))
          if (!nv[j]) {
            nv[j] = s->v[i];
            break;
          }
    s->v = nv;
    s->cap = nc;
  }
  for (size_t i = fnv(k) & (s->cap - 1);; i = (i + 1) & (s->cap - 1)) {
    if (!s->v[i]) {
      s->v[i] = quadra_strdup(a, k);
      s->n++;
      return 1;
    }
    if (!strcmp(s->v[i], k)) return 0;
  }
}

typedef struct {
  const char *name, *label, *ns, *prefix, *repo, *ref, *commit;
  qj *files;
  int upper;
  quadra_buf nt;
  long ntriples;
} opart;

struct quadra_pinned {
  quadra_arena a;
  opart parts[64];
  int n;
  termset triples, classes, props, defined, typed_class, typed_prop, link_preds;
  qj *namespaces;
};

struct quadra_onto {
  pthread_mutex_t mu;
  quadra_pinned *active;
  char *blocked;
  const char *base, *cache;
};

static const char *CLASS_TYPES[] = {Q_OWL "Class", Q_RDFS "Class", 0};
static const char *PROP_TYPES[] = {Q_RDF "Property", Q_OWL "ObjectProperty", Q_OWL "DatatypeProperty", Q_OWL "AnnotationProperty", 0};
static const char *SCHEMA_EXTRA[] = {Q_OWL "Ontology", Q_OWL "Restriction", Q_SH "NodeShape", Q_SH "PropertyShape", 0};
static const char *SCHEMA_PREDS[] = {Q_RDFS "subClassOf", Q_RDFS "subPropertyOf", Q_RDFS "domain", Q_RDFS "range", Q_OWL "equivalentClass", Q_OWL "equivalentProperty",
                                     Q_OWL "inverseOf", Q_OWL "onProperty", Q_OWL "imports", Q_OWL "disjointWith", 0};
static const char *ALLOW_PREDS[] = {Q_RDF "type", Q_RDFS "label", Q_RDFS "comment", Q_RDFS "seeAlso", Q_OWL "sameAs", Q_OWL "deprecated", Q_STATUS, 0};
static const char *ALLOW_NS[] = {Q_SKOS, Q_DCT, Q_PROV, Q_OBO, 0};

static int in_list(const char *s, const char *const *l) {
  for (int i = 0; s && l[i]; i++)
    if (!strcmp(s, l[i])) return 1;
  return 0;
}

static int starts_list(const char *s, const char *const *l) {
  for (int i = 0; s && l[i]; i++)
    if (quadra_starts(s, l[i])) return 1;
  return 0;
}

typedef struct {
  quadra_pinned *p;
  opart *part;
  SerdEnv *env;
  int file;
  char err[512];
} rd;

static char *node_nt(rd *r, const SerdNode *n) {
  quadra_arena *a = &r->p->a;
  if (n->type == SERD_BLANK) return quadra_printf(a, "_:o%dx%d%s", (int)(r->part - r->p->parts), r->file, (const char *)n->buf);
  SerdNode e = serd_env_expand_node(r->env, n);
  if (!e.buf) return 0;
  char *s = quadra_printf(a, "<%s>", (const char *)e.buf);
  serd_node_free(&e);
  return s;
}

static SerdStatus r_base(void *h, const SerdNode *u) { return serd_env_set_base_uri(((rd *)h)->env, u); }
static SerdStatus r_prefix(void *h, const SerdNode *n, const SerdNode *u) { return serd_env_set_prefix(((rd *)h)->env, n, u); }

static SerdStatus r_error(void *h, const SerdError *e) {
  rd *r = h;
  if (r->err[0]) return SERD_SUCCESS;
  char m[400];
  va_list ap;
  va_copy(ap, *e->args);
  vsnprintf(m, sizeof m, e->fmt, ap);
  va_end(ap);
  size_t n = strlen(m);
  while (n && m[n - 1] == '\n') m[--n] = 0;
  snprintf(r->err, sizeof r->err, "line %u: %s", e->line, m);
  return SERD_SUCCESS;
}

static SerdStatus r_stmt(void *h, SerdStatementFlags fl, const SerdNode *g, const SerdNode *s, const SerdNode *p, const SerdNode *o, const SerdNode *dt,
                         const SerdNode *lang) {
  (void)fl, (void)g;
  rd *r = h;
  quadra_arena *a = &r->p->a;
  char *ss = node_nt(r, s), *ps = node_nt(r, p), *os;
  if (!ss || !ps) return SERD_ERR_UNKNOWN;
  if (o->type == SERD_LITERAL) {
    char *esc = quadra_nt_esc(a, (const char *)o->buf);
    if (lang && lang->buf) os = quadra_printf(a, "\"%s\"@%s", esc, (const char *)lang->buf);
    else if (dt && dt->buf) {
      SerdNode e = serd_env_expand_node(r->env, dt);
      if (!e.buf) return SERD_ERR_UNKNOWN;
      os = !strcmp((const char *)e.buf, Q_XSD "string") ? quadra_printf(a, "\"%s\"", esc) : quadra_printf(a, "\"%s\"^^<%s>", esc, (const char *)e.buf);
      serd_node_free(&e);
    } else os = quadra_printf(a, "\"%s\"", esc);
  } else if (!(os = node_nt(r, o))) return SERD_ERR_UNKNOWN;
  char *t = quadra_printf(a, "%s %s %s .\n", ss, ps, os);
  if (!ss_add(&r->p->triples, a, t)) return SERD_SUCCESS;
  quadra_buf_put(&r->part->nt, t);
  r->part->ntriples++;
  if (ss[0] == '<') {
    char *si = quadra_iri_of(a, ss);
    ss_add(&r->p->defined, a, si);
    if (!strcmp(ps, "<" Q_RDF_TYPE ">") && os[0] == '<') {
      char *oi = quadra_iri_of(a, os);
      if (in_list(oi, CLASS_TYPES)) ss_add(&r->p->classes, a, si);
      if (in_list(oi, PROP_TYPES)) ss_add(&r->p->props, a, si);
    }
  }
  return SERD_SUCCESS;
}

static int parse_into(quadra_pinned *p, opart *part, int file, const char *data, size_t n, const char *fname, quadra_err *e) {
  rd r;
  memset(&r, 0, sizeof r);
  r.p = p;
  r.part = part;
  r.file = file;
  SerdNode base = serd_node_from_string(SERD_URI, (const uint8_t *)"file:///ontology/");
  r.env = serd_env_new(&base);
  SerdReader *reader = serd_reader_new(quadra_ends(fname, ".nt") ? SERD_NTRIPLES : SERD_TURTLE, &r, 0, r_base, r_prefix, r_stmt, 0);
  serd_reader_set_strict(reader, 1);
  serd_reader_set_error_sink(reader, r_error, &r);
  char *z = quadra_strndup(&p->a, data, n);
  SerdStatus st = serd_reader_read_string(reader, (const uint8_t *)z);
  serd_reader_free(reader);
  serd_env_free(r.env);
  if (r.err[0] || st > SERD_FAILURE) return quadra_fail(e, 400, "%s", r.err[0] ? r.err : (const char *)serd_strerror(st));
  return 0;
}

static int is_url(const char *r) { return strstr(r, "://") || quadra_starts(r, "git@"); }

static char *git(quadra_ctx *x, const char *const *args, const char *cwd, size_t *n) {
  const char *argv[16];
  int k = 0;
  argv[k++] = "git";
  for (int i = 0; args[i] && k < 15; i++) argv[k++] = args[i];
  argv[k] = 0;
  char *out = 0, *err = 0;
  int rc = quadra_run(A_, argv, cwd, 0, &out, n, &err);
  if (rc) {
    quadra_buf b = {0};
    for (int i = 0; args[i]; i++) quadra_buf_printf(&b, "%s%s", i ? " " : "", args[i]);
    quadra_raise(x, 400, "git %s: %s", quadra_buf_take(&b, A_), quadra_trim(A_, err ? err : ""));
  }
  return out;
}

static const char *repo_local(quadra_ctx *x, const char *repo) {
  quadra_onto *o = x->app->onto;
  if (!is_url(repo)) {
    if (!quadra_is_dir(repo)) quadra_raise(x, 400, "ontology repo %s not found", repo);
    return repo;
  }
  char h[65];
  quadra_sha256_hex(repo, strlen(repo), h);
  h[16] = 0;
  const char *d = quadra_printf(A_, "%s/%s", o->cache, h);
  if (!quadra_is_dir(d)) {
    quadra_mkdirs(o->cache);
    git(x, (const char *[]){"clone", "--bare", "--quiet", repo, d, 0}, 0, 0);
  }
  return d;
}

static const char *repo_commit(quadra_ctx *x, const char *repo, const char *ref) {
  const char *d = repo_local(x, repo);
  const char *spec = quadra_printf(A_, "%s^{commit}", ref);
  const char *argv[] = {"git", "rev-parse", "--verify", "--quiet", spec, 0};
  char *out = 0, *err = 0;
  if (!quadra_run(A_, argv, d, 0, &out, 0, &err)) return quadra_trim(A_, out);
  if (is_url(repo)) {
    git(x, (const char *[]){"fetch", "--quiet", "--tags", "--force", "origin", "+refs/heads/*:refs/heads/*", 0}, d, 0);
    if (!quadra_run(A_, argv, d, 0, &out, 0, &err)) return quadra_trim(A_, out);
  }
  quadra_raise(x, 400, "%s has no tag or commit %s", repo, ref);
}

static char *repo_show(quadra_ctx *x, const char *repo, const char *commit, const char *path, size_t *n) {
  const char *argv[] = {"git", "show", quadra_printf(A_, "%s:%s", commit, path), 0};
  char *out = 0, *err = 0;
  if (quadra_run(A_, argv, repo_local(x, repo), 0, &out, n, &err)) return 0;
  return out;
}

static const char *join_repo(quadra_ctx *x, const char *base, const char *rel) {
  rel = quadra_env_expand(A_, rel);
  if (is_url(rel) || rel[0] == '/') return rel;
  if (is_url(base)) {
    const char *sep = strstr(base, "://");
    const char *head = sep ? quadra_strndup(A_, base, (size_t)(sep - base)) : "";
    const char *path = sep ? sep + 3 : base;
    const char *sl = strchr(path, '/');
    const char *host = sl ? quadra_strndup(A_, path, (size_t)(sl - path)) : path;
    const char *p = sl ? sl : "";
    char *joined = quadra_printf(A_, "%s/%s", p, rel);
    char *parts[256];
    int np = 0;
    char *save = 0;
    for (char *t = strtok_r(joined, "/", &save); t && np < 256; t = strtok_r(0, "/", &save)) {
      if (!strcmp(t, ".")) continue;
      if (!strcmp(t, "..")) {
        if (np) np--;
        continue;
      }
      parts[np++] = t;
    }
    quadra_buf b = {0};
    quadra_buf_put(&b, host);
    for (int i = 0; i < np; i++) quadra_buf_printf(&b, "/%s", parts[i]);
    char *j = quadra_buf_take(&b, A_);
    return *head ? quadra_printf(A_, "%s://%s", head, j) : j;
  }
  char cwd[4096];
  const char *absb = base[0] == '/' ? base : quadra_printf(A_, "%s/%s", getcwd(cwd, sizeof cwd) ? cwd : ".", base);
  char *joined = quadra_printf(A_, "%s/%s", absb, rel);
  char *parts[256];
  int np = 0;
  char *save = 0;
  for (char *t = strtok_r(joined, "/", &save); t && np < 256; t = strtok_r(0, "/", &save)) {
    if (!strcmp(t, ".")) continue;
    if (!strcmp(t, "..")) {
      if (np) np--;
      continue;
    }
    parts[np++] = t;
  }
  quadra_buf b = {0};
  for (int i = 0; i < np; i++) quadra_buf_printf(&b, "/%s", parts[i]);
  return quadra_buf_take(&b, A_);
}

static const char *local_path(quadra_ctx *x, const char *base, const char *p) {
  p = quadra_env_expand(A_, p);
  char *home = getenv("HOME");
  if (p[0] == '~' && home) p = quadra_printf(A_, "%s%s", home, p + 1);
  if (p[0] == '/') return p;
  return join_repo(x, base, p);
}

static const char *S(const qj *o, const char *k, const char *d) {
  const char *s = qj_gs(o, k);
  return s ? s : d;
}

typedef struct {
  quadra_ctx *x;
  quadra_pinned *p;
  qj *pinned;
} resolver;

static int claim(resolver *rv, const char *name, const char *commit, const char *ref, const char *via) {
  quadra_ctx *x = rv->x;
  const char *have = qj_gs(rv->pinned, name);
  if (have) {
    if (strcmp(have, commit)) quadra_raise(x, 400, "%s pins %s@%s, another ontology pins %s at %.12s", via, name, ref, name, have);
    return 0;
  }
  qj_set(rv->pinned, name, qj_str(A_, commit));
  return 1;
}

static opart *new_part(resolver *rv, quadra_ctx *x) {
  if (rv->p->n >= 64) quadra_raise(x, 400, "too many ontologies");
  opart *p = &rv->p->parts[rv->p->n++];
  memset(p, 0, sizeof *p);
  return p;
}

static void visit(resolver *rv, const char *repo, const char *ref, const char *sub, int upper, const char *via);
static void visit_local(resolver *rv, const char *path, const qj *spec, int upper, const char *via);

static void imports(resolver *rv, const qj *m, const char *repo, const char *sub, const char *via) {
  quadra_ctx *x = rv->x;
  qj *imp;
  QJ_EACH(i, imp, qj_get(m, "imports")) {
    int up = qj_get(imp, "upper") ? qj_truthy(qj_get(imp, "upper")) : 1;
    if (qj_gs(imp, "local")) {
      if (is_url(repo)) quadra_raise(x, 400, "%s imports local %s, which needs a local ontology repo", via, qj_gs(imp, "local"));
      visit_local(rv, local_path(x, sub ? quadra_printf(A_, "%s/%s", repo, sub) : repo, qj_gs(imp, "local")), imp, up, via);
    } else {
      qj *t = qj_get(imp, "tag") ? qj_get(imp, "tag") : qj_get(imp, "ref");
      visit(rv, join_repo(x, repo, S(imp, "repo", "")), qj_s(t) ? qj_s(t) : qj_text(A_, t), qj_gs(imp, "path"), up, via);
    }
  }
}

static const char *subpath(quadra_ctx *x, const char *sub, const char *f) {
  if (!sub || !*sub) return f;
  const char *s = sub;
  while (*s == '/') s++;
  size_t n = strlen(s);
  while (n && s[n - 1] == '/') n--;
  return quadra_printf(A_, "%.*s/%s", (int)n, s, f);
}

static void visit(resolver *rv, const char *repo, const char *ref, const char *sub, int upper, const char *via) {
  quadra_ctx *x = rv->x;
  quadra_pinned *P = rv->p;
  const char *commit = repo_commit(x, repo, ref);
  const char *mp = subpath(x, sub, MANIFEST);
  size_t n;
  char *mt = repo_show(x, repo, commit, mp, &n);
  if (!mt) quadra_raise(x, 400, "%s@%.12s has no %s", repo, commit, mp);
  quadra_err e = {0};
  qj *m = quadra_yaml_parse(A_, mt, n, &e);
  if (!m) quadra_raise(x, 400, "%s: %s", mp, e.msg);
  const char *name = qj_gs(m, "name");
  if (!name) {
    char *b = quadra_strdup(A_, repo);
    size_t l = strlen(b);
    while (l && b[l - 1] == '/') b[--l] = 0;
    char *sl = strrchr(b, '/');
    name = sl ? sl + 1 : b;
    if (quadra_ends(name, ".git")) name = quadra_strndup(A_, name, strlen(name) - 4);
  }
  if (!claim(rv, name, commit, ref, via)) return;
  qj *files = qj_get(m, "files");
  if (!qj_len(files)) quadra_raise(x, 400, "%s@%s: " MANIFEST " lists no files", name, ref);
  opart *pt = new_part(rv, x);
  qj *f;
  QJ_EACH(i, f, files) {
    const char *fp = subpath(x, sub, qj_s(f));
    size_t fl;
    char *data = repo_show(x, repo, commit, fp, &fl);
    if (!data) quadra_raise(x, 400, "%s@%s: %s not found", name, ref, fp);
    if (parse_into(P, pt, i, data, fl, fp, &e)) quadra_raise(x, 400, "%s@%s: %s: %s", name, ref, fp, e.msg);
  }
  quadra_arena *a = &P->a;
  pt->name = quadra_strdup(a, name);
  pt->label = quadra_strdup(a, S(m, "label", name));
  pt->ns = quadra_strdup(a, S(m, "namespace", ""));
  pt->prefix = quadra_strdup(a, S(m, "prefix", name));
  pt->repo = quadra_strdup(a, repo);
  pt->ref = quadra_strdup(a, ref);
  pt->commit = quadra_strdup(a, commit);
  pt->files = qj_copy(a, files);
  pt->upper = upper;
  imports(rv, m, repo, sub, name);
}

static void visit_local(resolver *rv, const char *path, const qj *spec, int upper, const char *via) {
  quadra_ctx *x = rv->x;
  quadra_pinned *P = rv->p;
  qj *m = qj_obj(A_), *files;
  const char *root, *name, *raw = "";
  size_t rawn = 0;
  quadra_err e = {0};
  if (quadra_is_dir(path)) {
    const char *mp = quadra_printf(A_, "%s/" MANIFEST, path);
    char *t = quadra_read_file(A_, mp, &rawn);
    if (!t) quadra_raise(x, 400, "%s has no " MANIFEST, path);
    raw = t;
    m = quadra_yaml_parse(A_, t, rawn, &e);
    if (!m) quadra_raise(x, 400, "%s: %s", mp, e.msg);
    if (m->t != QJ_OBJ) m = qj_obj(A_);
    files = qj_get(m, "files");
    if (!qj_len(files)) quadra_raise(x, 400, "%s: " MANIFEST " lists no files", path);
    root = path;
    const char *sl = strrchr(path, '/');
    name = S(m, "name", sl ? sl + 1 : path);
  } else if (quadra_is_file(path)) {
    const char *sl = strrchr(path, '/');
    const char *bn = sl ? sl + 1 : path;
    files = qj_arr(A_);
    qj_push(files, qj_str(A_, bn));
    root = sl ? quadra_strndup(A_, path, (size_t)(sl - path)) : ".";
    const char *dot = strrchr(bn, '.');
    name = dot ? quadra_strndup(A_, bn, (size_t)(dot - bn)) : bn;
  } else quadra_raise(x, 400, "local ontology %s not found", path);
  static const char *ks[] = {"name", "label", "namespace", "prefix", 0};
  for (int i = 0; ks[i]; i++)
    if (qj_truthy(qj_get(spec, ks[i]))) qj_set(m, ks[i], qj_get(spec, ks[i]));
  name = S(m, "name", name);
  quadra_sha256 h;
  quadra_sha256_init(&h);
  quadra_sha256_add(&h, raw, rawn);
  opart *pt = new_part(rv, x);
  qj *f;
  QJ_EACH(i, f, files) {
    const char *fp = quadra_printf(A_, "%s/%s", root, qj_s(f));
    size_t fl;
    char *data = quadra_read_file(A_, fp, &fl);
    if (!data) quadra_raise(x, 400, "%s: %s not found", name, fp);
    quadra_sha256_add(&h, qj_s(f), strlen(qj_s(f)));
    quadra_sha256_add(&h, "", 1);
    quadra_sha256_add(&h, data, fl);
    if (parse_into(P, pt, i, data, fl, qj_s(f), &e)) quadra_raise(x, 400, "%s: %s: %s", name, qj_s(f), e.msg);
  }
  unsigned char d[32];
  char hex[65];
  quadra_sha256_end(&h, d);
  quadra_hex(d, 32, hex);
  const char *commit = quadra_printf(A_, "sha256:%s", hex);
  if (!claim(rv, name, commit, "local", via)) {
    quadra_buf_free(&pt->nt);
    P->n--;
    return;
  }
  quadra_arena *a = &P->a;
  pt->name = quadra_strdup(a, name);
  pt->label = quadra_strdup(a, S(m, "label", name));
  pt->ns = quadra_strdup(a, S(m, "namespace", ""));
  pt->prefix = quadra_strdup(a, S(m, "prefix", name));
  pt->repo = quadra_strdup(a, path);
  pt->ref = "local";
  pt->commit = quadra_strdup(a, commit);
  pt->files = qj_copy(a, files);
  pt->upper = upper;
  imports(rv, m, quadra_is_dir(path) ? path : root, 0, name);
}

static void pinned_free(quadra_pinned *p) {
  if (!p) return;
  for (int i = 0; i < p->n; i++) quadra_buf_free(&p->parts[i].nt);
  quadra_arena_reset(&p->a);
  free(p);
}

static void finish(quadra_pinned *p) {
  p->namespaces = qj_arr(&p->a);
  for (int i = 0; i < p->n; i++)
    if (p->parts[i].ns && *p->parts[i].ns) qj_push(p->namespaces, qj_str(&p->a, p->parts[i].ns));
  for (int i = 0; i < p->n; i++) {
    if (!p->parts[i].upper || !*p->parts[i].ns) continue;
    for (size_t k = 0; k < p->props.cap; k++)
      if (p->props.v[k] && quadra_starts(p->props.v[k], p->parts[i].ns)) ss_add(&p->link_preds, &p->a, p->props.v[k]);
  }
}

static quadra_pinned *resolve_cfg(quadra_ctx *x, const qj *co, const char *ref) {
  quadra_onto *o = x->app->onto;
  quadra_pinned *p = calloc(1, sizeof *p);
  if (!p) abort();
  resolver rv = {x, p, qj_obj(A_)};
  jmp_buf jb, *old = x->jb;
  if (setjmp(jb)) {
    x->jb = old;
    pinned_free(p);
    quadra_reraise(x);
  }
  x->jb = &jb;
  if (qj_gs(co, "local")) visit_local(&rv, local_path(x, o->base, qj_gs(co, "local")), co, 0, "config");
  else {
    const char *root = quadra_env_expand(A_, S(co, "repo", ""));
    if (!is_url(root) && root[0] != '/') root = join_repo(x, o->base, root);
    qj *t = qj_get(co, "tag") ? qj_get(co, "tag") : qj_get(co, "ref");
    const char *r = ref ? ref : qj_s(t) ? qj_s(t) : t ? qj_text(A_, t) : "None";
    visit(&rv, root, r, qj_gs(co, "path"), 0, "config");
  }
  qj *imp;
  QJ_EACH(i, imp, qj_get(co, "imports")) {
    int up = qj_get(imp, "upper") ? qj_truthy(qj_get(imp, "upper")) : 1;
    if (qj_gs(imp, "local")) visit_local(&rv, local_path(x, o->base, qj_gs(imp, "local")), imp, up, "config");
    else {
      const char *r = quadra_env_expand(A_, S(imp, "repo", ""));
      if (!is_url(r) && r[0] != '/') r = join_repo(x, o->base, r);
      qj *t = qj_get(imp, "tag") ? qj_get(imp, "tag") : qj_get(imp, "ref");
      visit(&rv, r, qj_s(t) ? qj_s(t) : qj_text(A_, t), qj_gs(imp, "path"), up, "config");
    }
  }
  x->jb = old;
  finish(p);
  return p;
}

quadra_pinned *quadra_onto_resolve(quadra_ctx *x, const char *ref) { return resolve_cfg(x, CFG->ontology, ref); }

int quadra_onto_on(quadra_app *app) { return app->cfg->ontology != 0; }

quadra_pinned *quadra_onto_active(quadra_app *app) {
  if (!app->onto) return 0;
  pthread_mutex_lock(&app->onto->mu);
  quadra_pinned *p = app->onto->active;
  pthread_mutex_unlock(&app->onto->mu);
  return p;
}

int quadra_pinned_in_ns(quadra_pinned *p, const char *iri) {
  qj *n;
  QJ_EACH(i, n, p->namespaces) if (quadra_starts(iri, qj_s(n))) return 1;
  return 0;
}

int quadra_pinned_link_pred(quadra_pinned *p, const char *iri) { return ss_has(&p->link_preds, iri); }

static const char *graph_key(quadra_ctx *x, const char *name) { return quadra_printf(A_, "ontology/%s", name); }

static void register_graphs(quadra_ctx *x, quadra_pinned *p) {
  qj *pairs = qj_arr(A_), *ns = qj_arr(A_);
  for (int i = 0; i < p->n; i++) {
    qj *pr = qj_arr(A_);
    qj_push(pr, qj_str(A_, p->parts[i].prefix));
    qj_push(pr, qj_str(A_, p->parts[i].ns));
    qj_push(pairs, pr);
    if (*p->parts[i].ns) qj_push(ns, qj_str(A_, p->parts[i].ns));
  }
  quadra_cfg_add_prefixes(CFG, pairs);
  quadra_cfg_set_onto_ns(CFG, ns);
  for (int i = 0; i < p->n; i++) {
    qj *ex = qj_obj(A_);
    qj_set(ex, "read_only", qj_bool(A_, 1));
    qj_set(ex, "ontology", qj_bool(A_, 1));
    qj_set(ex, "label", qj_str(A_, p->parts[i].label));
    qj_set(ex, "module", qj_str(A_, "ontology"));
    quadra_cfg_add_graph(CFG, graph_key(x, p->parts[i].name), ex);
  }
}

static void set_active(quadra_ctx *x, quadra_pinned *p) {
  quadra_onto *o = x->app->onto;
  pthread_mutex_lock(&o->mu);
  o->active = p;
  pthread_mutex_unlock(&o->mu);
}

static void set_blocked(quadra_ctx *x, const qj *report) {
  quadra_onto *o = x->app->onto;
  pthread_mutex_lock(&o->mu);
  free(o->blocked);
  o->blocked = report ? strdup(qj_text(A_, report)) : 0;
  pthread_mutex_unlock(&o->mu);
}

qj *quadra_pinned_key(quadra_ctx *x, quadra_pinned *p) {
  qj *o = qj_obj(A_);
  for (int i = 0; i < p->n; i++) qj_set(o, p->parts[i].name, qj_str(A_, p->parts[i].commit));
  return o;
}

qj *quadra_pinned_view(quadra_ctx *x, quadra_pinned *p) {
  qj *out = qj_arr(A_);
  for (int i = 0; i < p->n; i++) {
    opart *t = &p->parts[i];
    qj *o = qj_obj(A_);
    qj_set(o, "name", qj_str(A_, t->name));
    qj_set(o, "label", qj_str(A_, t->label));
    qj_set(o, "namespace", qj_str(A_, t->ns));
    qj_set(o, "prefix", qj_str(A_, t->prefix));
    qj_set(o, "repo", qj_str(A_, t->repo));
    qj_set(o, "ref", qj_str(A_, t->ref));
    qj_set(o, "commit", qj_str(A_, t->commit));
    qj_set(o, "files", t->files ? qj_copy(A_, t->files) : qj_arr(A_));
    qj_set(o, "upper", qj_bool(A_, t->upper));
    qj_set(o, "triples", qj_int(A_, t->ntriples));
    qj_push(out, o);
  }
  return out;
}

qj *quadra_pinned_parts(quadra_ctx *x, quadra_pinned *p) { return quadra_pinned_view(x, p); }

static qj *bad(quadra_ctx *x, qj *out, qj *seen, const char *rule, const char *msg) {
  const char *k = quadra_printf(A_, "%s\x1f%s", rule, msg);
  if (qj_has_str(seen, k)) return out;
  qj_push(seen, qj_str(A_, k));
  qj *o = qj_obj(A_);
  qj_set(o, "rule", qj_str(A_, rule));
  qj_set(o, "message", qj_str(A_, msg));
  return qj_push(out, o);
}

qj *quadra_pinned_check_edits(quadra_ctx *x, quadra_pinned *p, const qj *edits, const qj *extra_allow) {
  qj *out = qj_arr(A_), *seen = qj_arr(A_), *e;
  const char *allow[16];
  int na = 0;
  for (int i = 0; ALLOW_NS[i]; i++) allow[na++] = ALLOW_NS[i];
  qj *xa;
  QJ_EACH(i, xa, extra_allow) if (na < 15 && qj_s(xa)) allow[na++] = qj_s(xa);
  allow[na] = 0;
  QJ_EACH(i, e, edits) {
    if (strcmp(qj_s(qj_at(e, 0)), "+")) continue;
    const char *s = qj_s(qj_at(e, 2)), *pp = qj_s(qj_at(e, 3)), *o = qj_s(qj_at(e, 4));
    const char *pi = quadra_iri_of(A_, pp);
    if (!pi) continue;
    const char *oi = o[0] == '<' ? quadra_iri_of(A_, o) : 0;
    if (in_list(pi, SCHEMA_PREDS) || quadra_starts(pi, Q_SH) || (quadra_starts(pi, Q_OWL) && !in_list(pi, ALLOW_PREDS))) {
      bad(x, out, seen, "schema-term", quadra_printf(A_, "<%s> defines schema; schema lives in the ontology repo", pi));
      continue;
    }
    if (!strcmp(pi, Q_RDF_TYPE) && oi && (in_list(oi, CLASS_TYPES) || in_list(oi, PROP_TYPES) || in_list(oi, SCHEMA_EXTRA))) {
      bad(x, out, seen, "schema-term", quadra_printf(A_, "<%s> defines schema; schema lives in the ontology repo", oi));
      continue;
    }
    if (!in_list(pi, ALLOW_PREDS) && !ss_has(&p->props, pi) && !starts_list(pi, allow))
      bad(x, out, seen, "undefined-term", quadra_printf(A_, "property <%s> is not defined in the pinned ontology", pi));
    if (!strcmp(pi, Q_RDF_TYPE) && oi && !ss_has(&p->classes, oi) && !starts_list(oi, allow))
      bad(x, out, seen, "undefined-term", quadra_printf(A_, "class <%s> is not defined in the pinned ontology", oi));
    const char *ts[2] = {s, o};
    for (int k = 0; k < 2; k++) {
      const char *ti = ts[k] && ts[k][0] == '<' ? quadra_iri_of(A_, ts[k]) : 0;
      if (ti && quadra_pinned_in_ns(p, ti) && !ss_has(&p->defined, ti))
        bad(x, out, seen, "undefined-term", quadra_printf(A_, "<%s> is not defined in the pinned ontology", ti));
    }
  }
  return out;
}

qj *quadra_onto_check_edits(quadra_ctx *x, const qj *edits, const qj *extra_allow) {
  quadra_pinned *p = quadra_onto_active(x->app);
  return p ? quadra_pinned_check_edits(x, p, edits, extra_allow) : qj_arr(A_);
}

static qj *sparql_rows(quadra_ctx *x, const char *text) {
  quadra_query_opts o;
  quadra_query_opts_init(&o);
  o.union_default = 1;
  quadra_err e = {0};
  qj *r = quadra_query_json(quadra_ro(x), text, strlen(text), &o, A_, &e);
  if (!r) quadra_raise(x, 400, "%s", e.msg);
  qj *out = qj_arr(A_), *row;
  qj *vars = qj_get(r, "vars");
  QJ_EACH(i, row, qj_get(r, "rows")) {
    qj *o2 = qj_obj(A_);
    for (int k = 0; k < qj_len(vars); k++)
      if (qj_s(qj_at(row, k))) qj_set(o2, qj_s(vars->v[k]), qj_at(row, k));
    qj_push(out, o2);
  }
  return out;
}

static int und_cmp(const void *a, const void *b) {
  const qj *x = *(qj *const *)a, *y = *(qj *const *)b;
  long long ux = qj_gi(x, "uses", 0), uy = qj_gi(y, "uses", 0);
  if (ux != uy) return ux > uy ? -1 : 1;
  return strcmp(qj_gs(x, "term"), qj_gs(y, "term"));
}

qj *quadra_onto_recheck(quadra_ctx *x, quadra_pinned *p, int limit) {
  quadra_reg *rg = quadra_cfg_reg(CFG);
  quadra_buf f = {0};
  int ng = 0;
  for (int i = 0; i < rg->graphs->n; i++)
    if (qj_gb(rg->graphs->v[i], "ontology")) quadra_buf_printf(&f, "%s<%s>", ng++ ? ", " : "", qj_gs(rg->graphs->v[i], "iri"));
  const char *flt = ng ? quadra_printf(A_, "FILTER(?g NOT IN (%s))", f.p) : "";
  quadra_buf_free(&f);
  qj *und = qj_arr(A_), *r;
  QJ_EACH(i, r, sparql_rows(x, quadra_printf(A_, "SELECT ?p (COUNT(*) AS ?n) WHERE { GRAPH ?g { ?s ?p ?o } %s } GROUP BY ?p", flt))) {
    qj *fake = qj_arr(A_), *e = qj_arr(A_);
    qj_push(e, qj_str(A_, "+"));
    qj_push(e, qj_str(A_, ""));
    qj_push(e, qj_str(A_, "<urn:x>"));
    qj_push(e, qj_get(r, "p"));
    qj_push(e, qj_str(A_, "\"\""));
    qj_push(fake, e);
    qj *v;
    QJ_EACH(k, v, quadra_pinned_check_edits(x, p, fake, 0)) {
      qj *o = qj_obj(A_);
      qj_set(o, "term", qj_str(A_, quadra_iri_of(A_, qj_gs(r, "p"))));
      qj_set(o, "kind", qj_str(A_, "property"));
      qj_set(o, "uses", qj_int(A_, atoll(quadra_term_value(A_, qj_gs(r, "n")))));
      qj_set(o, "rule", qj_get(v, "rule"));
      qj_set(o, "message", qj_get(v, "message"));
      qj_push(und, o);
    }
  }
  QJ_EACH(i, r, sparql_rows(x, quadra_printf(A_, "SELECT ?t (COUNT(*) AS ?n) WHERE { GRAPH ?g { ?s a ?t } %s } GROUP BY ?t", flt))) {
    if (!quadra_starts(qj_gs(r, "t"), "<")) continue;
    qj *fake = qj_arr(A_), *e = qj_arr(A_);
    qj_push(e, qj_str(A_, "+"));
    qj_push(e, qj_str(A_, ""));
    qj_push(e, qj_str(A_, "<urn:x>"));
    qj_push(e, qj_str(A_, "<" Q_RDF_TYPE ">"));
    qj_push(e, qj_get(r, "t"));
    qj_push(fake, e);
    qj *v;
    QJ_EACH(k, v, quadra_pinned_check_edits(x, p, fake, 0)) {
      qj *o = qj_obj(A_);
      qj_set(o, "term", qj_str(A_, quadra_iri_of(A_, qj_gs(r, "t"))));
      qj_set(o, "kind", qj_str(A_, "class"));
      qj_set(o, "uses", qj_int(A_, atoll(quadra_term_value(A_, qj_gs(r, "n")))));
      qj_set(o, "rule", qj_get(v, "rule"));
      qj_set(o, "message", qj_get(v, "message"));
      qj_push(und, o);
    }
  }
  if (qj_len(p->namespaces)) {
    quadra_buf ns = {0};
    qj *n;
    QJ_EACH(i, n, p->namespaces) quadra_buf_printf(&ns, "%sSTRSTARTS(STR(?o), \"%s\")", i ? " || " : "", qj_s(n));
    const char *q = quadra_printf(A_, "SELECT ?o (COUNT(*) AS ?n) WHERE { GRAPH ?g { ?s ?p ?o } FILTER(isIRI(?o) && (%s)) %s } GROUP BY ?o", ns.p, flt);
    quadra_buf_free(&ns);
    QJ_EACH(i, r, sparql_rows(x, q)) {
      const char *oi = quadra_iri_of(A_, qj_gs(r, "o"));
      if (!oi || ss_has(&p->defined, oi)) continue;
      qj *o = qj_obj(A_);
      qj_set(o, "term", qj_str(A_, oi));
      qj_set(o, "kind", qj_str(A_, "value"));
      qj_set(o, "uses", qj_int(A_, atoll(quadra_term_value(A_, qj_gs(r, "n")))));
      qj_set(o, "rule", qj_str(A_, "undefined-term"));
      qj_set(o, "message", qj_strf(A_, "<%s> is not defined in the pinned ontology", oi));
      qj_push(und, o);
    }
  }
  qj *shacl = qj_arr(A_);
  if (x->app->validator.check) {
    quadra_buf ttl = {0};
    for (int i = 0; i < p->n; i++) quadra_buf_putn(&ttl, p->parts[i].nt.p ? p->parts[i].nt.p : "", p->parts[i].nt.n);
    quadra_validate_req vr = {0, 0, quadra_buf_take(&ttl, A_), limit};
    qj *viol = 0;
    int shapes = 0;
    quadra_err e = {0};
    if (quadra_validate(&x->app->validator, quadra_wr(x)->pg, &vr, A_, &viol, &shapes, &e)) {
      qj *o = qj_obj(A_);
      qj_set(o, "shape", qj_null(A_));
      qj_set(o, "kind", qj_str(A_, "shacl"));
      qj_set(o, "error", qj_str(A_, e.msg));
      qj_push(shacl, o);
    } else {
      shacl = viol;
      qj *vv;
      QJ_EACH(i, vv, shacl) quadra_violation_finish(x, vv, qj_arr(A_));
    }
  }
  qj_sort(und, und_cmp);
  qj *out = qj_obj(A_);
  qj_set(out, "ok", qj_bool(A_, !und->n && !qj_len(shacl)));
  qj_set(out, "undefined", qj_slice(A_, und, 0, limit));
  qj_set(out, "shacl", qj_slice(A_, shacl, 0, limit));
  qj_set(out, "undefined_total", qj_int(A_, und->n));
  qj_set(out, "shacl_total", qj_int(A_, qj_len(shacl)));
  qj *tg = qj_obj(A_);
  for (int i = 0; i < p->n; i++) qj_set(tg, p->parts[i].name, qj_str(A_, p->parts[i].ref));
  qj_set(out, "target", tg);
  return out;
}

long long quadra_onto_apply(quadra_ctx *x, quadra_pinned *p, const qj *report) {
  register_graphs(x, p);
  qj *old = Q0(x, "select * from ontology_pin");
  quadra_buf parts = {0};
  for (int i = 0; i < p->n; i++) {
    const char *g = qj_gs(quadra_cfg_graph(CFG, graph_key(x, p->parts[i].name)), "iri");
    const char *art = quadra_put_artifact(x, p->parts[i].nt.p ? p->parts[i].nt.p : "", p->parts[i].nt.n);
    quadra_buf_printf(&parts, "%sDROP SILENT GRAPH <%s> ;\nLOAD <file://%s> INTO GRAPH <%s>", parts.n ? " ;\n" : "", g, quadra_artifact_path(x, art), g);
  }
  qj *r;
  QJ_EACH(i, r, old) {
    int keep = 0;
    for (int k = 0; k < p->n; k++)
      if (!strcmp(p->parts[k].name, qj_gs(r, "name"))) keep = 1;
    if (!keep) quadra_buf_printf(&parts, " ;\nDROP SILENT GRAPH <%s>", qj_gs(r, "graph"));
  }
  const char *text = quadra_buf_take(&parts, A_);
  quadra_lock_apply(x);
  qj *res = quadra_stage(x, text, 0, 1, 0, "ontology", 0, 0, 0);
  quadra_unlock_apply(x);
  quadra_buf t = {0};
  quadra_buf_printf(&t, "Pin ontology %s@%s", p->parts[0].name, p->parts[0].ref);
  for (int i = 1; i < p->n; i++) quadra_buf_printf(&t, ", %s@%s", p->parts[i].name, p->parts[i].ref);
  const char *title = quadra_buf_take(&t, A_);
  const char *now = quadra_now(x);
  long long v = qj_gi(res, "version", 0);
  if (v && qj_gb(res, "applied") && (qj_gi(res, "adds", 0) || qj_gi(res, "retires", 0))) {
    qj *gs = qj_arr(A_);
    for (int i = 0; i < p->n; i++) qj_push(gs, qj_str(A_, graph_key(x, p->parts[i].name)));
    X(x, "insert into vmeta (version, cs, title, author, action, kind, graphs, adds, retires, at) values ($1, null, $2, 'data-graph-server', 'ontology', 'ontology', "
         "$3::text[], $4, $5, $6::timestamptz) on conflict (version) do nothing",
      quadra_i(x, v), title, quadra_pg_array(A_, gs), quadra_i(x, qj_gi(res, "adds", 0)), quadra_i(x, qj_gi(res, "retires", 0)), now);
  } else v = quadra_head(x);
  X0(x, "delete from ontology_pin");
  for (int i = 0; i < p->n; i++) {
    opart *pt = &p->parts[i];
    X(x, "insert into ontology_pin (name, label, namespace, prefix, repo, ref, commit, upper, graph, version, at) values ($1, $2, $3, $4, $5, $6, $7, $8::boolean, $9, $10, "
         "$11::timestamptz)",
      pt->name, pt->label, pt->ns, pt->prefix, pt->repo, pt->ref, pt->commit, pt->upper ? "true" : "false",
      qj_gs(quadra_cfg_graph(CFG, graph_key(x, pt->name)), "iri"), quadra_i(x, v), now);
  }
  X(x, "insert into ontology_check (at, target, report, applied) values ($1::timestamptz, $2::jsonb, $3::jsonb, true)", now, qj_text(A_, quadra_pinned_view(x, p)),
    qj_text(A_, report));
  quadra_tids_clear(x->app->tids);
  quadra_ix_catch_up(x);
  set_active(x, p);
  set_blocked(x, 0);
  quadra_head_changed(x->app);
  return v;
}

static quadra_pinned *stored(quadra_ctx *x, qj *rows) {
  int local = 0;
  qj *r;
  QJ_EACH(i, r, rows) if (!strcmp(qj_gs(r, "ref"), "local")) local = 1;
  if (!local && !qj_truthy(qj_get(CFG->ontology, "imports"))) {
    qj *root = 0;
    QJ_EACH(i, r, rows) if (!root && !qj_gb(r, "upper")) root = r;
    if (!root) root = qj_at(rows, 0);
    qj *co = qj_obj(A_);
    qj_set(co, "repo", qj_get(root, "repo"));
    qj_set(co, "path", qj_get(CFG->ontology, "path"));
    return resolve_cfg(x, co, qj_gs(root, "commit"));
  }
  quadra_pinned *p = calloc(1, sizeof *p);
  if (!p) abort();
  QJ_EACH(i, r, rows) {
    if (p->n >= 64) break;
    opart *pt = &p->parts[p->n++];
    quadra_arena *a = &p->a;
    pt->name = quadra_strdup(a, qj_gs(r, "name"));
    pt->label = quadra_strdup(a, qj_gs(r, "label"));
    pt->ns = quadra_strdup(a, qj_gs(r, "namespace"));
    pt->prefix = quadra_strdup(a, qj_gs(r, "prefix"));
    pt->repo = quadra_strdup(a, qj_gs(r, "repo"));
    pt->ref = quadra_strdup(a, qj_gs(r, "ref"));
    pt->commit = quadra_strdup(a, qj_gs(r, "commit"));
    pt->upper = qj_gb(r, "upper");
    pt->files = qj_arr(a);
    qj *q, *trip = sparql_rows(x, quadra_printf(A_, "SELECT ?s ?p ?o WHERE { GRAPH <%s> { ?s ?p ?o } }", qj_gs(r, "graph")));
    quadra_buf nt = {0};
    QJ_EACH(k, q, trip) quadra_buf_printf(&nt, "%s %s %s .\n", qj_gs(q, "s"), qj_gs(q, "p"), qj_gs(q, "o"));
    quadra_err e = {0};
    if (nt.n) parse_into(p, pt, 0, nt.p, nt.n, "stored.nt", &e);
    quadra_buf_free(&nt);
  }
  finish(p);
  return p;
}

static const char *SCHEMA_SQL =
    "create table if not exists ontology_pin (name text primary key, label text not null, namespace text not null default '', prefix text not null default '', "
    "repo text not null, ref text not null, commit text not null, upper boolean not null default false, graph text not null, version bigint, at timestamptz not null);"
    "create table if not exists ontology_check (id bigserial primary key, at timestamptz not null, target jsonb not null, report jsonb not null, "
    "applied boolean not null default false);"
    "create table if not exists data_graph (key text primary key, kind text not null, created_by text not null, at timestamptz not null);";

void quadra_onto_start(quadra_ctx *x) {
  quadra_app *app = x->app;
  if (!app->onto) {
    quadra_onto *o = calloc(1, sizeof *o);
    if (!o) abort();
    pthread_mutex_init(&o->mu, 0);
    o->base = quadra_strdup(&app->perm, CFG->dir);
    const char *cache = getenv("DGS_ONTOLOGY_CACHE");
    cache = quadra_env_expand(A_, cache && *cache ? cache : "var/ontology-cache");
    char cwd[4096];
    if (cache[0] != '/' && getcwd(cwd, sizeof cwd)) cache = quadra_printf(A_, "%s/%s", cwd, cache);
    o->cache = quadra_strdup(&app->perm, cache);
    app->onto = o;
  }
  X0(x, SCHEMA_SQL);
  if (x->app->reader_role) X0(x, quadra_printf(A_, "grant select on ontology_pin, ontology_check, data_graph to %s", x->app->reader_role));
  qj *r;
  qj *addg = qj_arr(A_);
  QJ_EACH(i, r, Q0(x, "select key from data_graph")) if (quadra_cfg_dynamic_key(CFG, qj_gs(r, "key"))) qj_push(addg, qj_get(r, "key"));
  quadra_cfg_add_graphs(CFG, addg);
  if (!CFG->ontology) return;
  quadra_pinned *desired = quadra_onto_resolve(x, 0);
  qj *rows = Q0(x, "select * from ontology_pin order by name");
  QJ_EACH(i, r, rows) {
    qj *ex = qj_obj(A_);
    qj_set(ex, "read_only", qj_bool(A_, 1));
    qj_set(ex, "ontology", qj_bool(A_, 1));
    qj_set(ex, "label", qj_get(r, "label"));
    qj_set(ex, "module", qj_str(A_, "ontology"));
    quadra_cfg_add_graph(CFG, graph_key(x, qj_gs(r, "name")), ex);
  }
  qj *have = qj_obj(A_);
  QJ_EACH(i, r, rows) qj_set(have, qj_gs(r, "name"), qj_get(r, "commit"));
  if (qj_len(rows) && qj_eq(have, quadra_pinned_key(x, desired))) {
    set_active(x, desired);
    register_graphs(x, desired);
    quadra_ix_catch_up(x);
    return;
  }
  if (!x->app->pin_sync) {
    if (qj_len(rows)) {
      quadra_pinned *s = stored(x, rows);
      set_active(x, s);
      register_graphs(x, s);
      quadra_ix_catch_up(x);
    }
    pinned_free(desired);
    return;
  }
  qj *report;
  if (qj_len(rows)) {
    set_active(x, stored(x, rows));
    register_graphs(x, quadra_onto_active(x->app));
    report = quadra_onto_recheck(x, desired, 200);
  } else {
    report = qj_obj(A_);
    qj_set(report, "ok", qj_bool(A_, 1));
    qj_set(report, "undefined", qj_arr(A_));
    qj_set(report, "shacl", qj_arr(A_));
  }
  if (qj_gb(report, "ok") || x->app->force_pin) {
    quadra_onto_apply(x, desired, report);
    return;
  }
  X(x, "insert into ontology_check (at, target, report) values ($1::timestamptz, $2::jsonb, $3::jsonb)", quadra_now(x), qj_text(A_, quadra_pinned_view(x, desired)),
    qj_text(A_, report));
  set_blocked(x, report);
  pinned_free(desired);
  quadra_ix_catch_up(x);
}

qj *quadra_onto_view(quadra_ctx *x) {
  int on = CFG->ontology != 0;
  qj *rows = Q0(x, "select * from ontology_pin order by upper, name");
  qj *last = Q10(x, "select * from ontology_check order by id desc limit 1");
  qj *o = qj_obj(A_);
  qj_set(o, "enabled", qj_bool(A_, on));
  if (on) {
    qj *c = qj_obj(A_);
    static const char *ks[] = {"repo", "tag", "local", "imports", 0};
    for (int i = 0; ks[i]; i++) qj_set(c, ks[i], qj_get(CFG->ontology, ks[i]) ? qj_get(CFG->ontology, ks[i]) : qj_null(A_));
    qj_set(o, "config", c);
  } else qj_set(o, "config", qj_null(A_));
  qj_set(o, "pins", rows);
  quadra_pinned *p = quadra_onto_active(x->app);
  if (p) {
    qj *t = qj_obj(A_);
    qj_set(t, "classes", qj_int(A_, (long long)p->classes.n));
    qj_set(t, "properties", qj_int(A_, (long long)p->props.n));
    qj_set(t, "defined", qj_int(A_, (long long)p->defined.n));
    qj_set(o, "terms", t);
  } else qj_set(o, "terms", qj_null(A_));
  qj *blocked = qj_null(A_);
  if (x->app->onto) {
    pthread_mutex_lock(&x->app->onto->mu);
    char *b = x->app->onto->blocked ? quadra_strdup(A_, x->app->onto->blocked) : 0;
    pthread_mutex_unlock(&x->app->onto->mu);
    quadra_err e;
    if (b) blocked = qj_parse(A_, b, strlen(b), &e);
  }
  qj_set(o, "blocked", blocked ? blocked : qj_null(A_));
  if (last) {
    qj *l = qj_obj(A_);
    qj_set(l, "at", qj_get(last, "at"));
    qj_set(l, "applied", qj_get(last, "applied"));
    qj_set(l, "report", qj_get(last, "report"));
    qj_set(l, "target", qj_get(last, "target"));
    qj_set(o, "last_check", l);
  } else qj_set(o, "last_check", qj_null(A_));
  return o;
}
