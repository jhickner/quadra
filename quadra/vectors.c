#include "vectors.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "endpoint.h"
#include "http.h"
#include "ix.h"
#include "yaml.h"

#define CFG (x->app->cfg)
#define HALF_MAX 65504.0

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
  long long max_scan, exact_below;
  double timeout;
  long long terms, embedded;
  char *error;
  vc_ent *cache;
  int ncache;
  long long seen_head;
  int chunk_on, csize, coverlap, cwhole, cbatch, cvals;
  const char *chunk_url, *ccfg;
  qj *cprops;
  long long chunks, chunked;
  int qbusy, url_down, crun;
  pthread_mutex_t chunk_mu;
  pthread_t cth;
  char *cerror;
};

#define XSD_DOUBLE "'http://www.w3.org/2001/XMLSchema#double'"
#define XSD_STRING "'http://www.w3.org/2001/XMLSchema#string'"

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
  X0(x, quadra_printf(A_, "create index if not exists %s on node_vec using hnsw (vec public.halfvec_cosine_ops) where model = %s", index_name(x, model), lit(x, model)));
  if (V(x)->chunk_on)
    X0(x, quadra_printf(A_, "create index if not exists chunk_%s on chunk_vec using hnsw (vec public.halfvec_cosine_ops) where model = %s", index_name(x, model) + 5, lit(x, model)));
  X(x, "insert into vec_model (model, dim, idx) values ($1, $2, $3) on conflict (model) do nothing", model, quadra_i(x, V(x)->dim), index_name(x, model));
}

#define PRUNE_SQL                                                                                                                                   \
  "do $$ declare r record; begin "                                                                                                                  \
  "for r in select m.model, m.idx from vec_model m where %s not exists (select 1 from node_vec v where v.model = m.model) loop "                 \
  "execute format('drop index if exists %%I', r.idx); "                                                                                            \
  "if not exists (select 1 from chunk_vec c where c.model = r.model) then execute format('drop index if exists %%I', 'chunk_' || substr(r.idx, 6)); end if; " \
  "delete from vec_model where model = r.model; end loop; "                                                                                         \
  "for r in select i.indexrelid::regclass as ix from pg_index i join pg_class c on c.oid = i.indexrelid where i.indrelid = to_regclass('node_vec') " \
  "and c.relname like 'node\\_vec\\_hnsw\\_%%' and c.relname not in (select idx from vec_model) loop execute 'drop index ' || r.ix; end loop; "      \
  "for r in select i.indexrelid::regclass as ix from pg_index i join pg_class c on c.oid = i.indexrelid where i.indrelid = to_regclass('chunk_vec') " \
  "and c.relname like 'chunk\\_vec\\_hnsw\\_%%' and 'node_' || substr(c.relname, 7) not in (select idx from vec_model) loop execute 'drop index ' || r.ix; end loop; end $$"

static void prune_indexes(quadra_ctx *x, const char *model) {
  X0(x, quadra_printf(A_, PRUNE_SQL, model ? quadra_printf(A_, "m.model = %s and", lit(x, model)) : ""));
  if (model && !strcmp(model, V(x)->model)) ensure_index(x, model);
}

static int http_embed_at(quadra_vectors *v, const char *url, int task, const char *const *texts, int n, float *out, quadra_err *e) {
  quadra_arena a = {0};
  int rc = 0;
  for (int i = 0; i < n && !rc; i += v->batch) {
    qj *body = qj_obj(&a), *inp = qj_arr(&a);
    qj_set(body, "model", qj_str(&a, v->model));
    for (int k = i; k < n && k < i + v->batch; k++) qj_push(inp, qj_strf(&a, "%s%s", task == QUADRA_EMBED_QUERY ? v->query_prefix : v->doc_prefix, texts[k]));
    qj_set(body, "input", inp);
    qj *r = quadra_http_json(&a, "POST", quadra_printf(&a, "%s/embeddings", url), 0, body, (int)(v->timeout * 1000), e);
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

static int http_embed(void *self, int task, const char *const *texts, int n, float *out, quadra_err *e) {
  quadra_vectors *v = self;
  return http_embed_at(v, v->url, task, texts, n, out, e);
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
  if (!*v->url) return quadra_fail(e, 400, "embeddings have no model_path or url in the config, so text queries cannot be embedded; compare nodes instead");
  return http_embed(v, task, texts, n, out, e);
}

static void nap_ms(int ms) {
  struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
  nanosleep(&ts, 0);
}

static int embed_chunks(quadra_ctx *x, const char *const *texts, int n, float *out, quadra_err *e) {
  quadra_vectors *v = V(x);
  for (int i = 0; i < n; i += v->cbatch) {
    int k = n - i < v->cbatch ? n - i : v->cbatch;
    for (int w = 0; w < 30000 && __atomic_load_n(&v->qbusy, __ATOMIC_ACQUIRE) > 0 && v->running; w++) nap_ms(1);
    float *o = out + (size_t)i * (size_t)v->dim;
    int rc = -1;
    if (*v->chunk_url && !(v->url_down && x->app->embedder)) {
      rc = http_embed_at(v, v->chunk_url, QUADRA_EMBED_DOCUMENT, texts + i, k, o, e);
      if (rc && x->app->embedder) {
        quadra_log(QUADRA_WARN, "chunks: %s; embedding with the built-in model", e->msg);
        v->url_down = 1;
      }
    }
    if (!__atomic_load_n(&v->crun, __ATOMIC_ACQUIRE) && v->running) return quadra_fail(e, 503, "stopping");
    if (rc && x->app->embedder) rc = quadra_embed(x->app->embedder, QUADRA_EMBED_DOCUMENT, texts + i, k, o, e);
    else if (rc && !*v->chunk_url) rc = quadra_fail(e, 400, "chunks need an embedding url or model_path in the config");
    if (rc) return rc;
  }
  return 0;
}

static size_t adv_chars(const char *s, size_t n, size_t i, int k) {
  while (i < n && k-- > 0) {
    i++;
    while (i < n && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
  }
  return i;
}

static size_t back_chars(const char *s, size_t i, int k) {
  while (i > 0 && k-- > 0) {
    i--;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
  }
  return i;
}

static int wsp(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

static void split_text(const char *s, int size, int overlap, int whole, void (*emit)(void *ctx, const char *p, size_t n), void *ctx) {
  size_t n = strlen(s), pos = 0;
  while (pos < n && wsp(s[pos])) pos++;
  while (n > pos && wsp(s[n - 1])) n--;
  if (pos < n && adv_chars(s, n, pos, whole) >= n) {
    emit(ctx, s + pos, n - pos);
    return;
  }
  while (pos < n) {
    size_t lim = adv_chars(s, n, pos, size);
    if (lim >= n) {
      emit(ctx, s + pos, n - pos);
      break;
    }
    size_t lo = adv_chars(s, n, pos, size / 2), end = 0;
    for (size_t i = lim; i > lo && !end; i--)
      if (s[i - 1] == '\n') end = i;
    for (size_t i = lim; i > lo && !end; i--)
      if (wsp(s[i]) && strchr(".!?;:", s[i - 1])) end = i;
    for (size_t i = lim; i > lo && !end; i--)
      if (wsp(s[i])) end = i;
    if (!end) end = lim;
    size_t e = end;
    while (e > pos && wsp(s[e - 1])) e--;
    emit(ctx, s + pos, e - pos);
    size_t ns = overlap > 0 ? back_chars(s, end, overlap) : end;
    if (ns > pos && ns < end && !wsp(s[ns - 1])) {
      size_t k = ns;
      while (k < end && !wsp(s[k])) k++;
      ns = k < end ? k : end;
    }
    if (ns <= pos) ns = end;
    pos = ns;
    while (pos < n && wsp(s[pos])) pos++;
  }
}

static void *loop(void *arg);
static void *cloop(void *arg);

#define VG_PRUNE                                                                    \
  "delete from vec_graph vg using c where vg.model = c.model and vg.g = c.g " \
  "and not exists (select 1 from quad_head q join node_vec v on v.term = q.s and v.model = c.model where q.g = c.g) " \
  "and not exists (select 1 from quad_head q join chunk_vec k on k.term = q.s and k.p = q.p and k.o = q.o and k.model = c.model where q.g = c.g)"
#define VG_ALL \
  "insert into vec_graph (model, g) select distinct v.model, q.g from node_vec v join quad_head q on q.s = v.term " \
  "union select distinct k.model, q.g from chunk_vec k join quad_head q on q.s = k.term and q.p = k.p and q.o = k.o order by 1, 2 on conflict do nothing"

static const char *knn_nodes(quadra_ctx *x, const char *k, const char *m, const char *q) {
  const char *pre = quadra_printf(A_, "(case when current_setting('quadra.knn_pre', true) <> '' then greatest(current_setting('quadra.knn_pre', true)::bigint, %s * 300) end)", k);
  return quadra_printf(A_,
                       "with p as materialized (select n.s from {nodes} n where %s is not null limit coalesce(%s, 0) + 1), "
                       "f as materialized (select (select count(*) from p) <= coalesce(%s, -1) as y), "
                       "a as materialized (select v.term as s, v.vec operator(public.<=>) (select %s) as d from node_vec v where v.model = %s and not {exact} "
                       "and not (select y from f) and {vis(v.term)} order by v.vec operator(public.<=>) %s limit %s) "
                       "select a.s, a.d from a where (select count(*) from a) >= %s "
                       "union all (select e.s, e.d from (select c.s, w.d from (select distinct p.s from p) c cross join lateral "
                       "(select (v.vec operator(public.<=>) (select %s)) + 0 as d from node_vec v where v.term = c.s and v.model = %s) w) e "
                       "where (select y from f) order by e.d limit %s) "
                       "union all (select z.s, z.d from (select v.term as s, (v.vec operator(public.<=>) (select %s)) + 0 as d from node_vec v "
                       "where v.model = %s order by d offset 0) z where not (select y from f) and (select count(*) from a) < %s and {vis(z.s)} order by z.d limit %s)",
                       q, pre, pre, q, m, q, k, k, q, m, k, q, m, k, k);
}

#define CVIS(t) "exists (select 1 from {quads} w where w.s = " t ".s and w.p = " t ".p and w.o = " t ".o)"

static const char *knn_chunks(quadra_ctx *x, const char *k, const char *m, const char *q) {
  return quadra_printf(A_,
                       "with ca as materialized (select c.term as s, c.body as sn, c.vec operator(public.<=>) (select %s) as d from chunk_vec c where c.model = %s and not {exact} "
                       "and exists (select 1 from {quads} w where w.s = c.term and w.p = c.p and w.o = c.o) order by c.vec operator(public.<=>) %s limit %s) "
                       "select ca.s, ca.d, ca.sn from ca where (select count(*) from ca) >= %s "
                       "union all (select z.s, z.d, z.sn from (select c.term as s, c.p, c.o, c.body as sn, (c.vec operator(public.<=>) (select %s)) + 0 as d from chunk_vec c "
                       "where c.model = %s order by d offset 0) z where (select count(*) from ca) < %s and " CVIS("z") " order by z.d limit %s)",
                       q, m, q, k, k, q, m, k, k);
}

static const char *knn_template(quadra_ctx *x) {
  quadra_vectors *v = V(x);
  const char *m = quadra_printf(A_, "coalesce(nullif({model}, ''), %s)", lit(x, v->model));
  const char *q = quadra_printf(A_, "quadra_vec(row({kind}, {arg}, '', '')::rt, %s)::public.halfvec", m);
  const char *sc = "case when b.d is not null then row(3, (1 - b.d)::float8::text, " XSD_DOUBLE ", '')::rt end as sc";
  if (!v->chunk_on) return quadra_printf(A_, "select b.s, %s from (%s) b", sc, knn_nodes(x, "{k}", m, q));
  return quadra_printf(A_,
                       "with n1 as materialized (%s), "
                       "c1 as materialized (%s), "
                       "y1 as materialized (select count(distinct c1.s) >= {k} or count(*) < {k} * 10 as y from c1), "
                       "c2 as materialized (select * from (%s) z where not (select y from y1)), "
                       "y2 as materialized (select (select y from y1) or count(distinct c2.s) >= {k} or count(*) < {k} * 100 as y from c2), "
                       "c3 as materialized (select distinct on (z.s) z.s, z.d, z.sn from (select c.term as s, c.p, c.o, c.body as sn, "
                       "(c.vec operator(public.<=>) (select %s)) + 0 as d from chunk_vec c where c.model = %s and not (select y from y2)) z where " CVIS("z") " order by z.s, z.d), "
                       "h as (select n1.s, n1.d, null::text as sn from n1 union all select * from c1 union all select * from c2 union all select * from c3), "
                       "b as (select distinct on (h.s) h.s, h.d, h.sn from h order by h.s, h.d, h.sn) "
                       "select b.s, %s, case when b.sn is not null then row(3, b.sn, " XSD_STRING ", '')::rt end as snip from (select * from b order by b.d limit {k}) b",
                       knn_nodes(x, "{k}", m, q), knn_chunks(x, "{k} * 10", m, q), knn_chunks(x, "{k} * 100", m, q), q, m, sc);
}

void quadra_vectors_start(quadra_ctx *x) {
  quadra_app *app = x->app;
  quadra_vectors *v = calloc(1, sizeof *v);
  if (!v) abort();
  pthread_mutex_init(&v->mu, 0);
  pthread_mutex_init(&v->sync_mu, 0);
  pthread_mutex_init(&v->chunk_mu, 0);
  app->vectors = v;
  qj *e = qj_get(CFG->raw, "embeddings");
  if (!qj_is(e, QJ_OBJ)) e = 0;
  quadra_arena *a = &app->perm;
  char *url = quadra_strdup(a, qj_gs(e, "url") ? qj_gs(e, "url") : "");
  size_t ul = strlen(url);
  while (ul && url[ul - 1] == '/') url[--ul] = 0;
  v->url = url;
  const char *mp = qj_gs(e, "model_path");
  if (!*url && (!mp || !*mp) && qj_get(e, "model_path")) mp = quadra_embed_default_model();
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
  v->exact_below = qj_gi(e, "exact_below", 20000);
  if (v->exact_below <= 0) v->exact_below = 20000;
  v->ef = (int)qj_gi(e, "ef_search", 40);
  qj *ch = qj_get(e, "chunks");
  if (ch && !qj_is(ch, QJ_OBJ)) quadra_raise(x, 400, "embeddings.chunks must be a map with properties, size and overlap");
  if (ch) {
    qj *ps = qj_get(ch, "properties"), *pi;
    if (qj_is(ps, QJ_STR)) {
      qj *one = qj_arr(A_);
      qj_push(one, ps);
      ps = one;
    }
    v->cprops = qj_arr(a);
    QJ_EACH(i, pi, ps) {
      const char *iri = qj_s(pi);
      if (!iri || !strchr(iri, ':') || strchr(iri, ' ') || strchr(iri, '<')) quadra_raise(x, 400, "embeddings.chunks.properties takes full IRIs, e.g. http://www.w3.org/2000/01/rdf-schema#comment");
      qj_push(v->cprops, qj_str(a, iri));
    }
    if (!v->cprops->n) quadra_raise(x, 400, "embeddings.chunks.properties names no property");
    v->csize = (int)qj_gi(ch, "size", 1500);
    v->coverlap = (int)qj_gi(ch, "overlap", 200);
    v->cwhole = (int)qj_gi(ch, "whole", v->csize > 2000 ? v->csize : 2000);
    if (v->csize < 40 || v->csize > 100000) quadra_raise(x, 400, "embeddings.chunks.size must be 40..100000 characters");
    if (v->coverlap < 0 || v->coverlap * 2 > v->csize) quadra_raise(x, 400, "embeddings.chunks.overlap must be 0..size/2 characters");
    if (v->cwhole < v->csize) quadra_raise(x, 400, "embeddings.chunks.whole must be at least size");
    v->cbatch = (int)qj_gi(ch, "batch", 16);
    if (v->cbatch < 1) v->cbatch = 1;
    v->cvals = (int)qj_gi(ch, "values_batch", 256);
    if (v->cvals < 1) v->cvals = 1;
    char *cu = quadra_strdup(a, qj_gs(ch, "url") ? qj_gs(ch, "url") : url);
    size_t cl = strlen(cu);
    while (cl && cu[cl - 1] == '/') cu[--cl] = 0;
    v->chunk_url = cu;
    v->ccfg = quadra_printf(a, "%d/%d/%d", v->csize, v->coverlap, v->cwhole);
    v->chunk_on = 1;
  } else v->chunk_url = "";
  if (mp && *mp) {
    quadra_embed_opts eo = {0};
    eo.model_path = quadra_env_expand(A_, mp);
    eo.model = v->model;
    eo.dim = v->dim;
    eo.doc_prefix = v->doc_prefix;
    eo.query_prefix = v->query_prefix;
    eo.threads = (int)qj_gi(e, "threads", 0);
    eo.cpu_only = qj_truthy(qj_get(e, "cpu_only"));
    quadra_err er = {0};
    app->embedder = quadra_embed_local(&eo, &er);
    if (!app->embedder) quadra_raise(x, 500, "embeddings: %s", er.msg);
  }
  if (!v->on) return;
  app->fns = v->chunk_on ? QUADRA_FN_SIMILAR "=quadra_similar\n" QUADRA_FN_SNIPPET "=quadra_snippet=snip" : QUADRA_FN_SIMILAR "=quadra_similar";
  app->knn_sql = quadra_strdup(&app->perm, knn_template(x));
  X0(x, "select pg_advisory_xact_lock(7275617762)");
  X0(x, "create extension if not exists vector with schema public");
  X0(x, "do $$ begin if to_regtype('public.halfvec') is null then alter extension vector update; end if; end $$");
  X0(x, "create table if not exists vec_state (id integer primary key, model text not null, dim integer not null)");
  qj *cur = Q10(x, "select model, dim from vec_state where id = 1");
  if (cur && qj_gi(cur, "dim", 0) != v->dim)
    X0(x, "drop table if exists node_vec; drop table if exists vec_model; drop table if exists term_vec; drop table if exists text_vec; drop table if exists vec_graph; drop table if exists chunk_vec; drop table if exists chunk_src");
  X0(x, quadra_printf(A_, "create table if not exists node_vec (term bigint not null, model text not null, h text not null, src smallint not null default 0, "
                          "vec public.halfvec(%d) not null, primary key (term, model)); create table if not exists vec_model (model text primary key, dim integer not null, idx text not null)",
                      v->dim));
  if (Q10(x, "select 1 as x from information_schema.tables where table_schema = current_schema() and table_name = 'term_vec'")) {
    const char *old = qj_gs(cur, "model") ? qj_gs(cur, "model") : v->model;
    X(x, "insert into node_vec (term, model, h, src, vec) select term, $1, encode(h, 'hex'), 0, vec from term_vec on conflict do nothing", old);
    X0(x, "drop table term_vec");
  }
  X0(x, "drop table if exists text_vec");
  X0(x, "alter table node_vec add column if not exists imp bigint; create index if not exists node_vec_imp on node_vec (imp, term) where imp is not null");
  X0(x, "alter table node_vec add column if not exists th text");
  X0(x, quadra_printf(A_, "create table if not exists chunk_vec (term bigint not null, p bigint not null, o bigint not null, model text not null, n integer not null, "
                          "h text not null, body text not null, src smallint not null default 0, imp bigint, vec public.halfvec(%d) not null, primary key (term, p, o, model, n)); "
                          "create index if not exists chunk_vec_h on chunk_vec (model, h); "
                          "create index if not exists chunk_vec_imp on chunk_vec (imp) where imp is not null; "
                          "create table if not exists chunk_src (term bigint not null, p bigint not null, o bigint not null, model text not null, cfg text not null, "
                          "primary key (term, p, o, model))",
                      v->dim));
  for (int i = 0; i < 2; i++) {
    const char *tb = i ? "chunk_vec" : "node_vec";
    if (!Q10(x, quadra_printf(A_, "select 1 as x from pg_attribute where attrelid = to_regclass('%s') and attname = 'vec' and atttypid = 'public.vector'::regtype", tb))) continue;
    double t = quadra_now_ms();
    X0(x, quadra_printf(A_, "do $$ declare r record; begin for r in select i.indexrelid::regclass as ix from pg_index i join pg_class c on c.oid = i.indexrelid join pg_am a on a.oid = c.relam "
                            "where i.indrelid = to_regclass('%s') and a.amname = 'hnsw' loop execute 'drop index ' || r.ix; end loop; end $$; "
                            "alter table %s alter column vec type public.halfvec(%d) using vec::public.halfvec(%d)",
                        tb, tb, v->dim, v->dim));
    quadra_log(QUADRA_INFO, "embeddings: %s stored as halfvec in %.1fs", tb, (quadra_now_ms() - t) / 1000);
  }
  int fresh = !Q10(x, "select 1 as x from information_schema.tables where table_schema = current_schema() and table_name = 'vec_graph'");
  X0(x, "create table if not exists vec_graph (model text not null, g bigint not null, primary key (model, g)); "
        "create or replace function quadra_vg_vec_trg() returns trigger language plpgsql as $$ begin "
        "if tg_op = 'INSERT' then "
        "insert into vec_graph (model, g) select distinct n.model, q.g from vg_new n join quad_head q on q.s = n.term order by 1, 2 on conflict do nothing; "
        "elsif tg_op = 'DELETE' then "
        "with c as (select distinct o.model, q.g from vg_old o join quad_head q on q.s = o.term) " VG_PRUNE "; "
        "else delete from vec_graph; end if; return null; end $$; "
        "create or replace function quadra_vg_quad_trg() returns trigger language plpgsql as $$ begin "
        "if tg_op in ('DELETE', 'UPDATE') then "
        "with c as (select distinct v.model, o.g from (select distinct g, s from vg_old) o join node_vec v on v.term = o.s "
        "union select distinct k.model, o.g from vg_old o join chunk_vec k on k.term = o.s and k.p = o.p and k.o = o.o) " VG_PRUNE "; end if; "
        "if tg_op in ('INSERT', 'UPDATE') then "
        "insert into vec_graph (model, g) select distinct v.model, n.g from (select distinct g, s from vg_new) n join node_vec v on v.term = n.s "
        "union select distinct k.model, n.g from vg_new n join chunk_vec k on k.term = n.s and k.p = n.p and k.o = n.o order by 1, 2 on conflict do nothing; end if; "
        "if tg_op = 'TRUNCATE' then delete from vec_graph; end if; return null; end $$; "
        "drop trigger if exists vg_ins on node_vec; "
        "create trigger vg_ins after insert on node_vec referencing new table as vg_new for each statement execute function quadra_vg_vec_trg(); "
        "drop trigger if exists vg_del on node_vec; "
        "create trigger vg_del after delete on node_vec referencing old table as vg_old for each statement execute function quadra_vg_vec_trg(); "
        "drop trigger if exists vg_trunc on node_vec; "
        "create trigger vg_trunc after truncate on node_vec for each statement execute function quadra_vg_vec_trg(); "
        "select 1");
  X0(x, "create or replace function quadra_vg_chunk_trg() returns trigger language plpgsql as $$ begin "
        "if tg_op = 'INSERT' then "
        "insert into vec_graph (model, g) select distinct n.model, q.g from vg_new n join quad_head q on q.s = n.term and q.p = n.p and q.o = n.o order by 1, 2 on conflict do nothing; "
        "elsif tg_op = 'DELETE' then "
        "with c as (select distinct o.model, q.g from vg_old o join quad_head q on q.s = o.term and q.p = o.p and q.o = o.o) " VG_PRUNE "; "
        "else delete from vec_graph; " VG_ALL "; end if; return null; end $$; "
        "drop trigger if exists vg_ins on chunk_vec; "
        "create trigger vg_ins after insert on chunk_vec referencing new table as vg_new for each statement execute function quadra_vg_chunk_trg(); "
        "drop trigger if exists vg_del on chunk_vec; "
        "create trigger vg_del after delete on chunk_vec referencing old table as vg_old for each statement execute function quadra_vg_chunk_trg(); "
        "drop trigger if exists vg_trunc on chunk_vec; "
        "create trigger vg_trunc after truncate on chunk_vec for each statement execute function quadra_vg_chunk_trg()");
  X0(x, "drop trigger if exists vg_ins on quad_head; "
        "create trigger vg_ins after insert on quad_head referencing new table as vg_new for each statement execute function quadra_vg_quad_trg(); "
        "drop trigger if exists vg_upd on quad_head; "
        "create trigger vg_upd after update on quad_head referencing new table as vg_new old table as vg_old for each statement execute function quadra_vg_quad_trg(); "
        "drop trigger if exists vg_del on quad_head; "
        "create trigger vg_del after delete on quad_head referencing old table as vg_old for each statement execute function quadra_vg_quad_trg(); "
        "drop trigger if exists vg_trunc on quad_head; "
        "create trigger vg_trunc after truncate on quad_head for each statement execute function quadra_vg_quad_trg()");
  if (fresh) X0(x, VG_ALL);
  X(x, "insert into vec_state (id, model, dim) values (1, $1, $2) on conflict (id) do update set model = excluded.model, dim = excluded.dim", v->model, quadra_i(x, v->dim));
  prune_indexes(x, 0);
  qj *mods = Q0(x, "select model from vec_model"), *mr;
  QJ_EACH(i, mr, mods) ensure_index(x, qj_gs(mr, "model"));
  ensure_index(x, v->model);
  X0(x, "drop function if exists quadra_vec(rt)");
  X0(x, quadra_printf(A_,
                      "create or replace function quadra_qvec(m text, body text) returns public.vector language sql stable parallel safe as $$ "
                      "select nullif(current_setting('quadra.q_' || left(encode(sha256(convert_to(m || E'\\n' || body, 'UTF8')), 'hex'), 40), true), '')::public.vector $$; "
                      "create or replace function quadra_vec(r rt, m text) returns public.vector language sql stable as $$ "
                      "select case when r.k in (1, 2) then (select v.vec::public.vector from term t join node_vec v on v.term = t.id and v.model = m where t.h = sp_hash(r.k, r.v, r.dt, r.lang)) "
                      "when r.k = 3 then quadra_qvec(m, r.v) end $$; "
                      "create or replace function quadra_model(o rt) returns text language sql immutable as $$ "
                      "select case when o.v like 'model=_%%' then substr(o.v, 7) else %s end $$; "
                      "create or replace function quadra_similar(a rt, b rt, o rt) returns rt language sql stable as $$ "
                      "select case when z.x is null or z.y is null then null::rt "
                      "else row(3, (1 - (z.x operator(public.<=>) z.y))::float8::text, 'http://www.w3.org/2001/XMLSchema#double', '')::rt end "
                      "from (select quadra_vec(a, quadra_model(o)) as x, quadra_vec(b, quadra_model(o)) as y) z $$; "
                      "create or replace function quadra_similar(a rt, b rt) returns rt language sql stable as $$ select quadra_similar(a, b, null::rt) $$",
                      lit(x, v->model)));
  if (v->chunk_on)
    X0(x, "create or replace function quadra_vis_g() returns bigint[] language sql stable as $$ select nullif(current_setting('quadra.vis_g', true), '')::bigint[] $$; "
          "create or replace function quadra_vecs(r rt, m text) returns table (vec public.vector, sn text) language sql stable as $$ "
          "select v.vec::public.vector, null::text from term t join node_vec v on v.term = t.id and v.model = m where r.k in (1, 2) and t.h = sp_hash(r.k, r.v, r.dt, r.lang) "
          "union all select c.vec::public.vector, c.body from term t join chunk_vec c on c.term = t.id and c.model = m where r.k in (1, 2) and t.h = sp_hash(r.k, r.v, r.dt, r.lang) "
          "and exists (select 1 from quad_head q where q.s = c.term and q.p = c.p and q.o = c.o and (quadra_vis_g() is null or q.g = any(quadra_vis_g()))) "
          "union all select x.v, null::text from (select quadra_qvec(m, r.v) as v) x where r.k = 3 and x.v is not null $$; "
          "create or replace function quadra_similar(a rt, b rt, o rt) returns rt language sql stable as $$ "
          "select case when z.d is null then null::rt else row(3, (1 - z.d)::float8::text, " XSD_DOUBLE ", '')::rt end "
          "from (select min(x.vec operator(public.<=>) y.vec) as d from quadra_vecs(a, quadra_model(o)) x, quadra_vecs(b, quadra_model(o)) y) z $$; "
          "create or replace function quadra_snippet(a rt, b rt, o rt) returns rt language sql stable as $$ "
          "select case when z.sn is null then null::rt else row(3, z.sn, " XSD_STRING ", '')::rt end "
          "from (select coalesce(x.sn, y.sn) as sn from quadra_vecs(a, quadra_model(o)) x, quadra_vecs(b, quadra_model(o)) y order by x.vec operator(public.<=>) y.vec, 1 limit 1) z $$; "
          "create or replace function quadra_snippet(a rt, b rt) returns rt language sql stable as $$ select quadra_snippet(a, b, null::rt) $$");
  if (app->reader_role) X0(x, quadra_printf(A_, "grant select on node_vec, vec_model, vec_state, vec_graph, chunk_vec, chunk_src to %s", app->reader_role));
  if (v->autoidx) {
    v->running = 1;
    pthread_create(&v->th, 0, loop, app);
    if (v->chunk_on) {
      v->crun = 1;
      pthread_create(&v->cth, 0, cloop, app);
    }
  }
}

int quadra_vectors_chunks_on(quadra_app *app) { return app->vectors && app->vectors->chunk_on; }

void quadra_vectors_stop(quadra_app *app) {
  quadra_vectors *v = app->vectors;
  if (!v || !v->running) return;
  pthread_mutex_lock(&app->mu);
  v->running = 0;
  __atomic_store_n(&v->crun, 0, __ATOMIC_RELEASE);
  pthread_cond_broadcast(&app->cv);
  pthread_mutex_unlock(&app->mu);
  pthread_join(v->th, 0);
  if (v->chunk_on) pthread_join(v->cth, 0);
  v->running = 0;
}

#define TH_SQL "(select encode(sha256(convert_to(" BODY ", 'UTF8')), 'hex') from ix where ix.term = v.term)"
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
  quadra_arena outer = x->a;
  int batch = 0;
  if (setjmp(jb)) {
    x->jb = old;
    if (batch) {
      quadra_err keep = x->err;
      keep.extra = 0;
      quadra_arena_reset(&x->a);
      x->a = outer;
      x->err = keep;
    }
    set_error(v, quadra_printf(A_, "%.500s", x->err.msg));
    quadra_log(QUADRA_WARN, "embeddings: %s", x->err.msg);
    pthread_mutex_unlock(&v->sync_mu);
    quadra_rollback(x);
    return quadra_vectors_state(x);
  }
  x->jb = &jb;
  X(x, "delete from node_vec v where v.src = 0 and v.model = $1 and not exists (select 1 from ix where ix.term = v.term)", v->model);
  X0(x, "create temp table if not exists vec_in (term bigint, h text, vec public.vector)");
  long long n = 0;
  for (;;) {
    outer = x->a;
    memset(&x->a, 0, sizeof x->a);
    batch = 1;
    qj *part = Q(x, "select ix.term, " BODY " as body from ix left join node_vec v on v.term = ix.term and v.model = $1 "
                    "where v.term is null or (v.src = 0 and v.h <> encode(sha256(convert_to(" BODY ", 'UTF8')), 'hex')) limit $2",
                 v->model, quadra_i(x, v->queue));
    int k = qj_len(part);
    if (k) {
      const char **texts = quadra_alloc(A_, sizeof *texts * (size_t)k);
      float *vecs = quadra_alloc(A_, sizeof *vecs * (size_t)k * (size_t)v->dim);
      qj *r;
      QJ_EACH(i, r, part) texts[i] = qj_gs(r, "body");
      quadra_err e = {0};
      if (embed_texts(x, QUADRA_EMBED_DOCUMENT, texts, k, vecs, &e)) quadra_raise(x, 500, "%s", e.msg);
      quadra_buf cb = {0};
      quadra_copy_start(&cb);
      QJ_EACH(i, r, part) {
        char h[65];
        quadra_sha256_hex(texts[i], strlen(texts[i]), h);
        quadra_copy_row(&cb, 3);
        quadra_copy_int8(&cb, qj_gi(r, "term", 0));
        quadra_copy_text(&cb, h, 64);
        quadra_copy_vec(&cb, vecs + (size_t)i * (size_t)v->dim, v->dim);
      }
      X0(x, "truncate vec_in");
      int rc = quadra_copy_send(quadra_wr(x)->pg, "copy vec_in (term, h, vec) from stdin (format binary)", &cb, &e);
      quadra_buf_free(&cb);
      if (rc) quadra_raise(x, 500, "%s", e.msg);
      X(x, "insert into node_vec (term, model, h, src, vec) select term, $1, h, 0, vec from vec_in "
           "on conflict (term, model) do update set h = excluded.h, vec = excluded.vec where node_vec.src = 0",
        v->model);
      n += k;
    }
    quadra_arena_reset(&x->a);
    x->a = outer;
    batch = 0;
    if (!k) break;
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

typedef struct {
  quadra_buf *cb;
  long long term, p, o;
  int n;
} chunk_emit;

static void put_chunk(void *ctx, const char *s, size_t n) {
  chunk_emit *c = ctx;
  char h[65];
  quadra_sha256_hex(s, n, h);
  quadra_copy_row(c->cb, 6);
  quadra_copy_int8(c->cb, c->term);
  quadra_copy_int8(c->cb, c->p);
  quadra_copy_int8(c->cb, c->o);
  quadra_copy_int8(c->cb, c->n++);
  quadra_copy_text(c->cb, h, 64);
  quadra_copy_text(c->cb, s, n);
}

static void set_cerror(quadra_vectors *v, const char *m) {
  pthread_mutex_lock(&v->mu);
  free(v->cerror);
  v->cerror = m ? strdup(m) : 0;
  pthread_mutex_unlock(&v->mu);
}

qj *quadra_chunks_sync(quadra_ctx *x) {
  quadra_vectors *v = V(x);
  if (!v->chunk_on) return quadra_vectors_state(x);
  pthread_mutex_lock(&v->chunk_mu);
  jmp_buf jb, *old = x->jb;
  quadra_arena outer = x->a;
  int batch = 0;
  quadra_buf cb = {0};
  if (setjmp(jb)) {
    x->jb = old;
    quadra_buf_free(&cb);
    if (batch) {
      quadra_err keep = x->err;
      keep.extra = 0;
      quadra_arena_reset(&x->a);
      x->a = outer;
      x->err = keep;
    }
    set_cerror(v, quadra_printf(A_, "%.500s", x->err.msg));
    quadra_log(QUADRA_WARN, "chunks: %s", x->err.msg);
    pthread_mutex_unlock(&v->chunk_mu);
    quadra_rollback(x);
    return quadra_vectors_state(x);
  }
  x->jb = &jb;
  qj *ids = Q(x, "select coalesce(array_agg(t.id order by t.id), '{}')::text as a from term t join unnest($1::text[]) p(iri) on t.h = sp_hash(1, p.iri, '', '')",
              quadra_pg_array(A_, v->cprops));
  const char *pa = qj_gs(qj_at(ids, 0), "a") ? qj_gs(qj_at(ids, 0), "a") : "{}";
  X(x, "delete from chunk_vec c where c.src = 0 and (c.model <> $1 or not (c.p = any($2::bigint[])))", v->model, pa);
  X(x, "delete from chunk_src c where c.cfg <> 'import' and (c.model <> $1 or not (c.p = any($2::bigint[])))", v->model, pa);
  X0(x, "delete from chunk_vec c where not exists (select 1 from quad_head q where q.s = c.term and q.p = c.p and q.o = c.o)");
  X0(x, "delete from chunk_src c where not exists (select 1 from quad_head q where q.s = c.term and q.p = c.p and q.o = c.o)");
  X0(x, "create temp table if not exists chunk_in (term bigint, p bigint, o bigint, n bigint, h text, body text, vec public.vector); "
        "create temp table if not exists chunk_new (h text, vec public.vector)");
  long long made = 0;
  for (;;) {
    outer = x->a;
    memset(&x->a, 0, sizeof x->a);
    batch = 1;
    qj *part = Q(x, "select q.s, q.p, q.o, t.lex from quad_head q join term t on t.id = q.o and t.kind = 3 where q.p = any($2::bigint[]) "
                    "and not exists (select 1 from chunk_src c where c.term = q.s and c.p = q.p and c.o = q.o and c.model = $1 and (c.cfg = $3 or c.cfg = 'import')) "
                    "group by q.s, q.p, q.o, t.lex limit $4",
                 v->model, pa, v->ccfg, quadra_i(x, v->cvals));
    int k = qj_len(part);
    if (k) {
      quadra_copy_start(&cb);
      qj *r;
      QJ_EACH(i, r, part) {
        chunk_emit ce = {&cb, qj_gi(r, "s", 0), qj_gi(r, "p", 0), qj_gi(r, "o", 0), 0};
        split_text(qj_gs(r, "lex"), v->csize, v->coverlap, v->cwhole, put_chunk, &ce);
        if (!ce.n) {
          quadra_copy_row(&cb, 6);
          quadra_copy_int8(&cb, ce.term);
          quadra_copy_int8(&cb, ce.p);
          quadra_copy_int8(&cb, ce.o);
          quadra_copy_int8(&cb, -1);
          quadra_copy_text(&cb, "", 0);
          quadra_copy_text(&cb, "", 0);
        }
      }
      quadra_err e = {0};
      X0(x, "truncate chunk_in; truncate chunk_new");
      int rc = quadra_copy_send(quadra_wr(x)->pg, "copy chunk_in (term, p, o, n, h, body) from stdin (format binary)", &cb, &e);
      quadra_buf_free(&cb);
      if (rc) quadra_raise(x, 500, "%s", e.msg);
      X(x, "update chunk_in i set vec = c.vec from (select distinct on (h) h, vec from chunk_vec where model = $1 and h in (select h from chunk_in where n >= 0)) c where c.h = i.h",
        v->model);
      qj *need = Q0(x, "select h, min(body) as body from chunk_in where vec is null and n >= 0 group by h");
      int nn = qj_len(need);
      if (nn) {
        const char **texts = quadra_alloc(A_, sizeof *texts * (size_t)nn);
        float *vecs = quadra_alloc(A_, sizeof *vecs * (size_t)nn * (size_t)v->dim);
        QJ_EACH(i, r, need) texts[i] = qj_gs(r, "body");
        if (embed_chunks(x, texts, nn, vecs, &e)) quadra_raise(x, 500, "%s", e.msg);
        quadra_copy_start(&cb);
        QJ_EACH(i, r, need) {
          quadra_copy_row(&cb, 2);
          quadra_copy_text(&cb, qj_gs(r, "h"), strlen(qj_gs(r, "h")));
          quadra_copy_vec(&cb, vecs + (size_t)i * (size_t)v->dim, v->dim);
        }
        rc = quadra_copy_send(quadra_wr(x)->pg, "copy chunk_new (h, vec) from stdin (format binary)", &cb, &e);
        quadra_buf_free(&cb);
        if (rc) quadra_raise(x, 500, "%s", e.msg);
        X0(x, "update chunk_in i set vec = n.vec from chunk_new n where n.h = i.h and i.vec is null");
      }
      quadra_begin(x);
      X(x, "delete from chunk_vec c using (select distinct term, p, o from chunk_in) z where c.term = z.term and c.p = z.p and c.o = z.o and c.model = $1 and c.src = 0", v->model);
      X(x, "insert into chunk_vec (term, p, o, model, n, h, body, src, vec) select term, p, o, $1, n, h, body, 0, vec from chunk_in where n >= 0 and vec is not null "
           "and not exists (select 1 from chunk_src s where s.term = chunk_in.term and s.p = chunk_in.p and s.o = chunk_in.o and s.model = $1 and s.cfg = 'import')",
        v->model);
      X(x, "insert into chunk_src (term, p, o, model, cfg) select distinct term, p, o, $1, $2 from chunk_in on conflict (term, p, o, model) do update set cfg = excluded.cfg "
           "where chunk_src.cfg <> 'import'",
        v->model, v->ccfg);
      quadra_commit(x);
      made += nn;
    }
    quadra_arena_reset(&x->a);
    x->a = outer;
    batch = 0;
    if (!k) break;
  }
  long long total = qj_gi(Q1(x, "select count(*) as n from chunk_vec where model = $1", v->model), "n", 0);
  x->jb = old;
  pthread_mutex_lock(&v->mu);
  v->chunks = total;
  v->chunked += made;
  free(v->cerror);
  v->cerror = 0;
  pthread_mutex_unlock(&v->mu);
  pthread_mutex_unlock(&v->chunk_mu);
  return quadra_vectors_state(x);
}

static void *cloop(void *arg) {
  quadra_app *app = arg;
  quadra_vectors *v = app->vectors;
  quadra_ctx x;
  quadra_ctx_init(&x, app);
  long long seq = -1;
  while (__atomic_load_n(&v->crun, __ATOMIC_ACQUIRE) && !app->stopping) {
    jmp_buf jb;
    x.jb = &jb;
    if (!setjmp(jb)) quadra_chunks_sync(&x);
    quadra_ctx_reset(&x);
    quadra_wait_seq(app, &seq, 1, 60000, &v->crun);
  }
  quadra_ctx_free(&x);
  return 0;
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
  if (v->chunk_on) {
    qj *c = qj_obj(A_), *pr = qj_arr(A_), *pi;
    QJ_EACH(i, pi, v->cprops) qj_push(pr, qj_str(A_, qj_s(pi)));
    qj_set(c, "properties", pr);
    qj_set(c, "size", qj_int(A_, v->csize));
    qj_set(c, "overlap", qj_int(A_, v->coverlap));
    qj_set(c, "whole", qj_int(A_, v->cwhole));
    qj_set(c, "url", qj_str(A_, v->chunk_url));
    qj_set(c, "chunks", qj_int(A_, v->chunks));
    qj_set(c, "embedded", qj_int(A_, v->chunked));
    qj_set(c, "error", v->cerror ? qj_str(A_, v->cerror) : qj_null(A_));
    qj_set(o, "chunks", c);
  }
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
    if (c == '<') {
      size_t j = i + 1;
      while (j < n && t[j] != '>' && !isspace((unsigned char)t[j])) j++;
      if (j < n && t[j] == '>') {
        i = j + 1;
        continue;
      }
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

static void use_model(quadra_ctx *x, qj *models, const char *m) {
  if (models && !qj_has_str(models, m)) qj_push(models, qj_str(A_, m));
}

static void query_calls(quadra_ctx *x, const char *text, const char *model, qj *want, qj *ks, qj *models) {
  size_t n = strlen(text);
  for (int pass = 0; pass < 2; pass++) {
    qj *names = call_names(x, text, pass ? QUADRA_FN_KNN : QUADRA_FN_SIMILAR), *nm;
    if (!pass && V(x)->chunk_on) {
      qj *more = call_names(x, text, QUADRA_FN_SNIPPET), *mm;
      QJ_EACH(k, mm, more) qj_push(names, mm);
    }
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
        use_model(x, models, mo);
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
        use_model(x, models, mo);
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

static float to_f4(double d);

static const char *query_vec(quadra_ctx *x, const char *model, const char *s) {
  const char *p = s;
  while (isspace((unsigned char)*p)) p++;
  if (*p != '[') return 0;
  quadra_vectors *v = V(x);
  quadra_err e = {0};
  qj *a = qj_parse(A_, s, strlen(s), &e);
  int ok = qj_is(a, QJ_ARR) && a->n > 0;
  for (int i = 0; ok && i < a->n; i++)
    if (a->v[i]->t != QJ_INT && a->v[i]->t != QJ_NUM) ok = 0;
  if (!ok) quadra_raise(x, 400, "query vector must be a JSON array of numbers, e.g. \"[0.12, -0.5, ...]\"");
  if (a->n != v->dim) quadra_raise(x, 400, "query vector has %d numbers; model %s takes %d", a->n, model, v->dim);
  float *f = quadra_alloc(A_, sizeof *f * (size_t)a->n);
  int nz = 0;
  for (int i = 0; i < a->n; i++) {
    nz |= (f[i] = to_f4(qj_d(a->v[i]))) != 0;
    if (!(fabsf(f[i]) <= HALF_MAX)) quadra_raise(x, 400, "query vector numbers must be within -65504 and 65504");
  }
  if (!nz) quadra_raise(x, 400, "query vector is all zeros");
  return vec_lit(x, f, a->n);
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

void quadra_vectors_gate(quadra_ctx *x, quadra_conn *c, const char *text, const qj *person, const char *allow_sql, int acl_all) {
  quadra_vectors *v = V(x);
  if (!v || !v->on || !person || acl_all || !allow_sql || (!strstr(text, "similar") && !strstr(text, "knn") && !strstr(text, "snippet"))) return;
  qj *models = qj_arr(A_), *m;
  query_calls(x, text, v->model, qj_arr(A_), qj_arr(A_), models);
  QJ_EACH(i, m, models) {
    quadra_err e = {0};
    const char *p[1] = {qj_s(m)};
    qj *r = quadra_exec(A_, c->pg, quadra_printf(A_, "select exists (select 1 from vec_graph vg where vg.model = $1 and vg.g in (%s)) as y", allow_sql), 1, p, &e);
    if (!r) quadra_raise(x, 500, "%s", e.msg);
    if (!qj_gb(qj_at(r, 0), "y")) quadra_raise(x, 403, "no readable graphs have vectors for model %s", qj_s(m));
  }
}

qj *quadra_vectors_settings(quadra_ctx *x, const char *text, const qj *person) {
  quadra_vectors *v = V(x);
  qj *out = qj_arr(A_);
  if (!v || !v->on || (!strstr(text, "similar") && !strstr(text, "knn") && !strstr(text, "snippet"))) return out;
  qj *want = qj_arr(A_), *ks = qj_arr(A_);
  query_calls(x, text, v->model, want, ks, 0);
  qj *uniq = qj_arr(A_), *keys = qj_arr(A_), *w;
  QJ_EACH(i, w, want) {
    const char *k = quadra_printf(A_, "%s\n%s", qj_s(qj_at(w, 0)), qj_s(qj_at(w, 1)));
    if (qj_has_str(keys, k)) continue;
    qj_push(keys, qj_str(A_, k));
    qj_push(uniq, w);
  }
  qj *vecs = qj_obj(A_), *need = qj_arr(A_), *k;
  QJ_EACH(i, k, keys) {
    const char *c = query_vec(x, qj_s(qj_at(uniq->v[i], 0)), qj_s(qj_at(uniq->v[i], 1)));
    if (!c) c = cache_get(v, qj_s(k), A_);
    if (c) qj_set(vecs, qj_s(k), qj_str(A_, c));
    else qj_push(need, qj_int(A_, i));
  }
  if (need->n) {
    if (!*v->url && !x->app->embedder) quadra_raise(x, 400, "embeddings: ValueError: embeddings have no model_path or url in the config, so text queries cannot be embedded; compare nodes instead");
    int nn = need->n;
    const char **texts = quadra_alloc(A_, sizeof *texts * (size_t)nn);
    float *vv = quadra_alloc(A_, sizeof *vv * (size_t)nn * (size_t)v->dim);
    for (int i = 0; i < nn; i++) texts[i] = qj_s(qj_at(uniq->v[qj_i(need->v[i])], 1));
    quadra_err e = {0};
    __atomic_add_fetch(&v->qbusy, 1, __ATOMIC_ACQ_REL);
    int erc = embed_texts(x, QUADRA_EMBED_QUERY, texts, nn, vv, &e);
    __atomic_sub_fetch(&v->qbusy, 1, __ATOMIC_ACQ_REL);
    if (erc) quadra_raise(x, 400, "embeddings: %.480s", e.msg);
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
    if (person && (x->vis_asof || qj_len(x->vis_hide))) {
      p = qj_arr(A_);
      qj_push(p, qj_str(A_, "quadra.knn_pre"));
      qj_push(p, qj_str(A_, quadra_i(x, v->exact_below)));
      qj_push(out, p);
    }
  }
  if (v->chunk_on && person) {
    qj *p = qj_arr(A_);
    qj_push(p, qj_str(A_, "quadra.vis_g"));
    qj_push(p, qj_str(A_, quadra_vis_ids(x, person)));
    qj_push(out, p);
  }
  return out;
}

static int bad_node(const char *s) {
  if (!s || !*s) return 1;
  for (; *s; s++)
    if (strchr("<> \"{}|\\^`\n", *s)) return 1;
  return 0;
}

typedef struct {
  long long inserted, updated, unchanged, rejected, good, imp;
  quadra_arena *outer;
  qj *errors;
  quadra_buf cb;
  float *fv;
  int chunks;
  long long values;
} vload;

static float to_f4(double d) {
  float f = (float)d;
  if ((double)f == d || isnan(d) || isinf(d)) return f;
  float o = nextafterf(f, d > (double)f ? INFINITY : -INFINITY);
  if (isinf(o) || ((double)f + (double)o) / 2 != d) return f;
  char t[40];
  return strtof(qj_num_text(t, d), 0);
}

static void add_row(quadra_ctx *x, quadra_arena *a, const qj *r, long long row, vload *t) {
  quadra_vectors *v = V(x);
  const char *node = qj_gs(r, "node"), *h = t->chunks ? qj_gs(r, "text") : qj_gs(r, "hash"), *prop = qj_gs(r, "property");
  qj *vec = qj_get(r, "vector");
  qj *b = 0;
  if (t->chunks && bad_node(prop) && !bad_node(node)) {
    b = qj_obj(a);
    qj_set(b, "row", qj_int(a, row));
    qj_set(b, "node", qj_str(a, node));
    qj_set(b, "error", qj_str(a, "property must be an IRI"));
  } else if (bad_node(node)) {
    b = qj_obj(a);
    qj_set(b, "row", qj_int(a, row));
    qj_set(b, "error", qj_str(a, "node must be an IRI"));
  } else if (!h || !*h) {
    b = qj_obj(a);
    qj_set(b, "row", qj_int(a, row));
    qj_set(b, "node", qj_str(a, node));
    qj_set(b, "error", qj_str(a, t->chunks ? "text is required" : "hash is required"));
  } else {
    int ok = qj_is(vec, QJ_ARR) && vec->n == v->dim;
    for (int k = 0; ok && k < vec->n; k++)
      if ((vec->v[k]->t != QJ_INT && vec->v[k]->t != QJ_NUM) || !(fabs(qj_d(vec->v[k])) <= HALF_MAX)) ok = 0;
    if (!ok) {
      b = qj_obj(a);
      qj_set(b, "row", qj_int(a, row));
      qj_set(b, "node", qj_str(a, node));
      qj_set(b, "error", qj_strf(a, "vector must be %d numbers within -65504 and 65504", v->dim));
    } else {
      if (!t->good) quadra_copy_start(&t->cb);
      for (int k = 0; k < vec->n; k++) t->fv[k] = to_f4(qj_d(vec->v[k]));
      quadra_copy_row(&t->cb, t->chunks ? 5 : 4);
      quadra_copy_text(&t->cb, node, strlen(node));
      if (t->chunks) quadra_copy_text(&t->cb, prop, strlen(prop));
      quadra_copy_text(&t->cb, h, strlen(h));
      quadra_copy_int8(&t->cb, row);
      quadra_copy_vec(&t->cb, t->fv, v->dim);
      t->good++;
    }
  }
  if (b) {
    t->rejected++;
    if (t->errors->n < 50) qj_push(t->errors, qj_copy(t->outer, b));
  }
}

static void flush_chunks(quadra_ctx *x, const char *model, vload *t) {
  quadra_begin(x);
  X0(x, "create temp table if not exists chunk_load (iri text, prop text, body text, n bigint, vec public.vector); "
        "create temp table if not exists chunk_lm (term bigint, p bigint, o bigint, n bigint, body text, h text, vec public.vector, iri text); truncate chunk_load; truncate chunk_lm");
  quadra_err e = {0};
  int rc = quadra_copy_send(quadra_wr(x)->pg, "copy chunk_load (iri, prop, body, n, vec) from stdin (format binary)", &t->cb, &e);
  t->cb.n = 0;
  t->good = 0;
  if (rc) quadra_raise(x, 400, "%s", e.msg);
  X0(x, "insert into chunk_lm select t.id, pt.id, (select q.o from quad_head q join term ot on ot.id = q.o and ot.kind = 3 where q.s = t.id and q.p = pt.id "
        "and (position(l.body in ot.lex) > 0 or position(regexp_replace(l.body, '\\s+', ' ', 'g') in regexp_replace(ot.lex, '\\s+', ' ', 'g')) > 0) order by q.o limit 1), "
        "l.n, l.body, encode(sha256(convert_to(l.body, 'UTF8')), 'hex'), l.vec, l.iri from chunk_load l "
        "left join term t on t.h = sp_hash(1, l.iri, '', '') left join term pt on pt.h = sp_hash(1, l.prop, '', '')");
  qj *bad = Q0(x, "select n, iri from chunk_lm where o is null order by n"), *r;
  QJ_EACH(i, r, bad) {
    t->rejected++;
    if (t->errors->n >= 50) continue;
    qj *b = qj_obj(t->outer);
    qj_set(b, "row", qj_int(t->outer, qj_gi(r, "n", 0)));
    qj_set(b, "node", qj_str(t->outer, qj_gs(r, "iri")));
    qj_set(b, "error", qj_str(t->outer, "text is not part of any value of that property on that node"));
    qj_push(t->errors, b);
  }
  X(x, "delete from chunk_vec c using (select distinct term, p, o from chunk_lm where o is not null) z where c.term = z.term and c.p = z.p and c.o = z.o "
       "and c.model = $1 and (c.src = 0 or c.imp is distinct from $2::bigint)",
    model, quadra_i(x, t->imp));
  qj *got = Q1(x, "with w as (insert into chunk_vec (term, p, o, model, n, h, body, src, imp, vec) select z.term, z.p, z.o, $1, "
                  "coalesce((select max(c.n) + 1 from chunk_vec c where c.term = z.term and c.p = z.p and c.o = z.o and c.model = $1), 0) "
                  "+ (row_number() over (partition by z.term, z.p, z.o order by z.n))::int - 1, z.h, z.body, 1, $2::bigint, z.vec from chunk_lm z where z.o is not null returning 1) "
                  "select (select count(*) from w) as n, (select count(*) from (select distinct term, p, o from chunk_lm where o is not null) d) as vals",
               model, quadra_i(x, t->imp));
  X(x, "insert into chunk_src (term, p, o, model, cfg) select distinct term, p, o, $1, 'import' from chunk_lm where o is not null "
       "on conflict (term, p, o, model) do update set cfg = 'import'",
    model);
  quadra_commit(x);
  t->inserted += qj_gi(got, "n", 0);
  t->values += qj_gi(got, "vals", 0);
}

static void flush_rows(quadra_ctx *x, const char *model, vload *t) {
  if (!t->good) return;
  if (t->chunks) {
    flush_chunks(x, model, t);
    return;
  }
  quadra_begin(x);
  X0(x, "create temp table if not exists vec_load (iri text, h text, n bigint, vec public.vector)");
  X0(x, "truncate vec_load");
  quadra_err e = {0};
  int rc = quadra_copy_send(quadra_wr(x)->pg, "copy vec_load (iri, h, n, vec) from stdin (format binary)", &t->cb, &e);
  t->cb.n = 0;
  t->good = 0;
  if (rc) quadra_raise(x, 400, "%s", e.msg);
  X0(x, "insert into term (id, kind, lex, lang, h) select nextval('term_seq'), 1, x, '', sp_hash(1, x, '', '') from (select distinct iri as x from vec_load) z "
        "where not exists (select 1 from term t where t.h = sp_hash(1, z.x, '', '')) on conflict (h) do nothing");
  qj *got = Q10(x, quadra_printf(A_, "with w as (insert into node_vec (term, model, h, src, vec, imp, th) select v.term, %s, v.h, 1, v.vec, %lld, " TH_SQL " "
                                     "from (select distinct on (t.id) t.id as term, z.h, z.vec from vec_load z join term t on t.h = sp_hash(1, z.iri, '', '') order by t.id, z.n desc) v "
                                     "on conflict (term, model) do update set h = excluded.h, vec = excluded.vec, src = excluded.src, imp = excluded.imp, th = excluded.th "
                                     "where node_vec.h <> excluded.h or node_vec.src <> excluded.src returning (xmax = 0) as ins) "
                                     "select count(*) filter (where ins) as ins, count(*) as n, (select count(distinct iri) from vec_load) as uniq from w",
                                 lit(x, model), t->imp));
  quadra_commit(x);
  long long ins = qj_gi(got, "ins", 0), n = qj_gi(got, "n", 0);
  t->inserted += ins;
  t->updated += n - ins;
  t->unchanged += qj_gi(got, "uniq", 0) - n;
}

static qj *load_lines(quadra_ctx *x, int chunks, const char *model, const char *author, const char *source, long (*next)(void *ctx, char *buf, size_t n), void *ctx);

qj *quadra_vectors_load_lines(quadra_ctx *x, const char *model, const char *author, const char *source, long (*next)(void *ctx, char *buf, size_t n), void *ctx) {
  return load_lines(x, 0, model, author, source, next, ctx);
}

qj *quadra_chunks_load_lines(quadra_ctx *x, const char *model, const char *author, const char *source, long (*next)(void *ctx, char *buf, size_t n), void *ctx) {
  if (!V(x)->chunk_on) quadra_raise(x, 400, "embeddings.chunks is not in the config");
  return load_lines(x, 1, model, author, source, next, ctx);
}

static qj *load_lines(quadra_ctx *x, int chunks, const char *model, const char *author, const char *source, long (*next)(void *ctx, char *buf, size_t n), void *ctx) {
  quadra_vectors *v = V(x);
  if (!v->on) quadra_raise(x, 400, "embeddings are off in the config");
  int ok = model && *model && strlen(model) <= 200;
  for (const char *p = model; ok && *p; p++)
    if (!(namechar(*p) || strchr(".:/@+-", *p))) ok = 0;
  if (!ok) quadra_raise(x, 400, "model must be 1-200 characters of letters, digits and . : / @ + - _");
  vload t = {0};
  t.chunks = chunks;
  t.imp = qj_gi(Q1(x, "insert into vec_import (model, author, source, at) values ($1, $2, $3, $4::timestamptz) returning id", model, author ? author : "",
                   source ? source : "", quadra_now(x)),
                "id", 0);
  t.outer = A_;
  t.errors = qj_arr(A_);
  t.fv = quadra_alloc(A_, sizeof *t.fv * (size_t)v->dim);
  long long received = 0;
  quadra_buf line = {0};
  quadra_arena la = {0};
  jmp_buf jb, *old = x->jb;
  if (setjmp(jb)) {
    quadra_buf_free(&line);
    quadra_buf_free(&t.cb);
    quadra_arena_reset(&la);
    x->jb = old;
    quadra_reraise(x);
  }
  x->jb = &jb;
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
      size_t a0 = start, a1 = i;
      start = i + 1;
      while (a0 < a1 && isspace((unsigned char)line.p[a0])) a0++;
      while (a1 > a0 && isspace((unsigned char)line.p[a1 - 1])) a1--;
      if (a0 == a1) continue;
      quadra_err e;
      qj *row = qj_parse(&la, line.p + a0, a1 - a0, &e);
      if (!row || row->t != QJ_OBJ) {
        row = qj_obj(&la);
        qj_set(row, "node", qj_null(&la));
      }
      add_row(x, &la, row, received, &t);
      quadra_arena_reset(&la);
      received++;
      if (t.good >= 2000) flush_rows(x, model, &t);
    }
    memmove(line.p, line.p + start, line.n - start);
    line.n -= start;
  }
  quadra_buf_free(&line);
  flush_rows(x, model, &t);
  quadra_buf_free(&t.cb);
  x->jb = old;
  X(x, "update vec_import set received = $2, inserted = $3, updated = $4, unchanged = $5, rejected = $6 where id = $1", quadra_i(x, t.imp), quadra_i(x, received),
    quadra_i(x, t.inserted), quadra_i(x, t.updated), quadra_i(x, t.unchanged), quadra_i(x, t.rejected));
  qj *tot = qj_obj(A_);
  qj_set(tot, "import", qj_int(A_, t.imp));
  qj_set(tot, "model", qj_str(A_, model));
  qj_set(tot, "received", qj_int(A_, received));
  qj_set(tot, "inserted", qj_int(A_, t.inserted));
  qj_set(tot, "updated", qj_int(A_, t.updated));
  qj_set(tot, "unchanged", qj_int(A_, t.unchanged));
  qj_set(tot, "rejected", qj_int(A_, t.rejected));
  qj_set(tot, "errors", t.errors);
  if (chunks) qj_set(tot, "values", qj_int(A_, t.values));
  ensure_index(x, model);
  X0(x, chunks ? "analyze chunk_vec" : "analyze node_vec");
  return tot;
}

qj *quadra_vectors_models(quadra_ctx *x) {
  return Q0(x, "select m.model, m.dim, count(v.term) as vectors, count(v.term) filter (where v.src = 1) as loaded, "
               "count(v.term) filter (where v.th is not null and v.th is distinct from " TH_SQL ") as stale from vec_model m left join node_vec v on v.model = m.model "
               "group by m.model, m.dim order by m.model");
}

qj *quadra_vectors_hashes(quadra_ctx *x, const char *model, const char *after, long long size) {
  return Q(x, "select t.lex as node, v.h as hash, (v.th is not null and v.th is distinct from " TH_SQL ") as stale from node_vec v join term t on t.id = v.term where v.model = $1 and ($2::text is null or t.lex > $2) order by t.lex limit $3",
           model, after, quadra_i(x, size));
}

long long quadra_vectors_drop(quadra_ctx *x, const char *model, const qj *nodes) {
  long long n = 0;
  if (V(x)->chunk_on) {
    if (qj_len(nodes)) {
      X(x, "delete from chunk_vec c using term t where t.id = c.term and c.model = $1 and c.src = 1 and t.h = any(select sp_hash(1, x, '', '') from unnest($2::text[]) x)", model,
        quadra_pg_array(A_, nodes));
      X(x, "delete from chunk_src c using term t where t.id = c.term and c.model = $1 and c.cfg = 'import' and t.h = any(select sp_hash(1, x, '', '') from unnest($2::text[]) x)",
        model, quadra_pg_array(A_, nodes));
    } else {
      X(x, "delete from chunk_vec where model = $1 and src = 1", model);
      X(x, "delete from chunk_src where model = $1 and cfg = 'import'", model);
    }
  }
  if (qj_len(nodes))
    n = qj_len(Q(x, "delete from node_vec v using term t where t.id = v.term and v.model = $1 and v.src = 1 and t.h = any(select sp_hash(1, x, '', '') from unnest($2::text[]) x) "
                    "returning v.term", model, quadra_pg_array(A_, nodes)));
  else
    n = qj_len(Q(x, "delete from node_vec where model = $1 and src = 1 returning term", model));
  if (n) prune_indexes(x, model);
  return n;
}
