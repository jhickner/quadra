#ifndef SPM_QUAD_H
#define SPM_QUAD_H

#include "spc.h"

typedef struct {
  void *ctx;
  long long (*lookup)(void *ctx, int k, const char *v, const char *dt, const char *lang);
  int (*pstat)(void *ctx, long long p, double *n, double *ns, double *no);
  int (*closure_pred)(void *ctx, long long p);
  int (*named_graphs)(void *ctx, long long **ids, int *n);
  const char *(*knn)(void *ctx, const char *iri);
  int (*pdup)(void *ctx, long long p);
  const char *(*knn_score)(void *ctx, const char *iri);
  const char *(*knn_col)(void *ctx, const char *iri, int i, const char **col);
} spm_quad_host;

typedef struct {
  const spm_quad_host *host;
  long long as_of;
  int fixed_order;
  int acl_on;
  long long *acl;
  int nacl;
  int acl_rel, dflt_rel;
  int ds_set, explicit_ds;
  long long *dflt;
  int ndflt;
  long long *named;
  int nnamed;
} spm_quad;

extern const spc_mapping spm_quad_mapping;

void spm_quad_init(spm_quad *m, const spm_quad_host *h);
void spm_quad_clear(spm_quad *m);
int spm_quad_dataset(spc *c, spm_quad *m, const sp_node *from, const sp_node *named);
int spm_quad_dataset_ids(spm_quad *m, const long long *dflt, int ndflt, const long long *named, int nnamed, int explicit_ds);
char *spm_quad_scan_src(spc *c, spm_quad *m);

#endif
