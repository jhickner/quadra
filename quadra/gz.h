#ifndef QUADRA_GZ_H
#define QUADRA_GZ_H

#include <stddef.h>

unsigned char *quadra_gzip(const unsigned char *in, size_t n, int level, size_t *out_n);
int quadra_gzip_ok(const char *accept_encoding);

#endif
