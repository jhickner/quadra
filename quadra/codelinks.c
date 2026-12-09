#include "codelinks.h"

#include <dirent.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "re.h"
#include "serd/serd.h"
#include "terms.h"
#include "yaml.h"

#define FN_DEFAULT "^(?:static\\s+|inline\\s+)*[A-Za-z_][\\w\\s\\*]*?\\b([A-Za-z_]\\w*)\\s*\\([^;]*\\)\\s*\\{?\\s*$"

typedef struct {
  quadra_arena *a;
  jmp_buf jb;
  char err[600];
} cl;

#define FAIL(c, ...)                                  \
  do {                                                \
    snprintf((c)->err, sizeof (c)->err, __VA_ARGS__); \
    longjmp((c)->jb, 1);                              \
  } while (0)

typedef struct {
  const char *s;
  size_t n;
} line;

typedef struct {
  line *v;
  int n;
} lines;

typedef struct {
  cl *c;
  const char *name, *label, *glob, *ttl;
  qj *cfg, *r, *prefixes, *shipping, *rules, *hints, *build, *extra, *lines, *facts, *replaced_by, *deprecated;
  quadra_re *tag, *fn;
  quadra_re **exempt;
  int nexempt;
  const char *root, *python;
} repo;

typedef struct {
  const char *work, *root, *code, *ttl, *map, *python;
} kwt;

static const char *S(const qj *o, const char *k, const char *d) {
  const char *s = qj_gs(o, k);
  return s ? s : d;
}

static qj *merge(quadra_arena *a, const qj *x, const qj *y) {
  qj *o = qj_obj(a);
  if (qj_is(x, QJ_OBJ)) qj_merge(o, x);
  if (qj_is(y, QJ_OBJ)) qj_merge(o, y);
  return o;
}

static char *abspath(quadra_arena *a, const char *p) {
  const char *home = getenv("HOME");
  if (p[0] == '~' && home) p = quadra_printf(a, "%s%s", home, p + 1);
  char cwd[4096];
  const char *full = p[0] == '/' ? p : quadra_printf(a, "%s/%s", getcwd(cwd, sizeof cwd) ? cwd : ".", p);
  char *parts[512];
  int n = 0;
  char *d = quadra_strdup(a, full), *save = 0;
  for (char *t = strtok_r(d, "/", &save); t && n < 512; t = strtok_r(0, "/", &save)) {
    if (!strcmp(t, ".")) continue;
    if (!strcmp(t, "..")) {
      if (n) n--;
      continue;
    }
    parts[n++] = t;
  }
  quadra_buf b = {0};
  for (int i = 0; i < n; i++) quadra_buf_printf(&b, "/%s", parts[i]);
  if (!b.n) quadra_buf_put(&b, "/");
  char *r = quadra_buf_take(&b, a);
  char *real = quadra_realpath(a, r);
  return real ? real : r;
}

static const char *join(quadra_arena *a, const char *base, const char *rel) { return rel[0] == '/' ? rel : quadra_printf(a, "%s/%s", base, rel); }

static const char *fill(cl *c, const char *t, const kwt *k) {
  quadra_buf b = {0};
  for (const char *p = t; *p; p++) {
    if (*p == '{') {
      const char *e = strchr(p, '}');
      if (e) {
        char key[32];
        snprintf(key, sizeof key, "%.*s", (int)(e - p - 1), p + 1);
        const char *v = !strcmp(key, "work") ? k->work : !strcmp(key, "root") ? k->root : !strcmp(key, "code") ? k->code : !strcmp(key, "ttl") ? k->ttl
                       : !strcmp(key, "map") ? k->map : !strcmp(key, "python") ? k->python : 0;
        if (v) {
          quadra_buf_put(&b, v);
          p = e;
          continue;
        }
      }
    }
    quadra_buf_putc(&b, *p);
  }
  return quadra_buf_take(&b, c->a);
}

static lines split(quadra_arena *a, const char *s, size_t n) {
  lines L = {0, 0};
  int cap = 0;
  size_t i = 0;
  while (i < n) {
    size_t j = i;
    while (j < n && s[j] != '\n') j++;
    size_t e = j;
    if (e > i && s[e - 1] == '\r') e--;
    if (L.n == cap) {
      cap = cap ? cap * 2 : 64;
      line *v = quadra_alloc(a, sizeof *v * (size_t)cap);
      if (L.n) memcpy(v, L.v, sizeof *v * (size_t)L.n);
      L.v = v;
    }
    L.v[L.n++] = (line){s + i, e - i};
    i = j + 1;
  }
  return L;
}

static const char *L(cl *c, const lines *l, int i) { return quadra_strndup(c->a, l->v[i].s, l->v[i].n); }
static int leq(const line *x, const line *y) { return x->n == y->n && !memcmp(x->s, y->s, x->n); }

static const char *sha_lines(cl *c, const lines *l, int from, int to) {
  quadra_sha256 s;
  quadra_sha256_init(&s);
  for (int i = from; i < to && i < l->n; i++) {
    if (i > from) quadra_sha256_add(&s, "\n", 1);
    quadra_sha256_add(&s, l->v[i].s, l->v[i].n);
  }
  unsigned char d[32];
  char hex[65];
  quadra_sha256_end(&s, d);
  quadra_hex(d, 32, hex);
  return quadra_strdup(c->a, hex);
}

static lines read_lines(cl *c, const char *path, int *ok) {
  size_t n;
  char *t = quadra_read_file(c->a, path, &n);
  *ok = t != 0;
  if (!t) return (lines){0, 0};
  return split(c->a, t, n);
}

static lines strip_comments(cl *c, const lines *in) {
  lines out = {quadra_alloc(c->a, sizeof(line) * (size_t)(in->n + 1)), in->n};
  int inside = 0;
  for (int k = 0; k < in->n; k++) {
    const char *l = in->v[k].s;
    size_t n = in->v[k].n, i = 0;
    quadra_buf b = {0};
    while (i < n) {
      if (inside) {
        const char *j = 0;
        for (size_t q = i; q + 1 < n; q++)
          if (l[q] == '*' && l[q + 1] == '/') {
            j = l + q;
            break;
          }
        if (!j) i = n;
        else {
          inside = 0;
          i = (size_t)(j - l) + 2;
        }
      } else if (i + 1 < n && l[i] == '/' && l[i + 1] == '*') {
        inside = 1;
        i += 2;
      } else if (i + 1 < n && l[i] == '/' && l[i + 1] == '/') break;
      else quadra_buf_putc(&b, l[i++]);
    }
    while (b.n && (b.p[b.n - 1] == ' ' || b.p[b.n - 1] == '\t')) b.n--;
    out.v[k] = (line){quadra_strndup(c->a, b.p ? b.p : "", b.n), b.n};
    quadra_buf_free(&b);
  }
  return out;
}

typedef struct {
  char kind[32];
  qj *curies;
  long s, e;
} tagm;

static int line_tags(repo *r, const char *l, size_t n, tagm *out, int max) {
  int k = 0;
  size_t from = 0;
  quadra_match m;
  while (k < max && from <= n && quadra_re_search(r->tag, l, n, from, &m)) {
    tagm *t = &out[k++];
    snprintf(t->kind, sizeof t->kind, "%.*s", (int)(m.end[1] - m.start[1]), l + m.start[1]);
    t->s = m.start[2];
    t->e = m.end[2];
    t->curies = qj_arr(r->c->a);
    char *seg = quadra_strndup(r->c->a, l + m.start[2], (size_t)(m.end[2] - m.start[2])), *save = 0;
    for (char *x = strtok_r(seg, " \t", &save); x; x = strtok_r(0, " \t", &save)) qj_push(t->curies, qj_str(r->c->a, x));
    from = m.end[0] > m.start[0] ? (size_t)m.end[0] : (size_t)m.start[0] + 1;
  }
  return k;
}

static const char *expand(repo *r, const char *curie) {
  const char *c = strchr(curie, ':');
  if (!c) return curie;
  char p[128];
  snprintf(p, sizeof p, "%.*s", (int)(c - curie), curie);
  const char *ns = qj_gs(r->prefixes, p);
  return ns ? quadra_printf(r->c->a, "%s%s", ns, c + 1) : curie;
}

static const char *compact(repo *r, const char *iri) {
  const char *best = 0, *bns = 0;
  for (int i = 0; i < qj_len(r->prefixes); i++) {
    const char *ns = qj_s(r->prefixes->v[i]);
    if (ns && quadra_starts(iri, ns) && (!bns || strlen(ns) > strlen(bns))) {
      best = r->prefixes->k[i];
      bns = ns;
    }
  }
  return best ? quadra_printf(r->c->a, "%s:%s", best, iri + strlen(bns)) : iri;
}

static qj *files(repo *r, const char *code) {
  qj *out = qj_arr(r->c->a);
  DIR *d = opendir(code);
  if (!d) return out;
  struct dirent *de;
  while ((de = readdir(d)))
    if (de->d_name[0] != '.' && quadra_fnmatch(r->glob, de->d_name) && quadra_is_file(quadra_printf(r->c->a, "%s/%s", code, de->d_name)))
      qj_push(out, qj_str(r->c->a, de->d_name));
  closedir(d);
  qj_sort(out, qj_cmp_str);
  return out;
}

static const char *key_iri(repo *r, const char *key) {
  return expand(r, strchr(key, ':') ? key : quadra_printf(r->c->a, "%s%s", S(r->shipping, "key_prefix", ""), key));
}

static int load_repo(cl *c, repo *r, const char *config, const char *name, const char *root, const char *python) {
  memset(r, 0, sizeof *r);
  r->c = c;
  quadra_err e = {0};
  size_t n;
  char *t = config && *config ? quadra_read_file(c->a, config, &n) : quadra_strdup(c->a, "");
  if (!t) FAIL(c, "cannot read config %s", config);
  qj *raw = quadra_yaml_parse(c->a, quadra_env_expand(c->a, t), strlen(quadra_env_expand(c->a, t)), &e);
  if (!raw) FAIL(c, "%s", e.msg);
  r->cfg = qj_get(raw, "code_links");
  qj *repos = qj_get(r->cfg, "repos");
  r->r = qj_get(repos, name);
  if (!r->r) {
    quadra_buf b = {0};
    for (int i = 0; i < qj_len(repos); i++) quadra_buf_printf(&b, "%s%s", i ? ", " : "", repos->k[i]);
    FAIL(c, "no code_links repo '%s' in the config; repos: %s", name, b.n ? b.p : "none");
  }
  if (!qj_is(r->r, QJ_OBJ)) r->r = qj_obj(c->a);
  r->name = name;
  r->label = S(r->r, "label", name);
  const char *tag = qj_gs(r->r, "tag") ? qj_gs(r->r, "tag") : qj_gs(r->cfg, "tag");
  if (!tag) FAIL(c, "code_links needs a tag pattern");
  if (!(r->tag = quadra_re_compile(c->a, tag, &e))) FAIL(c, "%s", e.msg);
  r->prefixes = merge(c->a, qj_get(r->cfg, "tag_prefixes"), qj_get(r->r, "tag_prefixes"));
  const char *fn = qj_gs(r->r, "function") ? qj_gs(r->r, "function") : qj_gs(r->cfg, "function") ? qj_gs(r->cfg, "function") : FN_DEFAULT;
  if (!(r->fn = quadra_re_compile(c->a, fn, &e))) FAIL(c, "%s", e.msg);
  r->glob = S(r->r, "code", "*.c");
  qj *ex = qj_get(r->r, "exempt") ? qj_get(r->r, "exempt") : qj_get(r->cfg, "exempt");
  if (!qj_is(ex, QJ_ARR)) ex = 0;
  r->exempt = quadra_alloc(c->a, sizeof *r->exempt * (size_t)(qj_len(ex) + 1));
  qj *x;
  QJ_EACH(i, x, ex) if (!(r->exempt[r->nexempt++] = quadra_re_compile(c->a, qj_s(x), &e))) FAIL(c, "%s", e.msg);
  r->lines = qj_get(r->r, "lines");
  r->build = qj_get(r->r, "build");
  r->shipping = qj_get(r->r, "shipping");
  if (!qj_truthy(r->shipping)) r->shipping = 0;
  r->ttl = qj_gs(r->r, "ttl") ? qj_gs(r->r, "ttl") : qj_gs(r->cfg, "ttl") ? qj_gs(r->cfg, "ttl") : "{work}/ontology.ttl";
  r->rules = qj_obj(c->a);
  static const char *R[][2] = {{"untagged", "code-untagged"}, {"dangling", "code-tag-dangling"}, {"deprecated", "code-tag-deprecated"},
                               {"renamed", "code-tag-renamed"}, {"stale", "ship-range-stale"}, {"gap", "ship-range-gap"}, {0, 0}};
  for (int i = 0; R[i][0]; i++) qj_set(r->rules, R[i][0], qj_str(c->a, R[i][1]));
  qj_merge(r->rules, qj_get(r->cfg, "rules"));
  qj_merge(r->rules, qj_get(r->r, "rules"));
  r->hints = qj_obj(c->a);
  qj_set(r->hints, "untagged", qj_str(c->a, "Tag the statement with the term it implements; if it implements none, remove it."));
  qj_set(r->hints, "dangling", qj_str(c->a, "Use a term from the new ontology version or remove the tag."));
  qj_set(r->hints, "deprecated", qj_str(c->a, "Replace the tag with a live term or remove the statement."));
  qj_set(r->hints, "renamed", qj_str(c->a, "Use the replacement term."));
  qj_merge(r->hints, qj_get(r->cfg, "hints"));
  qj_merge(r->hints, qj_get(r->r, "hints"));
  r->extra = qj_get(r->r, "lint_extra");
  r->replaced_by = qj_get(r->cfg, "replaced_by");
  if (!qj_truthy(r->replaced_by)) {
    r->replaced_by = qj_arr(c->a);
    qj_push(r->replaced_by, qj_str(c->a, Q_REPLACED_BY));
  }
  r->deprecated = qj_get(r->cfg, "deprecated");
  if (!qj_truthy(r->deprecated)) {
    r->deprecated = qj_arr(c->a);
    qj_push(r->deprecated, qj_str(c->a, Q_DEPRECATED));
  }
  r->facts = merge(c->a, qj_get(r->cfg, "facts"), qj_get(r->r, "facts"));
  r->root = abspath(c->a, root ? root : S(r->r, "root", "."));
  r->python = python ? python : "python3";
  return 0;
}

static kwt make_kw(repo *r, const char *work, const char *code, const char *ttl) {
  cl *c = r->c;
  kwt k = {0};
  k.work = abspath(c->a, work);
  k.root = r->root;
  k.python = r->python;
  k.code = code && !strcmp(code, "none") ? "none" : abspath(c->a, code ? code : quadra_printf(c->a, "%s/code", k.work));
  k.ttl = ttl ? abspath(c->a, ttl) : fill(c, r->ttl, &k);
  k.map = r->shipping ? fill(c, S(r->shipping, "map", "{work}/shipmap.yaml"), &k) : 0;
  return k;
}

typedef struct {
  qj *subjects, *dep, *replaced;
  cl *c;
  SerdEnv *env;
  repo *r;
} onto;

static char *nd(onto *o, const SerdNode *n) {
  if (n->type == SERD_BLANK) return quadra_printf(o->c->a, "_:%s", (const char *)n->buf);
  if (n->type == SERD_LITERAL) return quadra_strdup(o->c->a, (const char *)n->buf);
  SerdNode e = serd_env_expand_node(o->env, n);
  if (!e.buf) return 0;
  char *s = quadra_strdup(o->c->a, (const char *)e.buf);
  serd_node_free(&e);
  return s;
}

static SerdStatus o_base(void *h, const SerdNode *u) { return serd_env_set_base_uri(((onto *)h)->env, u); }
static SerdStatus o_prefix(void *h, const SerdNode *n, const SerdNode *u) { return serd_env_set_prefix(((onto *)h)->env, n, u); }

static SerdStatus o_stmt(void *h, SerdStatementFlags fl, const SerdNode *g, const SerdNode *s, const SerdNode *p, const SerdNode *ob, const SerdNode *dt,
                         const SerdNode *lang) {
  (void)fl, (void)g, (void)dt, (void)lang;
  onto *o = h;
  char *ss = nd(o, s), *ps = nd(o, p), *os = nd(o, ob);
  if (!ss || !ps || !os) return SERD_SUCCESS;
  quadra_arena *a = o->c->a;
  if (s->type == SERD_URI || s->type == SERD_CURIE) qj_set(o->subjects, ss, qj_bool(a, 1));
  if (qj_has_str(o->r->deprecated, ps) && (!strcasecmp(os, "true") || !strcmp(os, "1"))) qj_set(o->dep, ss, qj_bool(a, 1));
  if (qj_has_str(o->r->replaced_by, ps)) {
    if (!qj_get(o->replaced, ss)) qj_set(o->replaced, ss, qj_arr(a));
    qj_push(qj_get(o->replaced, ss), qj_str(a, os));
  }
  return SERD_SUCCESS;
}

static onto load_onto(repo *r, const char *ttl) {
  cl *c = r->c;
  onto o = {qj_obj(c->a), qj_obj(c->a), qj_obj(c->a), c, 0, r};
  size_t n;
  char *t = ttl ? quadra_read_file(c->a, ttl, &n) : 0;
  if (!t) return o;
  SerdNode base = serd_node_from_string(SERD_URI, (const uint8_t *)quadra_printf(c->a, "file://%s", ttl));
  o.env = serd_env_new(&base);
  SerdReader *rd = serd_reader_new(SERD_TURTLE, &o, 0, o_base, o_prefix, o_stmt, 0);
  SerdStatus st = serd_reader_read_string(rd, (const uint8_t *)t);
  serd_reader_free(rd);
  serd_env_free(o.env);
  if (st > SERD_FAILURE) FAIL(c, "%s: %s", ttl, serd_strerror(st));
  return o;
}

typedef struct {
  int s, e;
  const char *name;
} fnr;

static int is_not_fn(const char *n) {
  static const char *k[] = {"if", "for", "while", "switch", "return", "sizeof", "do", "else", 0};
  for (int i = 0; k[i]; i++)
    if (!strcmp(k[i], n)) return 1;
  return 0;
}

static int fn_ranges(repo *r, const lines *raw, fnr *out, int max) {
  cl *c = r->c;
  lines code = strip_comments(c, raw);
  int k = 0, i = 0;
  while (i < code.n) {
    quadra_match m;
    const line *l = &code.v[i];
    if (quadra_re_match(r->fn, l->s, l->n, &m) && m.start[1] >= 0) {
      const char *nm = quadra_strndup(c->a, l->s + m.start[1], (size_t)(m.end[1] - m.start[1]));
      size_t ln = l->n;
      while (ln && (l->s[ln - 1] == ' ' || l->s[ln - 1] == '\t')) ln--;
      if (!is_not_fn(nm) && !(ln && l->s[ln - 1] == ';')) {
        int j = i;
        while (j < code.n && !memchr(code.v[j].s, '{', code.v[j].n)) j++;
        int depth = 0, q = j;
        while (q < code.n) {
          for (size_t x = 0; x < code.v[q].n; x++) depth += code.v[q].s[x] == '{' ? 1 : code.v[q].s[x] == '}' ? -1 : 0;
          if (depth <= 0 && memchr(code.v[q].s, '}', code.v[q].n)) break;
          q++;
        }
        if (j < code.n) {
          if (k < max) out[k++] = (fnr){i + 1, (q < code.n - 1 ? q : code.n - 1) + 1, nm};
          i = q;
        }
      }
    }
    i++;
  }
  return k;
}

static qj *spans(repo *r, const char *code) {
  cl *c = r->c;
  qj *out = qj_arr(c->a), *f;
  QJ_EACH(fi, f, files(r, code)) {
    int ok;
    lines ls = read_lines(c, quadra_printf(c->a, "%s/%s", code, qj_s(f)), &ok);
    fnr fns[512];
    int nf = fn_ranges(r, &ls, fns, 512);
    qj *cur = qj_obj(c->a), *mine = qj_arr(c->a);
    for (int n = 1; n <= ls.n; n++) {
      tagm t[16];
      int nt = line_tags(r, ls.v[n - 1].s, ls.v[n - 1].n, t, 16);
      for (int k = 0; k < nt; k++) {
        qj *cu;
        QJ_EACH(j, cu, t[k].curies) {
          const char *key = quadra_printf(c->a, "%s\x1f%s", qj_s(cu), t[k].kind);
          qj *s = qj_get(cur, key);
          if (s && qj_gi(s, "end", 0) == n - 1) qj_set(s, "end", qj_int(c->a, n));
          else {
            s = qj_obj(c->a);
            qj_set(s, "term", qj_str(c->a, expand(r, qj_s(cu))));
            qj_set(s, "curie", cu);
            qj_set(s, "kind", qj_str(c->a, t[k].kind));
            qj_set(s, "file", f);
            qj_set(s, "start", qj_int(c->a, n));
            qj_set(s, "end", qj_int(c->a, n));
            qj_set(cur, key, s);
            qj_push(mine, s);
          }
        }
      }
    }
    qj *s;
    QJ_EACH(j, s, mine) {
      long st = qj_gi(s, "start", 0);
      const char *fn = 0;
      for (int k = 0; k < nf && !fn; k++)
        if (fns[k].s <= st && st <= fns[k].e) fn = fns[k].name;
      qj_set(s, "function", fn ? qj_str(c->a, fn) : qj_null(c->a));
      qj_set(s, "sha256", qj_str(c->a, sha_lines(c, &ls, (int)st - 1, (int)qj_gi(s, "end", 0))));
      qj_push(out, s);
    }
  }
  return out;
}

static const char *facts_ttl(repo *r, qj *sp) {
  cl *c = r->c;
  qj *f = qj_obj(c->a);
  qj_set(f, "fulfilled_by", qj_str(c->a, "https://example.org/lifecycle/fulfilledBy"));
  qj_set(f, "line_range", qj_str(c->a, "https://example.org/lifecycle/lineRange"));
  qj_set(f, "value", qj_str(c->a, "http://www.w3.org/ns/prov#value"));
  qj_set(f, "part_of", qj_str(c->a, "https://example.org/lifecycle/sdlc/partOf"));
  qj_set(f, "code_class", qj_str(c->a, "https://example.org/lifecycle/Code"));
  qj_set(f, "file_ns", qj_str(c->a, "urn:code:file:"));
  qj_set(f, "span_ns", qj_str(c->a, "urn:code:span:"));
  qj_merge(f, r->facts);
  quadra_buf b = {0};
  qj *seen = qj_arr(c->a), *s;
  QJ_EACH(i, s, sp) {
    const char *file = qj_gs(s, "file");
    const char *dot = strrchr(file, '.');
    char *stem = quadra_strndup(c->a, file, dot ? (size_t)(dot - file) : strlen(file));
    quadra_buf st = {0};
    int dash = 0;
    for (char *p = stem; *p; p++) {
      int ok = (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-';
      if (ok) {
        quadra_buf_putc(&st, *p);
        dash = 0;
      } else if (!dash) {
        quadra_buf_putc(&st, '-');
        dash = 1;
      }
    }
    const char *curie = qj_gs(s, "curie"), *cc = strchr(curie, ':');
    const char *iri = quadra_printf(c->a, "%s%s-%s-%lld", qj_gs(f, "span_ns"), cc ? cc + 1 : curie, quadra_buf_take(&st, c->a), qj_gi(s, "start", 0));
    if (qj_has_str(seen, iri)) continue;
    qj_push(seen, qj_str(c->a, iri));
    quadra_buf_printf(&b, "<%s> <%s> <%s> .\n", qj_gs(s, "term"), qj_gs(f, "fulfilled_by"), iri);
    quadra_buf_printf(&b, "<%s> <" Q_RDF_TYPE "> <%s> .\n", iri, qj_gs(f, "code_class"));
    quadra_buf_printf(&b, "<%s> <%s> \"%lld-%lld\" .\n", iri, qj_gs(f, "line_range"), qj_gi(s, "start", 0), qj_gi(s, "end", 0));
    quadra_buf_printf(&b, "<%s> <%s> \"sha256:%s\" .\n", iri, qj_gs(f, "value"), qj_gs(s, "sha256"));
    quadra_buf_printf(&b, "<%s> <%s> <%s%s> .\n", iri, qj_gs(f, "part_of"), qj_gs(f, "file_ns"), file);
  }
  return b.n ? quadra_buf_take(&b, c->a) : (quadra_buf_free(&b), "");
}

typedef struct {
  int tag;
  int i1, i2, j1, j2;
} opcode;

static void longest(const int *a, const int *b, int alo, int ahi, int blo, int bhi, int nb, int *bi, int *bj, int *bs, int *prev, int *cur) {
  *bi = alo;
  *bj = blo;
  *bs = 0;
  for (int j = 0; j <= nb; j++) prev[j] = 0;
  for (int i = alo; i < ahi; i++) {
    for (int j = blo; j < bhi; j++) {
      cur[j + 1] = a[i] == b[j] ? prev[j] + 1 : 0;
      if (cur[j + 1] > *bs) {
        *bi = i - cur[j + 1] + 1;
        *bj = j - cur[j + 1] + 1;
        *bs = cur[j + 1];
      }
    }
    for (int j = blo; j < bhi; j++) prev[j + 1] = cur[j + 1];
    for (int j = blo; j < bhi; j++) cur[j + 1] = 0;
  }
}

typedef struct {
  int i, j, n;
} block;

static int cmp_block(const void *x, const void *y) {
  const block *a = x, *b = y;
  return a->i != b->i ? a->i - b->i : a->j - b->j;
}

static int opcodes(cl *c, const lines *A, const lines *B, opcode *out, int max) {
  int na = A->n, nb = B->n;
  int *a = quadra_alloc(c->a, sizeof(int) * (size_t)(na + 1)), *b = quadra_alloc(c->a, sizeof(int) * (size_t)(nb + 1));
  for (int i = 0; i < na; i++) {
    a[i] = i;
    for (int k = 0; k < i; k++)
      if (leq(&A->v[i], &A->v[k])) {
        a[i] = a[k];
        break;
      }
  }
  for (int j = 0; j < nb; j++) {
    b[j] = -1 - j;
    for (int k = 0; k < na; k++)
      if (leq(&B->v[j], &A->v[k])) {
        b[j] = a[k];
        break;
      }
  }
  int *prev = quadra_zalloc(c->a, sizeof(int) * (size_t)(nb + 2)), *cur = quadra_zalloc(c->a, sizeof(int) * (size_t)(nb + 2));
  block *mb = quadra_alloc(c->a, sizeof *mb * (size_t)(na + nb + 2));
  int nmb = 0;
  int qcap = na + nb + 4, qn = 0;
  int (*q)[4] = quadra_alloc(c->a, sizeof *q * (size_t)qcap);
  q[qn][0] = 0, q[qn][1] = na, q[qn][2] = 0, q[qn][3] = nb, qn++;
  while (qn) {
    qn--;
    int alo = q[qn][0], ahi = q[qn][1], blo = q[qn][2], bhi = q[qn][3];
    int i, j, k;
    longest(a, b, alo, ahi, blo, bhi, nb, &i, &j, &k, prev, cur);
    if (k) {
      mb[nmb++] = (block){i, j, k};
      if (alo < i && blo < j && qn < qcap) q[qn][0] = alo, q[qn][1] = i, q[qn][2] = blo, q[qn][3] = j, qn++;
      if (i + k < ahi && j + k < bhi && qn < qcap) q[qn][0] = i + k, q[qn][1] = ahi, q[qn][2] = j + k, q[qn][3] = bhi, qn++;
    }
  }
  qsort(mb, (size_t)nmb, sizeof *mb, cmp_block);
  block *m2 = quadra_alloc(c->a, sizeof *m2 * (size_t)(nmb + 1));
  int n2 = 0;
  for (int x = 0; x < nmb; x++) {
    if (n2 && m2[n2 - 1].i + m2[n2 - 1].n == mb[x].i && m2[n2 - 1].j + m2[n2 - 1].n == mb[x].j) m2[n2 - 1].n += mb[x].n;
    else m2[n2++] = mb[x];
  }
  m2[n2++] = (block){na, nb, 0};
  int i = 0, j = 0, no = 0;
  for (int x = 0; x < n2; x++) {
    int ai = m2[x].i, bj = m2[x].j, sz = m2[x].n;
    int tag = i < ai && j < bj ? 'r' : i < ai ? 'd' : j < bj ? 'i' : 0;
    if (tag && no < max) out[no++] = (opcode){tag, i, ai, j, bj};
    i = ai + sz;
    j = bj + sz;
    if (sz && no < max) out[no++] = (opcode){'e', ai, i, bj, j};
  }
  return no;
}

static void changed(cl *c, const lines *base, const lines *nw, char *mark) {
  opcode ops[4096];
  int n = opcodes(c, base, nw, ops, 4096);
  for (int k = 0; k < n; k++)
    if (ops[k].tag != 'e')
      for (int j = ops[k].j1; j < ops[k].j2; j++) mark[j] = 1;
}

static int needs_tag(repo *r, const lines *raw, int n, const lines *code, const qj *cls) {
  cl *c = r->c;
  if (cls) {
    qj *row = qj_get(cls, quadra_printf(c->a, "%d", n));
    return row && qj_has_str(qj_get(r->lines, "needs_tag"), qj_gs(row, "class"));
  }
  const char *cs = quadra_trim(c->a, L(c, code, n - 1));
  tagm t[8];
  if (!*cs || line_tags(r, raw->v[n - 1].s, raw->v[n - 1].n, t, 8)) return 0;
  quadra_match m;
  for (int i = 0; i < r->nexempt; i++)
    if (quadra_re_search(r->exempt[i], cs, strlen(cs), 0, &m)) return 0;
  if (!strcmp(cs, "{") || !strcmp(cs, "}") || !strcmp(cs, "};") || cs[0] == '#' || quadra_re_match(r->fn, cs, strlen(cs), &m)) return 0;
  int k = n - 1;
  while (k >= 1) {
    const char *pv = L(c, code, k - 1);
    const char *pt = quadra_trim(c->a, pv);
    if (!*pt) break;
    size_t pl = strlen(pt);
    if (pt[pl - 1] == ';' || pt[pl - 1] == '{' || pt[pl - 1] == '}') break;
    if (line_tags(r, raw->v[k - 1].s, raw->v[k - 1].n, t, 8)) return 0;
    k--;
  }
  return 1;
}

typedef struct {
  int git;
  const char *dir, *rev;
} tree;

static tree tree_of(repo *r, const char *spec) {
  cl *c = r->c;
  tree t = {0, 0, 0};
  if (quadra_starts(spec, "git:")) {
    const char *at = strrchr(spec + 4, '@');
    t.git = 1;
    t.dir = abspath(c->a, join(c->a, r->root, quadra_strndup(c->a, spec + 4, at ? (size_t)(at - spec - 4) : strlen(spec + 4))));
    t.rev = at ? at + 1 : "HEAD";
  } else t.dir = abspath(c->a, join(c->a, r->root, spec));
  return t;
}

static int tree_read(repo *r, const tree *t, const char *rel, lines *out) {
  cl *c = r->c;
  if (t->git) {
    char *o = 0;
    size_t n = 0;
    if (quadra_run(c->a, (const char *[]){"git", "-C", t->dir, "show", quadra_printf(c->a, "%s:%s", t->rev, rel), 0}, 0, 0, &o, &n, 0)) return 0;
    *out = split(c->a, o, n);
    return 1;
  }
  int ok;
  *out = read_lines(c, quadra_printf(c->a, "%s/%s", t->dir, rel), &ok);
  return ok;
}

typedef struct {
  int a, al, b, bl;
} hunk;

static int git_hunks(repo *r, const tree *t, const char *rel, const char *other, hunk *out, int max) {
  cl *c = r->c;
  char *o = 0;
  quadra_run(c->a, (const char *[]){"git", "-C", t->dir, "diff", "-U0", t->rev, other, "--", rel, 0}, 0, 0, &o, 0, 0);
  int k = 0;
  for (char *p = o; p && *p && k < max;) {
    char *nl = strchr(p, '\n');
    if (!strncmp(p, "@@ -", 4)) {
      int a, al = 1, b, bl = 1;
      char *q = p + 4;
      a = (int)strtol(q, &q, 10);
      if (*q == ',') al = (int)strtol(q + 1, &q, 10);
      q = strchr(q, '+');
      if (q) {
        b = (int)strtol(q + 1, &q, 10);
        if (*q == ',') bl = (int)strtol(q + 1, &q, 10);
        out[k++] = (hunk){a, al, b, bl};
      }
    }
    p = nl ? nl + 1 : 0;
  }
  return k;
}

static int diff_hunks(cl *c, const lines *a, const lines *b, hunk *out, int max) {
  opcode ops[4096];
  int n = opcodes(c, a, b, ops, 4096), k = 0;
  for (int i = 0; i < n && k < max; i++)
    if (ops[i].tag != 'e') out[k++] = (hunk){ops[i].i1 + 1, ops[i].i2 - ops[i].i1, ops[i].j1 + 1, ops[i].j2 - ops[i].j1};
  return k;
}

static int find_block(cl *c, const lines *ls, const lines *blk, int from, int norm, int *hits, int max) {
  (void)from;
  int n = blk->n, k = 0;
  for (int i = 0; i + n <= ls->n; i++) {
    int ok = 1;
    for (int j = 0; j < n && ok; j++) {
      if (!norm) ok = leq(&ls->v[i + j], &blk->v[j]);
      else {
        const char *x = L(c, ls, i + j), *y = L(c, blk, j);
        quadra_buf bx = {0}, by = {0};
        for (int z = 0; z < 2; z++) {
          const char *s = z ? y : x;
          quadra_buf *b = z ? &by : &bx;
          int sp = 0;
          for (; *s; s++) {
            if (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n' || *s == '\f' || *s == '\v') sp = 1;
            else {
              if (sp && b->n) quadra_buf_putc(b, ' ');
              sp = 0;
              quadra_buf_putc(b, *s);
            }
          }
        }
        ok = bx.n == by.n && (!bx.n || !memcmp(bx.p, by.p, bx.n));
        quadra_buf_free(&bx);
        quadra_buf_free(&by);
      }
    }
    if (ok && k < max) hits[k++] = i + 1;
  }
  return k;
}

typedef struct {
  const char *alias, *rel;
  int a, b;
} ref;

static int parse_ref(cl *c, const qj *aliases, const char *s, ref *out) {
  const char *dash = strrchr(s, '-');
  if (!dash) return 0;
  const char *col = dash;
  while (col > s && col[-1] != ':') col--;
  if (col == s) return 0;
  const char *p;
  for (p = col; p < dash; p++)
    if (*p < '0' || *p > '9') return 0;
  for (p = dash + 1; *p; p++)
    if (*p < '0' || *p > '9') return 0;
  if (col == dash || !dash[1]) return 0;
  const char *path = quadra_strndup(c->a, s, (size_t)(col - 1 - s));
  if (!*path) return 0;
  out->a = atoi(col);
  out->b = atoi(dash + 1);
  out->alias = "";
  out->rel = path;
  const char *best = 0;
  for (int i = 0; i < qj_len(aliases); i++)
    if (quadra_starts(path, aliases->k[i]) && (!best || strlen(aliases->k[i]) > strlen(best))) best = aliases->k[i];
  if (best) {
    out->alias = best;
    out->rel = quadra_printf(c->a, "%s%s", qj_gs(aliases, best) ? qj_gs(aliases, best) : "", path + strlen(best));
  }
  return 1;
}

static const char *lock_path(cl *c, const char *map) {
  const char *dot = strrchr(map, '.'), *sl = strrchr(map, '/');
  if (dot && (!sl || dot > sl)) return quadra_printf(c->a, "%.*s.lock.json", (int)(dot - map), map);
  return quadra_printf(c->a, "%s.lock.json", map);
}

static qj *ship_link(repo *r, kwt *kw, onto *o, const char *from_tree, const char *to_tree, const qj *exempt) {
  cl *c = r->c;
  quadra_arena *a = c->a;
  qj *sh = r->shipping;
  const char *src = fill(c, S(sh, "source", "{root}/shipmap.yaml"), kw);
  size_t n;
  char *t = quadra_read_file(a, src, &n);
  if (!t) FAIL(c, "[Errno 2] No such file or directory: '%s'", src);
  quadra_err e = {0};
  qj *sm = quadra_yaml_parse(a, t, n, &e);
  if (!sm) FAIL(c, "%s", e.msg);
  if (!qj_is(sm, QJ_OBJ)) sm = qj_obj(a);
  const char *rk = S(sh, "refs_key", "refs"), *ak = S(sh, "aliases_key", "aliases");
  qj *aliases = qj_is(qj_get(sm, ak), QJ_OBJ) ? qj_get(sm, ak) : qj_obj(a);
  qj *res = qj_obj(a), *gapsl = qj_arr(a), *moves = qj_arr(a), *pruned = qj_arr(a), *exempted = qj_arr(a);
  long ranges = 0, kept = 0, shifted = 0, matched = 0;
  if (o && qj_len(o->subjects)) {
    qj *secs = qj_get(sh, "prune"), *sec;
    if (!qj_truthy(secs)) {
      secs = qj_arr(a);
      qj_push(secs, qj_str(a, rk));
    }
    QJ_EACH(i, sec, secs) {
      qj *d = qj_get(sm, qj_s(sec)), *nd2 = qj_obj(a);
      for (int k = 0; k < qj_len(d); k++) {
        if (!qj_get(o->subjects, key_iri(r, d->k[k]))) {
          if (!qj_has_str(pruned, d->k[k])) qj_push(pruned, qj_str(a, d->k[k]));
        } else qj_set(nd2, d->k[k], d->v[k]);
      }
      qj_set(sm, qj_s(sec), nd2);
    }
  }
  qj *ex = qj_is(qj_get(sh, "exempt"), QJ_OBJ) ? qj_get(sh, "exempt") : qj_obj(a);
  if (qj_len(exempt)) {
    const char *kp = S(sh, "key_prefix", "");
    qj *keys = qj_obj(a), *x;
    QJ_EACH(i, x, exempt) {
      const char *cc = compact(r, expand(r, qj_s(x)));
      if (*kp && quadra_starts(cc, kp)) cc += strlen(kp);
      qj_set(keys, cc, qj_str(a, S(ex, "reason", "added in the change set")));
    }
    qj *secs = qj_get(ex, "sections"), *sec;
    if (!qj_truthy(secs)) {
      secs = qj_arr(a);
      qj_push(secs, qj_str(a, "none"));
    }
    QJ_EACH(i, sec, secs) qj_set(sm, qj_s(sec), qj_merge(qj_merge(qj_obj(a), qj_get(sm, qj_s(sec))), keys));
    QJ_EACH(i, sec, qj_get(ex, "replace")) qj_set(sm, qj_s(sec), qj_merge(qj_obj(a), keys));
    for (int k = 0; k < keys->n; k++) qj_push(exempted, qj_str(a, keys->k[k]));
    qj_sort(exempted, qj_cmp_str);
  }
  qj *refs = qj_is(qj_get(sm, rk), QJ_OBJ) ? qj_get(sm, rk) : qj_obj(a);
  for (int k = 0; k < refs->n; k++) ranges += qj_len(refs->v[k]);
  if (!from_tree && qj_gs(sh, "tree")) from_tree = fill(c, qj_gs(sh, "tree"), kw);
  if (!to_tree) to_tree = from_tree;
  tree nt = to_tree ? tree_of(r, to_tree) : (tree){0, 0, 0};
  if (!from_tree || !strcmp(from_tree, to_tree)) kept = ranges;
  else {
    tree ot = tree_of(r, from_tree);
    qj *new_refs = qj_obj(a), *gaps = qj_obj(a);
    for (int k = 0; k < refs->n; k++) {
      const char *key = refs->k[k];
      qj *keep = qj_arr(a), *rv;
      QJ_EACH(i, rv, refs->v[k]) {
        const char *rs = qj_s(rv);
        ref pr;
        if (!rs || !parse_ref(c, aliases, rs, &pr)) {
          qj_push(keep, rv);
          continue;
        }
        lines ol, nl;
        int ho = tree_read(r, &ot, pr.rel, &ol), hn = tree_read(r, &nt, pr.rel, &nl);
        hunk h[1024];
        int nh = -1;
        if (ho && hn) {
          int same = ol.n == nl.n;
          for (int z = 0; same && z < ol.n; z++) same = leq(&ol.v[z], &nl.v[z]);
          if (!same) nh = ot.git && nt.git && !strcmp(ot.dir, nt.dir) ? git_hunks(r, &ot, pr.rel, nt.rev, h, 1024) : diff_hunks(c, &ol, &nl, h, 1024);
        }
        const char *rel_short = *pr.alias ? quadra_printf(a, "%s%s", pr.alias, pr.rel + strlen(qj_gs(aliases, pr.alias) ? qj_gs(aliases, pr.alias) : "")) : pr.rel;
        if (!ho || !hn) {
          if (!qj_get(gaps, key)) qj_set(gaps, key, qj_arr(a));
          qj *g = qj_obj(a);
          qj_set(g, "ref", rv);
          qj_set(g, "why", qj_str(a, !ho ? "not in the old source tree" : "file removed in the new source tree"));
          qj_push(qj_get(gaps, key), g);
          continue;
        }
        if (nh <= 0) {
          qj_push(keep, rv);
          kept++;
          continue;
        }
        int touched = 0;
        for (int z = 0; z < nh; z++) touched |= h[z].al ? (h[z].a <= pr.b && h[z].a + h[z].al - 1 >= pr.a) : (pr.a <= h[z].a && h[z].a <= pr.b);
        if (!touched) {
          int delta = 0;
          for (int z = 0; z < nh; z++)
            if ((h[z].al ? h[z].a + h[z].al - 1 : h[z].a) < pr.a) delta += h[z].bl - h[z].al;
          const char *nr = quadra_printf(a, "%s:%d-%d", rel_short, pr.a + delta, pr.b + delta);
          qj_push(keep, qj_str(a, nr));
          if (delta) {
            shifted++;
            qj *mv = qj_obj(a);
            qj_set(mv, "key", qj_str(a, key));
            qj_set(mv, "from", rv);
            qj_set(mv, "to", qj_str(a, nr));
            qj_set(mv, "how", qj_str(a, "git diff"));
            qj_push(moves, mv);
          } else kept++;
          continue;
        }
        lines blk = {ol.v + pr.a - 1, pr.b - pr.a + 1};
        if (pr.a < 1 || pr.b > ol.n) blk.n = 0;
        int hits[8];
        int nhits = find_block(c, &nl, &blk, 0, 0, hits, 8);
        if (!nhits) nhits = find_block(c, &nl, &blk, 0, 1, hits, 8);
        const char *bsha = sha_lines(c, &ol, pr.a - 1, pr.b);
        if (nhits == 1) {
          const char *nr = quadra_printf(a, "%s:%d-%d", rel_short, hits[0], hits[0] + blk.n - 1);
          qj_push(keep, qj_str(a, nr));
          matched++;
          qj *mv = qj_obj(a);
          qj_set(mv, "key", qj_str(a, key));
          qj_set(mv, "from", rv);
          qj_set(mv, "to", qj_str(a, nr));
          qj_set(mv, "how", qj_str(a, "stored text"));
          qj_set(mv, "sha256", qj_str(a, bsha));
          qj_push(moves, mv);
        } else {
          if (!qj_get(gaps, key)) qj_set(gaps, key, qj_arr(a));
          qj *g = qj_obj(a);
          qj_set(g, "ref", rv);
          qj_set(g, "sha256", qj_str(a, bsha));
          qj_set(g, "why", nhits ? qj_strf(a, "range edited; stored text found %d times", nhits) : qj_str(a, "range edited; stored text not found"));
          qj_push(qj_get(gaps, key), g);
        }
      }
      if (keep->n) qj_set(new_refs, key, keep);
    }
    qj_set(sm, rk, new_refs);
    refs = new_refs;
    for (int k = 0; k < gaps->n; k++) {
      qj *g;
      QJ_EACH(i, g, gaps->v[k]) {
        qj *o2 = qj_obj(a);
        qj_set(o2, "key", qj_str(a, gaps->k[k]));
        qj_merge(o2, g);
        qj_push(gapsl, o2);
      }
    }
  }
  const char *gk = S(sh, "gaps_key", "reanchor_gaps");
  qj_del(sm, gk);
  if (gapsl->n) {
    qj *gm = qj_obj(a), *g;
    QJ_EACH(i, g, gapsl) {
      if (!qj_get(gm, qj_gs(g, "key"))) qj_set(gm, qj_gs(g, "key"), qj_arr(a));
      qj_push(qj_get(gm, qj_gs(g, "key")), qj_get(g, "ref"));
    }
    qj_set(sm, gk, gm);
  }
  qj *lock = qj_obj(a);
  if (to_tree) {
    for (int k = 0; k < refs->n; k++) {
      qj *rv;
      QJ_EACH(i, rv, refs->v[k]) {
        ref pr;
        lines ls;
        if (qj_s(rv) && parse_ref(c, aliases, qj_s(rv), &pr) && tree_read(r, &nt, pr.rel, &ls) && pr.b <= ls.n)
          qj_set(lock, qj_s(rv), qj_str(a, sha_lines(c, &ls, pr.a - 1, pr.b)));
      }
    }
  }
  const char *out = kw->map;
  char *dir = quadra_strdup(a, out), *sl = strrchr(dir, '/');
  if (sl) {
    *sl = 0;
    quadra_mkdirs(dir);
  }
  quadra_buf yb = {0};
  quadra_yaml_emit(&yb, sm, 0);
  quadra_write_file(out, yb.p ? yb.p : "", yb.n);
  quadra_buf_free(&yb);
  qj *lk = qj_obj(a);
  qj_set(lk, "tree", qj_str(a, to_tree ? to_tree : ""));
  qj_set(lk, "ranges", lock);
  const char *lt = quadra_printf(a, "%s\n", qj_text(a, lk));
  quadra_write_file(lock_path(c, out), lt, strlen(lt));
  qj_set(res, "ranges", qj_int(a, ranges));
  qj_set(res, "kept", qj_int(a, kept));
  qj_set(res, "shifted", qj_int(a, shifted));
  qj_set(res, "matched", qj_int(a, matched));
  qj_set(res, "gaps", gapsl);
  qj_set(res, "moves", moves);
  qj_set(res, "pruned", pruned);
  qj_set(res, "exempted", exempted);
  qj_set(res, "tree", qj_str(a, to_tree ? to_tree : ""));
  return res;
}

static double secs_since(struct timeval *t0) {
  struct timeval t;
  gettimeofday(&t, 0);
  return (double)(t.tv_sec - t0->tv_sec) + (double)(t.tv_usec - t0->tv_usec) / 1e6;
}

static qj *link_(repo *r, const char *work, const char *code, const char *ttl, const qj *renames, const char *from_tree, const char *to_tree, const qj *exempt) {
  cl *c = r->c;
  quadra_arena *a = c->a;
  struct timeval t0;
  gettimeofday(&t0, 0);
  kwt kw = make_kw(r, work, code, ttl);
  onto o = load_onto(r, kw.ttl);
  qj *pairs = qj_obj(a);
  for (int i = 0; i < qj_len(o.replaced); i++) {
    qj *ts = qj_arr(a), *x;
    QJ_EACH(k, x, o.replaced->v[i]) if (!qj_has_str(ts, qj_s(x))) qj_push(ts, x);
    qj_sort(ts, qj_cmp_str);
    qj_set(pairs, o.replaced->k[i], ts);
  }
  for (int i = 0; i < qj_len(renames); i++) {
    qj *tv = renames->v[i], *ts = qj_arr(a), *x;
    if (tv->t == QJ_STR) qj_push(ts, qj_str(a, expand(r, tv->str.s)));
    else QJ_EACH(k, x, tv) if (!qj_has_str(ts, expand(r, qj_s(x)))) qj_push(ts, qj_str(a, expand(r, qj_s(x))));
    qj_sort(ts, qj_cmp_str);
    qj_set(pairs, expand(r, renames->k[i]), ts);
  }
  qj *into = qj_obj(a);
  for (int i = 0; i < pairs->n; i++) {
    qj *x;
    QJ_EACH(k, x, pairs->v[i]) {
      if (!qj_get(into, qj_s(x))) qj_set(into, qj_s(x), qj_arr(a));
      qj_push(qj_get(into, qj_s(x)), qj_str(a, pairs->k[i]));
    }
  }
  qj *rmap = qj_obj(a);
  for (int i = 0; i < pairs->n; i++)
    if (qj_len(pairs->v[i]) == 1 && qj_len(qj_get(into, qj_s(pairs->v[i]->v[0]))) == 1) qj_set(rmap, pairs->k[i], pairs->v[i]->v[0]);
  qj *applied = qj_arr(a), *f;
  if (rmap->n) QJ_EACH(fi, f, files(r, kw.code)) {
      const char *path = quadra_printf(a, "%s/%s", kw.code, qj_s(f));
      size_t n;
      char *src = quadra_read_file(a, path, &n);
      quadra_buf outb = {0};
      size_t i = 0;
      int ln = 0;
      while (i < n) {
        size_t j = i;
        while (j < n && src[j] != '\n') j++;
        size_t lend = j < n ? j + 1 : j;
        ln++;
        char *l = quadra_strndup(a, src + i, lend - i);
        tagm t[16];
        int nt = line_tags(r, l, strlen(l), t, 16);
        for (int k = nt - 1; k >= 0; k--) {
          qj *ntoks = qj_arr(a), *tk;
          int diff = 0;
          QJ_EACH(z, tk, t[k].curies) {
            const char *ex = expand(r, qj_s(tk));
            const char *nv = qj_gs(rmap, ex) ? compact(r, qj_gs(rmap, ex)) : qj_s(tk);
            if (strcmp(nv, qj_s(tk))) {
              diff = 1;
              qj *ap = qj_obj(a);
              qj_set(ap, "file", f);
              qj_set(ap, "line", qj_int(a, ln));
              qj_set(ap, "old", tk);
              qj_set(ap, "new", qj_str(a, nv));
              qj_push(applied, ap);
            }
            qj_push(ntoks, qj_str(a, nv));
          }
          if (!diff) continue;
          quadra_buf nb = {0};
          QJ_EACH(z, tk, ntoks) quadra_buf_printf(&nb, "%s%s", z ? " " : "", qj_s(tk));
          const char *seg = quadra_strndup(a, l + t[k].s, (size_t)(t[k].e - t[k].s));
          size_t sl = strlen(seg), keep = sl;
          while (keep && (seg[keep - 1] == ' ' || seg[keep - 1] == '\t' || seg[keep - 1] == '\n' || seg[keep - 1] == '\r')) keep--;
          l = quadra_printf(a, "%.*s%s%s%s", (int)t[k].s, l, nb.p, seg + keep, l + t[k].e);
          quadra_buf_free(&nb);
        }
        quadra_buf_put(&outb, l);
        i = lend;
      }
      if (outb.n != n || memcmp(outb.p, src, n)) quadra_write_file(path, outb.p, outb.n);
      quadra_buf_free(&outb);
    }
  qj *res = qj_obj(a);
  qj_set(res, "repo", qj_str(a, r->name));
  qj_set(res, "renames", applied);
  qj *rm = qj_obj(a), *um = qj_obj(a);
  for (int i = 0; i < rmap->n; i++) qj_set(rm, compact(r, rmap->k[i]), qj_str(a, compact(r, qj_s(rmap->v[i]))));
  for (int i = 0; i < pairs->n; i++)
    if (!qj_get(rmap, pairs->k[i])) {
      qj *l = qj_arr(a), *x;
      QJ_EACH(k, x, pairs->v[i]) qj_push(l, qj_str(a, compact(r, qj_s(x))));
      qj_set(um, compact(r, pairs->k[i]), l);
    }
  qj_set(res, "rename_map", rm);
  qj_set(res, "unmapped", um);
  qj *sh = r->shipping ? ship_link(r, &kw, &o, from_tree, to_tree, exempt) : 0;
  qj_set(res, "shipping", sh ? sh : qj_null(a));
  qj *built = qj_arr(a), *cmd;
  QJ_EACH(i, cmd, r->build) {
    const char *argv[64];
    int k = 0;
    qj *x;
    QJ_EACH(j, x, cmd) if (k < 63) argv[k++] = fill(c, qj_s(x), &kw);
    argv[k] = 0;
    char *out = 0, *er = 0;
    const char *nm = strrchr(k > 1 ? argv[1] : argv[0], '/');
    nm = nm ? nm + 1 : (k > 1 ? argv[1] : argv[0]);
    if (quadra_run(a, argv, r->root, 0, &out, 0, &er)) {
      const char *tail = quadra_trim(a, er && *er ? er : out ? out : "");
      const char *ll = strrchr(tail, '\n');
      FAIL(c, "%s: %.300s", nm, ll ? ll + 1 : *tail ? tail : "failed");
    }
    qj_push(built, qj_str(a, nm));
  }
  qj *sp = spans(r, kw.code);
  if (!qj_len(r->build)) {
    const char *ttl2 = facts_ttl(r, sp);
    quadra_write_file(quadra_printf(a, "%s/links.ttl", kw.work), ttl2, strlen(ttl2));
  }
  int nfiles = qj_len(files(r, kw.code));
  qj *terms = qj_arr(a), *s;
  QJ_EACH(i, s, sp) if (!qj_has_str(terms, qj_gs(s, "term"))) qj_push(terms, qj_get(s, "term"));
  qj_set(res, "built", built);
  qj_set(res, "files", qj_int(a, nfiles));
  qj_set(res, "tags", qj_int(a, qj_len(sp)));
  qj_set(res, "terms", qj_int(a, terms->n));
  qj_set(res, "spans", sp);
  quadra_buf b = {0};
  int na = qj_len(applied);
  if (na) quadra_buf_printf(&b, "%d tag%s renamed", na, na != 1 ? "s" : "");
  else quadra_buf_put(&b, "no renames");
  if (um->n) quadra_buf_printf(&b, " · %d split or merged terms left for the generator", um->n);
  if (sh) {
    quadra_buf_printf(&b, " · %lld shipping ranges: %lld kept, %lld shifted, %lld matched by stored text, %d gaps", qj_gi(sh, "ranges", 0), qj_gi(sh, "kept", 0),
                      qj_gi(sh, "shifted", 0), qj_gi(sh, "matched", 0), qj_len(qj_get(sh, "gaps")));
    if (qj_len(qj_get(sh, "pruned"))) quadra_buf_printf(&b, " · %d removed with their terms", qj_len(qj_get(sh, "pruned")));
  }
  quadra_buf_printf(&b, " · gutter map: %d spans in %d files", qj_len(sp), nfiles);
  qj_set(res, "summary", qj_str(a, quadra_buf_take(&b, a)));
  qj_set(res, "secs", qj_num(a, (double)(long long)(secs_since(&t0) * 100 + 0.5) / 100));
  qj *copy = qj_copy(a, res);
  qj_del(copy, "spans");
  const char *lj = quadra_printf(a, "%s\n", qj_text(a, copy));
  quadra_write_file(quadra_printf(a, "%s/link.json", kw.work), lj, strlen(lj));
  return res;
}

static qj *failure(repo *r, const char *kind, const char *by, const char *file, int line, const char *text) {
  quadra_arena *a = r->c->a;
  qj *f = qj_obj(a);
  qj_set(f, "rule", qj_get(r->rules, kind));
  qj_set(f, "by", qj_str(a, by));
  qj_set(f, "file", qj_str(a, file));
  qj_set(f, "line", qj_int(a, line));
  qj_set(f, "text", qj_str(a, text));
  return f;
}

static void hint(repo *r, qj *f, const char *kind) {
  if (qj_gs(r->hints, kind)) qj_set(f, "hint", qj_get(r->hints, kind));
}

static void stale(repo *r, kwt *kw, const char *tree_spec, qj *out) {
  cl *c = r->c;
  quadra_arena *a = c->a;
  if (!kw->map || !quadra_is_file(kw->map)) return;
  size_t n;
  char *t = quadra_read_file(a, kw->map, &n);
  quadra_err e = {0};
  qj *sm = quadra_yaml_parse(a, t, n, &e);
  if (!sm) FAIL(c, "%s", e.msg);
  qj *sh = r->shipping;
  qj *aliases = qj_is(qj_get(sm, S(sh, "aliases_key", "aliases")), QJ_OBJ) ? qj_get(sm, S(sh, "aliases_key", "aliases")) : qj_obj(a);
  const char *lp = lock_path(c, kw->map);
  qj *lock = qj_obj(a);
  if (quadra_is_file(lp)) {
    size_t ln;
    char *lt = quadra_read_file(a, lp, &ln);
    qj *x = qj_parse(a, lt, ln, &e);
    if (x) lock = x;
  }
  const char *tr = tree_spec ? tree_spec : qj_truthy(qj_get(lock, "tree")) ? qj_gs(lock, "tree") : qj_gs(sh, "tree") ? fill(c, qj_gs(sh, "tree"), kw) : 0;
  tree tt = tr ? tree_of(r, tr) : (tree){0, 0, 0};
  const char *mname = strrchr(kw->map, '/') ? strrchr(kw->map, '/') + 1 : kw->map;
  qj *refs = qj_get(sm, S(sh, "refs_key", "refs"));
  for (int k = 0; k < qj_len(refs); k++) {
    qj *rv;
    QJ_EACH(i, rv, refs->v[k]) {
      ref pr;
      if (!qj_s(rv) || !parse_ref(c, aliases, qj_s(rv), &pr) || !tr) continue;
      lines ls;
      int have = tree_read(r, &tt, pr.rel, &ls);
      const char *why = 0;
      if (!have) why = "file is not in the source tree";
      else if (pr.b > ls.n || pr.a > pr.b) why = "range runs past the end of the file";
      else {
        const char *want = qj_gs(qj_get(lock, "ranges"), qj_s(rv));
        if (want && strcmp(want, sha_lines(c, &ls, pr.a - 1, pr.b))) why = "source text changed since link";
      }
      if (why) {
        qj *f = failure(r, "stale", "map", mname, 0, quadra_printf(a, "%s: %s: %s", refs->k[k], qj_s(rv), why));
        qj_set(f, "key", qj_str(a, refs->k[k]));
        qj_set(f, "ref", rv);
        qj_push(out, f);
      }
    }
  }
  qj *gaps = qj_get(sm, S(sh, "gaps_key", "reanchor_gaps"));
  for (int k = 0; k < qj_len(gaps); k++) {
    qj *rv;
    QJ_EACH(i, rv, gaps->v[k]) {
      qj *f = failure(r, "gap", "map", mname, 0, quadra_printf(a, "%s: %s: range edited in the new source; stored text not found", gaps->k[k], qj_s(rv)));
      qj_set(f, "key", qj_str(a, gaps->k[k]));
      qj_set(f, "ref", rv);
      qj_push(out, f);
    }
  }
}

static qj *lint_(repo *r, const char *work, const char *code, const char *base, const char *ttl, const char *tree_spec, int extra) {
  cl *c = r->c;
  quadra_arena *a = c->a;
  struct timeval t0;
  gettimeofday(&t0, 0);
  kwt kw = make_kw(r, work, code, ttl);
  onto o = load_onto(r, kw.ttl);
  qj *cls_all = 0;
  if (qj_truthy(r->lines)) {
    const char *lf = fill(c, S(r->lines, "file", ""), &kw);
    if (quadra_is_file(lf)) {
      size_t n;
      char *t = quadra_read_file(a, lf, &n);
      quadra_err e;
      qj *d = qj_parse(a, t, n, &e);
      const char *key = S(r->lines, "key", "");
      char *kd = quadra_strdup(a, key), *save = 0;
      for (char *k = strtok_r(kd, ".", &save); k && d; k = strtok_r(0, ".", &save)) d = qj_get(d, k) ? qj_get(d, k) : qj_obj(a);
      cls_all = qj_obj(a);
      for (int i = 0; i < qj_len(d); i++) {
        const char *rel = d->k[i], *bn = strrchr(rel, '/');
        qj *m = qj_obj(a), *row;
        QJ_EACH(k, row, d->v[i]) qj_set(m, quadra_printf(a, "%lld", qj_gi(row, "line", 0)), row);
        qj_set(cls_all, bn ? bn + 1 : rel, m);
      }
    }
  }
  qj *out = qj_arr(a), *f;
  long nchanged = 0;
  if (strcmp(kw.code, "none")) QJ_EACH(fi, f, files(r, kw.code)) {
      int ok;
      lines ls = read_lines(c, quadra_printf(a, "%s/%s", kw.code, qj_s(f)), &ok);
      char *mark = quadra_zalloc(a, (size_t)ls.n + 1);
      const char *bp = base ? quadra_printf(a, "%s/%s", base, qj_s(f)) : 0;
      if (bp && quadra_is_file(bp)) {
        lines bl = read_lines(c, bp, &ok);
        changed(c, &bl, &ls, mark);
      } else memset(mark, 1, (size_t)ls.n);
      for (int i = 0; i < ls.n; i++) nchanged += mark[i];
      lines stripped = strip_comments(c, &ls);
      qj *cls = cls_all ? (qj_get(cls_all, qj_s(f)) ? qj_get(cls_all, qj_s(f)) : qj_obj(a)) : 0;
      for (int n = 1; n <= ls.n; n++)
        if (mark[n - 1] && needs_tag(r, &ls, n, &stripped, cls)) {
          qj *x = failure(r, "untagged", "code", qj_s(f), n, quadra_printf(a, "%s:%d: code line has no @fact tag: %s", qj_s(f), n, quadra_trim(a, L(c, &ls, n - 1))));
          hint(r, x, "untagged");
          qj_push(out, x);
        }
      for (int n = 1; n <= ls.n; n++) {
        tagm t[16];
        int nt = line_tags(r, ls.v[n - 1].s, ls.v[n - 1].n, t, 16);
        for (int k = 0; k < nt; k++) {
          qj *cu;
          QJ_EACH(j, cu, t[k].curies) {
            const char *iri = expand(r, qj_s(cu));
            qj *x = 0;
            const char *kind = 0;
            if (qj_get(o.replaced, iri)) {
              quadra_buf b = {0};
              qj *y;
              QJ_EACH(z, y, qj_get(o.replaced, iri)) quadra_buf_printf(&b, "%s%s", z ? ", " : "", compact(r, qj_s(y)));
              kind = "renamed";
              x = failure(r, kind, "code", qj_s(f), n, quadra_printf(a, "%s:%d: @fact tag %s was replaced by %s", qj_s(f), n, qj_s(cu), b.p));
              quadra_buf_free(&b);
            } else if (qj_get(o.dep, iri)) {
              kind = "deprecated";
              x = failure(r, kind, "code", qj_s(f), n, quadra_printf(a, "%s:%d: @fact tag %s is deprecated in the new version", qj_s(f), n, qj_s(cu)));
            } else if (!qj_get(o.subjects, iri)) {
              kind = "dangling";
              x = failure(r, kind, "code", qj_s(f), n, quadra_printf(a, "%s:%d: @fact tag %s is not a term in the new version", qj_s(f), n, qj_s(cu)));
            }
            if (x) {
              qj_set(x, "tag", cu);
              hint(r, x, kind);
              qj_push(out, x);
            }
          }
        }
      }
    }
  if (r->shipping) stale(r, &kw, tree_spec, out);
  qj *ran = qj_arr(a), *xe;
  if (extra) QJ_EACH(i, xe, r->extra) {
      const char *argv[64];
      int k = 0;
      qj *y;
      QJ_EACH(j, y, qj_get(xe, "cmd")) if (k < 63) argv[k++] = fill(c, qj_s(y), &kw);
      argv[k] = 0;
      if (!k) continue;
      const char *nm = strrchr(k > 1 ? argv[1] : argv[0], '/');
      nm = nm ? nm + 1 : (k > 1 ? argv[1] : argv[0]);
      qj_push(ran, qj_str(a, nm));
      char *so = 0, *er = 0;
      quadra_run(a, argv, r->root, 0, &so, 0, &er);
      const char *tl = so ? quadra_trim(a, so) : "";
      const char *last = strrchr(tl, '\n');
      quadra_err e;
      qj *rows = *tl ? qj_parse(a, last ? last + 1 : tl, strlen(last ? last + 1 : tl), &e) : 0;
      if (!qj_is(rows, QJ_ARR)) {
        const char *src = quadra_trim(a, er && *er ? er : tl);
        const char *ll = strrchr(src, '\n');
        qj *fl = qj_obj(a);
        qj_set(fl, "rule", qj_str(a, "lint-failed"));
        qj_set(fl, "by", qj_str(a, "spec"));
        qj_set(fl, "file", qj_str(a, nm));
        qj_set(fl, "line", qj_int(a, 0));
        qj_set(fl, "text", qj_strf(a, "%s: %.300s", nm, *src ? (ll ? ll + 1 : src) : "did not run"));
        qj_push(out, fl);
        continue;
      }
      qj *row;
      QJ_EACH(j, row, rows) {
        const char *rule = S(row, "rule", "");
        int drop = 0, isc = 0;
        qj *d;
        QJ_EACH(z, d, qj_get(xe, "drop")) if (quadra_fnmatch(qj_s(d), rule)) drop = 1;
        if (drop) continue;
        QJ_EACH(z, d, qj_get(xe, "code_rules")) if (quadra_fnmatch(qj_s(d), rule)) isc = 1;
        qj *fl = qj_obj(a);
        qj_set(fl, "rule", qj_str(a, rule));
        qj_set(fl, "by", qj_str(a, isc ? "code" : "spec"));
        qj_set(fl, "file", qj_str(a, S(row, "file", nm)));
        qj_set(fl, "line", qj_int(a, qj_gi(row, "line", 0)));
        qj_set(fl, "text", qj_str(a, qj_gs(row, "text") ? qj_gs(row, "text") : qj_gs(row, "msg") ? qj_gs(row, "msg") : rule));
        qj_push(out, fl);
      }
    }
  qj *counts = qj_obj(a), *by = qj_obj(a);
  QJ_EACH(i, f, out) qj_set(counts, qj_gs(f, "rule"), qj_int(a, qj_gi(counts, qj_gs(f, "rule"), 0) + 1));
  static const char *bys[] = {"code", "map", "spec", 0};
  quadra_buf sb = {0};
  for (int i = 0; bys[i]; i++) {
    long n = 0;
    QJ_EACH(k, f, out) if (!strcmp(qj_gs(f, "by"), bys[i])) n++;
    qj_set(by, bys[i], qj_int(a, n));
    if (n) quadra_buf_printf(&sb, "%s%ld %s", sb.n ? ", " : "", n, bys[i]);
  }
  qj *res = qj_obj(a);
  qj_set(res, "repo", qj_str(a, r->name));
  qj_set(res, "failures", out);
  qj_set(res, "counts", counts);
  qj_set(res, "by", by);
  qj_set(res, "changed", qj_int(a, nchanged));
  qj_set(res, "extra", ran);
  qj_set(res, "secs", qj_num(a, (double)(long long)(secs_since(&t0) * 100 + 0.5) / 100));
  int nf = qj_len(out);
  const char *summ = nf ? quadra_printf(a, "%d failure%s (%s)", nf, nf != 1 ? "s" : "", sb.p) : "0 failures";
  quadra_buf_free(&sb);
  qj_set(res, "summary", qj_strf(a, "%s · %ld changed lines checked", summ, nchanged));
  return res;
}

qj *quadra_code_tool(quadra_arena *a, const char *config, int lint, const qj *args) {
  cl c;
  memset(&c, 0, sizeof c);
  c.a = a;
  if (setjmp(c.jb)) {
    qj *o = qj_obj(a);
    qj_set(o, "error", qj_str(a, c.err));
    return o;
  }
  repo r;
  load_repo(&c, &r, config, qj_gs(args, "repo") ? qj_gs(args, "repo") : "", qj_gs(args, "root"), 0);
  if (lint) return lint_(&r, qj_gs(args, "work"), qj_gs(args, "code"), qj_gs(args, "base"), qj_gs(args, "ttl"), qj_gs(args, "tree"), 1);
  qj *out = link_(&r, qj_gs(args, "work"), qj_gs(args, "code"), qj_gs(args, "ttl"), qj_get(args, "renames"), qj_gs(args, "from_tree"), qj_gs(args, "to_tree"),
                  qj_get(args, "exempt"));
  qj_del(out, "spans");
  return out;
}

int quadra_code_main(const char *config, int argc, char **argv) {
  quadra_arena a = {0};
  const char *tool = argc ? argv[0] : "";
  if (strcmp(tool, "lint") && strcmp(tool, "link")) {
    fputs("usage: quadra code lint|link --repo R --work DIR [--code DIR] [--ttl FILE] [--root DIR] [--base DIR] [--tree T] [--no-extra] [--renames JSON] "
          "[--from-tree T] [--to-tree T] [--exempt TERM]...\n",
          stderr);
    return 2;
  }
  qj *args = qj_obj(&a), *exempt = qj_arr(&a);
  int extra = 1;
  for (int i = 1; i < argc; i++) {
    const char *k = argv[i];
    if (!strcmp(k, "--no-extra")) {
      extra = 0;
      continue;
    }
    if (i + 1 >= argc || strncmp(k, "--", 2)) continue;
    const char *v = argv[++i];
    if (!strcmp(k, "--exempt")) qj_push(exempt, qj_str(&a, v));
    else qj_set(args, quadra_replace(&a, k + 2, "-", "_"), qj_str(&a, v));
  }
  if (!qj_gs(args, "repo") || !qj_gs(args, "work")) {
    fputs("--repo and --work are required\n", stderr);
    return 2;
  }
  cl c;
  memset(&c, 0, sizeof c);
  c.a = &a;
  if (setjmp(c.jb)) {
    qj *o = qj_obj(&a);
    qj_set(o, "error", qj_str(&a, c.err));
    puts(qj_text(&a, o));
    quadra_arena_reset(&a);
    return 1;
  }
  repo r;
  load_repo(&c, &r, config, qj_gs(args, "repo"), qj_gs(args, "root"), qj_gs(args, "python"));
  int rc = 0;
  qj *res;
  if (!strcmp(tool, "lint")) {
    res = lint_(&r, qj_gs(args, "work"), qj_gs(args, "code"), qj_gs(args, "base"), qj_gs(args, "ttl"), qj_gs(args, "tree"), extra);
    rc = qj_len(qj_get(res, "failures")) ? 3 : 0;
  } else {
    qj *ren = 0;
    if (qj_gs(args, "renames")) {
      size_t n;
      char *t = quadra_read_file(&a, qj_gs(args, "renames"), &n);
      quadra_err e;
      ren = t ? qj_parse(&a, t, n, &e) : 0;
    }
    res = link_(&r, qj_gs(args, "work"), qj_gs(args, "code"), qj_gs(args, "ttl"), ren, qj_gs(args, "from_tree"), qj_gs(args, "to_tree"), exempt);
  }
  puts(qj_text(&a, res));
  quadra_arena_reset(&a);
  return rc;
}
