#include <stddef.h>
#include <stdint.h>

#include "yaml.h"

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
  quadra_arena a = {0};
  quadra_err e = {0};
  char *t = quadra_strndup(&a, (const char *)d, n);
  quadra_env_expand(&a, t);
  qj *v = quadra_yaml_parse(&a, t, n, &e);
  if (v) {
    quadra_buf b = {0};
    quadra_yaml_emit(&b, v, 0);
    quadra_buf_free(&b);
  }
  quadra_arena_reset(&a);
  return 0;
}
