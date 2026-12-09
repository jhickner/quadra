#ifndef QUADRA_FEDERATE_H
#define QUADRA_FEDERATE_H

#include "json.h"

const char *quadra_federate(quadra_arena *a, const char *text, const qj *allowed, const char *token, int timeout_ms, qj **used, quadra_err *e);

#endif
