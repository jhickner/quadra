#include <stddef.h>
#include <stdint.h>

#include "http.h"

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
  quadra_arena a = {0};
  quadra_req r;
  if (!quadra_req_parse(&r, &a, (const char *)d, n)) {
    quadra_req_header(&r, "content-type");
    quadra_req_param(&r, "query");
  }
  quadra_parse_query(&a, (const char *)d, n);
  quadra_arena_reset(&a);
  return 0;
}
