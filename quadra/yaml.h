#ifndef QUADRA_YAML_H
#define QUADRA_YAML_H

#include "json.h"

qj *quadra_yaml_parse(quadra_arena *a, const char *text, size_t n, quadra_err *e);
char *quadra_env_expand(quadra_arena *a, const char *text);
void quadra_yaml_emit(quadra_buf *b, const qj *v, int indent);

#endif
