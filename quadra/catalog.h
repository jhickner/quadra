#ifndef QUADRA_CATALOG_H
#define QUADRA_CATALOG_H

#include "http.h"

void quadra_catalog_start(quadra_ctx *x);
void quadra_catalog_stop(quadra_app *app);
int quadra_catalog_on(quadra_app *app);
void quadra_catalog_publish(quadra_app *app);
qj *quadra_catalog_entries(quadra_ctx *x, int fresh, quadra_err *e);
qj *quadra_catalog_check_links(quadra_ctx *x, const qj *edits);
qj *quadra_catalog_endpoints(quadra_ctx *x);
qj *quadra_catalog_status(quadra_ctx *x);
const char *quadra_catalog_peer_token(quadra_app *app);

typedef struct {
  const char *db, *schema;
  qj *tokens;
} quadra_catalog_server;

void quadra_catalog_handle(void *ctx, quadra_ctx *x, quadra_req *r);
int quadra_catalog_init(quadra_ctx *x, quadra_catalog_server *s);

#endif
