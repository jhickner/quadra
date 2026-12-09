#include <stddef.h>
#include <stdint.h>

#include "serd/serd.h"
#include "terms.h"

static SerdStatus stmt(void *h, SerdStatementFlags f, const SerdNode *g, const SerdNode *s, const SerdNode *p, const SerdNode *o, const SerdNode *dt,
                       const SerdNode *l) {
  (void)f, (void)g, (void)s, (void)p, (void)dt, (void)l;
  quadra_arena *a = h;
  if (o->type == SERD_LITERAL) quadra_term_parse(a, quadra_nt_lit(a, (const char *)o->buf, 0, 0));
  return SERD_SUCCESS;
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
  quadra_arena a = {0};
  char *t = quadra_strndup(&a, (const char *)d, n);
  for (int syn = 0; syn < 3; syn++) {
    SerdReader *r = serd_reader_new(syn == 0 ? SERD_NQUADS : syn == 1 ? SERD_TURTLE : SERD_TRIG, &a, 0, 0, 0, stmt, 0);
    serd_reader_set_strict(r, 1);
    serd_reader_read_string(r, (const uint8_t *)t);
    serd_reader_free(r);
  }
  quadra_term_parse(&a, t);
  quadra_arena_reset(&a);
  return 0;
}
