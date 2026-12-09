#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "federate.h"
#include "sparql.h"

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
  for (int accept = 0; accept < 2; accept++) {
    sp_options o;
    memset(&o, 0, sizeof o);
    o.accept = accept ? SP_ACCEPT_UPDATE : SP_ACCEPT_QUERY;
    sp_request *r = 0;
    sp_error e;
    memset(&e, 0, sizeof e);
    if (sp_parse((const char *)d, (int)n, &o, &r, &e) == SP_OK) sp_request_free(r);
  }
  quadra_arena a = {0};
  quadra_err e = {0};
  qj *used = 0;
  char *t = quadra_strndup(&a, (const char *)d, n);
  quadra_federate(&a, t, qj_obj(&a), "", 1, &used, &e);
  quadra_arena_reset(&a);
  return 0;
}
