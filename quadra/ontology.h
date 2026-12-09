#ifndef QUADRA_ONTOLOGY_H
#define QUADRA_ONTOLOGY_H

#include "app.h"

typedef struct quadra_pinned quadra_pinned;

void quadra_onto_start(quadra_ctx *x);
int quadra_onto_on(quadra_app *app);
quadra_pinned *quadra_onto_active(quadra_app *app);
quadra_pinned *quadra_onto_resolve(quadra_ctx *x, const char *ref);
qj *quadra_onto_check_edits(quadra_ctx *x, const qj *edits, const qj *extra_allow);
qj *quadra_pinned_check_edits(quadra_ctx *x, quadra_pinned *p, const qj *edits, const qj *extra_allow);
qj *quadra_onto_recheck(quadra_ctx *x, quadra_pinned *p, int limit);
long long quadra_onto_apply(quadra_ctx *x, quadra_pinned *p, const qj *report);
qj *quadra_onto_view(quadra_ctx *x);
qj *quadra_pinned_view(quadra_ctx *x, quadra_pinned *p);
qj *quadra_pinned_key(quadra_ctx *x, quadra_pinned *p);
qj *quadra_pinned_parts(quadra_ctx *x, quadra_pinned *p);
int quadra_pinned_in_ns(quadra_pinned *p, const char *iri);
int quadra_pinned_link_pred(quadra_pinned *p, const char *iri);

#endif
