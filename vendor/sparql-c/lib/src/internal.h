#ifndef SP_INTERNAL_H
#define SP_INTERNAL_H

#include "sparql.h"

#include <stdint.h>

#ifndef SP_PUBLIC
#define SP_PUBLIC __attribute__((visibility("default")))
#endif

#define XSD "http://www.w3.org/2001/XMLSchema#"
#define RDFNS "http://www.w3.org/1999/02/22-rdf-syntax-ns#"

typedef struct sp_chunk sp_chunk;
struct sp_chunk {
  sp_chunk *next;
  size_t cap, used;
};

typedef struct {
  const sp_alloc *al;
  sp_chunk *head;
  int oom;
  int nhidden;
} sp_arena;

extern const sp_alloc sp_default_alloc;

void *sp_ar_alloc(sp_arena *a, size_t n);
char *sp_ar_dup(sp_arena *a, const char *s, int n);
void sp_arena_free(sp_arena *a);

int sp_utf8_decode(const unsigned char *s, int n, uint32_t *cp);
int sp_utf8_encode(uint32_t cp, char *out);
int sp_iri_check(const char *s, int n, int absolute);
char *sp_iri_resolve(const sp_alloc *al, const char *base, int bn, const char *ref, int rn, int *outn);

sp_node *sp_ar_node(sp_arena *a, int type, int line, int col);
int sp_ar_add(sp_arena *a, sp_node *parent, sp_node *kid);
int sp_algebra_query(sp_arena *a, sp_query *q);
int sp_algebra_op(sp_arena *a, sp_op *op);

#endif
