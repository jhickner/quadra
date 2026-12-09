#ifndef QUADRA_CHANGES_H
#define QUADRA_CHANGES_H

#include "app.h"

typedef struct {
  const char *text, *title;
  const char *cls;
} quadra_built;

typedef struct {
  qj *res, *graphs, *subjects, *checks;
  const char *cls;
} quadra_eval;

const char *quadra_cs_ref(quadra_ctx *x, long long id);
const char *quadra_put_artifact(quadra_ctx *x, const char *data, size_t n);
const char *quadra_artifact_path(quadra_ctx *x, const char *h);
const char *quadra_graph_param(quadra_ctx *x, const char *v, const qj *person);
qj *quadra_ensure_graph(quadra_ctx *x, const char *key, const qj *person);
quadra_built quadra_cs_build(quadra_ctx *x, const char *action, const qj *params, const qj *person);
qj *quadra_stage(quadra_ctx *x, const char *text, const qj *checks, int apply, const char *expect, const char *action, const qj *params, int with_shacl,
                 const qj *focus);
quadra_eval quadra_cs_evaluate(quadra_ctx *x, const char *text, const qj *person, const char *spec_class);
qj *quadra_cs_requirements(quadra_ctx *x, const qj *graphs, const char *cls, const qj *person, const qj *edits, const qj *origin);
qj *quadra_cs_row(quadra_ctx *x, long long id);
qj *quadra_cs_propose(quadra_ctx *x, const char *action, const qj *params, const qj *person, const char *title, const char *note, const qj *origin,
                      const qj *workspace, const qj *meta);
qj *quadra_cs_amend(quadra_ctx *x, long long id, const qj *person, const qj *params, const char *title, const char *note);
qj *quadra_cs_withdraw(quadra_ctx *x, long long id, const qj *person);
qj *quadra_cs_decide(quadra_ctx *x, long long id, const qj *person, const char *decision, const char *note);
qj *quadra_cs_return(quadra_ctx *x, long long id, const qj *person, const char *note);
qj *quadra_cs_post_check(quadra_ctx *x, long long id, const qj *person, const char *name, const char *state, const char *summary, const char *url);
qj *quadra_cs_attach(quadra_ctx *x, long long id, const qj *person, const char *action, const qj *params, const char *title, const char *note);
qj *quadra_cs_view(quadra_ctx *x, long long id, const qj *person, int full);
qj *quadra_cs_card(quadra_ctx *x, long long id);
qj *quadra_cs_migrate(quadra_ctx *x, const qj *items, const qj *person, int record);
long long quadra_cs_comment(quadra_ctx *x, const char *target, const qj *person, const char *body, int decided);
long long quadra_workspace_new(quadra_ctx *x, const char *name, const qj *person);
void quadra_event(quadra_ctx *x, const char *kind, long long cs, const qj *data);
void quadra_apply_rule(quadra_ctx *x, qj *c);
qj *quadra_imports(quadra_ctx *x, const char *kind, long long page);
qj *quadra_import_rows(quadra_ctx *x, long long id, const char *after, long long size);
qj *quadra_bulk_load(quadra_ctx *x, const qj *paths, const qj *person, const char *graph, int replace, const char *syntax, const char *title,
                     const qj *params);
qj *quadra_ext_checks(quadra_ctx *x, const qj *c);
void quadra_publish(quadra_ctx *x);
void quadra_violation_finish(quadra_ctx *x, qj *v, const qj *edits);

#endif
