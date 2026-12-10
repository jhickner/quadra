#ifndef QUADRA_VECTORS_H
#define QUADRA_VECTORS_H

#include "app.h"

#define QUADRA_FN_SIMILAR "urn:quadra:similar"
#define QUADRA_FN_KNN "urn:quadra:knn"
#define QUADRA_FN_SNIPPET "urn:quadra:snippet"

void quadra_vectors_start(quadra_ctx *x);
void quadra_vectors_stop(quadra_app *app);
int quadra_vectors_on(quadra_app *app);
void quadra_vectors_gate(quadra_ctx *x, quadra_conn *c, const char *text, const qj *person, const char *allow_sql, int acl_all);
qj *quadra_vectors_settings(quadra_ctx *x, const char *text, const qj *person);
qj *quadra_vectors_sync(quadra_ctx *x);
qj *quadra_chunks_sync(quadra_ctx *x);
qj *quadra_vectors_state(quadra_ctx *x);
qj *quadra_vectors_models(quadra_ctx *x);
qj *quadra_vectors_hashes(quadra_ctx *x, const char *model, const char *after, long long size);
long long quadra_vectors_drop(quadra_ctx *x, const char *model, const qj *nodes);
qj *quadra_vectors_load_lines(quadra_ctx *x, const char *model, const char *author, const char *source, long (*next)(void *ctx, char *buf, size_t n), void *ctx);
qj *quadra_chunks_load_lines(quadra_ctx *x, const char *model, const char *author, const char *source, long (*next)(void *ctx, char *buf, size_t n), void *ctx);
int quadra_vectors_chunks_on(quadra_app *app);
const char *quadra_vectors_model(quadra_app *app);
int quadra_vectors_dim(quadra_app *app);

#endif
