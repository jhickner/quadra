#ifndef QUADRA_TERMS_H
#define QUADRA_TERMS_H

#include "json.h"

#define Q_XSD "http://www.w3.org/2001/XMLSchema#"
#define Q_RDF "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
#define Q_RDFS "http://www.w3.org/2000/01/rdf-schema#"
#define Q_OWL "http://www.w3.org/2002/07/owl#"
#define Q_SKOS "http://www.w3.org/2004/02/skos/core#"
#define Q_PROV "http://www.w3.org/ns/prov#"
#define Q_DCT "http://purl.org/dc/terms/"
#define Q_VS "http://www.w3.org/2003/06/sw-vocab-status/ns#"
#define Q_SH "http://www.w3.org/ns/shacl#"
#define Q_OBO "http://www.geneontology.org/formats/oboInOwl#"
#define Q_RDF_TYPE Q_RDF "type"
#define Q_STATUS Q_VS "term_status"
#define Q_DEPRECATED Q_OWL "deprecated"
#define Q_REPLACED_BY Q_DCT "isReplacedBy"
#define Q_CONSIDER Q_OBO "consider"
#define Q_DERIVED Q_PROV "wasDerivedFrom"

extern const char *const quadra_std_prefixes[][2];

typedef struct {
  const char *name, *iri;
  size_t len;
} quadra_prefix;

typedef struct {
  quadra_prefix *v;
  int n;
} quadra_prefixes;

quadra_prefixes quadra_prefixes_make(quadra_arena *a, const quadra_prefix *pairs, int n);
const char *quadra_qname(quadra_arena *a, const quadra_prefixes *p, const char *iri);
const char *quadra_prefix_of(const quadra_prefixes *p, const char *iri);
const char *quadra_expand(quadra_arena *a, const quadra_prefixes *p, const char *q);
const char *quadra_short(quadra_arena *a, const quadra_prefixes *p, const char *nt);
const char *quadra_prefix_iri(const quadra_prefixes *p, const char *name);

qj *quadra_term_parse(quadra_arena *a, const char *nt);
const char *quadra_term_value(quadra_arena *a, const char *nt);
char *quadra_nt_iri(quadra_arena *a, const char *iri);
char *quadra_nt_lit(quadra_arena *a, const char *v, const char *dt, const char *lang);
char *quadra_nt_esc(quadra_arena *a, const char *s);
char *quadra_nt_unesc(quadra_arena *a, const char *s, size_t n);
char *quadra_term_from_json(quadra_arena *a, const qj *t);
int quadra_is_iri(const char *s);
char *quadra_coerce(quadra_arena *a, const qj *v, const char *kind, quadra_err *e);
char *quadra_iri_of(quadra_arena *a, const char *nt);

#endif
