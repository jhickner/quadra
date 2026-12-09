#ifndef QUADRA_RE_H
#define QUADRA_RE_H

#include "base.h"

#define QUADRA_RE_GROUPS 16

typedef struct quadra_re quadra_re;

typedef struct {
  int ngroups;
  long start[QUADRA_RE_GROUPS], end[QUADRA_RE_GROUPS];
} quadra_match;

quadra_re *quadra_re_compile(quadra_arena *a, const char *pattern, quadra_err *e);
int quadra_re_search(const quadra_re *re, const char *s, size_t n, size_t from, quadra_match *m);
int quadra_re_match(const quadra_re *re, const char *s, size_t n, quadra_match *m);
int quadra_re_fullmatch(const quadra_re *re, const char *s, size_t n, quadra_match *m);

#endif
