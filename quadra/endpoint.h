#ifndef QUADRA_ENDPOINT_H
#define QUADRA_ENDPOINT_H

#include "http.h"

typedef struct quadra_runs quadra_runs;

qj *quadra_app_query(quadra_ctx *x, const char *text, const qj *person, long long version, long long limit, const char *run);
qj *quadra_app_query_page(quadra_ctx *x, const char *text, const qj *person, long long version, const char *run, long long page, long long size);
void quadra_sparql_stream(quadra_ctx *x, quadra_req *r, const char *text, const qj *person, long long version, const char *accept);
qj *quadra_app_explain(quadra_ctx *x, const char *text, const qj *person, long long version, int analyze);
qj *quadra_sparql_json(quadra_ctx *x, const qj *res);
const char *quadra_sparql_format(quadra_ctx *x, const qj *res, const char *accept, size_t *n, const char **ctype);
qj *quadra_sparql_rows(quadra_ctx *x, const char *text, long long version);
int quadra_cancel_run(quadra_app *app, const char *run);
int quadra_stream_accept(const char *accept);
const char *quadra_vis_sql(quadra_ctx *x, const qj *person, quadra_conn *c, int *all);
const char *quadra_vis_ids(quadra_ctx *x, const qj *person);
void quadra_vis_sync(quadra_ctx *x);

#endif
