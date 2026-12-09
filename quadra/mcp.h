#ifndef QUADRA_MCP_H
#define QUADRA_MCP_H

#include "http.h"

int quadra_mcp_main(int argc, char **argv);
void quadra_mcp_http(quadra_ctx *x, quadra_req *r);

#endif
