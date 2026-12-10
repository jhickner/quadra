#ifndef QUADRA_APP_H
#define QUADRA_APP_H

#include <pthread.h>
#include <setjmp.h>

#include "config.h"
#include "query.h"
#include "embed.h"
#include "store.h"
#include "validate.h"

typedef struct quadra_onto quadra_onto;
typedef struct quadra_catalog quadra_catalog;
typedef struct quadra_vectors quadra_vectors;
typedef struct quadra_qcache quadra_qcache;
typedef struct quadra_runs quadra_runs;

typedef struct {
  int none, min_pw, lock_n, ip_n;
  long long idle_s, max_s, lock_win_s;
  const char *mode, *source;
} quadra_auth_set;

struct quadra_app {
  quadra_config *cfg;
  const char *db_url, *read_url, *schema, *lib, *reader_role, *read_opts, *root, *adir;
  const char *fns, *knn_sql;
  pthread_mutex_t mu, apply_mu;
  pthread_cond_t cv;
  long long ev_seq, head_seq;
  long long clock_us;
  long long graphs_v, meta_n, data_gen, boot_us;
  const void *meta_reg;
  int warmed;
  quadra_tids *tids;
  quadra_qcache *qcache;
  quadra_runs *runs;
  quadra_onto *onto;
  quadra_catalog *catalog;
  quadra_vectors *vectors;
  quadra_validator validator;
  quadra_embedder *embedder;
  int do_register, pin_sync, force_pin, stopping, workers;
  struct {
    quadra_auth_set d;
    int secure, pinned, listen_port;
    const char *dummy, *listen_host;
  } auth;
  struct {
    pthread_t th;
    int bg, running, dirty, full, hold, held, failed, passes;
    long long started_us, finished_us, version, terms, gen;
    char reason[32], error[256];
  } ix;
  struct {
    pthread_t th;
    int running;
  } cnt;
  struct {
    long long gen, pres_head, pres_gen, tick;
    int ready, nmk;
    char *mk[64];
    int mid[64];
    char pres[256];
    struct {
      char key[17];
      char *arr;
      long long n, tick;
    } e[8];
  } vis;
  struct {
    pthread_t th;
    int running;
    void *cancel;
  } qix;
  struct {
    pthread_t th;
    int running, live, head_ok, au_ok, fd[2];
    long long gen, head, au_gen;
    quadra_auth_set au;
    PGconn *pg;
  } lsn;
  quadra_arena perm;
};

typedef struct quadra_ctx {
  quadra_app *app;
  quadra_arena a;
  quadra_conn *wr, *ro;
  quadra_err err;
  jmp_buf *jb;
  int holds_apply;
  const char *vis_asof;
  qj *vis_hide;
  quadra_err vis_err;
  int vis_bad;
  qj *gids;
  const char *gids_who;
  const char *vis_in, *vis_in_who;
  long long vis_head;
  quadra_auth_set au;
} quadra_ctx;

typedef struct {
  const char *config, *db, *read_db, *schema, *root;
  int do_register, pin_sync, force_pin, ix_bg;
} quadra_app_opts;

quadra_app *quadra_app_new(const quadra_app_opts *o, quadra_err *e);
int quadra_app_start(quadra_app *app, quadra_ctx *x);
void quadra_qix_start(quadra_app *app, quadra_ctx *x);
void quadra_app_free(quadra_app *app);
void quadra_ctx_init(quadra_ctx *x, quadra_app *app);
void quadra_ctx_reset(quadra_ctx *x);
void quadra_ctx_free(quadra_ctx *x);
void quadra_ctx_warm(quadra_ctx *x);

_Noreturn void quadra_raise(quadra_ctx *x, int status, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
_Noreturn void quadra_reraise(quadra_ctx *x);
_Noreturn void quadra_raise_extra(quadra_ctx *x, int status, qj *extra, const char *fmt, ...) __attribute__((format(printf, 4, 5)));

quadra_conn *quadra_wr(quadra_ctx *x);
quadra_conn *quadra_ro(quadra_ctx *x);
qj *quadra_q(quadra_ctx *x, const char *sql, int n, const char *const *params);
qj *quadra_q1(quadra_ctx *x, const char *sql, int n, const char *const *params);
long long quadra_x(quadra_ctx *x, const char *sql, int n, const char *const *params);
long long quadra_head(quadra_ctx *x);
long long quadra_head_fast(quadra_ctx *x);
void quadra_listen_start(quadra_app *app);
int quadra_auth_cached(quadra_app *app, quadra_auth_set *out, long long *gen);
void quadra_auth_cache_put(quadra_app *app, const quadra_auth_set *au, long long gen);
void quadra_auth_changed(quadra_app *app);
long long quadra_tid(quadra_ctx *x, const char *iri);
qj *quadra_tids_of(quadra_ctx *x, const qj *iris);
void quadra_begin(quadra_ctx *x);
void quadra_commit(quadra_ctx *x);
void quadra_rollback(quadra_ctx *x);
void quadra_lock_apply(quadra_ctx *x);
void quadra_unlock_apply(quadra_ctx *x);

long long quadra_now_us(quadra_app *app);
const char *quadra_now(quadra_ctx *x);
void quadra_clock_set(quadra_app *app, long long us);
void quadra_clock_advance(quadra_app *app, long long ms);
void quadra_notify(quadra_app *app);
void quadra_head_changed(quadra_app *app);
int quadra_wait_seq(quadra_app *app, long long *seq, int head, double timeout_ms, const int *cancel);
qj *quadra_mark(quadra_ctx *x, const char *name);
void quadra_sync_graphs(quadra_ctx *x);
void quadra_sync_graph_meta(quadra_ctx *x);
const char *quadra_vis_time(quadra_ctx *x, const char *v, quadra_err *e);

const char *quadra_i(quadra_ctx *x, long long v);

typedef struct {
  const char *v[256];
  int n;
  quadra_arena *a;
} quadra_params;

const char *quadra_param(quadra_params *p, const char *v);
qj *quadra_qp(quadra_ctx *x, const char *sql, const quadra_params *p);

quadra_qcache *quadra_qcache_new(void);
void quadra_qcache_clear(quadra_app *app);
qj *quadra_qcache_get(quadra_app *app, const char *key, quadra_arena *a);
void quadra_qcache_put(quadra_app *app, const char *key, const qj *v);
int quadra_qcache_ids_page(quadra_app *app, const char *key, long long from, long long to, quadra_arena *a, quadra_idrows *out);
void quadra_qcache_ids_put(quadra_app *app, const char *key, quadra_idrows *r);

#define QN(...) (int)(sizeof((const char *[]){__VA_ARGS__}) / sizeof(const char *))
#define Q(x, sql, ...) quadra_q((x), (sql), QN(__VA_ARGS__), (const char *[]){__VA_ARGS__})
#define Q1(x, sql, ...) quadra_q1((x), (sql), QN(__VA_ARGS__), (const char *[]){__VA_ARGS__})
#define X(x, sql, ...) quadra_x((x), (sql), QN(__VA_ARGS__), (const char *[]){__VA_ARGS__})
#define Q0(x, sql) quadra_q((x), (sql), 0, 0)
#define Q10(x, sql) quadra_q1((x), (sql), 0, 0)
#define X0(x, sql) quadra_x((x), (sql), 0, 0)
#define A_ (&x->a)

#endif
