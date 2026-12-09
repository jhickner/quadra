#ifndef QUADRA_CODELINKS_H
#define QUADRA_CODELINKS_H

#include "json.h"

int quadra_code_main(const char *config, int argc, char **argv);
qj *quadra_code_tool(quadra_arena *a, const char *config, int lint, const qj *args);

#endif
