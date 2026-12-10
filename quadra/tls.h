#ifndef QUADRA_TLS_H
#define QUADRA_TLS_H

#include "base.h"

typedef struct quadra_tls quadra_tls;

quadra_tls *quadra_tls_open(int fd, const char *host, int timeout_ms, quadra_err *e);
long quadra_tls_send(quadra_tls *t, const void *p, size_t n);
long quadra_tls_recv(quadra_tls *t, void *p, size_t n);
void quadra_tls_close(quadra_tls *t);
void quadra_tls_set_timeout(quadra_tls *t, int timeout_ms);

#endif
