#include "mcp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codelinks.h"
#include "api.h"
#include "http.h"

typedef struct {
  const char *name, *desc, *method, *path, *params;
  int kind;
} tool;

enum { T_GET, T_POST, T_SPECIAL };

static const char *SPARQL_DESC =
    "Run a SPARQL 1.1 query (SELECT, ASK, CONSTRUCT, DESCRIBE). Every fact lives in a named graph; the default graph is the union of graphs you may read. version: number "
    "or release name. changeset: preview with that change set staged. quadra:similar(a, b) with PREFIX quadra: <urn:quadra:> gives the cosine similarity (xsd:double) of two "
    "terms, of a term and a text, or of a term and a query vector given as a JSON array string of the embedding's numbers, e.g. BIND(quadra:similar(?t, \"rail stays on after suspend\") AS ?score) ORDER BY DESC(?score). For nearest-neighbour search over the vector "
    "index, put ?t quadra:knn (\"rail stays on after suspend\" 20) first in the pattern: it binds the 20 nearest nodes you may read; a node IRI or a query vector string \"[0.12, -0.5, ...]\" works in place of the text; add \"exact\" for exact search or "
    "\"model=ID\" for loaded vectors of another model. Long text values may be embedded as passages: a term then comes back once, scored by its best passage, and "
    "BIND(quadra:snippet(?t, \"rail stays on after suspend\") AS ?passage) gives the passage that matched.";

static const tool TOOLS[] = {
    {"quadra_session", "Who you are: person, role, groups, instance name, head version, counts.", "GET", "/api/session", "", T_GET},
    {"quadra_config", "Instance configuration history (board only).", "GET", "/api/config", "", T_GET},
    {"quadra_search", "Search terms by label, IRI or definition. Filters: prefix, type (class IRI), status. Returns a page of terms with facet counts.", "GET", "/api/search",
     "q:s= prefix:s? type:s? status:s? sort:s=relevance page:i=1 size:i=20", T_GET},
    {"quadra_similar", "Terms with similar labels or definitions, for duplicate checks.", "GET", "/api/similar", "text:s limit:i=10", T_GET},
    {"quadra_get",
     "Get one term: status, owner, redirects, its first 50 facts (facts.next pages on with quadra_facts) and link (url of the stored source document in file storage, with #page=N "
     "for a section; link.download.url fetches the original file when configured). Follows replacements of deprecated terms. version: number or release name.",
     "GET", "/api/terms", "iri:s version:s?", T_SPECIAL},
    {"quadra_facts", "Page through the facts of a term. direction: out or in. predicate filters to one property. after: the next cursor of the previous page.", "GET",
     "/api/terms/facts", "iri:s direction:s=out@dir predicate:s?@pred version:s? after:s? size:i=50", T_GET},
    {"quadra_history", "Version history of one term, newest first: the versions and change sets that touched it. before: the next value of the previous page.", "GET",
     "/api/terms/history", "iri:s before:i? size:i=50", T_GET},
    {"quadra_term_changesets", "Change sets that touch a term, newest first. before: the next value of the previous page.", "GET", "/api/terms/changesets",
     "iri:s before:i? size:i=50", T_GET},
    {"quadra_resolve", "Resolve an IRI through alias redirects to its current term.", "GET", "/api/resolve", "iri:s version:s?", T_GET},
    {"quadra_impact", "Dependents of a term (incoming links, open change sets, consumers) or of a change set (changeset: CS-n).", "GET", "/api/impact",
     "iri:s? changeset:s? after:s?", T_GET},
    {"quadra_schema", "Classes and properties, optionally for one module.", "GET", "/api/schema", "module:s? version:s?", T_GET},
    {"quadra_query", "Typed query. kind: term (iri), links (iri, direction in|out, predicate), instances (class), closure (iri, predicate, direction), select (patterns, filters).",
     "POST", "/api/typed-query", "kind:s iri:s? predicate:s? direction:s=out cls:s?@class patterns:a? filters:a? version:s?", T_POST},
    {"quadra_sparql", 0, "POST", "/api/query", "query:s version:s? changeset:s? page:i=1 size:i=100", T_POST},
    {"quadra_sparql_update", "Submit a SPARQL 1.1 Update. It becomes a change set that applies after approval. Name the graph in INSERT/DELETE templates with GRAPH.", "POST",
     "/api/changesets", "update:s title:s? note:s=", T_SPECIAL},
    {"quadra_deprecations", "Deprecated terms with their replacements and remaining uses.", "GET", "/api/deprecations", "page:i=1", T_GET},
    {"quadra_validate", 0, "POST", "/api/validate", "action:s params:o", T_POST},
    {"quadra_propose", 0, "POST", "/api/changesets", "action:s params:o title:s? note:s= origin:o? workspace:i?", T_SPECIAL},
    {"quadra_request_promotion", "Request promotion of a team term to a central IRI. The change set copies the facts, deprecates the team term and adds a redirect.", "POST",
     "/api/changesets", "term:s target:s note:s=", T_SPECIAL},
    {"quadra_changesets",
     "List change sets. state: needs_me, open, proposed, approved, failing, applied, auto, rejected, withdrawn. Filters: author, kind, origin, prefix, graph, rule (R-n), "
     "workspace, q.",
     "GET", "/api/changesets", "state:s? author:s? kind:s? origin:s? prefix:s? graph:s? rule:s? workspace:i? q:s? page:i=1 size:i=25", T_GET},
    {"quadra_changeset_counts", "Change set counts per state.", "GET", "/api/changesets/counts", "", T_GET},
    {"quadra_changeset_status", "Status of a change set: state, approvals, checks, rules, edits.", "GET", "/api/changesets/{changeset}", "changeset:s", T_SPECIAL},
    {"quadra_approve",
     "Approve a change set. Agents may approve only where the change set's approval rule lists them as an agent approver; the error names the rule otherwise.", "POST",
     "/api/changesets/{changeset}/approve", "changeset:s note:s=", T_POST},
    {"quadra_reject", "Reject a change set. Agents may reject only where the change set's approval rule lists them as an agent approver.", "POST",
     "/api/changesets/{changeset}/reject", "changeset:s note:s=", T_POST},
    {"quadra_amend", "Amend your own open change set with new params, title or note. Approvals reset.", "POST", "/api/changesets/{changeset}/amend",
     "changeset:s params:o? title:s? note:s?", T_POST},
    {"quadra_withdraw", "Withdraw your own open change set.", "POST", "/api/changesets/{changeset}/withdraw", "changeset:s", T_POST},
    {"quadra_return", "Return a change set to review. Approvals reset.", "POST", "/api/changesets/{changeset}/return", "changeset:s note:s=", T_POST},
    {"quadra_revert", "Propose a change set that reverts an applied change set.", "POST", "/api/changesets/{changeset}/revert", "changeset:s", T_POST},
    {"quadra_post_check", "Post an external check result on a change set. state: pending, running, success, failure, neutral.", "POST", "/api/changesets/{changeset}/checks",
     "changeset:s name:s state:s summary:s= details_url:s=", T_POST},
    {"quadra_attach", "Attach a derived change set to an existing one; both apply together.", "POST", "/api/changesets/{changeset}/derived",
     "changeset:s action:s params:o title:s? note:s=", T_POST},
    {"quadra_comment", "Comment on a change set.", "POST", "/api/changesets/{changeset}/comment", "changeset:s body:s", T_POST},
    {"quadra_comments", "Newest comments on a target (a term IRI or cs:N), oldest first. before: a comment id to page back from.", "GET", "/api/comments",
     "target:s before:i? limit:i=100", T_GET},
    {"quadra_comment_term", "Comment on a term.", "POST", "/api/comments", "iri:s@target body:s", T_POST},
    {"quadra_watch", "Watch or stop watching a term IRI or change set (cs:N).", "POST", "/api/watch", "target:s on:b=true", T_POST},
    {"quadra_events", "Events after a cursor (change set proposed, approved, applied, head moved). wait: seconds to wait for new events, up to 30.", "GET", "/api/events",
     "since:i=0 changeset:s?@cs origin:s? wait:n=0", T_GET},
    {"quadra_artifact_upload", "Store a source artifact (text) and get its sha256 for importRdf or citations.", "POST", "/api/artifacts", "content:s", T_SPECIAL},
    {"quadra_artifact_get", "Read a stored artifact by sha256.", "GET", "/api/artifacts/{sha}", "sha:s", T_GET},
    {"quadra_versions", "Versions, newest first. releases: only named releases. breaking: only breaking versions. prefix: versions touching that prefix.", "GET",
     "/api/versions", "releases:b=false breaking:b=false prefix:s? page:i=1 size:i=50", T_GET},
    {"quadra_head", "Latest version number. wait_after: wait up to timeout seconds for a newer version.", "GET", "/api/versions/head", "wait_after:i? timeout:n=10", T_GET},
    {"quadra_diff", "Net fact changes between two versions, ordered by subject, one page per call; pass the returned next as after for the following page.", "GET", "/api/diff",
     "from_version:i@from to_version:i@to after:s= size:i=200", T_GET},
    {"quadra_imports", "Bulk imports, one entry each, newest first. kind: quads (version, graphs, adds, retires; list its rows with quadra_diff from version - 1 to version) or vectors (model and counts; list its rows with quadra_import_rows).",
     "GET", "/api/imports", "kind:s? page:i=1", T_GET},
    {"quadra_import_rows", "Nodes and hashes written by one vector import; pass the returned next as after for the following page.", "GET", "/api/imports/rows",
     "id:i after:s? size:i=1000", T_GET},
    {"quadra_release", "Promote a version to a named release.", "POST", "/api/releases", "name:s version:i?", T_POST},
    {"quadra_workspaces", "Workspaces: groups of change sets that apply together.", "GET", "/api/workspaces", "page:i=1", T_GET},
    {"quadra_workspace_create", "Create a workspace; pass its id as workspace to quadra_propose.", "POST", "/api/workspaces", "name:s", T_POST},
    {"quadra_rules", "Approval rules: per graph pattern, change class, writers, whether review is required, approver group, quorum and agent approvers.", "GET", "/api/rules",
     "q:s? state:s? namespace:s? writer:s? approver:s? page:i=1", T_SPECIAL},
    {"quadra_rule", "One approval rule (R-n) with the change sets applied under it.", "GET", "/api/rules/{rule}", "rule:s", T_GET},
    {"quadra_rule_change",
     "Propose a new or changed approval rule. The board approves rule changes. Pass id to change an existing rule (R-n). agent_approvers: agent ids or agent roles that may "
     "approve or reject under the rule.",
     "POST", "/api/changesets",
     "name:s pattern:s review_required:b=true approver_group:s? quorum:i=1 change_class:s=all writers:a? writer_kinds:a? agent_approvers:a? id:s?", T_SPECIAL},
    {"quadra_audit", "Audit log of API calls. Filters: person, kind (human, agent, service), action, result, rule.", "GET", "/api/audit",
     "person:s? kind:s? action:s? result:s? rule:s? page:i=1", T_GET},
    {"quadra_saved_queries", "Saved SPARQL queries. scope: mine, team, agents, all.", "GET", "/api/queries", "scope:s=mine q:s?", T_GET},
    {"quadra_save_query", "Save a SPARQL query by name.", "POST", "/api/queries", "name:s body:s scope:s=", T_POST},
    {"quadra_migrate", "Board import of RDF artifacts as versions. items: [{message, files or artifacts}].", "POST", "/api/admin/migrate", "items:A", T_POST},
    {"quadra_admin_mark", "Dev instances: save a named reset point.", "POST", "/api/admin/mark", "name:s=default", T_POST},
    {"quadra_admin_reset", "Dev instances: reset to a mark or version.", "POST", "/api/admin/reset", "mark:s? to_version:i?", T_SPECIAL},
    {"quadra_admin_clock", "Dev instances: set or advance the service clock.", "POST", "/api/admin/clock", "set:s? advance_ms:i=0", T_SPECIAL},
    {"quadra_ontology",
     "The pinned ontology: repo, tag and commit of each ontology (domain and upper), term counts, and the last recheck of the data against a pin.", "GET", "/api/ontology", "",
     T_GET},
    {"quadra_ontology_check",
     "Dry-run a tag of the configured ontology repo against the existing data: terms the data uses that the tag drops, and SHACL violations under the tag's shapes. Changes "
     "nothing.",
     "POST", "/api/ontology/check", "tag:s", T_POST},
    {"quadra_graphs", "Named graphs on this server with kind, label, triple count and whether they are read-only (ontology graphs are). Filter by kind.", "GET", "/api/graphs",
     "kind:s?", T_GET},
    {"quadra_catalog",
     "The shared catalog: every registered server with its SPARQL endpoint, namespaces, graphs and ontology pins. Use an endpoint in SPARQL SERVICE to query another team's "
     "data.",
     "GET", "/api/catalog", "", T_GET},
    {"quadra_code_lint",
     "Lint generated code against an ontology version (read-only): changed lines without @fact tags, tags naming unknown, renamed or deprecated terms, stale shipping "
     "ranges, plus the repo's configured checks. Returns failures; by=code ones go back to the generator.",
     0, 0, "repo:s work:s code:s? base:s? ttl:s? tree:s? root:s?", T_SPECIAL},
    {"quadra_code_link",
     "Link generated code to an ontology version without a model: apply the change set's renames to @fact tags, move shipping ranges across source commits by git diff "
     "(stored text and hash as fallback, else a gap), rebuild the gutter map from @fact tags.",
     0, 0, "repo:s work:s code:s? ttl:s? renames:o? from_tree:s? to_tree:s? exempt:a? root:s?", T_SPECIAL},
    {0, 0, 0, 0, 0, 0}};

typedef struct {
  quadra_ctx *x;
  quadra_req *outer;
  const char *url, *token, *model, *prompt_hash, *config, *asof, *hide;
  quadra_arena *ap;
  qj *session;
  qj *queries;
} mcp;

typedef struct {
  char name[64], target[64], type;
  int optional;
  const char *def;
} pspec;

static int parse_params(quadra_arena *a, const char *spec, pspec *out, int max) {
  int n = 0;
  char *d = quadra_strdup(a, spec), *save = 0;
  for (char *t = strtok_r(d, " ", &save); t && n < max; t = strtok_r(0, " ", &save)) {
    pspec *p = &out[n++];
    memset(p, 0, sizeof *p);
    char *at = strchr(t, '@');
    if (at) {
      *at = 0;
      snprintf(p->target, sizeof p->target, "%s", at + 1);
    }
    char *c = strchr(t, ':');
    *c = 0;
    snprintf(p->name, sizeof p->name, "%s", t);
    if (!at) snprintf(p->target, sizeof p->target, "%s", t);
    char *ty = c + 1;
    p->type = ty[0];
    if (ty[1] == '?') p->optional = 1;
    else if (ty[1] == '=') {
      p->optional = 1;
      p->def = ty + 2;
    }
  }
  return n;
}

static qj *schema_for(quadra_arena *a, const tool *t) {
  pspec ps[24];
  int n = parse_params(a, t->params, ps, 24);
  qj *props = qj_obj(a), *req = qj_arr(a);
  for (int i = 0; i < n; i++) {
    qj *s = qj_obj(a);
    const char *ty = ps[i].type == 's' ? "string" : ps[i].type == 'i' ? "integer" : ps[i].type == 'n' ? "number" : ps[i].type == 'b' ? "boolean" : ps[i].type == 'o' ? "object" : "array";
    qj_set(s, "title", qj_str(a, ps[i].name));
    if (ps[i].optional && !ps[i].def) {
      qj *any = qj_arr(a), *t1 = qj_obj(a), *t2 = qj_obj(a);
      qj_set(t1, "type", qj_str(a, ty));
      if (ps[i].type == 'a' || ps[i].type == 'A') {
        qj *it = qj_obj(a);
        qj_set(it, "type", qj_str(a, ps[i].type == 'a' ? "string" : "object"));
        qj_set(t1, "items", it);
      }
      qj_set(t2, "type", qj_str(a, "null"));
      qj_push(any, t1);
      qj_push(any, t2);
      qj_set(s, "anyOf", any);
      qj_set(s, "default", qj_null(a));
    } else {
      qj_set(s, "type", qj_str(a, ty));
      if (ps[i].type == 'a' || ps[i].type == 'A') {
        qj *it = qj_obj(a);
        qj_set(it, "type", qj_str(a, ps[i].type == 'a' ? "string" : "object"));
        qj_set(s, "items", it);
      }
      if (ps[i].def) {
        if (ps[i].type == 'i') qj_set(s, "default", qj_int(a, atoll(ps[i].def)));
        else if (ps[i].type == 'n') qj_set(s, "default", qj_num(a, atof(ps[i].def)));
        else if (ps[i].type == 'b') qj_set(s, "default", qj_bool(a, !strcmp(ps[i].def, "true")));
        else qj_set(s, "default", qj_str(a, ps[i].def));
      }
    }
    qj_set(props, ps[i].name, s);
    if (!ps[i].optional) qj_push(req, qj_str(a, ps[i].name));
  }
  qj *o = qj_obj(a);
  qj_set(o, "type", qj_str(a, "object"));
  qj_set(o, "properties", props);
  if (req->n) qj_set(o, "required", req);
  return o;
}

static const char *desc_of(mcp *m, const tool *t) {
  quadra_arena *a = m->ap;
  if (t->desc) return t->desc;
  if (!strcmp(t->name, "quadra_sparql")) return SPARQL_DESC;
  qj *acts = qj_arr(a), *ia = qj_path(m->session, "instance.actions");
  static const char *gen[] = {"setValue", "addValue", "removeValue", "createTerm", "deprecate", "setStatus", "attachSource", "map", "edits", 0};
  for (int i = 0; gen[i]; i++) qj_push(acts, qj_str(a, gen[i]));
  for (int i = 0; i < qj_len(ia); i++) qj_push(acts, qj_str(a, ia->k[i]));
  qj_sort(acts, qj_cmp_str);
  quadra_buf b = {0};
  qj *v;
  QJ_EACH(i, v, acts) quadra_buf_printf(&b, "%s%s", i ? ", " : "", qj_s(v));
  const char *list = quadra_buf_take(&b, a);
  if (!strcmp(t->name, "quadra_validate"))
    return quadra_printf(a, "Run checks for an action without submitting it. Returns edits, checks, approval rules and required approvers. Actions: %s.", list);
  return quadra_printf(a, "Propose a typed action as a change set. Actions: %s. params names come from the action. workspace groups change sets that apply together.", list);
}

static int allowed(mcp *m, const char *name) {
  qj *cfg = qj_get(m->session, "mcp"), *p;
  int ok = 0;
  QJ_EACH(i, p, qj_get(cfg, "tools")) if (quadra_fnmatch(qj_s(p), name)) ok = 1;
  QJ_EACH(i, p, qj_get(cfg, "deny")) if (quadra_fnmatch(qj_s(p), name)) ok = 0;
  if (!strcmp(name, "quadra_sparql_update") && !qj_gb(cfg, "sparql_update")) ok = 0;
  return ok;
}

static qj *call_inproc(mcp *m, const char *method, const char *path, const qj *body, const char *raw, size_t rawn, int *text) {
  quadra_ctx *x = m->x;
  quadra_arena *a = &x->a;
  quadra_req r;
  memset(&r, 0, sizeof r);
  quadra_buf cap = {0};
  r.capture = &cap;
  r.method = method;
  r.target = path;
  const char *qm = strchr(path, '?');
  r.path = qm ? quadra_strndup(a, path, (size_t)(qm - path)) : path;
  r.query = qm ? qm + 1 : "";
  r.params = quadra_parse_query(a, r.query, strlen(r.query));
  r.headers = qj_copy(a, m->outer->headers);
  if (body) {
    r.body = qj_text(a, body);
    r.body_len = strlen(r.body);
    qj_set(r.headers, "content-type", qj_str(a, "application/json"));
  } else if (raw) {
    r.body = quadra_strndup(a, raw, rawn);
    r.body_len = rawn;
    qj_set(r.headers, "content-type", qj_str(a, "application/octet-stream"));
  } else r.body = "";
  r.content_length = (long long)r.body_len;
  jmp_buf *jb = x->jb;
  quadra_api_handle(0, x, &r);
  x->jb = jb;
  char *out = quadra_buf_take(&cap, a);
  size_t n = strlen(out);
  *text = 0;
  quadra_err e = {0};
  if (r.capture_ctype && strstr(r.capture_ctype, "json")) {
    qj *v = qj_parse(a, out, n, &e);
    if (!v) v = qj_str(a, out);
    if (r.status >= 400) {
      qj *o = qj_obj(a);
      qj_set(o, "error", qj_get(v, "error") ? qj_get(v, "error") : qj_str(a, out));
      for (int i = 0; v && v->t == QJ_OBJ && i < v->n; i++)
        if (strcmp(v->k[i], "error")) qj_set(o, v->k[i], v->v[i]);
      return o;
    }
    return v;
  }
  if (r.status >= 400) {
    qj *o = qj_obj(a);
    qj_set(o, "error", qj_str(a, out));
    return o;
  }
  *text = 1;
  return qj_str(a, out);
}

static qj *call(mcp *m, const char *method, const char *path, const qj *body, const char *raw, size_t rawn, int *text) {
  if (m->x) return call_inproc(m, method, path, body, raw, rawn, text);
  quadra_arena *a = m->ap;
  qj *h = qj_obj(a);
  qj_set(h, "Authorization", qj_strf(a, "Bearer %s", m->token));
  if (m->model) qj_set(h, "X-Onto-Model", qj_str(a, m->model));
  if (m->prompt_hash) qj_set(h, "X-Onto-Prompt-Hash", qj_str(a, m->prompt_hash));
  if (m->asof && *m->asof) qj_set(h, "X-Quadra-Asof", qj_str(a, m->asof));
  if (m->hide && *m->hide) qj_set(h, "X-Quadra-Hide", qj_str(a, m->hide));
  const char *b = raw ? raw : body ? qj_text(a, body) : 0;
  size_t bl = raw ? rawn : b ? strlen(b) : 0;
  quadra_http_resp r;
  quadra_err e = {0};
  *text = 0;
  if (quadra_http_request(a, method, quadra_printf(a, "%s%s", m->url, path), h, b, bl, raw ? "application/octet-stream" : body ? "application/json" : 0, 120000, &r, &e)) {
    qj *o = qj_obj(a);
    qj_set(o, "error", qj_str(a, e.msg));
    return o;
  }
  if (r.ctype && strstr(r.ctype, "json")) {
    qj *v = qj_parse(a, r.body, r.len, &e);
    if (!v) v = qj_str(a, r.body);
    if (r.status >= 400) {
      qj *o = qj_obj(a);
      qj_set(o, "error", qj_get(v, "error") ? qj_get(v, "error") : qj_str(a, r.body));
      for (int i = 0; v && v->t == QJ_OBJ && i < v->n; i++)
        if (strcmp(v->k[i], "error")) qj_set(o, v->k[i], v->v[i]);
      return o;
    }
    return v;
  }
  if (r.status >= 400) {
    qj *o = qj_obj(a);
    qj_set(o, "error", qj_str(a, r.body));
    return o;
  }
  *text = 1;
  return qj_strn(a, r.body, r.len);
}

static const char *cs_ref(quadra_arena *a, const char *s) { return quadra_starts(s, "CS-") ? s : quadra_printf(a, "CS-%s", s); }

static const char *coerce(quadra_arena *a, const pspec *p, qj *v, qj **out) {
  if (!v || v->t == QJ_NULL) {
    if (!p->optional) return "Field required";
    *out = 0;
    if (p->def) {
      if (p->type == 'i') *out = qj_int(a, atoll(p->def));
      else if (p->type == 'n') *out = qj_num(a, atof(p->def));
      else if (p->type == 'b') *out = qj_bool(a, !strcmp(p->def, "true"));
      else *out = qj_str(a, p->def);
    }
    return 0;
  }
  switch (p->type) {
    case 'i':
      if (v->t == QJ_INT) *out = v;
      else if (v->t == QJ_NUM && v->d == (double)(long long)v->d) *out = qj_int(a, (long long)v->d);
      else if (v->t == QJ_STR && quadra_is_int(quadra_trim(a, v->str.s))) *out = qj_int(a, atoll(v->str.s));
      else return "Input should be a valid integer, unable to parse string as an integer";
      return 0;
    case 'n':
      if (v->t == QJ_INT || v->t == QJ_NUM) *out = v;
      else if (v->t == QJ_STR) {
        char *e;
        double d = strtod(v->str.s, &e);
        if (*e) return "Input should be a valid number";
        *out = qj_num(a, d);
      } else return "Input should be a valid number";
      return 0;
    case 'b':
      if (v->t == QJ_BOOL) *out = v;
      else if (v->t == QJ_STR && (!strcmp(v->str.s, "true") || !strcmp(v->str.s, "false"))) *out = qj_bool(a, !strcmp(v->str.s, "true"));
      else if (v->t == QJ_INT && (v->i == 0 || v->i == 1)) *out = qj_bool(a, v->i);
      else return "Input should be a valid boolean";
      return 0;
    case 's':
      if (v->t == QJ_STR) *out = v;
      else return "Input should be a valid string";
      return 0;
    case 'o':
      if (v->t == QJ_OBJ) *out = v;
      else return "Input should be a valid dictionary";
      return 0;
    default:
      if (v->t == QJ_ARR) *out = v;
      else return "Input should be a valid list";
      return 0;
  }
}

static const char *val_text(quadra_arena *a, const qj *v) {
  if (v->t == QJ_STR) return v->str.s;
  if (v->t == QJ_BOOL) return v->b ? "True" : "False";
  if (v->t == QJ_INT) return quadra_printf(a, "%lld", v->i);
  char t[40];
  if (v->t == QJ_NUM) return quadra_strdup(a, qj_num_text(t, v->d));
  return qj_text(a, v);
}

static qj *run_tool(mcp *m, const tool *t, qj *args, int *is_error, int *text) {
  quadra_arena *a = m->ap;
  pspec ps[24];
  int n = parse_params(a, t->params, ps, 24);
  qj *v[24];
  *is_error = 0;
  *text = 0;
  for (int i = 0; i < n; i++) {
    const char *err = coerce(a, &ps[i], qj_get(args, ps[i].name), &v[i]);
    if (err) {
      *is_error = 1;
      return qj_strf(a, "Error executing tool %s: 1 validation error for %sArguments\n%s: %s", t->name, t->name, ps[i].name, err);
    }
  }
#define ARG(name) argv_of(ps, v, n, name)
  const char *path = t->path ? t->path : "";
  for (int i = 0; i < n; i++) {
    const char *ph = quadra_printf(a, "{%s}", ps[i].name);
    if (strstr(path, ph) && v[i]) path = quadra_replace(a, path, ph, !strcmp(ps[i].name, "changeset") ? cs_ref(a, qj_s(v[i])) : quadra_urlenc(a, val_text(a, v[i])));
  }
  if (t->kind == T_GET || (t->kind == T_SPECIAL && t->method && !strcmp(t->method, "GET"))) {
    quadra_buf q = {0};
    for (int i = 0; i < n; i++) {
      const char *ph = quadra_printf(a, "{%s}", ps[i].name);
      if (!v[i] || strstr(t->path, ph)) continue;
      if ((!strcmp(t->name, "quadra_versions")) && v[i]->t == QJ_BOOL) {
        if (!v[i]->b) continue;
        quadra_buf_printf(&q, "%s%s=1", q.n ? "&" : "?", ps[i].target);
        continue;
      }
      if (!strcmp(t->name, "quadra_diff") && !strcmp(ps[i].name, "after") && !*val_text(a, v[i])) continue;
      quadra_buf_printf(&q, "%s%s=%s", q.n ? "&" : "?", ps[i].target, quadra_urlenc(a, val_text(a, v[i])));
    }
    const char *full = quadra_printf(a, "%s%s", path, q.n ? q.p : "");
    quadra_buf_free(&q);
    qj *r = call(m, "GET", full, 0, 0, 0, text);
    if (!strcmp(t->name, "quadra_get") && qj_gs(qj_get(r, "redirect"), "iri")) {
      const char *ver = 0;
      for (int i = 0; i < n; i++)
        if (!strcmp(ps[i].name, "version") && v[i]) ver = qj_s(v[i]);
      r = call(m, "GET", quadra_printf(a, "/api/terms?iri=%s%s", quadra_urlenc(a, qj_gs(qj_get(r, "redirect"), "iri")), ver ? quadra_printf(a, "&version=%s", quadra_urlenc(a, ver)) : ""), 0,
               0, 0, text);
    }
    if (!strcmp(t->name, "quadra_changeset_status") && qj_is(qj_get(r, "edits"), QJ_ARR)) qj_set(r, "edits", qj_slice(a, qj_get(r, "edits"), 0, 100));
    if (!strcmp(t->name, "quadra_rules") && r && r->t == QJ_OBJ) qj_del(r, "graphs");
    return r;
  }
  qj *body = qj_obj(a);
  if (!strcmp(t->name, "quadra_sparql_update")) {
    qj *p = qj_obj(a);
    qj_set(p, "update", v[0]);
    qj_set(body, "action", qj_str(a, "sparqlUpdate"));
    qj_set(body, "params", p);
    qj_set(body, "title", v[1] ? v[1] : qj_null(a));
    qj_set(body, "note", v[2]);
  } else if (!strcmp(t->name, "quadra_propose")) {
    const char *act = qj_s(v[0]);
    if (!strcmp(act, "sparqlUpdate") || !strcmp(act, "setRule")) {
      qj *o = qj_obj(a);
      qj_set(o, "error", qj_str(a, "use quadra_sparql_update or quadra_rule_change"));
      return o;
    }
    for (int i = 0; i < n; i++) qj_set(body, ps[i].target, v[i] ? v[i] : qj_null(a));
  } else if (!strcmp(t->name, "quadra_request_promotion")) {
    qj *p = qj_obj(a);
    qj_set(p, "term", v[0]);
    qj_set(p, "target", v[1]);
    qj_set(body, "action", qj_str(a, "promote"));
    qj_set(body, "params", p);
    qj_set(body, "note", v[2]);
  } else if (!strcmp(t->name, "quadra_rule_change")) {
    qj *p = qj_obj(a);
    for (int i = 0; i < n; i++) {
      if (!strcmp(ps[i].name, "agent_approvers")) {
        if (v[i]) qj_set(p, "agent_approvers", v[i]);
        continue;
      }
      if ((!strcmp(ps[i].name, "writers") || !strcmp(ps[i].name, "writer_kinds")) && !v[i]) v[i] = qj_arr(a);
      qj_set(p, ps[i].name, v[i] ? v[i] : qj_null(a));
    }
    qj_set(body, "action", qj_str(a, "setRule"));
    qj_set(body, "params", p);
  } else if (!strcmp(t->name, "quadra_admin_reset")) {
    qj_set(body, "mark", v[0] ? v[0] : qj_null(a));
    if (v[1]) qj_set(body, "to_version", v[1]);
  } else if (!strcmp(t->name, "quadra_admin_clock")) {
    qj_set(body, "advance_ms", v[1]);
    if (v[0] && *qj_s(v[0])) qj_set(body, "set", v[0]);
  } else if (!strcmp(t->name, "quadra_artifact_upload")) {
    return call(m, "POST", "/api/artifacts", 0, qj_s(v[0]), v[0]->str.len, text);
  } else if (!strcmp(t->name, "quadra_code_lint") || !strcmp(t->name, "quadra_code_link")) {
    qj *o = qj_obj(a);
    for (int i = 0; i < n; i++)
      if (v[i]) qj_set(o, ps[i].name, v[i]);
    return quadra_code_tool(a, m->config, !strcmp(t->name, "quadra_code_lint"), o);
  } else {
    for (int i = 0; i < n; i++) {
      const char *ph = quadra_printf(a, "{%s}", ps[i].name);
      if (strstr(t->path, ph)) continue;
      if (!strcmp(t->name, "quadra_query") && (!strcmp(ps[i].name, "patterns") || !strcmp(ps[i].name, "filters")) && !v[i]) v[i] = qj_arr(a);
      qj_set(body, ps[i].target, v[i] ? v[i] : qj_null(a));
    }
  }
  return call(m, "POST", path, body, 0, 0, text);
}

static qj *resp(quadra_arena *a, const qj *id, qj *result, int code, const char *msg) {
  qj *o = qj_obj(a);
  qj_set(o, "jsonrpc", qj_str(a, "2.0"));
  qj_set(o, "id", id ? qj_copy(a, id) : qj_null(a));
  if (result) qj_set(o, "result", result);
  else {
    qj *e = qj_obj(a);
    qj_set(e, "code", qj_int(a, code));
    qj_set(e, "message", qj_str(a, msg));
    qj_set(o, "error", e);
  }
  return o;
}

static qj *handle(mcp *m, qj *msg) {
  quadra_arena *a = m->ap;
  const char *method = qj_gs(msg, "method");
  qj *id = qj_get(msg, "id"), *params = qj_get(msg, "params");
  if (!method) return 0;
  if (!id) return 0;
  if (!strcmp(method, "initialize")) {
    qj *r = qj_obj(a), *caps = qj_obj(a), *tl = qj_obj(a), *pl = qj_obj(a), *si = qj_obj(a);
    qj_set(r, "protocolVersion", qj_gs(params, "protocolVersion") ? qj_get(params, "protocolVersion") : qj_str(a, "2025-06-18"));
    qj_set(tl, "listChanged", qj_bool(a, 0));
    qj_set(pl, "listChanged", qj_bool(a, 0));
    qj_set(caps, "tools", tl);
    qj_set(caps, "prompts", pl);
    qj_set(r, "capabilities", caps);
    const char *nm = quadra_lower(a, qj_gs(qj_get(m->session, "instance"), "name") ? qj_gs(qj_get(m->session, "instance"), "name") : "quadra");
    qj_set(si, "name", qj_strf(a, "%s-data-graph", quadra_replace(a, nm, " ", "-")));
    qj_set(si, "version", qj_str(a, "1.0.0"));
    qj_set(r, "serverInfo", si);
    return resp(a, id, r, 0, 0);
  }
  if (!strcmp(method, "ping")) return resp(a, id, qj_obj(a), 0, 0);
  if (!strcmp(method, "tools/list")) {
    qj *tools = qj_arr(a);
    for (const tool *t = TOOLS; t->name; t++) {
      if (!allowed(m, t->name)) continue;
      qj *o = qj_obj(a);
      qj_set(o, "name", qj_str(a, t->name));
      qj_set(o, "description", qj_str(a, desc_of(m, t)));
      qj_set(o, "inputSchema", schema_for(a, t));
      qj_push(tools, o);
    }
    qj *r = qj_obj(a);
    qj_set(r, "tools", tools);
    return resp(a, id, r, 0, 0);
  }
  if (!strcmp(method, "tools/call")) {
    const char *name = qj_gs(params, "name");
    const tool *t = 0;
    for (const tool *x = TOOLS; x->name; x++)
      if (name && !strcmp(x->name, name) && allowed(m, x->name)) t = x;
    qj *r = qj_obj(a), *content = qj_arr(a), *c = qj_obj(a);
    int iserr = 0, text = 0;
    qj *out;
    if (!t) {
      out = qj_strf(a, "Unknown tool: %s", name ? name : "");
      iserr = 1;
    } else out = run_tool(m, t, qj_is(qj_get(params, "arguments"), QJ_OBJ) ? qj_get(params, "arguments") : qj_obj(a), &iserr, &text);
    qj_set(c, "type", qj_str(a, "text"));
    qj_set(c, "text", qj_str(a, iserr || text || (out && out->t == QJ_STR) ? qj_s(out) : qj_text(a, out)));
    qj_push(content, c);
    qj_set(r, "content", content);
    qj_set(r, "isError", qj_bool(a, iserr));
    return resp(a, id, r, 0, 0);
  }
  if (!strcmp(method, "prompts/list")) {
    qj *ps = qj_arr(a), *q;
    QJ_EACH(i, q, m->queries) {
      qj *o = qj_obj(a);
      qj_set(o, "name", qj_get(q, "name"));
      qj_set(o, "description", qj_strf(a, "Saved %s query", qj_gs(q, "form") ? qj_gs(q, "form") : "SELECT"));
      qj_set(o, "arguments", qj_arr(a));
      qj_push(ps, o);
    }
    qj *r = qj_obj(a);
    qj_set(r, "prompts", ps);
    return resp(a, id, r, 0, 0);
  }
  if (!strcmp(method, "prompts/get")) {
    const char *name = qj_gs(params, "name");
    qj *q, *hit = 0;
    QJ_EACH(i, q, m->queries) if (name && !strcmp(qj_gs(q, "name"), name)) hit = q;
    if (!hit) return resp(a, id, 0, -32602, "Unknown prompt");
    qj *r = qj_obj(a), *msgs = qj_arr(a), *mm = qj_obj(a), *c = qj_obj(a);
    qj_set(r, "description", qj_strf(a, "Saved %s query", qj_gs(hit, "form")));
    qj_set(c, "type", qj_str(a, "text"));
    qj_set(c, "text", qj_strf(a, "Run this saved SPARQL query with quadra_sparql:\n\n%s", qj_gs(hit, "body")));
    qj_set(mm, "role", qj_str(a, "user"));
    qj_set(mm, "content", c);
    qj_push(msgs, mm);
    qj_set(r, "messages", msgs);
    return resp(a, id, r, 0, 0);
  }
  if (!strcmp(method, "resources/list")) {
    qj *r = qj_obj(a);
    qj_set(r, "resources", qj_arr(a));
    return resp(a, id, r, 0, 0);
  }
  return resp(a, id, 0, -32601, "Method not found");
}

void quadra_mcp_http(quadra_ctx *x, quadra_req *r) {
  mcp m;
  memset(&m, 0, sizeof m);
  m.x = x;
  m.ap = &x->a;
  m.outer = r;
  m.config = x->app->cfg->path;
  int text;
  quadra_err e = {0};
  if (strcmp(r->method, "POST")) {
    quadra_resp_send(r, 405, "application/json", "Allow: POST\r\n", "{\"error\": \"method not allowed\"}", 31);
    return;
  }
  if (quadra_req_body(r, &x->a, &e)) {
    quadra_resp_send(r, 400, "application/json", 0, "{\"error\": \"bad body\"}", 22);
    return;
  }
  m.session = call(&m, "GET", "/api/session", 0, 0, 0, &text);
  if (!m.session || qj_get(m.session, "error")) {
    quadra_resp_json(r, 401, m.session, 0);
    return;
  }
  qj *msg = qj_parse(&x->a, r->body ? r->body : "", r->body_len, &e);
  if (allowed(&m, "quadra_sparql")) m.queries = qj_get(call(&m, "GET", "/api/queries?scope=all", 0, 0, 0, &text), "items");
  qj *out;
  if (!msg) out = resp(&x->a, 0, 0, -32700, "Parse error");
  else if (msg->t == QJ_ARR) {
    out = qj_arr(&x->a);
    qj *one;
    QJ_EACH(i, one, msg) {
      qj *o = handle(&m, one);
      if (o) qj_push(out, o);
    }
  } else out = handle(&m, msg);
  if (!out || (out->t == QJ_ARR && !out->n)) quadra_resp_send(r, 202, "application/json", 0, "", 0);
  else quadra_resp_json(r, 200, out, 0);
}

int quadra_mcp_main(int argc, char **argv) {
  mcp m;
  memset(&m, 0, sizeof m);
  quadra_arena arena = {0};
  m.ap = &arena;
  m.url = getenv("QUADRA_URL") ? getenv("QUADRA_URL") : "http://127.0.0.1:7480";
  m.token = getenv("QUADRA_TOKEN");
  m.model = getenv("QUADRA_MODEL");
  m.prompt_hash = getenv("QUADRA_PROMPT_HASH");
  m.asof = getenv("QUADRA_ASOF");
  m.hide = getenv("QUADRA_HIDE");
  m.config = getenv("QUADRA_CONFIG") ? getenv("QUADRA_CONFIG") : "";
  int list = 0;
  for (int i = 0; i < argc; i++) {
    if (!strcmp(argv[i], "--url") && i + 1 < argc) m.url = argv[++i];
    else if (!strcmp(argv[i], "--token") && i + 1 < argc) m.token = argv[++i];
    else if (!strcmp(argv[i], "--model") && i + 1 < argc) m.model = argv[++i];
    else if (!strcmp(argv[i], "--prompt-hash") && i + 1 < argc) m.prompt_hash = argv[++i];
    else if (!strcmp(argv[i], "--asof") && i + 1 < argc) m.asof = argv[++i];
    else if (!strcmp(argv[i], "--hide") && i + 1 < argc) m.hide = argv[++i];
    else if (!strcmp(argv[i], "--list")) list = 1;
  }
  if (!m.token || !*m.token) {
    fputs("a token is required (--token or QUADRA_TOKEN)\n", stderr);
    return 2;
  }
  int text;
  m.session = call(&m, "GET", "/api/session", 0, 0, 0, &text);
  if (!m.session || qj_get(m.session, "error")) {
    fprintf(stderr, "%s\n", qj_text(m.ap, m.session));
    return 1;
  }
  if (list) {
    qj *names = qj_arr(m.ap);
    for (const tool *t = TOOLS; t->name; t++)
      if (allowed(&m, t->name)) qj_push(names, qj_str(m.ap, t->name));
    qj_sort(names, qj_cmp_str);
    qj *n;
    QJ_EACH(i, n, names) puts(qj_s(n));
    return 0;
  }
  if (allowed(&m, "quadra_sparql")) {
    qj *q = call(&m, "GET", "/api/queries?scope=all", 0, 0, 0, &text);
    m.queries = qj_get(q, "items");
  }
  quadra_buf line = {0};
  quadra_arena msg_a = {0};
  m.ap = &msg_a;
  int ch;
  while ((ch = getchar()) != EOF) {
    if (ch != '\n') {
      quadra_buf_putc(&line, (char)ch);
      continue;
    }
    if (!line.n) continue;
    quadra_err e = {0};
    qj *msg = qj_parse(m.ap, line.p, line.n, &e);
    line.n = 0;
    qj *out = msg ? handle(&m, msg) : resp(m.ap, 0, 0, -32700, "Parse error");
    if (out) {
      char *t = qj_text(m.ap, out);
      fputs(t, stdout);
      fputc('\n', stdout);
      fflush(stdout);
    }
    quadra_arena_reset(&msg_a);
  }
  quadra_arena_reset(&arena);
  quadra_buf_free(&line);
  return 0;
}
