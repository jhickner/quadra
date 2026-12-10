#include "app.h"
#include "auth.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>

#include "assets.h"
#include "catalog.h"
#include "counts.h"
#include "endpoint.h"
#include "ix.h"
#include "ontology.h"
#include "rules.h"
#include "vectors.h"

const quadra_asset *quadra_asset_get(const char *name) {
  for (const quadra_asset *a = quadra_assets; a->name; a++)
    if (!strcmp(a->name, name)) return a;
  return 0;
}

typedef struct qc_ent {
  char *key, *json;
  struct qc_ent *next;
} qc_ent;

typedef struct qi_ent {
  char *key;
  quadra_idrows r;
  size_t bytes;
  struct qi_ent *next;
} qi_ent;

struct quadra_qcache {
  pthread_mutex_t mu;
  qc_ent *head;
  int n;
  qi_ent *ids;
  int nids;
  size_t ibytes;
};

static void qi_free(qi_ent *e) {
  free(e->key);
  quadra_idrows_free(&e->r);
  free(e);
}

quadra_qcache *quadra_qcache_new(void) {
  quadra_qcache *q = calloc(1, sizeof *q);
  if (!q) abort();
  pthread_mutex_init(&q->mu, 0);
  return q;
}

void quadra_qcache_clear(quadra_app *app) {
  quadra_qcache *q = app->qcache;
  pthread_mutex_lock(&q->mu);
  while (q->head) {
    qc_ent *n = q->head->next;
    free(q->head->key);
    free(q->head->json);
    free(q->head);
    q->head = n;
  }
  q->n = 0;
  while (q->ids) {
    qi_ent *n = q->ids->next;
    qi_free(q->ids);
    q->ids = n;
  }
  q->nids = 0;
  q->ibytes = 0;
  pthread_mutex_unlock(&q->mu);
  pthread_mutex_lock(&app->mu);
  app->vis.gen++;
  for (int i = 0; i < 8; i++) {
    free(app->vis.e[i].arr);
    memset(&app->vis.e[i], 0, sizeof app->vis.e[i]);
  }
  pthread_mutex_unlock(&app->mu);
}

int quadra_qcache_ids_page(quadra_app *app, const char *key, long long from, long long to, quadra_arena *a, quadra_idrows *out) {
  quadra_qcache *q = app->qcache;
  int hit = 0;
  pthread_mutex_lock(&q->mu);
  for (qi_ent **pp = &q->ids; *pp; pp = &(*pp)->next)
    if (!strcmp((*pp)->key, key)) {
      qi_ent *e = *pp;
      quadra_idrows_slice(a, &e->r, from, to, out);
      *pp = e->next;
      e->next = q->ids;
      q->ids = e;
      hit = 1;
      break;
    }
  pthread_mutex_unlock(&q->mu);
  return hit;
}

void quadra_qcache_ids_put(quadra_app *app, const char *key, quadra_idrows *r) {
  quadra_qcache *q = app->qcache;
  size_t bytes = sizeof(qi_ent) + strlen(key) + (size_t)(r->n * r->ncols) * (sizeof(long long) + (r->txt ? sizeof(char *) : 0));
  for (long long i = 0; r->txt && i < r->n * r->ncols; i++)
    if (r->txt[i]) bytes += strlen(r->txt[i]) + 1;
  if (bytes > (32u << 20)) {
    quadra_idrows_free(r);
    return;
  }
  qi_ent *e = calloc(1, sizeof *e);
  if (!e || !(e->key = strdup(key))) abort();
  e->r = *r;
  e->bytes = bytes;
  memset(r, 0, sizeof *r);
  pthread_mutex_lock(&q->mu);
  for (qi_ent **pp = &q->ids; *pp;)
    if (!strcmp((*pp)->key, key)) {
      qi_ent *d = *pp;
      *pp = d->next;
      q->ibytes -= d->bytes;
      q->nids--;
      qi_free(d);
    } else pp = &(*pp)->next;
  e->next = q->ids;
  q->ids = e;
  q->nids++;
  q->ibytes += bytes;
  while (q->ids->next && (q->nids > 64 || q->ibytes > (128u << 20))) {
    qi_ent **pp = &q->ids;
    while ((*pp)->next) pp = &(*pp)->next;
    q->ibytes -= (*pp)->bytes;
    q->nids--;
    qi_free(*pp);
    *pp = 0;
  }
  pthread_mutex_unlock(&q->mu);
}

qj *quadra_qcache_get(quadra_app *app, const char *key, quadra_arena *a) {
  quadra_qcache *q = app->qcache;
  qj *v = 0;
  pthread_mutex_lock(&q->mu);
  for (qc_ent *e = q->head; e; e = e->next)
    if (!strcmp(e->key, key)) {
      quadra_err er;
      v = qj_parse(a, e->json, strlen(e->json), &er);
      break;
    }
  pthread_mutex_unlock(&q->mu);
  return v;
}

void quadra_qcache_put(quadra_app *app, const char *key, const qj *v) {
  quadra_qcache *q = app->qcache;
  quadra_arena t = {0};
  char *j = qj_text(&t, v);
  if (strlen(j) > (4 << 20)) {
    quadra_arena_reset(&t);
    return;
  }
  qc_ent *e = calloc(1, sizeof *e);
  if (!e) abort();
  e->key = strdup(key);
  e->json = strdup(j);
  quadra_arena_reset(&t);
  pthread_mutex_lock(&q->mu);
  if (q->n >= 256) {
    qc_ent **pp = &q->head;
    while (*pp && (*pp)->next) pp = &(*pp)->next;
    if (*pp) {
      free((*pp)->key);
      free((*pp)->json);
      free(*pp);
      *pp = 0;
      q->n--;
    }
  }
  e->next = q->head;
  q->head = e;
  q->n++;
  pthread_mutex_unlock(&q->mu);
}

_Noreturn void quadra_reraise(quadra_ctx *x) {
  if (!x->jb) {
    fprintf(stderr, "%s\n", x->err.msg);
    exit(1);
  }
  longjmp(*x->jb, 1);
}

_Noreturn void quadra_raise(quadra_ctx *x, int status, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(x->err.msg, sizeof x->err.msg, fmt, ap);
  va_end(ap);
  x->err.status = status;
  x->err.extra = 0;
  quadra_reraise(x);
}

_Noreturn void quadra_raise_extra(quadra_ctx *x, int status, qj *extra, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(x->err.msg, sizeof x->err.msg, fmt, ap);
  va_end(ap);
  x->err.status = status;
  x->err.extra = extra;
  quadra_reraise(x);
}

const char *quadra_i(quadra_ctx *x, long long v) { return quadra_printf(&x->a, "%lld", v); }

const char *quadra_param(quadra_params *p, const char *v) {
  if (p->n >= 256) abort();
  p->v[p->n++] = v;
  return quadra_printf(p->a, "$%d", p->n);
}

qj *quadra_qp(quadra_ctx *x, const char *sql, const quadra_params *p) { return quadra_q(x, sql, p->n, p->v); }

static const char *ro_opts(quadra_app *app) { return app->read_opts; }

static quadra_conn *open_conn(quadra_ctx *x, int ro) {
  quadra_app *app = x->app;
  quadra_conn_opts o = {ro ? app->read_url : app->db_url, 0, ro ? ro_opts(app) : 0, ro};
  quadra_err e = {0};
  quadra_conn *c = quadra_conn_open(&o, 0, &e);
  if (!c) quadra_raise(x, 503, "%s", e.msg);
  if (quadra_conn_use(c, app->schema, app->fns, app->knn_sql ? "urn:quadra:knn" : 0, app->knn_sql, &e)) {
    quadra_conn_close(c);
    quadra_raise(x, 503, "%s", e.msg);
  }
  return c;
}

quadra_conn *quadra_wr(quadra_ctx *x) {
  if (x->wr && !quadra_conn_ok(x->wr)) {
    quadra_conn_close(x->wr);
    x->wr = 0;
  }
  if (!x->wr) x->wr = open_conn(x, 0);
  else if (x->app->fns && x->wr->fns != x->app->fns) {
    quadra_err e = {0};
    if (quadra_conn_use(x->wr, x->app->schema, x->app->fns, x->app->knn_sql ? "urn:quadra:knn" : 0, x->app->knn_sql, &e)) quadra_raise(x, 503, "%s", e.msg);
  }
  return x->wr;
}

quadra_conn *quadra_ro(quadra_ctx *x) {
  if (x->ro && !quadra_conn_ok(x->ro)) {
    quadra_conn_close(x->ro);
    x->ro = 0;
  }
  if (!x->ro) x->ro = open_conn(x, 1);
  else if (x->app->fns && x->ro->fns != x->app->fns) {
    quadra_err e = {0};
    if (quadra_conn_use(x->ro, x->app->schema, x->app->fns, x->app->knn_sql ? "urn:quadra:knn" : 0, x->app->knn_sql, &e)) quadra_raise(x, 503, "%s", e.msg);
  }
  pthread_mutex_lock(&x->app->mu);
  long long g = x->app->lsn.live ? x->app->lsn.gen : -1;
  pthread_mutex_unlock(&x->app->mu);
  if (g < 0 || x->ro->sgen != g) {
    spg_flush(x->ro->g);
    x->ro->sgen = g;
  }
  return x->ro;
}

qj *quadra_q(quadra_ctx *x, const char *sql, int n, const char *const *params) {
  quadra_conn *c = quadra_wr(x);
  quadra_err e = {0};
  qj *r = quadra_exec(&x->a, c->pg, sql, n, params, &e);
  if (!r) {
    if (PQstatus(c->pg) != CONNECTION_OK) {
      quadra_conn_close(x->wr);
      x->wr = 0;
    }
    quadra_raise(x, 500, "%s", e.msg);
  }
  return r;
}

qj *quadra_q1(quadra_ctx *x, const char *sql, int n, const char *const *params) { return qj_at(quadra_q(x, sql, n, params), 0); }

long long quadra_x(quadra_ctx *x, const char *sql, int n, const char *const *params) {
  quadra_conn *c = quadra_wr(x);
  quadra_err e = {0};
  long long rows = 0;
  if (quadra_exec_cmd(c->pg, sql, n, params, &rows, &e)) quadra_raise(x, 500, "%s", e.msg);
  return rows;
}

void quadra_begin(quadra_ctx *x) { X0(x, "begin"); }
void quadra_commit(quadra_ctx *x) { X0(x, "commit"); }
void quadra_rollback(quadra_ctx *x) {
  if (x->wr && PQtransactionStatus(x->wr->pg) != PQTRANS_IDLE) PQclear(PQexec(x->wr->pg, "rollback"));
}

void quadra_lock_apply(quadra_ctx *x) {
  if (x->holds_apply++) return;
  pthread_mutex_lock(&x->app->apply_mu);
}

void quadra_unlock_apply(quadra_ctx *x) {
  if (x->holds_apply <= 0) return;
  if (--x->holds_apply == 0) pthread_mutex_unlock(&x->app->apply_mu);
}

long long quadra_head(quadra_ctx *x) { return qj_gi(Q10(x, "select coalesce(max(id), 0) as v from version"), "v", 0); }

long long quadra_head_fast(quadra_ctx *x) {
  quadra_app *app = x->app;
  pthread_mutex_lock(&app->mu);
  int ok = app->lsn.live && app->lsn.head_ok;
  long long v = app->lsn.head, g = app->lsn.gen;
  pthread_mutex_unlock(&app->mu);
  if (ok) return v;
  v = quadra_head(x);
  pthread_mutex_lock(&app->mu);
  if (app->lsn.live && app->lsn.gen == g) {
    app->lsn.head = v;
    app->lsn.head_ok = 1;
  }
  pthread_mutex_unlock(&app->mu);
  return v;
}

int quadra_auth_cached(quadra_app *app, quadra_auth_set *out, long long *gen) {
  pthread_mutex_lock(&app->mu);
  int ok = app->lsn.live && app->lsn.au_ok;
  if (ok) *out = app->lsn.au;
  *gen = app->lsn.live ? app->lsn.au_gen : -1;
  pthread_mutex_unlock(&app->mu);
  return ok;
}

void quadra_auth_cache_put(quadra_app *app, const quadra_auth_set *au, long long gen) {
  pthread_mutex_lock(&app->mu);
  if (gen >= 0 && app->lsn.live && app->lsn.au_gen == gen) {
    app->lsn.au = *au;
    app->lsn.au_ok = 1;
  }
  pthread_mutex_unlock(&app->mu);
}

void quadra_auth_changed(quadra_app *app) {
  pthread_mutex_lock(&app->mu);
  app->lsn.au_ok = 0;
  app->lsn.au_gen++;
  pthread_mutex_unlock(&app->mu);
}

static void lsn_drop(quadra_app *app, int live) {
  pthread_mutex_lock(&app->mu);
  app->lsn.live = live;
  app->lsn.head_ok = app->lsn.au_ok = 0;
  app->lsn.gen++;
  app->lsn.au_gen++;
  pthread_mutex_unlock(&app->mu);
}

static PGconn *lsn_connect(quadra_app *app) {
  char listen[128];
  snprintf(listen, sizeof listen, "listen \"qn_%s\"", app->schema);
  PGconn *pg = PQconnectdb(app->db_url);
  int ok = PQstatus(pg) == CONNECTION_OK;
  if (ok) {
    PQclear(PQexec(pg, "set application_name = 'quadra-listen'"));
    PGresult *r = PQexec(pg, listen);
    ok = PQresultStatus(r) == PGRES_COMMAND_OK;
    PQclear(r);
  }
  if (!ok) {
    PQfinish(pg);
    return 0;
  }
  lsn_drop(app, 1);
  return pg;
}

static void *lsn_loop(void *arg) {
  quadra_app *app = arg;
  PGconn *pg = app->lsn.pg;
  app->lsn.pg = 0;
  for (;;) {
    pthread_mutex_lock(&app->mu);
    int stop = app->stopping;
    pthread_mutex_unlock(&app->mu);
    if (stop) break;
    if (!pg) pg = lsn_connect(app);
    int ok = pg != 0;
    while (ok) {
      fd_set rs;
      FD_ZERO(&rs);
      int fd = PQsocket(pg), mx = fd > app->lsn.fd[0] ? fd : app->lsn.fd[0];
      FD_SET(fd, &rs);
      FD_SET(app->lsn.fd[0], &rs);
      struct timeval tv = {60, 0};
      int n = select(mx + 1, &rs, 0, 0, &tv);
      if (n < 0 && errno != EINTR) ok = 0;
      if (n > 0 && FD_ISSET(app->lsn.fd[0], &rs)) break;
      if (!PQconsumeInput(pg) || PQstatus(pg) != CONNECTION_OK) ok = 0;
      PGnotify *nf;
      int head = 0, au = 0;
      while ((nf = PQnotifies(pg))) {
        if (!strcmp(nf->extra, "auth_setting")) au = 1;
        else head = 1;
        PQfreemem(nf);
      }
      if (head) {
        pthread_mutex_lock(&app->mu);
        app->lsn.head_ok = 0;
        app->lsn.gen++;
        pthread_mutex_unlock(&app->mu);
      }
      if (au) quadra_auth_changed(app);
    }
    lsn_drop(app, 0);
    if (pg) PQfinish(pg);
    pg = 0;
    pthread_mutex_lock(&app->mu);
    if (!app->stopping) {
      struct timeval now;
      gettimeofday(&now, 0);
      struct timespec until = {now.tv_sec + 1, (long)now.tv_usec * 1000};
      pthread_cond_timedwait(&app->cv, &app->mu, &until);
    }
    pthread_mutex_unlock(&app->mu);
  }
  return 0;
}

void quadra_listen_start(quadra_app *app) {
  if (app->lsn.running || pipe(app->lsn.fd)) return;
  app->lsn.pg = lsn_connect(app);
  app->lsn.running = 1;
  pthread_create(&app->lsn.th, 0, lsn_loop, app);
}

long long quadra_tid(quadra_ctx *x, const char *iri) {
  if (!iri) return -1;
  long long id;
  if (quadra_tids_get(x->app->tids, iri, &id)) return id;
  qj *r = Q1(x, "select id from term where h = sp_hash(1, $1, '', '')", iri);
  if (!r) return -1;
  id = qj_gi(r, "id", -1);
  quadra_tids_put(x->app->tids, iri, id);
  return id;
}

qj *quadra_tids_of(quadra_ctx *x, const qj *iris) {
  qj *out = qj_arr(A_), *i;
  QJ_EACH(k, i, iris) qj_push(out, qj_int(A_, quadra_tid(x, qj_s(i))));
  return out;
}

long long quadra_now_us(quadra_app *app) {
  pthread_mutex_lock(&app->mu);
  long long v = app->clock_us;
  pthread_mutex_unlock(&app->mu);
  return v ? v : quadra_wall_us();
}

const char *quadra_now(quadra_ctx *x) { return quadra_iso_us(&x->a, quadra_now_us(x->app)); }

void quadra_clock_set(quadra_app *app, long long us) {
  pthread_mutex_lock(&app->mu);
  app->clock_us = us;
  pthread_mutex_unlock(&app->mu);
}

void quadra_clock_advance(quadra_app *app, long long ms) {
  pthread_mutex_lock(&app->mu);
  if (!app->clock_us) app->clock_us = quadra_wall_us();
  app->clock_us += ms * 1000;
  pthread_mutex_unlock(&app->mu);
}

void quadra_notify(quadra_app *app) {
  pthread_mutex_lock(&app->mu);
  app->ev_seq++;
  pthread_cond_broadcast(&app->cv);
  pthread_mutex_unlock(&app->mu);
}

void quadra_head_changed(quadra_app *app) {
  quadra_qcache_clear(app);
  pthread_mutex_lock(&app->mu);
  app->head_seq++;
  app->lsn.head_ok = 0;
  app->lsn.gen++;
  pthread_cond_broadcast(&app->cv);
  pthread_mutex_unlock(&app->mu);
}

int quadra_wait_seq(quadra_app *app, long long *seq, int head, double timeout_ms, const int *cancel) {
  struct timeval now;
  gettimeofday(&now, 0);
  long long ns = (long long)now.tv_usec * 1000 + (long long)(timeout_ms * 1e6);
  struct timespec until = {now.tv_sec + (time_t)(ns / 1000000000LL), (long)(ns % 1000000000LL)};
  pthread_mutex_lock(&app->mu);
  long long *ctr = head ? &app->head_seq : &app->ev_seq;
  if (*seq < 0) *seq = *ctr;
  int got = 0;
  while (*ctr <= *seq && !app->stopping && !(cancel && !*cancel))
    if (pthread_cond_timedwait(&app->cv, &app->mu, &until)) break;
  got = *ctr > *seq;
  *seq = *ctr;
  pthread_mutex_unlock(&app->mu);
  return got;
}

void quadra_sync_graphs(quadra_ctx *x) {
  quadra_config *c = x->app->cfg;
  if (!qj_len(c->graph_prefixes)) return;
  long long h = quadra_head_fast(x);
  pthread_mutex_lock(&x->app->mu);
  long long since = x->app->graphs_v;
  pthread_mutex_unlock(&x->app->mu);
  if (h == since) return;
  qj *r, *add = qj_arr(A_);
  QJ_EACH(i, r, Q(x, "select distinct unnest(graphs) as k from vmeta where version > $1", quadra_i(x, since))) {
    const char *k = qj_gs(r, "k");
    if (k && !quadra_cfg_graph(c, k) && quadra_cfg_dynamic_key(c, k)) qj_push(add, qj_get(r, "k"));
  }
  quadra_cfg_add_graphs(c, add);
  pthread_mutex_lock(&x->app->mu);
  x->app->graphs_v = h;
  pthread_mutex_unlock(&x->app->mu);
}

void quadra_sync_graph_meta(quadra_ctx *x) {
  quadra_config *c = x->app->cfg;
  quadra_reg *rg = quadra_cfg_reg(c);
  pthread_mutex_lock(&x->app->mu);
  int seen = x->app->meta_reg == rg;
  pthread_mutex_unlock(&x->app->mu);
  if (seen) return;
  qj *iris = qj_arr(A_), *keys = qj_arr(A_), *marks = qj_arr(A_), *pres = qj_arr(A_), *pmarks = qj_arr(A_), *gp;
  for (int i = 0; i < rg->graphs->n; i++) {
    qj *g = rg->graphs->v[i];
    if (!qj_gs(g, "iri") || quadra_cfg_prefix_graph(c, rg->graphs->k[i])) continue;
    qj_push(iris, qj_get(g, "iri"));
    qj_push(keys, qj_str(A_, rg->graphs->k[i]));
    qj_push(marks, qj_str(A_, qj_gs(g, "marking") ? qj_gs(g, "marking") : ""));
  }
  pthread_mutex_lock(&x->app->mu);
  int same = x->app->meta_n == iris->n;
  if (same) x->app->meta_reg = rg;
  pthread_mutex_unlock(&x->app->mu);
  if (same) return;
  QJ_EACH(i, gp, c->graph_prefixes) {
    qj_push(pres, qj_at(gp, 0));
    const char *mk = qj_gs(qj_get(c->modules, qj_s(qj_at(gp, 1))), "marking");
    qj_push(pmarks, qj_str(A_, mk ? mk : ""));
  }
  quadra_begin(x);
  X(x, "insert into graph_meta (gid, iri, key, marking) select sp_intern(row(1, x.i, '', '')::rt), x.i, x.k, x.m from unnest($1::text[], $2::text[], $3::text[]) as x(i, k, m) "
       "on conflict (gid) do update set iri = excluded.iri, key = excluded.key, marking = excluded.marking "
       "where (graph_meta.iri, graph_meta.key, graph_meta.marking) is distinct from (excluded.iri, excluded.key, excluded.marking)",
    quadra_pg_array(A_, iris), quadra_pg_array(A_, keys), quadra_pg_array(A_, marks));
  X(x, "update graph_meta m set marking = x.m from unnest($1::text[], $2::text[]) as x(p, m) where starts_with(m.iri, x.p) and m.marking <> x.m", quadra_pg_array(A_, pres),
    quadra_pg_array(A_, pmarks));
  X(x, "delete from graph_meta where not (iri = any($1::text[])) and not exists (select 1 from unnest($2::text[]) p where starts_with(iri, p))", quadra_pg_array(A_, iris),
    quadra_pg_array(A_, pres));
  quadra_commit(x);
  quadra_vis_sync(x);
  pthread_mutex_lock(&x->app->mu);
  x->app->meta_n = iris->n;
  x->app->meta_reg = rg;
  pthread_mutex_unlock(&x->app->mu);
}

const char *quadra_vis_time(quadra_ctx *x, const char *v, quadra_err *e) {
  const char *t = quadra_trim(A_, v ? v : "");
  if (!*t) return 0;
  long long us;
  if (quadra_parse_iso(t, &us)) {
    quadra_fail(e, 400, "asof must be an ISO 8601 date or time, not %.60s", t);
    return 0;
  }
  return quadra_iso_us(A_, us);
}

static const char *SNAP[] = {"cs", "cs_approval", "comment", "cs_check", "watch", "workspace", "release", "saved_query", "event", "audit", "data_graph", 0};

qj *quadra_mark(quadra_ctx *x, const char *name) {
  quadra_buf b = {0};
  quadra_buf_put(&b, "insert into admin_mark (name, version, data, at) select $1, (select coalesce(max(id), 0) from version), jsonb_build_object(");
  for (int i = 0; SNAP[i]; i++) {
    if (i) quadra_buf_put(&b, ", ");
    if (!strcmp(SNAP[i], "event") || !strcmp(SNAP[i], "audit")) quadra_buf_printf(&b, "'%s', (select coalesce(max(id), 0) from %s)", SNAP[i], SNAP[i]);
    else quadra_buf_printf(&b, "'%s', (select coalesce(jsonb_agg(to_jsonb(t)), '[]') from %s t)", SNAP[i], SNAP[i]);
  }
  quadra_buf_put(&b, "), $2::timestamptz on conflict (name) do update set version = excluded.version, data = excluded.data, at = excluded.at returning version");
  qj *r = Q1(x, quadra_buf_take(&b, A_), name, quadra_now(x));
  return qj_get(r, "version");
}

void quadra_ctx_init(quadra_ctx *x, quadra_app *app) {
  memset(x, 0, sizeof *x);
  x->app = app;
}

void quadra_ctx_reset(quadra_ctx *x) {
  if (x->holds_apply) {
    x->holds_apply = 1;
    quadra_unlock_apply(x);
  }
  for (int i = 0; i < 2; i++) {
    quadra_conn *c = i ? x->ro : x->wr;
    if (!c) continue;
    if (PQtransactionStatus(c->pg) != PQTRANS_IDLE) PQclear(PQexec(c->pg, "rollback"));
    if (i) spg_clear(c->g);
    else spg_reset(c->g);
  }
  quadra_arena_reset(&x->a);
  quadra_err_clear(&x->err);
  x->vis_asof = 0;
  x->vis_hide = 0;
  x->vis_bad = 0;
  x->gids = 0;
  x->gids_who = 0;
  x->vis_in = 0;
  x->vis_in_who = 0;
  x->vis_head = 0;
  x->jb = 0;
}

void quadra_ctx_warm(quadra_ctx *x) {
  pthread_mutex_lock(&x->app->mu);
  x->app->warmed++;
  pthread_mutex_unlock(&x->app->mu);
  jmp_buf jb;
  x->jb = &jb;
  if (!setjmp(jb)) {
    quadra_conn *cs[2] = {quadra_wr(x), quadra_ro(x)};
    spg_prime(cs[1]->g);
    for (int i = 0; i < 2; i++) {
      if (!cs[i]) continue;
      quadra_err e = {0};
      quadra_exec(&x->a, cs[i]->pg,
                  "select (select coalesce(max(id), 0) from version) as v, (select id from term where h = sp_hash(1, '', '', '')) as t, "
                  "(select count(*) from (select 1 from quad_head where s = 0 and p = 0 and o = 0 and g = 0 limit 1) z) as q",
                  0, 0, &e);
    }
  }
  quadra_ctx_reset(x);
}

void quadra_ctx_free(quadra_ctx *x) {
  quadra_ctx_reset(x);
  quadra_conn_close(x->wr);
  quadra_conn_close(x->ro);
  x->wr = x->ro = 0;
}

quadra_app *quadra_app_new(const quadra_app_opts *o, quadra_err *e) {
  quadra_config *cfg = quadra_config_load(o->config, e);
  if (!cfg) return 0;
  quadra_app *app = calloc(1, sizeof *app);
  if (!app) abort();
  app->cfg = cfg;
  quadra_arena *a = &app->perm;
  app->db_url = quadra_strdup(a, o->db);
  app->read_url = quadra_strdup(a, o->read_db && *o->read_db ? o->read_db : o->db);
  app->schema = quadra_strdup(a, o->schema);
  app->root = quadra_strdup(a, o->root ? o->root : ".");
  app->boot_us = quadra_wall_us();
  app->do_register = o->do_register;
  app->pin_sync = o->pin_sync;
  app->force_pin = o->force_pin;
  app->ix.bg = o->ix_bg;
  app->ix.dirty = o->ix_bg;
  app->ix.hold = o->ix_bg && getenv("QUADRA_IX_HOLD") && *getenv("QUADRA_IX_HOLD") == '1';
  pthread_mutex_init(&app->mu, 0);
  pthread_mutex_init(&app->apply_mu, 0);
  pthread_cond_init(&app->cv, 0);
  app->tids = quadra_tids_new();
  app->qcache = quadra_qcache_new();
  app->validator = quadra_validator_default();
  const char *ap = qj_gs(cfg->artifacts, "path");
  if (!ap) ap = "var/artifacts";
  char *home = getenv("HOME");
  if (ap[0] == '~' && home) ap = quadra_printf(a, "%s%s", home, ap + 1);
  ap = quadra_path_resolve(a, 0, ap);
  app->adir = quadra_strdup(a, ap);
  quadra_mkdirs(app->adir);
  app->meta_n = -1;
  return app;
}

static int start_reader(quadra_ctx *x) {
  quadra_app *app = x->app;
  const char *url = getenv("ONTO_READ_PG_URL");
  const char *role = 0;
  if (!url || !*url) {
    role = quadra_printf(&app->perm, "%s_reader", app->schema);
    quadra_conn *c = quadra_wr(x);
    quadra_err e = {0};
    const char *sql = quadra_printf(A_,
                                    "do $$ begin if not exists (select 1 from pg_roles where rolname = '%s') then create role %s nologin; end if; end $$;"
                                    "grant usage on schema %s, %s, public to %s; grant select on all tables in schema %s to %s;"
                                    "alter default privileges in schema %s grant select on tables to %s;"
                                    "revoke all on auth_user, auth_session, auth_token, auth_attempt, auth_setting from %s",
                                    role, role, app->schema, app->lib, role, app->schema, role, app->schema, role, role);
    if (quadra_exec_cmd(c->pg, sql, 0, 0, 0, &e)) {
      quadra_log(QUADRA_WARN, "read-only role %s: %s; queries run in read-only transactions as the main user", role, e.msg);
      role = 0;
    } else quadra_exec_cmd(c->pg, quadra_printf(A_, "grant %s to current_user", role), 0, 0, 0, &e);
  } else app->read_url = quadra_strdup(&app->perm, url);
  app->reader_role = role;
  app->read_opts = role ? quadra_printf(&app->perm, "-c role=%s -c default_transaction_read_only=on", role) : "-c default_transaction_read_only=on";
  return 0;
}

static const char *const QIX[][2] = {{"quad_head_spog", "s, p, o, g"}, {"quad_head_posg", "p, o, s, g"}, {"quad_head_ospg", "o, s, p, g"}};
static const char *const QIX_OLD[] = {"quad_head_spo", "quad_head_pos", "quad_head_osp"};
static const char QIX_GO[] = "select (to_regclass('quad_head_spo') is not null or to_regclass('quad_head_pos') is not null "
                             "or to_regclass('quad_head_osp') is not null or (select count(*) from pg_index where indisvalid and indexrelid in "
                             "(to_regclass('quad_head_spog'), to_regclass('quad_head_posg'), to_regclass('quad_head_ospg'))) < 3) as go";

static void *qix_loop(void *arg) {
  quadra_app *app = arg;
  quadra_ctx c, *x = &c;
  quadra_ctx_init(x, app);
  jmp_buf jb;
  x->jb = &jb;
  if (setjmp(jb)) quadra_log(QUADRA_WARN, "quad index migration failed: %s", x->err.msg);
  else {
    double t0 = quadra_now_ms();
    PGcancel *cn = PQgetCancel(quadra_wr(x)->pg);
    pthread_mutex_lock(&app->mu);
    int stop = app->stopping;
    if (!stop) app->qix.cancel = cn;
    pthread_mutex_unlock(&app->mu);
    if (stop) quadra_raise(x, 503, "stopping");
    if (qj_gb(Q10(x, QIX_GO), "go")) {
      for (int i = 0; i < 3; i++) {
        qj *r = Q1(x, "select indisvalid as ok from pg_index where indexrelid = to_regclass($1)", QIX[i][0]);
        if (r && qj_gb(r, "ok")) continue;
        if (r) X0(x, quadra_printf(A_, "drop index concurrently %s", QIX[i][0]));
        double t1 = quadra_now_ms();
        X0(x, quadra_printf(A_, "create index concurrently %s on quad_head (%s)", QIX[i][0], QIX[i][1]));
        quadra_log(QUADRA_INFO, "quad index %s built %.0fms", QIX[i][0], quadra_now_ms() - t1);
      }
      for (int i = 0; i < 3; i++) X0(x, quadra_printf(A_, "drop index concurrently if exists %s", QIX_OLD[i]));
      double t2 = quadra_now_ms();
      X0(x, "vacuum (analyze) quad_head");
      quadra_log(QUADRA_INFO, "quad indexes migrated %.0fms, vacuum %.0fms", quadra_now_ms() - t0, quadra_now_ms() - t2);
    }
    qj *r = Q1(x, "select indisvalid as ok from pg_index where indexrelid = to_regclass($1)", "term_lex_trgm");
    if (!r || !qj_gb(r, "ok")) {
      if (r) X0(x, "drop index concurrently term_lex_trgm");
      double t1 = quadra_now_ms();
      X0(x, "create index concurrently term_lex_trgm on term using gin (lex gin_trgm_ops) where kind = 3");
      quadra_log(QUADRA_INFO, "term trigram index built %.0fms", quadra_now_ms() - t1);
    }
  }
  pthread_mutex_lock(&app->mu);
  if (app->qix.cancel) PQfreeCancel(app->qix.cancel);
  app->qix.cancel = 0;
  pthread_mutex_unlock(&app->mu);
  quadra_ctx_free(x);
  return 0;
}

void quadra_qix_start(quadra_app *app, quadra_ctx *x) {
  if (!app->ix.bg || app->qix.running) return;
  if (!qj_gb(Q10(x, QIX_GO), "go") &&
      qj_gb(Q10(x, "select exists (select 1 from pg_index where indisvalid and indexrelid = to_regclass('term_lex_trgm')) as ok"), "ok"))
    return;
  app->qix.running = 1;
  pthread_create(&app->qix.th, 0, qix_loop, app);
}

int quadra_app_start(quadra_app *app, quadra_ctx *x) {
  quadra_config *cfg = app->cfg;
  quadra_conn_opts o = {app->db_url, 0, 0, 0};
  quadra_err e = {0};
  const char *lib = 0;
  quadra_conn *c = quadra_conn_open(&o, &lib, &e);
  if (!c) quadra_raise(x, 503, "%s", e.msg);
  app->lib = quadra_strdup(&app->perm, lib);
  int ex = 0;
  if (!spg_store_exists(c->g, app->schema, &ex) || (!ex && !spg_store_create(c->g, app->schema)) || !spg_store_use(c->g, app->schema)) {
    quadra_conn_fail(c, &e);
    quadra_conn_close(c);
    quadra_raise(x, 500, "%s", e.msg);
  }
  qj *t;
  QJ_EACH(i, t, cfg->transitive) if (!spg_register_closure(c->g, qj_s(t))) {
    quadra_conn_fail(c, &e);
    quadra_conn_close(c);
    quadra_raise(x, 500, "%s", e.msg);
  }
  const quadra_asset *sch = quadra_asset_get("schema.sql");
  char sh[65];
  quadra_sha256_hex(sch->data, sch->len, sh);
  const char *shp[] = {sh};
  quadra_err he = {0};
  qj *same = quadra_exec(A_, c->pg, "select 1 as ok from meta where key = 'app_schema' and val = $1", 1, shp, &he);
  if (!qj_len(same)) {
    if (quadra_exec_cmd(c->pg, (const char *)sch->data, 0, 0, 0, &e)) {
      quadra_conn_close(c);
      quadra_raise(x, 500, "%s", e.msg);
    }
    quadra_exec_cmd(c->pg, "insert into meta (key, val) values ('app_schema', $1) on conflict (key) do update set val = excluded.val", 1, shp, 0, &he);
  }
  const quadra_asset *cmp = quadra_asset_get("compact.sql");
  if (quadra_exec_cmd(c->pg, (const char *)cmp->data, 0, 0, 0, &e)) {
    quadra_conn_close(c);
    quadra_raise(x, 500, "%s", e.msg);
  }
  quadra_conn_close(c);
  qj *have = Q10(x, "select hash from app_config order by id desc limit 1");
  if (!have || strcmp(qj_gs(have, "hash") ? qj_gs(have, "hash") : "", cfg->hash))
    X(x, "insert into app_config (yaml, hash, by, at) values ($1, $2, 'onto-api', $3::timestamptz)", cfg->text, cfg->hash, quadra_now(x));
  start_reader(x);
  quadra_vis_sync(x);
  if (!Q10(x, "select 1 as x from approval_rule limit 1")) quadra_rules_seed(x);
  quadra_vectors_start(x);
  quadra_onto_start(x);
  quadra_ix_catch_up(x);
  app->graphs_v = quadra_head(x);
  quadra_catalog_start(x);
  quadra_auth_start(x);
  quadra_ix_start(app);
  quadra_counts_start(app);
  return 0;
}

void quadra_app_free(quadra_app *app) {
  if (!app) return;
  pthread_mutex_lock(&app->mu);
  app->stopping = 1;
  pthread_cond_broadcast(&app->cv);
  if (app->qix.cancel) {
    char eb[256];
    PQcancel(app->qix.cancel, eb, sizeof eb);
  }
  pthread_mutex_unlock(&app->mu);
  if (app->lsn.running) {
    if (write(app->lsn.fd[1], "x", 1) < 0) quadra_log(QUADRA_WARN, "listen stop: %s", strerror(errno));
    pthread_join(app->lsn.th, 0);
    close(app->lsn.fd[0]);
    close(app->lsn.fd[1]);
    app->lsn.running = 0;
  }
  quadra_catalog_stop(app);
  quadra_ix_stop(app);
  quadra_counts_stop(app);
  if (app->qix.running) pthread_join(app->qix.th, 0);
  quadra_vectors_stop(app);
  quadra_embedder_free(app->embedder);
  if (app->validator.free) app->validator.free(app->validator.self);
}
