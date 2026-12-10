#ifndef QUADRA_IX_H
#define QUADRA_IX_H

#include "app.h"

void quadra_ix_catch_up(quadra_ctx *x);
void quadra_ix_catch_up_txn(quadra_ctx *x);
void quadra_ix_rebuild(quadra_ctx *x);
void quadra_ix_reindex_since(quadra_ctx *x, long long to);
void quadra_ix_reindex_graphs(quadra_ctx *x, const qj *iris);
void quadra_ix_reset_end(quadra_ctx *x, long long to);
void quadra_ix_start(quadra_app *app);
void quadra_ix_stop(quadra_app *app);
void quadra_ix_release(quadra_app *app);
qj *quadra_ix_status(quadra_ctx *x);
int quadra_ix_rebuilding(quadra_app *app);

const char *quadra_qsrc(quadra_ctx *x, long long version);
qj *quadra_readable_gids(quadra_ctx *x, const qj *person);
const char *quadra_vis_in(quadra_ctx *x, const qj *person);
int quadra_cut_hidden(quadra_ctx *x, long long t);
qj *quadra_labels(quadra_ctx *x, const qj *iris);
qj *quadra_item(quadra_ctx *x, const qj *row, const qj *tl);
qj *quadra_term_view(quadra_ctx *x, const char *nt, const qj *lab);
qj *quadra_count_cap(quadra_ctx *x, const char *sql, int n, const char *const *params, long long cap);
qj *quadra_ix_search(quadra_ctx *x, const qj *f, const qj *person, long long page, long long size, const char *sort);
qj *quadra_with_instances(quadra_ctx *x, const qj *ids, const qj *person);
qj *quadra_ix_similar(quadra_ctx *x, const char *text, const qj *person, long long limit);
qj *quadra_resolve(quadra_ctx *x, const char *iri, long long version);
qj *quadra_facts(quadra_ctx *x, const char *iri, const qj *person, long long version, const char *dir, const qj *preds, const char *after, long long size,
                 const qj *skip);
qj *quadra_term(quadra_ctx *x, const char *iri, const qj *person, long long version, long long size);
qj *quadra_term_preview(quadra_ctx *x, const char *iri, const qj *person, long long version);
qj *quadra_tab_count(quadra_ctx *x, const char *iri, const qj *person, const char *tab, long long version, const qj *preds);
qj *quadra_history(quadra_ctx *x, const char *iri, const char *before, long long limit);
qj *quadra_versions(quadra_ctx *x, long long page, long long size, int releases, const char *prefix, int breaking);
qj *quadra_diff(quadra_ctx *x, long long a, long long b, const qj *person, const char *after, long long size);
qj *quadra_diff_count(quadra_ctx *x, long long a, long long b, const qj *person);
const char *quadra_action_label(quadra_ctx *x, const char *key);
qj *quadra_skos_match(quadra_ctx *x);

#define QCAP(x) ((x)->app->cfg->cap)

#endif
