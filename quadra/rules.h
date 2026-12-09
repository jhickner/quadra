#ifndef QUADRA_RULES_H
#define QUADRA_RULES_H

#include "app.h"

void quadra_rules_seed(quadra_ctx *x);
const char *quadra_rref(quadra_ctx *x, long long id);
int quadra_pattern_match(const char *pattern, const char *gk);
int quadra_agent_may_decide(const qj *rule, const qj *person);
qj *quadra_rules_decide(quadra_ctx *x, const qj *rules, const qj *graphs, const char *cls, const qj *person, const qj *edits);
qj *quadra_origin_checks(quadra_ctx *x, const qj *graphs, const qj *origin);
qj *quadra_rule_view(quadra_ctx *x, const qj *r, const qj *matched, const qj *applied, const qj *pending);

#endif
