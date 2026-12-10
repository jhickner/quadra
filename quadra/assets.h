#ifndef QUADRA_ASSETS_H
#define QUADRA_ASSETS_H

#include <stddef.h>

typedef struct {
  const char *name;
  const unsigned char *data;
  size_t len;
  const unsigned char *gz;
  size_t gz_len;
  const char *etag;
} quadra_asset;

extern const quadra_asset quadra_assets[];
const quadra_asset *quadra_asset_get(const char *name);

#endif
