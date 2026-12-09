#ifndef QUADRA_LINKS_H
#define QUADRA_LINKS_H

#include "app.h"

qj *quadra_links_resolve(quadra_ctx *x, const qj *iris, const qj *person, long long version);
qj *quadra_links_attach(quadra_ctx *x, qj *items, const qj *person, long long version);

#endif
