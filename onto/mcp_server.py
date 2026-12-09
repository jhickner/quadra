import argparse
import fnmatch
import json
import logging
import os
import sys

import httpx
from mcp.server.mcpserver import MCPServer


def config_path():
    return os.environ.get("ONTO_CONFIG", os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "examples", "two-teams", "firmware.yaml"))


class Client:
    def __init__(self, url, token, model=None, prompt_hash=None, asof=None, hide=None):
        h = {"Authorization": f"Bearer {token}"}
        if asof:
            h["X-Quadra-Asof"] = asof
        if hide:
            h["X-Quadra-Hide"] = hide
        if model:
            h["X-Onto-Model"] = model
        if prompt_hash:
            h["X-Onto-Prompt-Hash"] = prompt_hash
        self.c = httpx.Client(base_url=url, headers=h, timeout=60)

    def get(self, path, **params):
        r = self.c.get(path, params={k: v for k, v in params.items() if v is not None})
        return self._out(r)

    def post(self, path, body=None, **kw):
        r = self.c.post(path, json=body, **kw)
        return self._out(r)

    def raw_post(self, path, data):
        return self._out(self.c.post(path, content=data, headers={"content-type": "application/octet-stream"}))

    def _out(self, r):
        ct = r.headers.get("content-type", "")
        if "json" in ct:
            data = r.json()
            if r.status_code >= 400:
                return {"error": data.get("error", r.text), **{k: v for k, v in data.items() if k != "error"}}
            return data
        if r.status_code >= 400:
            return {"error": r.text}
        return r.text


def allowed_tools(session, names):
    m = session.get("mcp") or {}
    pats = m.get("tools") or []
    deny = m.get("deny") or []
    out = {n for n in names if any(fnmatch.fnmatchcase(n, x) for x in pats) and not any(fnmatch.fnmatchcase(n, x) for x in deny)}
    if not m.get("sparql_update"):
        out.discard("onto_sparql_update")
    return out


def build(cl, session):
    inst = session["instance"]
    reg = []

    def tool(name, desc):
        def deco(fn):
            reg.append((name, desc, fn))
            return fn
        return deco

    def cs(x):
        return x if str(x).startswith("CS-") else f"CS-{x}"

    @tool("onto_session", "Who you are: person, role, groups, instance name, head version, counts.")
    def onto_session() -> dict:
        return cl.get("/api/session")

    @tool("onto_config", "Instance configuration history (board only).")
    def onto_config() -> dict:
        return cl.get("/api/config")

    @tool("onto_search", "Search terms by label, IRI or definition. Filters: prefix, type (class IRI), status. Returns a page of terms with facet counts.")
    def onto_search(q: str = "", prefix: str | None = None, type: str | None = None, status: str | None = None, sort: str = "relevance", page: int = 1, size: int = 20) -> dict:
        return cl.get("/api/search", q=q, prefix=prefix, type=type, status=status, sort=sort, page=page, size=size)

    @tool("onto_similar", "Terms with similar labels or definitions, for duplicate checks.")
    def onto_similar(text: str, limit: int = 10) -> list:
        return cl.get("/api/similar", text=text, limit=limit)

    @tool("onto_get", "Get one term: status, owner, redirects, its first 50 facts (facts.next pages on with onto_facts) and link (url of the stored source document in file storage, with #page=N for a section; link.download.url fetches the original file when configured). Follows replacements of deprecated terms. version: number or release name.")
    def onto_get(iri: str, version: str | None = None) -> dict:
        r = cl.get("/api/terms", iri=iri, version=version)
        if isinstance(r, dict) and r.get("redirect"):
            r = cl.get("/api/terms", iri=r["redirect"]["iri"], version=version)
        return r

    @tool("onto_facts", "Page through the facts of a term. direction: out or in. predicate filters to one property. after: the next cursor of the previous page.")
    def onto_facts(iri: str, direction: str = "out", predicate: str | None = None, version: str | None = None, after: str | None = None, size: int = 50) -> dict:
        return cl.get("/api/terms/facts", iri=iri, dir=direction, pred=predicate, version=version, after=after, size=size)

    @tool("onto_history", "Version history of one term, newest first: the versions and change sets that touched it. before: the next value of the previous page.")
    def onto_history(iri: str, before: int | None = None, size: int = 50) -> dict:
        return cl.get("/api/terms/history", iri=iri, before=before, size=size)

    @tool("onto_term_changesets", "Change sets that touch a term, newest first. before: the next value of the previous page.")
    def onto_term_changesets(iri: str, before: int | None = None, size: int = 50) -> dict:
        return cl.get("/api/terms/changesets", iri=iri, before=before, size=size)

    @tool("onto_resolve", "Resolve an IRI through alias redirects to its current term.")
    def onto_resolve(iri: str, version: str | None = None) -> dict:
        return cl.get("/api/resolve", iri=iri, version=version)

    @tool("onto_impact", "Dependents of a term (incoming links, open change sets, consumers) or of a change set (changeset: CS-n).")
    def onto_impact(iri: str | None = None, changeset: str | None = None, after: str | None = None) -> dict:
        return cl.get("/api/impact", iri=iri, changeset=changeset, after=after)

    @tool("onto_schema", "Classes and properties, optionally for one module.")
    def onto_schema(module: str | None = None, version: str | None = None) -> dict:
        return cl.get("/api/schema", module=module, version=version)

    @tool("onto_query", "Typed query. kind: term (iri), links (iri, direction in|out, predicate), instances (class), closure (iri, predicate, direction), select (patterns, filters).")
    def onto_query(kind: str, iri: str | None = None, predicate: str | None = None, direction: str = "out", cls: str | None = None,
                   patterns: list[str] | None = None, filters: list[str] | None = None, version: str | None = None) -> dict:
        body = {"kind": kind, "iri": iri, "predicate": predicate, "direction": direction, "class": cls, "patterns": patterns or [], "filters": filters or [],
                "version": version}
        return cl.post("/api/typed-query", body)

    @tool("onto_sparql", "Run a SPARQL 1.1 query (SELECT, ASK, CONSTRUCT, DESCRIBE). Every fact lives in a named graph; the default graph is the union of graphs you may read. version: number or release name. changeset: preview with that change set staged. quadra:similar(a, b) with PREFIX quadra: <urn:quadra:> gives the cosine similarity (xsd:double) of two terms or of a term and a text, e.g. BIND(quadra:similar(?t, \"rail stays on after suspend\") AS ?score) ORDER BY DESC(?score). For nearest-neighbour search over the vector index, put ?t quadra:knn (\"rail stays on after suspend\" 20) first in the pattern: it binds the 20 nearest nodes you may read; add \"exact\" for exact search or \"model=ID\" for loaded vectors of another model.")
    def onto_sparql(query: str, version: str | None = None, changeset: str | None = None, page: int = 1, size: int = 100) -> dict:
        return cl.post("/api/query", {"query": query, "version": version, "changeset": changeset, "page": page, "size": size})

    @tool("onto_sparql_update", "Submit a SPARQL 1.1 Update. It becomes a change set that applies after approval. Name the graph in INSERT/DELETE templates with GRAPH.")
    def onto_sparql_update(update: str, title: str | None = None, note: str = "") -> dict:
        return cl.post("/api/changesets", {"action": "sparqlUpdate", "params": {"update": update}, "title": title, "note": note})

    @tool("onto_deprecations", "Deprecated terms with their replacements and remaining uses.")
    def onto_deprecations(page: int = 1) -> dict:
        return cl.get("/api/deprecations", page=page)

    acts = ", ".join(sorted(["setValue", "addValue", "removeValue", "createTerm", "deprecate", "setStatus", "attachSource", "map", "edits"] + list(inst["actions"])))

    @tool("onto_validate", f"Run checks for an action without submitting it. Returns edits, checks, approval rules and required approvers. Actions: {acts}.")
    def onto_validate(action: str, params: dict) -> dict:
        return cl.post("/api/validate", {"action": action, "params": params})

    @tool("onto_propose", f"Propose a typed action as a change set. Actions: {acts}. params names come from the action. workspace groups change sets that apply together.")
    def onto_propose(action: str, params: dict, title: str | None = None, note: str = "", origin: dict | None = None, workspace: int | None = None) -> dict:
        if action in ("sparqlUpdate", "setRule"):
            return {"error": "use onto_sparql_update or onto_rule_change"}
        return cl.post("/api/changesets", {"action": action, "params": params, "title": title, "note": note, "origin": origin, "workspace": workspace})

    @tool("onto_request_promotion", "Request promotion of a team term to a central IRI. The change set copies the facts, deprecates the team term and adds a redirect.")
    def onto_request_promotion(term: str, target: str, note: str = "") -> dict:
        return cl.post("/api/changesets", {"action": "promote", "params": {"term": term, "target": target}, "note": note})

    @tool("onto_changesets", "List change sets. state: needs_me, open, proposed, approved, failing, applied, auto, rejected, withdrawn. Filters: author, kind, origin, prefix, graph, rule (R-n), workspace, q.")
    def onto_changesets(state: str | None = None, author: str | None = None, kind: str | None = None, origin: str | None = None, prefix: str | None = None,
                        graph: str | None = None, rule: str | None = None, workspace: int | None = None, q: str | None = None, page: int = 1, size: int = 25) -> dict:
        return cl.get("/api/changesets", state=state, author=author, kind=kind, origin=origin, prefix=prefix, graph=graph, rule=rule, workspace=workspace,
                      q=q, page=page, size=size)

    @tool("onto_changeset_counts", "Change set counts per state.")
    def onto_changeset_counts() -> dict:
        return cl.get("/api/changesets/counts")

    @tool("onto_changeset_status", "Status of a change set: state, approvals, checks, rules, edits.")
    def onto_changeset_status(changeset: str) -> dict:
        r = cl.get(f"/api/changesets/{cs(changeset)}")
        if isinstance(r, dict) and "edits" in r:
            r["edits"] = r["edits"][:100]
        return r

    @tool("onto_approve", "Approve a change set. Agents may approve only where the change set's approval rule lists them as an agent approver; the error names the rule otherwise.")
    def onto_approve(changeset: str, note: str = "") -> dict:
        return cl.post(f"/api/changesets/{cs(changeset)}/approve", {"note": note})

    @tool("onto_reject", "Reject a change set. Agents may reject only where the change set's approval rule lists them as an agent approver.")
    def onto_reject(changeset: str, note: str = "") -> dict:
        return cl.post(f"/api/changesets/{cs(changeset)}/reject", {"note": note})

    @tool("onto_amend", "Amend your own open change set with new params, title or note. Approvals reset.")
    def onto_amend(changeset: str, params: dict | None = None, title: str | None = None, note: str | None = None) -> dict:
        return cl.post(f"/api/changesets/{cs(changeset)}/amend", {"params": params, "title": title, "note": note})

    @tool("onto_withdraw", "Withdraw your own open change set.")
    def onto_withdraw(changeset: str) -> dict:
        return cl.post(f"/api/changesets/{cs(changeset)}/withdraw", {})

    @tool("onto_return", "Return a change set to review. Approvals reset.")
    def onto_return(changeset: str, note: str = "") -> dict:
        return cl.post(f"/api/changesets/{cs(changeset)}/return", {"note": note})

    @tool("onto_revert", "Propose a change set that reverts an applied change set.")
    def onto_revert(changeset: str) -> dict:
        return cl.post(f"/api/changesets/{cs(changeset)}/revert", {})

    @tool("onto_post_check", "Post an external check result on a change set. state: pending, running, success, failure, neutral.")
    def onto_post_check(changeset: str, name: str, state: str, summary: str = "", details_url: str = "") -> dict:
        return cl.post(f"/api/changesets/{cs(changeset)}/checks", {"name": name, "state": state, "summary": summary, "details_url": details_url})

    @tool("onto_attach", "Attach a derived change set to an existing one; both apply together.")
    def onto_attach(changeset: str, action: str, params: dict, title: str | None = None, note: str = "") -> dict:
        return cl.post(f"/api/changesets/{cs(changeset)}/derived", {"action": action, "params": params, "title": title, "note": note})

    @tool("onto_comment", "Comment on a change set.")
    def onto_comment(changeset: str, body: str) -> dict:
        return cl.post(f"/api/changesets/{cs(changeset)}/comment", {"body": body})

    @tool("onto_comments", "Newest comments on a target (a term IRI or cs:N), oldest first. before: a comment id to page back from.")
    def onto_comments(target: str, before: int | None = None, limit: int = 100) -> list:
        return cl.get("/api/comments", target=target, before=before, limit=limit)

    @tool("onto_comment_term", "Comment on a term.")
    def onto_comment_term(iri: str, body: str) -> list:
        return cl.post("/api/comments", {"target": iri, "body": body})

    @tool("onto_watch", "Watch or stop watching a term IRI or change set (cs:N).")
    def onto_watch(target: str, on: bool = True) -> dict:
        return cl.post("/api/watch", {"target": target, "on": on})

    @tool("onto_events", "Events after a cursor (change set proposed, approved, applied, head moved). wait: seconds to wait for new events, up to 30.")
    def onto_events(since: int = 0, changeset: str | None = None, origin: str | None = None, wait: float = 0) -> dict:
        return cl.get("/api/events", since=since, cs=changeset, origin=origin, wait=wait)

    @tool("onto_artifact_upload", "Store a source artifact (text) and get its sha256 for importRdf or citations.")
    def onto_artifact_upload(content: str) -> dict:
        return cl.raw_post("/api/artifacts", content.encode())

    @tool("onto_artifact_get", "Read a stored artifact by sha256.")
    def onto_artifact_get(sha: str) -> str:
        return cl.get(f"/api/artifacts/{sha}")

    @tool("onto_versions", "Versions, newest first. releases: only named releases. breaking: only breaking versions. prefix: versions touching that prefix.")
    def onto_versions(releases: bool = False, breaking: bool = False, prefix: str | None = None, page: int = 1, size: int = 50) -> dict:
        return cl.get("/api/versions", releases="1" if releases else None, breaking="1" if breaking else None, prefix=prefix, page=page, size=size)

    @tool("onto_head", "Latest version number. wait_after: wait up to timeout seconds for a newer version.")
    def onto_head(wait_after: int | None = None, timeout: float = 10) -> dict:
        return cl.get("/api/versions/head", wait_after=wait_after, timeout=timeout)

    @tool("onto_diff", "Net fact changes between two versions, ordered by subject, one page per call; pass the returned next as after for the following page.")
    def onto_diff(from_version: int, to_version: int, after: str = "", size: int = 200) -> dict:
        return cl.get("/api/diff", **{"from": from_version, "to": to_version, "size": size, **({"after": after} if after else {})})

    @tool("onto_release", "Promote a version to a named release.")
    def onto_release(name: str, version: int | None = None) -> dict:
        return cl.post("/api/releases", {"name": name, "version": version})

    @tool("onto_workspaces", "Workspaces: groups of change sets that apply together.")
    def onto_workspaces(page: int = 1) -> dict:
        return cl.get("/api/workspaces", page=page)

    @tool("onto_workspace_create", "Create a workspace; pass its id as workspace to onto_propose.")
    def onto_workspace_create(name: str) -> dict:
        return cl.post("/api/workspaces", {"name": name})

    @tool("onto_rules", "Approval rules: per graph pattern, change class, writers, whether review is required, approver group, quorum and agent approvers.")
    def onto_rules(q: str | None = None, state: str | None = None, namespace: str | None = None, writer: str | None = None, approver: str | None = None,
                   page: int = 1) -> dict:
        r = cl.get("/api/rules", q=q, state=state, namespace=namespace, writer=writer, approver=approver, page=page)
        if isinstance(r, dict):
            r.pop("graphs", None)
        return r

    @tool("onto_rule", "One approval rule (R-n) with the change sets applied under it.")
    def onto_rule(rule: str) -> dict:
        return cl.get(f"/api/rules/{rule}")

    @tool("onto_rule_change", "Propose a new or changed approval rule. The board approves rule changes. Pass id to change an existing rule (R-n). agent_approvers: agent ids or agent roles that may approve or reject under the rule.")
    def onto_rule_change(name: str, pattern: str, review_required: bool = True, approver_group: str | None = None, quorum: int = 1,
                         change_class: str = "all", writers: list[str] | None = None, writer_kinds: list[str] | None = None,
                         agent_approvers: list[str] | None = None, id: str | None = None) -> dict:
        params = {"id": id, "name": name, "pattern": pattern, "review_required": review_required, "approver_group": approver_group, "quorum": quorum,
                  "change_class": change_class, "writers": writers or [], "writer_kinds": writer_kinds or []}
        if agent_approvers is not None:
            params["agent_approvers"] = agent_approvers
        return cl.post("/api/changesets", {"action": "setRule", "params": params})

    @tool("onto_imports", "Bulk imports, one entry each, newest first. kind: quads (version, graphs, adds, retires; list its rows with onto_diff from version - 1 to version) or vectors (model and counts; list its rows with onto_import_rows).")
    def onto_imports(kind: str | None = None, page: int = 1) -> dict:
        return cl.get("/api/imports", kind=kind, page=page)

    @tool("onto_import_rows", "Nodes and hashes written by one vector import; pass the returned next as after for the following page.")
    def onto_import_rows(id: int, after: str | None = None, size: int = 1000) -> dict:
        return cl.get("/api/imports/rows", id=id, after=after, size=size)

    @tool("onto_audit", "Audit log of API calls. Filters: person, kind (human, agent, service), action, result, rule.")
    def onto_audit(person: str | None = None, kind: str | None = None, action: str | None = None, result: str | None = None, rule: str | None = None,
                   page: int = 1) -> dict:
        return cl.get("/api/audit", person=person, kind=kind, action=action, result=result, rule=rule, page=page)

    @tool("onto_saved_queries", "Saved SPARQL queries. scope: mine, team, agents, all.")
    def onto_saved_queries(scope: str = "mine", q: str | None = None) -> dict:
        return cl.get("/api/queries", scope=scope, q=q)

    @tool("onto_save_query", "Save a SPARQL query by name.")
    def onto_save_query(name: str, body: str, scope: str = "") -> dict:
        return cl.post("/api/queries", {"name": name, "body": body, "scope": scope})

    @tool("onto_migrate", "Board import of RDF artifacts as versions. items: [{message, files or artifacts}].")
    def onto_migrate(items: list[dict]) -> dict:
        return cl.post("/api/admin/migrate", {"items": items})

    @tool("onto_admin_mark", "Dev instances: save a named reset point.")
    def onto_admin_mark(name: str = "default") -> dict:
        return cl.post("/api/admin/mark", {"name": name})

    @tool("onto_admin_reset", "Dev instances: reset to a mark or version.")
    def onto_admin_reset(mark: str | None = None, to_version: int | None = None) -> dict:
        b = {"mark": mark}
        if to_version is not None:
            b["to_version"] = to_version
        return cl.post("/api/admin/reset", b)

    @tool("onto_admin_clock", "Dev instances: set or advance the service clock.")
    def onto_admin_clock(set: str | None = None, advance_ms: int = 0) -> dict:
        b = {"advance_ms": advance_ms}
        if set:
            b["set"] = set
        return cl.post("/api/admin/clock", b)

    @tool("onto_ontology", "The pinned ontology: repo, tag and commit of each ontology (domain and upper), term counts, and the last recheck of the data against a pin.")
    def onto_ontology() -> dict:
        return cl.get("/api/ontology")

    @tool("onto_ontology_check", "Dry-run a tag of the configured ontology repo against the existing data: terms the data uses that the tag drops, and SHACL violations under the tag's shapes. Changes nothing.")
    def onto_ontology_check(tag: str) -> dict:
        return cl.post("/api/ontology/check", {"tag": tag})

    @tool("onto_graphs", "Named graphs on this server with kind, label, triple count and whether they are read-only (ontology graphs are). Filter by kind.")
    def onto_graphs(kind: str | None = None) -> dict:
        return cl.get("/api/graphs", kind=kind)

    @tool("onto_catalog", "The shared catalog: every registered server with its SPARQL endpoint, namespaces, graphs and ontology pins. Use an endpoint in SPARQL SERVICE to query another team's data.")
    def onto_catalog() -> dict:
        return cl.get("/api/catalog")

    def code_repo(repo, root=None, python=None):
        from . import codelinks as CL
        from . import config as configmod
        return CL, CL.Repo(configmod.load(config_path()), repo, root, python)

    @tool("onto_code_lint", "Lint generated code against an ontology version (read-only): changed lines without @fact tags, tags naming unknown, renamed or deprecated terms, stale shipping ranges, plus the repo's configured checks. Returns failures; by=code ones go back to the generator.")
    def onto_code_lint(repo: str, work: str, code: str | None = None, base: str | None = None, ttl: str | None = None, tree: str | None = None, root: str | None = None) -> dict:
        try:
            CL, r = code_repo(repo, root)
            return CL.lint(r, work, code, base, ttl, tree)
        except Exception as e:
            return {"error": str(e)}

    @tool("onto_code_link", "Link generated code to an ontology version without a model: apply the change set's renames to @fact tags, move shipping ranges across source commits by git diff (stored text and hash as fallback, else a gap), rebuild the gutter map from @fact tags.")
    def onto_code_link(repo: str, work: str, code: str | None = None, ttl: str | None = None, renames: dict | None = None, from_tree: str | None = None,
                       to_tree: str | None = None, exempt: list[str] | None = None, root: str | None = None) -> dict:
        try:
            CL, r = code_repo(repo, root)
            out = CL.link(r, work, code, ttl, renames, from_tree, to_tree, exempt or ())
            out.pop("spans", None)
            return out
        except Exception as e:
            return {"error": str(e)}

    allowed = allowed_tools(session, [r[0] for r in reg])
    mcp = MCPServer(inst["name"].lower().replace(" ", "-") + "-data-graph")
    for name, desc, fn in reg:
        if name in allowed:
            mcp.add_tool(fn, name=name, description=desc)
    qs = cl.get("/api/queries", scope="all") if "onto_sparql" in allowed else {}
    for sq in (qs.get("items", []) if isinstance(qs, dict) else []):
        body = sq["body"]

        def make(b):
            def prompt() -> str:
                return "Run this saved SPARQL query with onto_sparql:\n\n" + b
            return prompt
        mcp.prompt(name=sq["name"], description=f"Saved {sq['form']} query")(make(body))
    mcp.tool_names = sorted(allowed)
    mcp.all_tool_names = [r[0] for r in reg]
    return mcp


def main(argv=None):
    ap = argparse.ArgumentParser(prog="data-graph-mcp", description="MCP server for data-graph-server. Tools follow the caller's role in the instance config.")
    ap.add_argument("--url", default=os.environ.get("ONTO_URL", "http://127.0.0.1:7480"), help="data-graph-server base URL")
    ap.add_argument("--token", default=os.environ.get("ONTO_TOKEN"), help="API token (or ONTO_TOKEN)")
    ap.add_argument("--model", default=os.environ.get("ONTO_MODEL"), help="model name recorded in the audit log")
    ap.add_argument("--prompt-hash", default=os.environ.get("ONTO_PROMPT_HASH"), help="prompt hash recorded in the audit log")
    ap.add_argument("--asof", default=os.environ.get("ONTO_ASOF"), help="SPARQL sees only graphs valid at this ISO 8601 time (or ONTO_ASOF)")
    ap.add_argument("--hide", default=os.environ.get("ONTO_HIDE"), help="comma-separated graph keys hidden from SPARQL (or ONTO_HIDE)")
    ap.add_argument("--http", type=int, help="serve streamable HTTP on this port instead of stdio")
    ap.add_argument("--list", action="store_true", help="print the tools this token gets and exit")
    a = ap.parse_args(argv)
    if not a.token:
        print("a token is required (--token or ONTO_TOKEN)", file=sys.stderr)
        return 2
    logging.getLogger("httpx").setLevel(logging.WARNING)
    cl = Client(a.url, a.token, a.model, a.prompt_hash, a.asof, a.hide)
    s = cl.get("/api/session")
    if "error" in s:
        print(json.dumps(s), file=sys.stderr)
        return 1
    mcp = build(cl, s)
    if a.list:
        print("\n".join(mcp.tool_names))
        return 0
    if a.http:
        mcp.run(transport="streamable-http", port=a.http)
    else:
        mcp.run()
    return 0


if __name__ == "__main__":
    sys.exit(main())
