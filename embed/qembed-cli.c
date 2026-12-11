#include "qembed.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *USAGE =
    "usage: qembed [options] < texts\n"
    "Embed one text per input line (\\n, \\t and \\\\ escapes) and print one vector per line.\n"
    "  -m, --model PATH     GGUF model (default build/models/nomic-embed-text.gguf)\n"
    "  -t, --task TASK      document, query, raw, or lines: each line starts with d, q or r and a tab (default document)\n"
    "  -b, --batch N        texts per embed call (default 256)\n"
    "  -j, --threads N      CPU threads (default performance cores)\n"
    "      --dim N          fail unless the model returns N dimensions\n"
    "      --id ID          model id (default the file name without .gguf)\n"
    "      --cpu            CPU only, no GPU offload\n"
    "      --info           print model id, dim, hash, backend and device as JSON and exit\n"
    "      --bench N        embed the input N times, print timings to stderr, no vectors\n"
    "  -v, --verbose        llama.cpp log on stderr\n"
    "  -h, --help           this help\n";

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

static void unescape(char *s) {
    char *w = s;
    for (char *r = s; *r; r++) {
        if (*r == '\\' && r[1]) {
            r++;
            *w++ = *r == 'n' ? '\n' : *r == 't' ? '\t' : *r == 'r' ? '\r' : *r;
        } else {
            *w++ = *r;
        }
    }
    *w = 0;
}

static int task_of(const char *s, enum qembed_task *t) {
    if (!strcmp(s, "document") || !strcmp(s, "d")) *t = QEMBED_DOCUMENT;
    else if (!strcmp(s, "query") || !strcmp(s, "q")) *t = QEMBED_QUERY;
    else if (!strcmp(s, "raw") || !strcmp(s, "r")) *t = QEMBED_RAW;
    else return -1;
    return 0;
}

static int run(qembed *e, enum qembed_task *tasks, char **texts, size_t n, size_t batch, float *out, qembed_err *err) {
    size_t i = 0;
    while (i < n) {
        size_t j = i + 1;
        while (j < n && j - i < batch && tasks[j] == tasks[i]) j++;
        if (qembed_embed(e, tasks[i], (const char *const *)texts + i, (int)(j - i), out + i * (size_t)qembed_dim(e), err)) return -1;
        i = j;
    }
    return 0;
}

static void log_stderr(void *ctx, int level, const char *msg) {
    if (ctx || level >= QEMBED_LOG_ERROR) fprintf(stderr, "%s\n", msg);
}

int main(int argc, char **argv) {
    qembed_opts o = {0};
    o.model_path = "build/models/nomic-embed-text.gguf";
    const char *task = "document";
    size_t batch = 256;
    int info = 0, bench = 0, verbose = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            fputs(USAGE, stdout);
            return 0;
        } else if ((!strcmp(a, "-m") || !strcmp(a, "--model")) && v) o.model_path = argv[++i];
        else if ((!strcmp(a, "-t") || !strcmp(a, "--task")) && v) task = argv[++i];
        else if ((!strcmp(a, "-b") || !strcmp(a, "--batch")) && v) batch = (size_t)atol(argv[++i]);
        else if ((!strcmp(a, "-j") || !strcmp(a, "--threads")) && v) o.threads = atoi(argv[++i]);
        else if (!strcmp(a, "--dim") && v) o.dim = atoi(argv[++i]);
        else if (!strcmp(a, "--id") && v) o.model_id = argv[++i];
        else if (!strcmp(a, "--bench") && v) bench = atoi(argv[++i]);
        else if (!strcmp(a, "--cpu")) o.cpu_only = 1;
        else if (!strcmp(a, "--info")) info = 1;
        else if (!strcmp(a, "-v") || !strcmp(a, "--verbose")) verbose = 1;
        else {
            fprintf(stderr, "qembed: unknown option %s\n%s", a, USAGE);
            return 2;
        }
    }
    enum qembed_task fixed = QEMBED_DOCUMENT;
    int per_line = !strcmp(task, "lines");
    if (!per_line && task_of(task, &fixed)) {
        fprintf(stderr, "qembed: unknown task %s\n", task);
        return 2;
    }
    if (!batch) batch = 1;
    size_t len = 0, cap = 1 << 16, n = 0;
    char *in = malloc(cap), *line;
    for (size_t r; !info && in && (r = fread(in + len, 1, cap - len - 1, stdin)) > 0;) {
        len += r;
        if (cap - len < 2) {
            char *t = realloc(in, cap * 2);
            if (!t) {
                free(in);
                in = NULL;
                break;
            }
            in = t;
            cap *= 2;
        }
    }
    if (!in) {
        fprintf(stderr, "qembed: out of memory\n");
        return 1;
    }
    in[len] = 0;
    size_t lines = len && in[len - 1] != '\n';
    for (size_t i = 0; i < len; i++) lines += in[i] == '\n';
    char **texts = malloc((lines ? lines : 1) * sizeof *texts);
    enum qembed_task *tasks = malloc((lines ? lines : 1) * sizeof *tasks);
    if (!texts || !tasks) {
        fprintf(stderr, "qembed: out of memory\n");
        return 1;
    }
    for (char *p = in, *end = in + len; p < end; p = line + 1) {
        line = memchr(p, '\n', (size_t)(end - p));
        if (!line) line = end;
        *line = 0;
        if (line > p && line[-1] == '\r') line[-1] = 0;
        char *s = p;
        tasks[n] = fixed;
        if (per_line) {
            char *tab = strchr(p, '\t');
            if (!tab) {
                fprintf(stderr, "qembed: line %zu has no task\n", n + 1);
                return 2;
            }
            *tab = 0;
            if (task_of(p, &tasks[n])) {
                fprintf(stderr, "qembed: line %zu: unknown task %s\n", n + 1, p);
                return 2;
            }
            s = tab + 1;
        }
        unescape(s);
        texts[n++] = s;
    }
    qembed_err err = {0};
    o.log = log_stderr;
    o.log_ctx = verbose ? &o : NULL;
    double t0 = now();
    qembed *e;
    if (qembed_open(&o, &e, &err)) {
        fprintf(stderr, "qembed: %s\n", err.msg);
        return 1;
    }
    double t_load = now() - t0;
    if (verbose) fprintf(stderr, "qembed: %s on %s\n", qembed_backend(e), qembed_device(e));
    if (info) {
        const char *h = NULL;
        qembed_model_hash(e, &h, &err);
        printf("{\"model\":\"%s\",\"dim\":%d,\"hash\":\"%s\",\"backend\":\"%s\",\"device\":\"%s\",\"load_s\":%.3f}\n", qembed_model_id(e),
               qembed_dim(e), h ? h : "", qembed_backend(e), qembed_device(e), t_load);
        qembed_free(e);
        return 0;
    }
    int dim = qembed_dim(e);
    float *out = malloc((n ? n : 1) * (size_t)dim * sizeof *out);
    if (!out) {
        fprintf(stderr, "qembed: out of memory\n");
        qembed_free(e);
        return 1;
    }
    int rc = 0;
    if (bench > 0) {
        size_t bytes = 0;
        for (size_t i = 0; i < n; i++) bytes += strlen(texts[i]);
        double best = 1e30, sum = 0;
        for (int r = 0; r < bench && !rc; r++) {
            double t = now();
            rc = run(e, tasks, texts, n, batch, out, &err);
            t = now() - t;
            sum += t;
            if (t < best) best = t;
        }
        if (!rc)
            fprintf(stderr, "{\"backend\":\"%s\",\"device\":\"%s\",\"texts\":%zu,\"bytes\":%zu,\"batch\":%zu,\"runs\":%d,\"load_s\":%.3f,\"best_s\":%.4f,\"mean_s\":%.4f,\"texts_per_s\":%.1f}\n",
                    qembed_backend(e), qembed_device(e), n, bytes, batch, bench, t_load, best, sum / bench, n / best);
    } else {
        rc = run(e, tasks, texts, n, batch, out, &err);
        for (size_t i = 0; !rc && i < n; i++) {
            for (int k = 0; k < dim; k++) printf(k ? " %.9g" : "%.9g", out[i * (size_t)dim + k]);
            putchar('\n');
        }
    }
    if (rc) fprintf(stderr, "qembed: %s\n", err.msg);
    free(in);
    free(texts);
    free(tasks);
    free(out);
    qembed_free(e);
    return rc ? 1 : 0;
}
