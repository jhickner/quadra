#include "qembed.h"

#include <ggml-backend.h>
#include <llama.h>

#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#endif

struct qembed {
    struct llama_model *model;
    struct llama_context *ctx;
    const struct llama_vocab *vocab;
    struct llama_batch_ext *batch;
    pthread_mutex_t mu;
    int dim, n_max, n_ubatch, n_seq_max, keep_last;
    char *path, *id, *prefix[3];
    char hash[72], backend[16], device[256];
    ggml_backend_dev_t devs[9];
    llama_token *tok;
    int tokcap;
    char *buf;
    size_t bufcap;
    int *slot;
    void (*log)(void *ctx, int level, const char *msg);
    void *log_ctx;
    int log_level;
    char line[1024];
    size_t line_len;
};

static int fail(qembed_err *err, int status, const char *fmt, ...) {
    if (!err) return -1;
    va_list ap;
    va_start(ap, fmt);
    err->status = status;
    vsnprintf(err->msg, sizeof err->msg, fmt, ap);
    va_end(ap);
    return -1;
}

static void log_none(enum ggml_log_level level, const char *text, void *user) {
    (void)level, (void)text, (void)user;
}

static void log_line(enum ggml_log_level level, const char *text, void *user) {
    qembed *e = user;
    if (level != GGML_LOG_LEVEL_CONT)
        e->log_level = level == GGML_LOG_LEVEL_ERROR ? QEMBED_LOG_ERROR : level == GGML_LOG_LEVEL_WARN ? QEMBED_LOG_WARN
                       : level == GGML_LOG_LEVEL_INFO ? QEMBED_LOG_INFO : QEMBED_LOG_DEBUG;
    for (const char *p = text; *p; p++) {
        if (*p != '\n' && e->line_len + 1 < sizeof e->line) {
            e->line[e->line_len++] = *p;
            continue;
        }
        e->line[e->line_len] = 0;
        if (e->line_len) e->log(e->log_ctx, e->log_level, e->line);
        e->line_len = 0;
        if (*p != '\n') e->line[e->line_len++] = *p;
    }
}

static char *dup0(const char *s) {
    size_t n = strlen(s) + 1;
    char *d = malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

static char *base_id(const char *path) {
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') b = p + 1;
    size_t n = strlen(b);
    if (n > 5 && !strcmp(b + n - 5, ".gguf")) n -= 5;
    char *d = malloc(n + 1);
    if (d) {
        memcpy(d, b, n);
        d[n] = 0;
    }
    return d;
}

static int default_threads(void) {
#ifdef __APPLE__
    int n = 0;
    size_t len = sizeof n;
    if (!sysctlbyname("hw.perflevel0.physicalcpu", &n, &len, NULL, 0) && n > 0) return n;
#endif
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    long c = (long)si.dwNumberOfProcessors;
#else
    long c = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    return c > 0 ? (int)(c > 16 ? 16 : c) : 4;
}

static void pick_devices(qembed *e, int cpu_only) {
    int n = 0;
    snprintf(e->backend, sizeof e->backend, "cpu");
    snprintf(e->device, sizeof e->device, "CPU");
    if (!cpu_only) {
        for (int pass = 0; pass < 2 && !n; pass++) {
            enum ggml_backend_dev_type want = pass ? GGML_BACKEND_DEVICE_TYPE_IGPU : GGML_BACKEND_DEVICE_TYPE_GPU;
            for (size_t i = 0; i < ggml_backend_dev_count() && n < 8; i++) {
                ggml_backend_dev_t d = ggml_backend_dev_get(i);
                if (ggml_backend_dev_type(d) != want) continue;
                if (n && ggml_backend_dev_backend_reg(d) != ggml_backend_dev_backend_reg(e->devs[0])) continue;
                e->devs[n++] = d;
            }
        }
    }
    e->devs[n] = NULL;
    if (!n) return;
    const char *reg = ggml_backend_reg_name(ggml_backend_dev_backend_reg(e->devs[0]));
    snprintf(e->backend, sizeof e->backend, "%s", !strcmp(reg, "MTL") ? "metal" : reg);
    for (char *p = e->backend; *p; p++) *p = (char)tolower((unsigned char)*p);
    size_t w = 0;
    for (int i = 0; i < n && w < sizeof e->device; i++) {
        int k = snprintf(e->device + w, sizeof e->device - w, "%s%s (%s)", i ? ", " : "", ggml_backend_dev_description(e->devs[i]),
                         ggml_backend_dev_name(e->devs[i]));
        if (k < 0) break;
        w += (size_t)k;
    }
}

static int open_fail(qembed *e, qembed_err *err, int status, const char *fmt, const char *arg) {
    fail(err, status, fmt, arg);
    qembed_free(e);
    return -1;
}

int qembed_open(const qembed_opts *o, qembed **out, qembed_err *err) {
    *out = NULL;
    if (!o || !o->model_path || !*o->model_path) return fail(err, 400, "embeddings: no model path");
    if (access(o->model_path, R_OK)) return fail(err, 503, "embeddings: cannot read model %s", o->model_path);
    qembed *e = calloc(1, sizeof *e);
    if (!e) return fail(err, 500, "embeddings: out of memory");
    pthread_mutex_init(&e->mu, NULL);
    e->log = o->log;
    e->log_ctx = o->log_ctx;
    llama_log_set(e->log ? log_line : log_none, e);
    llama_backend_init();
    e->path = dup0(o->model_path);
    e->id = o->model_id && *o->model_id ? dup0(o->model_id) : base_id(o->model_path);
    e->prefix[QEMBED_DOCUMENT] = dup0(o->doc_prefix ? o->doc_prefix : "search_document: ");
    e->prefix[QEMBED_QUERY] = dup0(o->query_prefix ? o->query_prefix : "search_query: ");
    e->prefix[QEMBED_RAW] = dup0("");
    if (!e->path || !e->id || !e->prefix[0] || !e->prefix[1] || !e->prefix[2])
        return open_fail(e, err, 500, "embeddings: out of memory%s", "");
    struct llama_model_params mp = llama_model_default_params();
    pick_devices(e, o->cpu_only);
    mp.devices = e->devs;
    mp.n_gpu_layers = e->devs[0] ? -1 : 0;
    e->model = llama_model_load_from_file(o->model_path, mp);
    if (!e->model) return open_fail(e, err, 503, "embeddings: cannot load model %s", o->model_path);
    e->vocab = llama_model_get_vocab(e->model);
    e->keep_last = llama_vocab_get_add_sep(e->vocab) || llama_vocab_get_add_eos(e->vocab);
    e->dim = llama_model_n_embd_out(e->model);
    if (o->dim > 0 && o->dim != e->dim) {
        char m[64];
        snprintf(m, sizeof m, "%d, the config says %d", e->dim, o->dim);
        return open_fail(e, err, 400, "embeddings: model returns %s dimensions", m);
    }
    e->n_max = llama_model_n_ctx_train(e->model);
    if (e->n_max <= 0 || e->n_max > 8192) e->n_max = 2048;
    e->n_ubatch = e->n_max;
    size_t ms = llama_max_parallel_sequences();
    e->n_seq_max = ms < 64 ? (int)ms : 64;
    struct llama_context_params cp = llama_context_default_params();
    cp.n_ctx = cp.n_batch = cp.n_ubatch = (uint32_t)e->n_ubatch;
    cp.n_seq_max = (uint32_t)e->n_seq_max;
    cp.kv_unified = true;
    cp.embeddings = true;
    cp.pooling_type = LLAMA_POOLING_TYPE_MEAN;
    cp.flash_attn_type = LLAMA_FLASH_ATTN_TYPE_AUTO;
    cp.n_threads = cp.n_threads_batch = o->threads > 0 ? o->threads : default_threads();
    cp.no_perf = true;
    if (!e->devs[0]) cp.op_offload = false;
    e->ctx = llama_init_from_model(e->model, cp);
    if (!e->ctx) return open_fail(e, err, 503, "embeddings: cannot create a context for %s", o->model_path);
    if (llama_pooling_type(e->ctx) != LLAMA_POOLING_TYPE_MEAN)
        return open_fail(e, err, 400, "embeddings: %s does not use mean pooling", o->model_path);
    e->batch = llama_batch_ext_init(e->ctx);
    e->slot = malloc(sizeof(int) * (size_t)e->n_seq_max);
    if (!e->batch || !e->slot) return open_fail(e, err, 500, "embeddings: out of memory%s", "");
    *out = e;
    return 0;
}

void qembed_free(qembed *e) {
    if (!e) return;
    if (e->batch) llama_batch_ext_free(e->batch);
    if (e->ctx) llama_free(e->ctx);
    if (e->model) llama_model_free(e->model);
    llama_log_set(log_none, NULL);
    free(e->path);
    free(e->id);
    for (int i = 0; i < 3; i++) free(e->prefix[i]);
    free(e->tok);
    free(e->buf);
    free(e->slot);
    pthread_mutex_destroy(&e->mu);
    free(e);
}

int qembed_dim(const qembed *e) { return e->dim; }
const char *qembed_model_id(const qembed *e) { return e->id; }
const char *qembed_backend(const qembed *e) { return e->backend; }
const char *qembed_device(const qembed *e) { return e->device; }

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha_block(uint32_t h[8], const unsigned char *p) {
    uint32_t w[64], a = h[0], b = h[1], c = h[2], d = h[3], f = h[4], g = h[5], k = h[6], l = h[7];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++)
        w[i] = w[i - 16] + (ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] +
               (ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10));
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = l + (ROR(f, 6) ^ ROR(f, 11) ^ ROR(f, 25)) + ((f & g) ^ (~f & k)) + K256[i] + w[i];
        uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        l = k, k = g, g = f, f = d + t1, d = c, c = b, b = a, a = t1 + t2;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += f, h[5] += g, h[6] += k, h[7] += l;
}

static int file_sha256(const char *path, char out[72]) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    size_t cap = 1 << 20, n, rest = 0;
    uint64_t total = 0;
    unsigned char *buf = malloc(cap + 128);
    if (!buf) {
        fclose(f);
        return -1;
    }
    while ((n = fread(buf + rest, 1, cap - rest, f)) > 0) {
        total += n;
        n += rest;
        size_t full = n & ~(size_t)63;
        for (size_t i = 0; i < full; i += 64) sha_block(h, buf + i);
        rest = n - full;
        memmove(buf, buf + full, rest);
    }
    int bad = ferror(f);
    fclose(f);
    buf[rest++] = 0x80;
    size_t pad = rest <= 56 ? 64 : 128;
    memset(buf + rest, 0, pad - rest);
    uint64_t bits = total * 8;
    for (int i = 0; i < 8; i++) buf[pad - 1 - i] = (unsigned char)(bits >> (8 * i));
    for (size_t i = 0; i < pad; i += 64) sha_block(h, buf + i);
    free(buf);
    if (bad) return -1;
    memcpy(out, "sha256:", 7);
    for (int i = 0; i < 8; i++) snprintf(out + 7 + 8 * i, 9, "%08x", h[i]);
    return 0;
}

int qembed_model_hash(qembed *e, const char **hash, qembed_err *err) {
    pthread_mutex_lock(&e->mu);
    if (!e->hash[0] && file_sha256(e->path, e->hash)) e->hash[0] = 0;
    pthread_mutex_unlock(&e->mu);
    *hash = e->hash[0] ? e->hash : NULL;
    return e->hash[0] ? 0 : fail(err, 500, "embeddings: cannot hash %s", e->path);
}

static int tokenize(qembed *e, const char *prefix, const char *text) {
    size_t pl = strlen(prefix), tl = strlen(text);
    if (pl + tl > INT32_MAX - 16) return -1;
    if (pl + tl + 1 > e->bufcap) {
        char *b = realloc(e->buf, pl + tl + 1);
        if (!b) return -1;
        e->buf = b;
        e->bufcap = pl + tl + 1;
    }
    memcpy(e->buf, prefix, pl);
    memcpy(e->buf + pl, text, tl + 1);
    int need = (int)(pl + tl) + 8;
    if (need > e->tokcap) {
        llama_token *t = realloc(e->tok, sizeof *t * (size_t)need);
        if (!t) return -1;
        e->tok = t;
        e->tokcap = need;
    }
    int n = llama_tokenize(e->vocab, e->buf, (int32_t)(pl + tl), e->tok, e->tokcap, true, true);
    if (n < 0) return -1;
    if (n > e->n_max) {
        if (e->keep_last) e->tok[e->n_max - 1] = e->tok[n - 1];
        n = e->n_max;
    }
    return n;
}

static int flush(qembed *e, int nseq, float *out, qembed_err *err) {
    if (!nseq) return 0;
    llama_memory_clear(llama_get_memory(e->ctx), true);
    int rc = llama_process(e->ctx, LLAMA_PROCESS_TYPE_DECODE, e->batch);
    llama_batch_ext_clear(e->batch);
    if (rc) return fail(err, 500, "embeddings: llama_process failed (%d)", rc);
    for (int s = 0; s < nseq; s++) {
        const float *v = llama_get_embeddings_seq(e->ctx, s);
        if (!v) return fail(err, 500, "embeddings: no vector for sequence %d", s);
        float *o = out + (size_t)e->slot[s] * (size_t)e->dim;
        double ss = 0;
        for (int i = 0; i < e->dim; i++) ss += (double)v[i] * v[i];
        float sc = ss > 0 ? (float)(1.0 / sqrt(ss)) : 0.0f;
        for (int i = 0; i < e->dim; i++) o[i] = v[i] * sc;
    }
    return 0;
}

int qembed_embed(qembed *e, enum qembed_task task, const char *const *texts, int n, float *out, qembed_err *err) {
    if ((unsigned)task > QEMBED_RAW) return fail(err, 400, "embeddings: unknown task %d", (int)task);
    if (n < 0) return fail(err, 400, "embeddings: negative text count");
    pthread_mutex_lock(&e->mu);
    int rc = 0, nseq = 0, ntok = 0;
    for (int i = 0; i < n && !rc; i++) {
        int k = tokenize(e, e->prefix[task], texts[i] ? texts[i] : "");
        if (k < 0) {
            rc = fail(err, 500, "embeddings: cannot tokenize text %d", i);
            break;
        }
        if (nseq == e->n_seq_max || ntok + k > e->n_ubatch) {
            rc = flush(e, nseq, out, err);
            nseq = ntok = 0;
            if (rc) break;
        }
        for (int j = 0; j < k && !rc; j++) {
            int idx = llama_batch_ext_add_token(e->batch, nseq, e->tok[j]);
            llama_pos pos = j;
            if (idx < 0 || !llama_batch_ext_set_pos(e->batch, idx, &pos) || !llama_batch_ext_set_output_embd(e->batch, idx, true))
                rc = fail(err, 500, "embeddings: cannot add text %d to the batch", i);
        }
        e->slot[nseq++] = i;
        ntok += k;
    }
    if (rc) llama_batch_ext_clear(e->batch);
    else rc = flush(e, nseq, out, err);
    pthread_mutex_unlock(&e->mu);
    return rc;
}
