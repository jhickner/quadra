#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include <string.h>

#include "json.h"

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
  quadra_arena a = {0};
  quadra_err e = {0};
  qj *v = qj_parse(&a, (const char *)d, n, &e);
  if (v) {
    char *t = qj_text(&a, v);
    qj *w = qj_parse(&a, t, strlen(t), &e);
    if (!w || !qj_eq(v, w)) abort();
  }
  quadra_arena_reset(&a);
  return 0;
}
