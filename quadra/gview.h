#ifndef QUADRA_GVIEW_H
#define QUADRA_GVIEW_H

#include "app.h"

typedef struct {
  const char *iri, *p, *dir, *sort, *text;
  const qj *ex, *cls_off, *cls_on, *gr_off, *pred_off;
  int cls_inv;
  long long off, size;
} quadra_gv_nb_opts;

qj *quadra_gv_node(quadra_ctx *x, const char *iri, const qj *person, long long version, const qj *ex);
qj *quadra_gv_nb(quadra_ctx *x, const quadra_gv_nb_opts *o, const qj *person, long long version);
qj *quadra_gv_uses(quadra_ctx *x, const char *iri, const char *text, long long off, long long size, const qj *person, long long version);
qj *quadra_gv_classes(quadra_ctx *x, const char *text, const char *sort, long long off, long long size, const qj *person, long long version);
qj *quadra_gv_reach(quadra_ctx *x, const char *iri, int hops, const qj *person, long long version);

qj *quadra_gv_schema(quadra_ctx *x, const char *iri, const qj *person, long long version);
qj *quadra_gv_insts(quadra_ctx *x, const char *iri, const char *text, const char *sort, const qj *f, long long off, long long size, const qj *person, long long version);
qj *quadra_gv_facet(quadra_ctx *x, const char *iri, const char *pred, const char *text, long long off, long long size, const qj *person, long long version);

#endif
