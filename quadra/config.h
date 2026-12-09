#ifndef QUADRA_CONFIG_H
#define QUADRA_CONFIG_H

#include <pthread.h>

#include "terms.h"

typedef struct {
  qj *graphs;
  qj *by_iri;
  quadra_prefixes prefixes;
  qj *onto_ns;
} quadra_reg;

typedef struct {
  quadra_arena a;
  char *text, *path, *hash, *dir;
  qj *raw, *instance, *dev, *modules, *kinds, *teams, *namespaces, *ns_sorted, *groups, *markings, *roles, *people, *tokens;
  qj *approval_rules, *standing_rules, *required_checks, *transitive, *label_preds, *def_preds, *actions, *load_allowlist;
  qj *consumers, *origins, *mcp, *limits, *artifacts, *catalog, *ontology, *statuses, *policies, *derived;
  qj *graph_prefixes, *prefix_of, *default_role, *open_person;
  const char *name, *board, *server_id, *graph_pattern, *default_rule_name, *base_iri;
  long long cap;
  quadra_reg *reg;
  pthread_mutex_t mu;
} quadra_config;

quadra_config *quadra_config_load(const char *path, quadra_err *e);
quadra_config *quadra_config_parse(const char *text, const char *path, quadra_err *e);
quadra_reg *quadra_cfg_reg(quadra_config *c);

const char *quadra_cfg_graph_iri(quadra_config *c, quadra_arena *a, const char *key);
int quadra_cfg_is_multi(quadra_config *c, const char *kind);
int quadra_cfg_dynamic_key(quadra_config *c, const char *key);
const char *quadra_cfg_dynamic_key_for_iri(quadra_config *c, quadra_arena *a, const char *iri);
int quadra_cfg_prefix_graph(quadra_config *c, const char *key);
qj *quadra_cfg_add_graph(quadra_config *c, const char *key, const qj *extra);
void quadra_cfg_drop_graph(quadra_config *c, const char *key);
void quadra_cfg_add_graphs(quadra_config *c, const qj *keys);
void quadra_cfg_add_prefixes(quadra_config *c, const qj *pairs);
void quadra_cfg_set_onto_ns(quadra_config *c, const qj *ns);
qj *quadra_cfg_graph(quadra_config *c, const char *key);
qj *quadra_cfg_graph_by_iri(quadra_config *c, const char *iri);
qj *quadra_cfg_graph_info(quadra_config *c, quadra_arena *a, const char *key);
qj *quadra_cfg_listed_graphs(quadra_config *c, quadra_arena *a);
const char *quadra_cfg_kind_label(quadra_config *c, const char *kind);
qj *quadra_cfg_ns_for(quadra_config *c, const char *iri);
const char *quadra_cfg_graph_key_for(quadra_config *c, quadra_arena *a, const char *iri);
const char *quadra_cfg_graph_iri_for(quadra_config *c, quadra_arena *a, const char *iri);
const char *quadra_cfg_group_label(quadra_config *c, const char *g);
const char *quadra_cfg_status_label(quadra_config *c, quadra_arena *a, const char *s);
const char *quadra_cfg_default_status(quadra_config *c, const qj *graph);
qj *quadra_cfg_role_of(quadra_config *c, const qj *person);
const char *quadra_cfg_kind_of(quadra_config *c, const qj *person);
int quadra_cfg_can(quadra_config *c, const qj *person, const char *what);
int quadra_cfg_board(quadra_config *c, const qj *person);
qj *quadra_cfg_readable_markings(quadra_config *c, quadra_arena *a, const qj *person);
qj *quadra_cfg_limits_for(quadra_config *c, quadra_arena *a, const qj *person);
qj *quadra_cfg_mcp_for(quadra_config *c, quadra_arena *a, const qj *person);
qj *quadra_cfg_public(quadra_config *c, quadra_arena *a);
int quadra_cfg_in_ontology(quadra_config *c, const char *iri);
const char *quadra_cfg_person_name(quadra_config *c, const char *id);
qj *quadra_cfg_person(quadra_config *c, const char *id);
qj *quadra_cfg_readable_graphs(quadra_config *c, quadra_arena *a, const qj *person);
const char *quadra_cfg_short(quadra_config *c, quadra_arena *a, const char *nt);
const char *quadra_cfg_qname(quadra_config *c, quadra_arena *a, const char *iri);

#endif
