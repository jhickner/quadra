#ifndef QEMBED_H
#define QEMBED_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct qembed qembed;

typedef struct qembed_err {
    int status;
    char msg[512];
} qembed_err;

enum qembed_task { QEMBED_DOCUMENT, QEMBED_QUERY, QEMBED_RAW };

enum qembed_log_level { QEMBED_LOG_DEBUG, QEMBED_LOG_INFO, QEMBED_LOG_WARN, QEMBED_LOG_ERROR };

typedef struct qembed_opts {
    const char *model_path;
    const char *model_id;
    int dim;
    int threads;
    int cpu_only;
    const char *doc_prefix;
    const char *query_prefix;
    void (*log)(void *ctx, int level, const char *msg);
    void *log_ctx;
} qembed_opts;

int qembed_open(const qembed_opts *opts, qembed **out, qembed_err *err);
void qembed_free(qembed *e);

int qembed_embed(qembed *e, enum qembed_task task, const char *const *texts, int n, float *out, qembed_err *err);

int qembed_dim(const qembed *e);
const char *qembed_model_id(const qembed *e);
const char *qembed_backend(const qembed *e);
const char *qembed_device(const qembed *e);
int qembed_model_hash(qembed *e, const char **hash, qembed_err *err);

#ifdef __cplusplus
}
#endif

#endif
