#include "vectors.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http.h"
#include "yaml.h"

#define CFG (x->app->cfg)

typedef struct vc_ent {
  char *key, *vec;
  struct vc_ent *next;
} vc_ent;

struct quadra_vectors {
  pthread_mutex_t mu, sync_mu;
  pthread_t th;
  int running;
  const char *url, *model, *doc_prefix, *query_prefix;
  int on, autoidx, dim, batch, queue, ef;
  long long max_scan;
  double timeout;
  long long terms, embedded;
  char *error;
  vc_ent *cache;
  int ncache;
  long long seen_head;
};

static quadra_vectors *V(quadra_ctx *x) { return x->app->vectors; }
int quadra_vectors_on(quadra_app *app) { return app->vectors && app->vectors->on; }
const char *quadra_vectors_model(quadra_app *app) { return app->vectors ? app->vectors->model : ""; }
int quadra_vectors_dim(quadra_app *app) { return app->vectors ? app->vectors->dim : 0; }

static const char *lit(quadra_ctx *x, const char *s) {
  quadra_buf b = {0};
  quadra_buf_sqlstr(&b, s);
  return quadra_buf_take(&b, A_);
}

static const char *index_name(quadra_ctx *x, const char *model) {
  char h[65];
  quadra_sha256_hex(model, strlen(model), h);
  h[12] = 0;
  return quadra_printf(A_, "node_vec_hnsw_%s", h);
}

static void ensure_index(quadra_ctx *x, const char *model) {
  X0(x, quadra_printf(A_, "create index if not exists %s on node_vec using hnsw (vec public.vector_cosine_ops) where model = %s", index_name(x, model), lit(x, model)));
  X(x, "insert into vec_model (model, dim, idx) values ($1, $2, $3) on conflict (model) do nothing", model, quadra_i(x, V(x)->dim), index_name(x, model));
}

static int http_embed(void *self, int task, const char *const *texts, int n, float *out, quadra_err *e) {
  quadra_vectors *v = self;
  quadra_arena a = {0};
  int rc = 0;
  for (int i = 0; i < n && !rc; i += v->batch) {
    qj *body = qj_obj(&a), *inp = qj_arr(&a);
    qj_set(body, "model", qj_str(&a, v->model));
    for (int k = i; k < n && k < i + v->batch; k++) qj_push(inp, qj_strf(&a, "%s%s", task == QUADRA_EMBED_QUERY ? v->query_prefix : v->doc_prefix, texts[k]));
    qj_set(body, "input", inp);
    qj *r = quadra_http_json(&a, "POST", quadra_printf(&a, "%s/embeddings", v->url), 0, body, (int)(v->timeout * 1000), e);
    if (!r) {
      rc = -1;
      break;
    }
    qj *d;
    QJ_EACH(k, d, qj_get(r, "data")) {
      long long idx = qj_gi(d, "index", k);
      qj *emb = qj_get(d, "embedding");
      if (qj_len(emb) != v->dim) {
        rc = quadra_fail(e, 400, "%s returned %d dimensions; the config says %d", v->model, qj_len(emb), v->dim);
        break;
      }
      if (i + idx >= n || idx < 0) continue;
      for (int j = 0; j < v->dim; j++) out[(size_t)(i + idx) * (size_t)v->dim + (size_t)j] = (float)qj_d(emb->v[j]);
    }
  }
  quadra_arena_reset(&a);
  return rc;
}

int quadra_embed(quadra_embedder *em, int task, const char *const *texts, int n, float *out, quadra_err *e) {
  if (!em || !em->embed) return quadra_fail(e, 503, "no embedder");
  return em->embed(em->self, task, texts, n, out, e);
}

void quadra_embedder_free(quadra_embedder *em) {
  if (!em) return;
  if (em->free) em->free(em->self);
  free(em);
}

static const char *vec_lit(quadra_ctx *x, const float *v, int dim) {
  quadra_buf b = {0};
  char t[40];
  quadra_buf_putc(&b, '[');
  for (int i = 0; i < dim; i++) {
    if (i) quadra_buf_putc(&b, ',');
    quadra_buf_put(&b, qj_num_text(t, (double)v[i]));
  }
  quadra_buf_putc(&b, ']');
  return quadra_buf_take(&b, A_);
}

static int embed_texts(quadra_ctx *x, int task, const char *const *texts, int n, float *out, quadra_err *e) {
  quadra_vectors *v = V(x);
  if (x->app->embedder) return quadra_embed(x->app->embedder, task, texts, n, out, e);
  if (!*v->url) return quadra_fail(e, 400, "embeddings have no url in the config, so text queries cannot be embedded; compare nodes instead");
  return http_embed(v, task, texts, n, out, e);
}

static void *loop(void *arg);

void quadra_vectors_start(quadra_ctx *x) {
  quadra_app *app = x->app;
  quadra_vectors *v = calloc(1, sizeof *v);
  if (!v) abort();
  pthread_mutex_init(&v->mu, 0);
  pthread_mutex_init(&v->sync_mu, 0);
  app->vectors = v;
  qj *e = qj_get(CFG->raw, "embeddings");
  if (!qj_is(e, QJ_OBJ)) e = 0;
  quadra_arena *a = &app->perm;
  char *url = quadra_strdup(a, qj_gs(e, "url") ? qj_gs(e, "url") : "");
  size_t ul = strlen(url);
  while (ul && url[ul - 1] == '/') url[--ul] = 0;
  v->url = url;
  const char *mp = qj_gs(e, "model_path");
  v->on = *url || (qj_truthy(qj_get(e, "dim")) && qj_truthy(qj_get(e, "model"))) || (mp && *mp);
  v->autoidx = (*url || (mp && *mp)) && !(qj_get(e, "index") && qj_get(e, "index")->t == QJ_BOOL && !qj_get(e, "index")->b);
  v->model = quadra_strdup(a, qj_gs(e, "model") ? qj_gs(e, "model") : "nomic-embed-text");
  v->dim = (int)qj_gi(e, "dim", 768);
  v->doc_prefix = quadra_strdup(a, qj_get(e, "document_prefix") ? qj_gs(e, "document_prefix") : "search_document: ");
  v->query_prefix = quadra_strdup(a, qj_get(e, "query_prefix") ? qj_gs(e, "query_prefix") : "search_query: ");
  v->batch = (int)qj_gi(e, "batch", 64);
  v->queue = (int)qj_gi(e, "queue_batch", 512);
  v->timeout = qj_get(e, "timeout_s") ? qj_d(qj_get(e, "timeout_s")) : 60;
  v->max_scan = qj_gi(e, "max_scan_tuples", 0);
  v->ef = (int)qj_gi(e, "ef_search", 40);
  if (mp && *mp) {
    quadra_embed_opts eo = {0};
    eo.model_path = quadra_env_expand(A_, mp);
    eo.model = v->model;
    eo.dim = v->dim;
    eo.doc_prefix = v->doc_prefix;
    eo.query_prefix = v->query_prefix;
    eo.threads = (int)qj_gi(e, "threads", 0);
    quadra_err er = {0};
    app->embedder = quadra_embed_local(&eo, &er);
    if (!app->embedder) quadra_raise(x, 500, "embeddings: %s", er.msg);
  }
  if (!v->on) return;
  app->fns = QUADRA_FN_SIMILAR "=quadra_similar";
  const char *m = quadra_printf(A_, "coalesce(nullif({model}, ''), %s)", lit(x, v->model));
  const char *q = quadra_printf(A_, "quadra_vec(row({kind}, {arg}, '', '')::rt, %s)", m);
  app->knn_sql = quadra_printf(&app->perm, "select v.term as s from node_vec v where v.model = %s and {vis(v.term)} "
                                           "order by case when {exact} then (v.vec operator(public.<=>) %s) + 0 else v.vec operator(public.<=>) %s end limit {k}", m, q, q);
  X0(x, "create extension if not exists vector with schema public");
  X0(x, "create table if not exists vec_state (id integer primary key, model text not null, dim integer not null)");
  qj *cur = Q10(x, "select model, dim from vec_state where id = 1");
  if (cur && qj_gi(cur, "dim", 0) != v->dim)
    X0(x, "drop table if exists node_vec; drop table if exists vec_model; drop table if exists term_vec; drop table if exists text_vec");
  X0(x, quadra_printf(A_, "create table if not exists node_vec (term bigint not null, model text not null, h text not null, src smallint not null default 0, "
                          "vec public.vector(%d) not null, primary key (term, model)); create table if not exists vec_model (model text primary key, dim integer not null, idx text not null)",
                      v->dim));
  if (Q10(x, "select 1 as x from information_schema.tables where table_schema = current_schema() and table_name = 'term_vec'")) {
    const char *old = qj_gs(cur, "model") ? qj_gs(cur, "model") : v->model;
    X(x, "insert into node_vec (term, model, h, src, vec) select term, $1, encode(h, 'hex'), 0, vec from term_vec on conflict do nothing", old);
    X0(x, "drop table term_vec");
  }
  X0(x, "drop table if exists text_vec");
  X(x, "insert into vec_state (id, model, dim) values (1, $1, $2) on conflict (id) do update set model = excluded.model, dim = excluded.dim", v->model, quadra_i(x, v->dim));
  ensure_index(x, v->model);
  X0(x, "drop function if exists quadra_vec(rt)");
  X0(x, quadra_printf(A_,
                      "create or replace function quadra_qvec(m text, body text) returns public.vector language sql stable parallel safe as $$ "
                      "select nullif(current_setting('quadra.q_' || left(encode(sha256(convert_to(m || E'\\n' || body, 'UTF8')), 'hex'), 40), true), '')::public.vector $$; "
                      "create or replace function quadra_vec(r rt, m text) returns public.vector language sql stable as $$ "
                      "select case when r.k in (1, 2) then (select v.vec from term t join node_vec v on v.term = t.id and v.model = m where t.h = sp_hash(r.k, r.v, r.dt, r.lang)) "
                      "when r.k = 3 then quadra_qvec(m, r.v) end $$; "
                      "create or replace function quadra_model(o rt) returns text language sql immutable as $$ "
                      "select case when o.v like 'model=_%%' then substr(o.v, 7) else %s end $$; "
                      "create or replace function quadra_similar(a rt, b rt, o rt) returns rt language sql stable as $$ "
                      "select case when z.x is null or z.y is null then null::rt "
                      "else row(3, (1 - (z.x operator(public.<=>) z.y))::float8::text, 'http://www.w3.org/2001/XMLSchema#double', '')::rt end "
                      "from (select quadra_vec(a, quadra_model(o)) as x, quadra_vec(b, quadra_model(o)) as y) z $$; "
                      "create or replace function quadra_similar(a rt, b rt) returns rt language sql stable as $$ select quadra_similar(a, b, null::rt) $$",
                      lit(x, v->model)));
  if (app->reader_role) X0(x, quadra_printf(A_, "grant select on node_vec, vec_model, vec_state to %s", app->reader_role));
  if (v->autoidx) {
    v->running = 1;
    pthread_create(&v->th, 0, loop, app);
  }
}

void quadra_vectors_stop(quadra_app *app) {
  quadra_vectors *v = app->vectors;
  if (!v || !v->running) return;
  pthread_mutex_lock(&app->mu);
  v->running = 0;
  pthread_cond_broadcast(&app->cv);
  pthread_mutex_unlock(&app->mu);
  pthread_join(v->th, 0);
}

#define BODY "ix.label || case when ix.definition <> '' then E'\\n' || ix.definition else '' end"

static void set_error(quadra_vectors *v, const char *m) {
  pthread_mutex_lock(&v->mu);
  free(v->error);
  v->error = m ? strdup(m) : 0;
  pthread_mutex_unlock(&v->mu);
}

qj *quadra_vectors_sync(quadra_ctx *x) {
  quadra_vectors *v = V(x);
  if (!v->autoidx) return quadra_vectors_state(x);
  pthread_mutex_lock(&v->sync_mu);
  jmp_buf jb, *old = x->jb;
  if (setjmp(jb)) {
    x->jb = old;
    set_error(v, quadra_printf(A_, "%.500s", x->err.msg));
    quadra_log(QUADRA_WARN, "embeddings: %s", x->err.msg);
    pthread_mutex_unlock(&v->sync_mu);
    quadra_rollback(x);
    return quadra_vectors_state(x);
  }
  x->jb = &jb;
  X(x, "delete from node_vec v where v.src = 0 and v.model = $1 and not exists (select 1 from ix where ix.term = v.term)", v->model);
  long long n = 0;
  for (;;) {
    qj *part = Q(x, "select ix.term, " BODY " as body from ix left join node_vec v on v.term = ix.term and v.model = $1 "
                    "where v.term is null or (v.src = 0 and v.h <> encode(sha256(convert_to(" BODY ", 'UTF8')), 'hex')) limit $2",
                 v->model, quadra_i(x, v->queue));
    int k = qj_len(part);
    if (!k) break;
    const char **texts = quadra_alloc(A_, sizeof *texts * (size_t)k);
    float *vecs = quadra_alloc(A_, sizeof *vecs * (size_t)k * (size_t)v->dim);
    qj *terms = qj_arr(A_), *hs = qj_arr(A_), *vs = qj_arr(A_), *r;
    QJ_EACH(i, r, part) texts[i] = qj_gs(r, "body");
    quadra_err e = {0};
    if (embed_texts(x, QUADRA_EMBED_DOCUMENT, texts, k, vecs, &e)) quadra_raise(x, 500, "%s", e.msg);
    QJ_EACH(i, r, part) {
      qj_push(terms, qj_get(r, "term"));
      char h[65];
      quadra_sha256_hex(texts[i], strlen(texts[i]), h);
      qj_push(hs, qj_str(A_, h));
      qj_push(vs, qj_str(A_, vec_lit(x, vecs + (size_t)i * (size_t)v->dim, v->dim)));
    }
    X(x, "insert into node_vec (term, model, h, src, vec) select t, $1, h, 0, v::public.vector from unnest($2::bigint[], $3::text[], $4::text[]) z(t, h, v) "
         "on conflict (term, model) do update set h = excluded.h, vec = excluded.vec where node_vec.src = 0",
      v->model, quadra_pg_int_array(A_, terms), quadra_pg_array(A_, hs), quadra_pg_array(A_, vs));
    n += k;
  }
  long long total = qj_gi(Q1(x, "select count(*) as n from node_vec where model = $1 and src = 0", v->model), "n", 0);
  x->jb = old;
  pthread_mutex_lock(&v->mu);
  v->terms = total;
  v->embedded += n;
  free(v->error);
  v->error = 0;
  pthread_mutex_unlock(&v->mu);
  pthread_mutex_unlock(&v->sync_mu);
  return quadra_vectors_state(x);
}

qj *quadra_vectors_state(quadra_ctx *x) {
  quadra_vectors *v = V(x);
  qj *o = qj_obj(A_);
  pthread_mutex_lock(&v->mu);
  qj_set(o, "model", qj_str(A_, v->model));
  qj_set(o, "dim", qj_int(A_, v->dim));
  qj_set(o, "url", qj_str(A_, v->url));
  qj_set(o, "terms", qj_int(A_, v->terms));
  qj_set(o, "embedded", qj_int(A_, v->embedded));
  qj_set(o, "error", v->error ? qj_str(A_, v->error) : qj_null(A_));
  pthread_mutex_unlock(&v->mu);
  return o;
}

static void *loop(void *arg) {
  quadra_app *app = arg;
  quadra_vectors *v = app->vectors;
  quadra_ctx x;
  quadra_ctx_init(&x, app);
  long long seq = -1;
  while (v->running && !app->stopping) {
    jmp_buf jb;
    x.jb = &jb;
    if (!setjmp(jb)) quadra_vectors_sync(&x);
    quadra_ctx_reset(&x);
    quadra_wait_seq(app, &seq, 1, 60000, &v->running);
  }
  quadra_ctx_free(&x);
  return 0;
}

static int namechar(char c) { return isalnum((unsigned char)c) || c == '_'; }

static qj *call_names(quadra_ctx *x, const char *text, const char *iri) {
  qj *names = qj_arr(A_);
  qj_push(names, qj_strf(A_, "<%s>", iri));
  const char *p = text;
  while ((p = quadra_strcasestr(p, "PREFIX"))) {
    const char *q = p + 6;
    if (!isspace((unsigned char)*q)) {
      p = q;
      continue;
    }
    while (isspace((unsigned char)*q)) q++;
    const char *pf = q;
    while (namechar(*q) || *q == '.' || *q == '-') q++;
    if (*q != ':') {
      p = q;
      continue;
    }
    const char *pfe = q++;
    while (isspace((unsigned char)*q)) q++;
    if (*q != '<') {
      p = q;
      continue;
    }
    const char *gt = strchr(q, '>');
    if (!gt) break;
    const char *ns = quadra_strndup(A_, q + 1, (size_t)(gt - q - 1));
    if (quadra_starts(iri, ns)) {
      const char *loc = iri + strlen(ns);
      int ok = (isalpha((unsigned char)*loc) || *loc == '_');
      for (const char *c = loc; ok && *c; c++)
        if (!(namechar(*c) || *c == '.' || *c == '-')) ok = 0;
      if (ok) qj_push(names, qj_strf(A_, "%.*s:%s", (int)(pfe - pf), pf, loc));
    }
    p = gt;
  }
  return names;
}

static size_t str_lit(const char *t, size_t i, size_t n, quadra_arena *a, char **out) {
  char c = t[i];
  size_t s, e;
  if (i + 2 < n && t[i + 1] == c && t[i + 2] == c) {
    s = i + 3;
    const char *end = 0;
    for (size_t j = s; j + 2 < n; j++)
      if (t[j] == c && t[j + 1] == c && t[j + 2] == c) {
        end = t + j;
        break;
      }
    if (!end) return 0;
    e = (size_t)(end - t);
    *out = quadra_strndup(a, t + s, e - s);
    return e + 3;
  }
  s = i + 1;
  size_t j = s;
  while (j < n && t[j] != c && t[j] != '\n') j += t[j] == '\\' ? 2 : 1;
  if (j >= n || t[j] != c) return 0;
  quadra_buf b = {0};
  for (size_t k = s; k < j; k++) {
    if (t[k] == '\\' && k + 1 < j) {
      char d = t[++k];
      const char *m = strchr("tnrbf\"'\\", d);
      static const char rep[] = "\t\n\r\b\f\"'\\";
      if (m) quadra_buf_putc(&b, rep[m - "tnrbf\"'\\"]);
      else {
        quadra_buf_putc(&b, '\\');
        quadra_buf_putc(&b, d);
      }
    } else quadra_buf_putc(&b, t[k]);
  }
  *out = quadra_buf_take(&b, a);
  return j + 1;
}

typedef struct {
  qj *items;
} items;

static void depth1(quadra_ctx *x, const char *t, size_t i, size_t n, qj *items) {
  int depth = 1;
  while (i < n && depth) {
    char c = t[i];
    if (c == '"' || c == '\'') {
      char *s = 0;
      size_t j = str_lit(t, i, n, A_, &s);
      if (!j) break;
      if (depth == 1) {
        qj *it = qj_arr(A_);
        qj_push(it, qj_str(A_, "s"));
        qj_push(it, qj_str(A_, s));
        qj_push(items, it);
      }
      i = j;
      continue;
    }
    if (depth == 1 && (isdigit((unsigned char)c) || (c == '+' && i + 1 < n && isdigit((unsigned char)t[i + 1]))) &&
        (i == 0 || !(isalnum((unsigned char)t[i - 1]) || strchr("_:?$", t[i - 1])))) {
      size_t j = i + (c == '+');
      while (j < n && isdigit((unsigned char)t[j])) j++;
      if (!(j < n && (namechar(t[j]) || t[j] == '.'))) {
        qj *it = qj_arr(A_);
        qj_push(it, qj_str(A_, "n"));
        qj_push(it, qj_int(A_, atoll(t + i)));
        qj_push(items, it);
        i = j;
        continue;
      }
    }
    depth += c == '(';
    depth -= c == ')';
    i++;
  }
}

static int name_at(const char *t, size_t i, const char *nm) {
  size_t l = strlen(nm);
  if (strncmp(t + i, nm, l)) return 0;
  if (i > 0 && (namechar(t[i - 1]) || t[i - 1] == ':' || t[i - 1] == '<')) return 0;
  return (int)l;
}

static void query_calls(quadra_ctx *x, const char *text, const char *model, qj *want, qj *ks) {
  size_t n = strlen(text);
  for (int pass = 0; pass < 2; pass++) {
    qj *names = call_names(x, text, pass ? QUADRA_FN_KNN : QUADRA_FN_SIMILAR), *nm;
    for (size_t i = 0; i < n; i++) {
      int l = 0;
      QJ_EACH(k, nm, names) if ((l = name_at(text, i, qj_s(nm)))) break;
      if (!l) continue;
      size_t j = i + (size_t)l;
      while (j < n && isspace((unsigned char)text[j])) j++;
      qj *its = qj_arr(A_);
      if (!pass) {
        if (j >= n || text[j] != '(') continue;
        depth1(x, text, j + 1, n, its);
        const char *mo = model;
        qj *it;
        QJ_EACH(k, it, its) if (!strcmp(qj_s(qj_at(it, 0)), "s") && quadra_starts(qj_s(qj_at(it, 1)), "model=") && qj_s(qj_at(it, 1))[6]) {
          mo = qj_s(qj_at(it, 1)) + 6;
          break;
        }
        QJ_EACH(k, it, its) if (!strcmp(qj_s(qj_at(it, 0)), "s") && !quadra_starts(qj_s(qj_at(it, 1)), "model=")) {
          qj *w = qj_arr(A_);
          qj_push(w, qj_str(A_, mo));
          qj_push(w, qj_at(it, 1));
          qj_push(want, w);
        }
      } else {
        if (j < n && text[j] == '(') depth1(x, text, j + 1, n, its);
        else if (j < n && (text[j] == '"' || text[j] == '\'')) {
          char *s = 0;
          if (str_lit(text, j, n, A_, &s)) {
            qj *it = qj_arr(A_);
            qj_push(it, qj_str(A_, "s"));
            qj_push(it, qj_str(A_, s));
            qj_push(its, it);
          }
        }
        const char *mo = model;
        qj *it;
        int nk = 0;
        QJ_EACH(k, it, its) {
          const char *t = qj_s(qj_at(it, 0));
          if (!strcmp(t, "s") && quadra_starts(qj_s(qj_at(it, 1)), "model=") && qj_s(qj_at(it, 1))[6]) mo = qj_s(qj_at(it, 1)) + 6;
          if (!strcmp(t, "n")) {
            qj_push(ks, qj_at(it, 1));
            nk++;
          }
        }
        if (!nk) qj_push(ks, qj_int(A_, 10));
        qj *f = qj_at(its, 0);
        if (f && !strcmp(qj_s(qj_at(f, 0)), "s") && !quadra_starts(qj_s(qj_at(f, 1)), "model=") && strcmp(qj_s(qj_at(f, 1)), "exact")) {
          qj *w = qj_arr(A_);
          qj_push(w, qj_str(A_, mo));
          qj_push(w, qj_at(f, 1));
          qj_push(want, w);
        }
      }
      i = j;
    }
  }
}

static const char *cache_get(quadra_vectors *v, const char *key, quadra_arena *a) {
  const char *r = 0;
  pthread_mutex_lock(&v->mu);
  vc_ent **pp = &v->cache;
  for (vc_ent *e = v->cache; e; pp = &e->next, e = e->next)
    if (!strcmp(e->key, key)) {
      r = quadra_strdup(a, e->vec);
      *pp = e->next;
      e->next = v->cache;
      v->cache = e;
      break;
    }
  pthread_mutex_unlock(&v->mu);
  return r;
}

static void cache_put(quadra_vectors *v, const char *key, const char *vec) {
  vc_ent *e = calloc(1, sizeof *e);
  if (!e) abort();
  e->key = strdup(key);
  e->vec = strdup(vec);
  pthread_mutex_lock(&v->mu);
  e->next = v->cache;
  v->cache = e;
  if (++v->ncache > 2048) {
    vc_ent **pp = &v->cache;
    while ((*pp)->next) pp = &(*pp)->next;
    free((*pp)->key);
    free((*pp)->vec);
    free(*pp);
    *pp = 0;
    v->ncache--;
  }
  pthread_mutex_unlock(&v->mu);
}

qj *quadra_vectors_settings(quadra_ctx *x, const char *text) {
  quadra_vectors *v = V(x);
  qj *out = qj_arr(A_);
  if (!v || !v->on || (!strstr(text, "similar") && !strstr(text, "knn"))) return out;
  qj *want = qj_arr(A_), *ks = qj_arr(A_);
  query_calls(x, text, v->model, want, ks);
  qj *uniq = qj_arr(A_), *keys = qj_arr(A_), *w;
  QJ_EACH(i, w, want) {
    const char *k = quadra_printf(A_, "%s\n%s", qj_s(qj_at(w, 0)), qj_s(qj_at(w, 1)));
    if (qj_has_str(keys, k)) continue;
    qj_push(keys, qj_str(A_, k));
    qj_push(uniq, w);
  }
  qj *vecs = qj_obj(A_), *need = qj_arr(A_), *k;
  QJ_EACH(i, k, keys) {
    const char *c = cache_get(v, qj_s(k), A_);
    if (c) qj_set(vecs, qj_s(k), qj_str(A_, c));
    else qj_push(need, qj_int(A_, i));
  }
  if (need->n) {
    if (!*v->url && !x->app->embedder) quadra_raise(x, 400, "embeddings: ValueError: embeddings have no url in the config, so text queries cannot be embedded; compare nodes instead");
    int nn = need->n;
    const char **texts = quadra_alloc(A_, sizeof *texts * (size_t)nn);
    float *vv = quadra_alloc(A_, sizeof *vv * (size_t)nn * (size_t)v->dim);
    for (int i = 0; i < nn; i++) texts[i] = qj_s(qj_at(uniq->v[qj_i(need->v[i])], 1));
    quadra_err e = {0};
    if (embed_texts(x, QUADRA_EMBED_QUERY, texts, nn, vv, &e)) quadra_raise(x, 400, "embeddings: %.480s", e.msg);
    for (int i = 0; i < nn; i++) {
      const char *key = qj_s(keys->v[qj_i(need->v[i])]);
      const char *l = vec_lit(x, vv + (size_t)i * (size_t)v->dim, v->dim);
      cache_put(v, key, l);
      qj_set(vecs, key, qj_str(A_, l));
    }
  }
  QJ_EACH(i, k, keys) {
    char h[65];
    quadra_sha256_hex(qj_s(k), strlen(qj_s(k)), h);
    h[40] = 0;
    qj *p = qj_arr(A_);
    qj_push(p, qj_strf(A_, "quadra.q_%s", h));
    qj_push(p, qj_get(vecs, qj_s(k)));
    qj_push(out, p);
  }
  if (ks->n) {
    long long mk = 0;
    QJ_EACH(i, k, ks) if (qj_i(k) > mk) mk = qj_i(k);
    long long ef = mk > v->ef ? mk : v->ef;
    if (ef > 1000) ef = 1000;
    qj *p = qj_arr(A_);
    qj_push(p, qj_str(A_, "hnsw.iterative_scan"));
    qj_push(p, qj_str(A_, "strict_order"));
    qj_push(out, p);
    p = qj_arr(A_);
    qj_push(p, qj_str(A_, "hnsw.ef_search"));
    qj_push(p, qj_str(A_, quadra_i(x, ef)));
    qj_push(out, p);
    if (v->max_scan) {
      p = qj_arr(A_);
      qj_push(p, qj_str(A_, "hnsw.max_scan_tuples"));
      qj_push(p, qj_str(A_, quadra_i(x, v->max_scan)));
      qj_push(out, p);
    }
  }
  return out;
}

static int bad_node(const char *s) {
  if (!s || !*s) return 1;
  for (; *s; s++)
    if (strchr("<> \"{}|\\^`\n", *s)) return 1;
  return 0;
}

static void put_rows(quadra_ctx *x, const char *model, qj *rows, long long base, qj *tot) {
  quadra_vectors *v = V(x);
  qj *iris = qj_arr(A_), *hs = qj_arr(A_), *vs = qj_arr(A_), *r, *bad = qj_arr(A_);
  QJ_EACH(i, r, rows) {
    const char *node = qj_gs(r, "node"), *h = qj_gs(r, "hash");
    qj *vec = qj_get(r, "vector");
    qj *b = 0;
    if (bad_node(node)) {
      b = qj_obj(A_);
      qj_set(b, "row", qj_int(A_, base + i));
      qj_set(b, "error", qj_str(A_, "node must be an IRI"));
    } else if (!h || !*h) {
      b = qj_obj(A_);
      qj_set(b, "row", qj_int(A_, base + i));
      qj_set(b, "node", qj_str(A_, node));
      qj_set(b, "error", qj_str(A_, "hash is required"));
    } else {
      int ok = qj_is(vec, QJ_ARR) && vec->n == v->dim;
      for (int k = 0; ok && k < vec->n; k++)
        if (vec->v[k]->t != QJ_INT && vec->v[k]->t != QJ_NUM) ok = 0;
      if (!ok) {
        b = qj_obj(A_);
        qj_set(b, "row", qj_int(A_, base + i));
        qj_set(b, "node", qj_str(A_, node));
        qj_set(b, "error", qj_strf(A_, "vector must be %d numbers", v->dim));
      } else {
        qj_push(iris, qj_str(A_, node));
        qj_push(hs, qj_str(A_, h));
        quadra_buf vb = {0};
        char t[40];
        quadra_buf_putc(&vb, '[');
        for (int k = 0; k < vec->n; k++) {
          if (k) quadra_buf_putc(&vb, ',');
          quadra_buf_put(&vb, qj_num_text(t, qj_d(vec->v[k])));
        }
        quadra_buf_putc(&vb, ']');
        qj_push(vs, qj_str(A_, quadra_buf_take(&vb, A_)));
      }
    }
    if (b) qj_push(bad, b);
  }
  if (iris->n) {
    quadra_begin(x);
    X(x, "insert into term (id, kind, lex, lang, h) select nextval('term_seq'), 1, x, '', sp_hash(1, x, '', '') from (select distinct x from unnest($1::text[]) x) z "
         "where not exists (select 1 from term t where t.h = sp_hash(1, z.x, '', '')) on conflict (h) do nothing",
      quadra_pg_array(A_, iris));
    qj *got = Q(x, "insert into node_vec (term, model, h, src, vec) select distinct on (t.id) t.id, $1, z.h, 1, z.v::public.vector "
                   "from unnest($2::text[], $3::text[], $4::text[]) with ordinality z(iri, h, v, n) join term t on t.h = sp_hash(1, z.iri, '', '') order by t.id, z.n desc "
                   "on conflict (term, model) do update set h = excluded.h, vec = excluded.vec, src = excluded.src "
                   "where node_vec.h <> excluded.h or node_vec.src <> excluded.src returning (xmax = 0) as ins",
                model, quadra_pg_array(A_, iris), quadra_pg_array(A_, hs), quadra_pg_array(A_, vs));
    quadra_commit(x);
    long long ins = 0;
    QJ_EACH(i, r, got) if (qj_gb(r, "ins")) ins++;
    qj *u = qj_arr(A_), *s;
    QJ_EACH(i, s, iris) if (!qj_has_str(u, qj_s(s))) qj_push(u, s);
    qj_set(tot, "inserted", qj_int(A_, qj_gi(tot, "inserted", 0) + ins));
    qj_set(tot, "updated", qj_int(A_, qj_gi(tot, "updated", 0) + qj_len(got) - ins));
    qj_set(tot, "unchanged", qj_int(A_, qj_gi(tot, "unchanged", 0) + u->n - qj_len(got)));
  }
  qj_set(tot, "rejected", qj_int(A_, qj_gi(tot, "rejected", 0) + bad->n));
  qj *errs = qj_get(tot, "errors"), *b;
  QJ_EACH(i, b, bad) if (errs->n < 50) qj_push(errs, b);
}

qj *quadra_vectors_load_lines(quadra_ctx *x, const char *model, long (*next)(void *ctx, char *buf, size_t n), void *ctx) {
  quadra_vectors *v = V(x);
  if (!v->on) quadra_raise(x, 400, "embeddings are off in the config");
  int ok = model && *model && strlen(model) <= 200;
  for (const char *p = model; ok && *p; p++)
    if (!(namechar(*p) || strchr(".:/@+-", *p))) ok = 0;
  if (!ok) quadra_raise(x, 400, "model must be 1-200 characters of letters, digits and . : / @ + - _");
  qj *tot = qj_obj(A_);
  qj_set(tot, "model", qj_str(A_, model));
  qj_set(tot, "received", qj_int(A_, 0));
  qj_set(tot, "inserted", qj_int(A_, 0));
  qj_set(tot, "updated", qj_int(A_, 0));
  qj_set(tot, "unchanged", qj_int(A_, 0));
  qj_set(tot, "rejected", qj_int(A_, 0));
  qj_set(tot, "errors", qj_arr(A_));
  qj *rows = qj_arr(A_);
  long long received = 0;
  quadra_buf line = {0};
  char buf[65536];
  long k;
  int done = 0;
  while (!done) {
    k = next(ctx, buf, sizeof buf);
    if (k <= 0) {
      done = 1;
      if (!line.n) break;
      quadra_buf_putc(&line, '\n');
    } else quadra_buf_putn(&line, buf, (size_t)k);
    size_t start = 0;
    for (size_t i = 0; i < line.n; i++) {
      if (line.p[i] != '\n') continue;
      char *t = quadra_trim(A_, quadra_strndup(A_, line.p + start, i - start));
      start = i + 1;
      if (!*t) continue;
      quadra_err e;
      qj *row = qj_parse(A_, t, strlen(t), &e);
      if (!row || row->t != QJ_OBJ) {
        row = qj_obj(A_);
        qj_set(row, "node", qj_null(A_));
      }
      qj_push(rows, row);
      received++;
      if (rows->n >= 2000) {
        put_rows(x, model, rows, received - rows->n, tot);
        rows = qj_arr(A_);
      }
    }
    memmove(line.p, line.p + start, line.n - start);
    line.n -= start;
  }
  quadra_buf_free(&line);
  if (rows->n) put_rows(x, model, rows, received - rows->n, tot);
  qj_set(tot, "received", qj_int(A_, received));
  ensure_index(x, model);
  X0(x, "analyze node_vec");
  return tot;
}

qj *quadra_vectors_models(quadra_ctx *x) {
  return Q0(x, "select m.model, m.dim, count(v.term) as vectors, count(v.term) filter (where v.src = 1) as loaded from vec_model m left join node_vec v on v.model = m.model "
               "group by m.model, m.dim order by m.model");
}

qj *quadra_vectors_hashes(quadra_ctx *x, const char *model, const char *after, long long size) {
  return Q(x, "select t.lex as node, v.h as hash from node_vec v join term t on t.id = v.term where v.model = $1 and ($2::text is null or t.lex > $2) order by t.lex limit $3",
           model, after, quadra_i(x, size));
}

long long quadra_vectors_drop(quadra_ctx *x, const char *model, const qj *nodes) {
  if (qj_len(nodes))
    return qj_len(Q(x, "delete from node_vec v using term t where t.id = v.term and v.model = $1 and v.src = 1 and t.h = any(select sp_hash(1, x, '', '') from unnest($2::text[]) x) "
                       "returning v.term", model, quadra_pg_array(A_, nodes)));
  return qj_len(Q(x, "delete from node_vec where model = $1 and src = 1 returning term", model));
}
