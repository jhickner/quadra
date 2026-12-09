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

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > 16384) return 0;
    qembed *e = fuzz_handle();
    int dim = qembed_dim(e);
    char *text = malloc(size + 1);
    float *out = malloc(sizeof(float) * (size_t)dim * 3);
    if (!text || !out) abort();
    memcpy(text, data, size);
    text[size] = 0;
    const char *const texts[3] = {text, text + size / 2, text};
    qembed_err err;
    enum qembed_task task = size ? (enum qembed_task)(data[0] % 3) : QEMBED_DOCUMENT;
    if (qembed_embed(e, task, texts, 3, out, &err)) abort();
    for (int v = 0; v < 3; v++) {
        double ss = 0;
        for (int i = 0; i < dim; i++) {
            float x = out[v * dim + i];
            if (!isfinite(x)) abort();
            ss += (double)x * x;
        }
        if (fabs(ss - 1.0) > 1e-3) abort();
    }
    free(text);
    free(out);
    return 0;
}
