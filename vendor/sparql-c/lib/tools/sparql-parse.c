#define _POSIX_C_SOURCE 200809L
#include "sparql.h"

#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>

static const char *usage =
    "usage: sparql-parse [--update | --any] [--base IRI] [--ast | --algebra] FILE\n"
    "       sparql-parse --batch [ARGS...]\n"
    "Parse a SPARQL 1.1 query (default) or update request from FILE ('-' for stdin).\n"
    "  --update     parse as SPARQL 1.1 Update\n"
    "  --any        accept a query or an update\n"
    "  --base IRI   base IRI for relative IRIs (default: the file's file:// IRI)\n"
    "  --ast        print the syntax tree as an S-expression\n"
    "  --algebra    print the SPARQL algebra as an S-expression\n"
    "  --batch      read requests from stdin, one per line, arguments separated by tabs and appended\n"
    "               to ARGS; answer each with 'RC NOUT NERR\\n' then NOUT bytes of stdout and NERR of stderr\n"
    "Exit status: 0 parsed, 1 syntax error (message on stderr), 2 usage or I/O error.\n";

static char *slurp(const char *path, long *n) {
  FILE *f = strcmp(path, "-") ? fopen(path, "rb") : stdin;
  if (!f) return 0;
  size_t cap = 65536, len = 0;
  char *b = malloc(cap);
  for (size_t r; b && (r = fread(b + len, 1, cap - len, f)) > 0;) {
    len += r;
    if (len == cap) {
      char *nb = realloc(b, cap *= 2);
      if (!nb) free(b);
      b = nb;
    }
  }
  if (f != stdin) fclose(f);
  if (b) b[len] = 0, *n = (long)len;
  return b;
}

static int run(int argc, char **argv, FILE *out, FILE *err) {
  sp_options o = {0};
  o.accept = SP_ACCEPT_QUERY;
  int print = 0;
  const char *file = 0;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--update")) o.accept = SP_ACCEPT_UPDATE;
    else if (!strcmp(argv[i], "--any")) o.accept = SP_ACCEPT_ANY;
    else if (!strcmp(argv[i], "--ast")) print = 1;
    else if (!strcmp(argv[i], "--algebra")) print = 2;
    else if (!strcmp(argv[i], "--base") && i + 1 < argc) o.base = argv[++i];
    else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
      fputs(usage, out);
      return 0;
    } else if (!file && (argv[i][0] != '-' || !strcmp(argv[i], "-"))) file = argv[i];
    else {
      fputs(usage, err);
      return 2;
    }
  }
  if (!file) {
    fputs(usage, err);
    return 2;
  }
  char base[PATH_MAX + 16];
  if (!o.base && strcmp(file, "-")) {
    char cwd[PATH_MAX];
    if (file[0] == '/') snprintf(base, sizeof base, "file://%s", file), o.base = base;
    else if (getcwd(cwd, sizeof cwd)) snprintf(base, sizeof base, "file://%s/%s", cwd, file), o.base = base;
  }
  long n = 0;
  char *text = slurp(file, &n);
  if (!text) {
    fprintf(err, "sparql-parse: cannot read %s\n", file);
    return 2;
  }
  sp_request *r = 0;
  sp_error e;
  int rc = sp_parse(text, (int)n, &o, &r, &e);
  free(text);
  if (rc != SP_OK) {
    if (rc == SP_NOMEM) fprintf(err, "%s: out of memory\n", file);
    else fprintf(err, "%s:%d:%d: %s\n", file, e.line, e.col, e.msg);
    return rc == SP_NOMEM ? 2 : 1;
  }
  if (print) {
    char *s = sp_request_sse(r, print == 2, 0);
    if (s) fputs(s, out), fputc('\n', out);
    sp_free(s, 0);
  }
  sp_request_free(r);
  return 0;
}

static int batch(int argc, char **argv) {
  char *line = 0;
  size_t cap = 0;
  ssize_t len;
  while ((len = getline(&line, &cap, stdin)) > 0) {
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
    int na = argc + 2;
    for (ssize_t i = 0; i < len; i++) na += line[i] == '\t';
    char **av = malloc(sizeof *av * (size_t)(na + 1));
    if (!av) return 2;
    int k = 0;
    av[k++] = "sparql-parse";
    for (int i = 0; i < argc; i++) av[k++] = argv[i];
    if (len) {
      for (char *t = line, *e; t; t = e) {
        if ((e = strchr(t, '\t'))) *e++ = 0;
        av[k++] = t;
      }
    }
    av[k] = 0;
    char *ob = 0, *eb = 0;
    size_t on = 0, en = 0;
    FILE *o = open_memstream(&ob, &on), *e = open_memstream(&eb, &en);
    if (!o || !e) return 2;
    int rc = run(k, av, o, e);
    fclose(o);
    fclose(e);
    printf("%d %zu %zu\n", rc, on, en);
    fwrite(ob, 1, on, stdout);
    fwrite(eb, 1, en, stdout);
    fflush(stdout);
    free(ob);
    free(eb);
    free(av);
  }
  free(line);
  return 0;
}

int main(int argc, char **argv) {
  for (int i = 1; i < argc; i++)
    if (!strcmp(argv[i], "--batch")) {
      for (int k = i; k + 1 < argc; k++) argv[k] = argv[k + 1];
      return batch(argc - 2, argv + 1);
    }
  return run(argc, argv, stdout, stderr);
}
