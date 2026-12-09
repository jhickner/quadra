#include "qembed.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static qembed *fuzz_handle(void) {
    static qembed *e;
    if (!e) {
        qembed_opts o = {0};
        o.model_path = getenv("QEMBED_FUZZ_MODEL");
        o.cpu_only = 1;
        o.threads = 2;
        qembed_err err;
        if (!o.model_path || qembed_open(&o, &e, &err)) abort();
    }
    return e;
}

static void unit(const float *v, int dim) {
    double ss = 0;
    for (int i = 0; i < dim; i++) {
        if (!isfinite(v[i])) abort();
        ss += (double)v[i] * v[i];
    }
    if (fabs(ss - 1.0) > 1e-3) abort();
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > 16384) return 0;
    qembed *e = fuzz_handle();
    int dim = qembed_dim(e);
    char *text = malloc(size + 1);
    const char **texts = malloc(sizeof *texts * (size + 1));
    if (!text || !texts) abort();
    memcpy(text, data, size);
    text[size] = 0;
    int n = 0;
    for (char *p = text;; p++) {
        texts[n++] = p;
        p = strchr(p, '\n');
        if (!p) break;
        *p = 0;
    }
    float *out = malloc(sizeof(float) * (size_t)dim * ((size_t)n + 1));
    if (!out) abort();
    qembed_err err;
    enum qembed_task task = size ? (enum qembed_task)(data[0] % 3) : QEMBED_DOCUMENT;
    if (qembed_embed(e, task, texts, n, out, &err)) abort();
    for (int v = 0; v < n; v++) unit(out + (size_t)v * dim, dim);
    int k = size ? data[size - 1] % n : 0;
    float *one = out + (size_t)n * dim;
    if (qembed_embed(e, task, texts + k, 1, one, &err)) abort();
    double dot = 0;
    for (int i = 0; i < dim; i++) dot += (double)one[i] * out[(size_t)k * dim + i];
    if (dot < 0.9999) abort();
    free(out);
    free(texts);
    free(text);
    return 0;
}
