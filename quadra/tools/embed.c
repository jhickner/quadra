#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gz.h"

typedef struct {
  const char *name, *path;
  unsigned char *raw, *out;
  size_t raw_n, out_n;
  char hash[17];
} asset;

static int ends(const char *s, const char *x) {
  size_t a = strlen(s), b = strlen(x);
  return a >= b && !strcmp(s + a - b, x);
}

static int is_text(const char *n) { return ends(n, ".html") || ends(n, ".css") || ends(n, ".js") || ends(n, ".svg"); }

static int refs(const char *n) { return ends(n, ".html") || ends(n, ".css") || ends(n, ".js"); }

static void fnv(const unsigned char *p, size_t n, char out[17]) {
  uint64_t h = 1469598103934665603ULL;
  for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ULL;
  snprintf(out, 17, "%016llx", (unsigned long long)h);
}

static void rewrite(asset *a, asset *all, int n) {
  free(a->out);
  size_t cap = a->raw_n + 1024, m = 0;
  unsigned char *o = malloc(cap);
  if (!o) exit(1);
  for (size_t i = 0; i < a->raw_n;) {
    int hit = -1;
    size_t nl = 0;
    if (a->raw[i] == '/' && i + 5 <= a->raw_n && !memcmp(a->raw + i, "/web/", 5))
      for (int k = 0; k < n; k++) {
        size_t l = strlen(all[k].name);
        if (l > 4 && !strncmp(all[k].name, "web/", 4) && i + 1 + l < a->raw_n && !memcmp(a->raw + i + 1, all[k].name, l) && strchr("\"')", a->raw[i + 1 + l])) {
          hit = k;
          nl = l;
        }
      }
    size_t need = hit >= 0 ? 1 + nl + 16 : 1;
    if (m + need >= cap) {
      cap = cap * 2 + need;
      o = realloc(o, cap);
      if (!o) exit(1);
    }
    if (hit < 0) {
      o[m++] = a->raw[i++];
      continue;
    }
    memcpy(o + m, a->raw + i, 1 + nl);
    m += 1 + nl;
    memcpy(o + m, "?v=", 3);
    memcpy(o + m + 3, all[hit].hash, 12);
    m += 15;
    i += 1 + nl;
  }
  a->out = o;
  a->out_n = m;
}

static void emit(FILE *o, const char *id, const unsigned char *p, size_t n) {
  fprintf(o, "static const unsigned char %s[] = {", id);
  for (size_t i = 0; i < n; i++) fprintf(o, "%s%d", i == 0 ? "\n" : i % 32 ? "," : ",\n", p[i]);
  fprintf(o, "%s0};\n", n ? "," : "");
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fputs("usage: embed OUT.c NAME=PATH...\n", stderr);
    return 2;
  }
  int n = argc - 2;
  asset *as = calloc((size_t)n + 1, sizeof *as);
  if (!as) return 1;
  for (int i = 0; i < n; i++) {
    char *eq = strchr(argv[i + 2], '=');
    if (!eq) return 2;
    *eq = 0;
    as[i].name = argv[i + 2];
    as[i].path = eq + 1;
    FILE *f = fopen(as[i].path, "rb");
    if (!f) {
      fprintf(stderr, "embed: cannot open %s\n", as[i].path);
      return 1;
    }
    size_t cap = 65536;
    as[i].raw = malloc(cap);
    size_t k;
    while (as[i].raw && (k = fread(as[i].raw + as[i].raw_n, 1, cap - as[i].raw_n, f)) > 0) {
      as[i].raw_n += k;
      if (as[i].raw_n == cap) as[i].raw = realloc(as[i].raw, cap *= 2);
    }
    fclose(f);
    if (!as[i].raw) return 1;
    as[i].out = malloc(as[i].raw_n + 1);
    if (!as[i].out) return 1;
    memcpy(as[i].out, as[i].raw, as[i].raw_n);
    as[i].out_n = as[i].raw_n;
    fnv(as[i].out, as[i].out_n, as[i].hash);
  }
  for (int round = 0; round < 3; round++) {
    for (int i = 0; i < n; i++)
      if (refs(as[i].name)) rewrite(&as[i], as, n);
    for (int i = 0; i < n; i++) fnv(as[i].out, as[i].out_n, as[i].hash);
  }
  FILE *o = fopen(argv[1], "w");
  if (!o) return 1;
  fputs("#include \"assets.h\"\n\n", o);
  for (int i = 0; i < n; i++) {
    char id[32];
    snprintf(id, sizeof id, "a%d", i);
    emit(o, id, as[i].out, as[i].out_n);
    size_t gn = 0;
    unsigned char *g = is_text(as[i].name) && as[i].out_n > 256 ? quadra_gzip(as[i].out, as[i].out_n, 9, &gn) : 0;
    if (g && gn * 10 < as[i].out_n * 9) {
      snprintf(id, sizeof id, "z%d", i);
      emit(o, id, g, gn);
      fprintf(o, "#define Z%d z%d\n#define ZL%d %zu\n", i, i, i, gn);
    } else fprintf(o, "#define Z%d 0\n#define ZL%d 0\n", i, i);
    free(g);
  }
  fputs("\nconst quadra_asset quadra_assets[] = {\n", o);
  for (int i = 0; i < n; i++) fprintf(o, "  {\"%s\", a%d, %zu, Z%d, ZL%d, \"\\\"%s\\\"\"},\n", as[i].name, i, as[i].out_n, i, i, as[i].hash);
  fputs("  {0, 0, 0, 0, 0, 0}};\n", o);
  return fclose(o) ? 1 : 0;
}
