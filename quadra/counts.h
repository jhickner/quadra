#ifndef QUADRA_COUNTS_H
#define QUADRA_COUNTS_H

#include "app.h"

typedef struct {
  const char *ns, *q, *section;
  int unused;
  long long off, size;
} quadra_cnt_opts;

void quadra_counts_start(quadra_app *app);
void quadra_counts_stop(quadra_app *app);
int quadra_counts_ready(quadra_ctx *x);
qj *quadra_counts_node(quadra_ctx *x, long long t, const qj *person);
qj *quadra_counts_catalog(quadra_ctx *x, const quadra_cnt_opts *o, const qj *person, long long version);

#endif
