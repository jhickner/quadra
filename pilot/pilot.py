import argparse
import datetime as dt
from urllib.parse import parse_qs, urlparse
import asyncio
import glob
import hashlib
import json
import math
import os
import re
import shutil
import urllib.parse
import subprocess
import sys
import time

import httpx

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MODE = {"san": False}


def quadra_bin():
    return os.environ.get("PILOT_QUADRA_BIN") or os.path.join(ROOT, "build-san" if MODE["san"] else "build", "bin", "quadra")


def cli_cmd(*args):
    return [quadra_bin(), *args]


def mcp_cmd():
    return (quadra_bin(), ["mcp"])


def engine_app(run):
    return "quadra-run:%" + run
SHOTS = os.path.join(ROOT, "var", "pilot")
T0 = "2026-11-11T16:00:00+00:00"
GROUPS = ["api", "rules", "reindex", "notfound", "ui", "nav", "narrow", "mcp", "busy", "detail", "offline", "fmt", "qback", "sclear", "inst", "selects", "termload", "rowclick", "vdiff", "approve", "codelinks", "terms"]

FAILS = []
PASSES = [0]


def check(cond, what):
    if cond:
        PASSES[0] += 1
    else:
        FAILS.append(what)
        print("  FAIL", what, flush=True)
    return cond


def port_free(port):
    r = subprocess.run(["lsof", "-nP", f"-iTCP:{port}", "-sTCP:LISTEN"], capture_output=True, text=True)
    return not r.stdout.strip()


class Api:
    def __init__(self, base):
        self.base = base
        self.c = {}

    def as_(self, token, **h):
        key = (token, tuple(sorted(h.items())))
        if key not in self.c:
            hd = {"Authorization": f"Bearer {token}"}
            hd.update(h)
            self.c[key] = httpx.AsyncClient(base_url=self.base, headers=hd, timeout=60)
        return self.c[key]

    async def close(self):
        for c in self.c.values():
            await c.aclose()


async def j(r):
    try:
        return r.json()
    except Exception:
        return {"_text": r.text}


FIXTURE_CONFIG = "pilot/fixture/config.yaml"
SEEDS = {"pilot": (FIXTURE_CONFIG, "pilot/fixture"), "dgs_fw": ("examples/two-teams/firmware.yaml", "examples/two-teams/firmware"),
         "dgs_ce": ("examples/two-teams/ce.yaml", "examples/two-teams/ce"), "pilot_ixboot": (FIXTURE_CONFIG, "pilot/fixture"),
         "pilot_ixfw": ("examples/two-teams/firmware.yaml", "examples/two-teams/firmware")}
TEAM_GROUPS = ["ontology", "graphs", "catalog", "federate", "teamui", "wb", "teammcp", "pin", "deploy", "vector"]
BULK_GROUPS = ["bulk", "stream"]
QUERY_GROUPS = ["qvalid", "qacl", "qfilter"]
QPERF_GROUPS = ["qperf"]


def seed_hash(schema="pilot"):
    cfg, ex = SEEDS[schema]
    h = hashlib.sha256()
    srcs = ["quadra/" + n for n in ("changes.c", "seed.c", "rules.c", "config.c", "update.c", "load.c", "ix.c", "ontology.c", "catalog.c", "validate.c", "terms.c", "yaml.c")]
    h.update(b"c")
    for rel in [cfg, ex + "/seed.yaml", "quadra/sql/schema.sql"] + srcs:
        with open(os.path.join(ROOT, rel), "rb") as f:
            h.update(f.read())
    for sub in ("data", "files"):
        d = os.path.join(ROOT, ex, sub)
        for n in sorted(os.listdir(d)) if os.path.isdir(d) else []:
            with open(os.path.join(d, n), "rb") as f:
                h.update(f.read())
    if schema != "pilot":
        od = os.path.join(ROOT, "examples/two-teams/ontologies")
        for dp, dn, fn in sorted(os.walk(od)):
            dn.sort()
            for n in sorted(fn):
                h.update(os.path.relpath(os.path.join(dp, n), od).encode())
                with open(os.path.join(dp, n), "rb") as f:
                    h.update(f.read())
    return h.hexdigest()[:16]


def meta_get(db, schema, key):
    import psycopg
    try:
        with psycopg.connect(db, autocommit=True) as c:
            r = c.execute(f"select val from {schema}.meta where key = %s", (key,)).fetchone()
            return r[0] if r else None
    except Exception:
        return None


def meta_set(db, schema, key, val):
    import psycopg
    with psycopg.connect(db, autocommit=True) as c:
        c.execute(f"insert into {schema}.meta values (%s, %s) on conflict (key) do update set val = excluded.val", (key, val))


async def ensure_seed(env, db, schema="pilot"):
    import psycopg
    cfg, ex = SEEDS[schema]
    want = seed_hash(schema)
    have = None
    try:
        with psycopg.connect(db, autocommit=True) as c:
            r = c.execute(f"select val from {schema}.meta where key = 'pilot_seed'").fetchone()
            have = r[0] if r else None
    except Exception:
        have = None
    if have == want:
        return False
    print(f"seeding {schema} schema", flush=True)
    await asyncio.to_thread(subprocess.run, cli_cmd("--schema", schema, "--config", cfg, "init", "--reset", "--example", ex), cwd=ROOT, env=env,
                            check=True, stdout=subprocess.DEVNULL)
    with psycopg.connect(db, autocommit=True) as c:
        c.execute(f"insert into {schema}.meta values ('pilot_seed', %s) on conflict (key) do update set val = excluded.val", (want,))
        c.execute(f"delete from {schema}.admin_mark where name <> 'seed'")
        for (t,) in c.execute("select tablename from pg_tables where schemaname = %s", (schema,)).fetchall():
            c.execute(f"analyze {schema}.{t}")
    return True


async def wait_ready(pg, view, after):
    try:
        await pg.wait_for_function(
            "([v, a]) => { const r = document.documentElement.dataset.ready || ''; const [n, s] = r.split(':'); return n === v && +s > a; }",
            arg=[view, after], timeout=8000)
    except Exception:
        cur = await pg.evaluate("document.documentElement.dataset.ready")
        err = await pg.evaluate("(document.querySelector('.banner.red, .err, .qerr') || {}).textContent || ''")
        raise RuntimeError(f"waiting for {view} after {after} at {pg.url}: ready={cur} {err}")


async def seq(pg):
    r = await pg.evaluate("document.documentElement.dataset.ready || ':0'")
    return int(r.split(":")[1] or 0)


async def nav(pg, base, path, view):
    s = await seq(pg)
    await pg.goto(base + path)
    await wait_ready(pg, view, 0 if s == 0 else -1)


async def click_wait(pg, selector, view):
    s = await seq(pg)
    await pg.click(selector)
    await wait_ready(pg, view, s)


async def g_notfound(A, base):
    tb = A.as_("dev-admin")
    for m, path in [("GET", "/api/export"), ("GET", "/api/nonexistent"), ("POST", "/api/nope/deeper"), ("DELETE", "/api/x"), ("GET", "/sparql/extra")]:
        r = await tb.request(m, path)
        b = await j(r)
        check(r.status_code == 404 and r.headers.get("content-type", "").startswith("application/json") and isinstance(b, dict) and b.get("error") == "not found", f"notfound: {m} {path} -> 404 JSON ({r.status_code} {r.headers.get('content-type')})")
    r = await tb.post("/api/changesets/counts")
    b = await j(r)
    check(r.status_code == 405 and isinstance(b, dict) and "error" in b, f"notfound: POST on GET-only API route -> 405 JSON ({r.status_code})")
    r = await tb.get("/api/changesets/counts")
    check(r.status_code == 200 and r.headers.get("content-type", "").startswith("application/json"), "notfound: known API route still answers")
    for path, params, param in [("/api/diff", {"to": 1}, "from"), ("/api/diff", {"from": 0}, "to"), ("/api/diff", {"from": "x", "to": 1}, "from"),
                                ("/api/diff", {"from": 0, "to": 99999}, "to"), ("/api/diff", {"from": -1, "to": 1}, "from"), ("/api/diff", {"from": 0, "to": 1, "size": "big"}, "size"),
                                ("/api/diff", {"from": 0, "to": 1, "after": "1.2"}, "after"), ("/api/diff/count", {"from": 0}, "to"), ("/api/diff/count", {"from": 0, "to": "y"}, "to")]:
        r = await tb.get(path, params=params)
        b = await j(r)
        check(r.status_code == 400 and r.headers.get("content-type", "").startswith("application/json") and isinstance(b, dict) and b.get("error") and b.get("param") == param,
              f"notfound: {path} {params} -> 400 JSON param={param} ({r.status_code} {b})")
    r = await tb.get("/api/diff", params={"from": 0, "to": 1, "size": 5})
    b = await j(r)
    check(r.status_code == 200 and len(b["items"]) <= 5, "notfound: valid diff still answers")
    for path in ("/audit", "/terms/x/y"):
        r = await tb.get(path)
        check(r.status_code == 200 and "text/html" in r.headers.get("content-type", ""), f"notfound: SPA fallback serves {path}")
    r = await tb.get("/sparql", params={"query": "ASK {}"}, headers={"Accept": "application/sparql-results+json"})
    check(r.status_code == 200, f"notfound: /sparql endpoint still answers ({r.status_code})")


async def g_api(A, base):
    tb = A.as_("dev-admin")
    km = A.as_("dev-steward2")
    av = A.as_("dev-contributor")
    ag = A.as_("dev-moda-fw-agent", **{"X-Onto-Model": "pilot-model", "X-Onto-Prompt-Hash": "abc123"})
    ci = A.as_("dev-coverage-ci")
    cl = A.as_("dev-code-linker")
    rg = A.as_("dev-regdb-ingest")
    od = A.as_("dev-onto-demo")
    s = await j(await tb.get("/api/session"))
    check(s["instance"]["name"] == "Example Firmware" and s["person"]["board"], "session: instance name from config, admin on board")
    head0 = s["head"]
    r = await j(await tb.get("/api/search", params={"q": "rail", "prefix": "moda"}))
    check(r["total"] > 0 and all(i["prefix"] == "moda" for i in r["items"]), "search: prefix filter")
    check(any(f["value"] == "moda" for f in r["facets"]["prefix"]) and len(r["facets"]["prefix"]) > 1, "search: facet counts ignore own filter")
    r2 = await j(await av.get("/api/search", params={"q": "rail"}))
    check(all(i["marking"] == "" for i in r2["items"]), "markings: contributor without spec group sees no spec terms")
    r3 = await j(await tb.get("/api/search", params={"size": 2, "page": 2}))
    check(r3["page"] == 2 and len(r3["items"]) == 2 and r3["total"] > 1000, "search: paging over thousands of terms")
    t = await j(await tb.get("/api/terms", params={"iri": "https://example.org/fw/moda/rail-up-gating"}))
    check(t["label"] == "Core array clock gating, debug only" and len(t["facts"]["items"]) >= 5 and t["owner_label"] == "Module A firmware team", "term: facts and owner from config")
    check(t["open_changeset"] and t["open_changeset"]["ref"] == "CS-5", "term: open change set shown")
    t403 = await av.get("/api/terms", params={"iri": "https://example.org/fw/moda/rail-up-gating"})
    check(t403.status_code == 403, "term: restricted for contributor without marking")
    q = "PREFIX lc: <https://example.org/lifecycle/> SELECT (COUNT(?r) AS ?n) WHERE { ?r a lc:Requirement }"
    r = await tb.post("/sparql", content=q, headers={"Content-Type": "application/sparql-query", "Accept": "application/sparql-results+json"})
    nreq = int(r.json()["results"]["bindings"][0]["n"]["value"])
    check(r.status_code == 200 and nreq > 200, f"sparql: protocol POST JSON ({nreq} requirements)")
    r = await tb.get("/sparql", params={"query": "SELECT ?s WHERE { GRAPH ?g { ?s a <https://example.org/fw/Register> } } LIMIT 3"}, headers={"Accept": "text/csv"})
    check(r.status_code == 200 and r.text.startswith("s\r\n") and r.text.count("\r\n") == 4, "sparql: GET CSV")
    r = await tb.post("/sparql", data={"query": "CONSTRUCT { ?s ?p ?o } WHERE { GRAPH ?g { ?s ?p ?o } } LIMIT 5"}, headers={"Accept": "text/turtle"})
    check(r.status_code == 200 and "@prefix" in r.text, "sparql: CONSTRUCT as Turtle with stored prefixes")
    r = await tb.post("/sparql", data={"query": "ASK { ?s <https://example.org/fw/reg/width> 32 }"}, headers={"Accept": "application/sparql-results+xml"})
    check("<boolean>true</boolean>" in r.text, "sparql: ASK as XML")
    r = await tb.post("/api/query", json={"query": "SELECT ?s WHERE { SERVICE <http://x/> { ?s ?p ?o } }"})
    check(r.status_code == 400, "sparql: SERVICE rejected")
    r = await tb.post("/api/query", json={"query": "SELECT ?s WHERE { ?s ?p "})
    b = await j(r)
    check(r.status_code == 400 and b.get("line") == 1, "sparql: syntax error with line and column")
    many = " . ".join(f"?s{i} ?p{i} ?o{i}" for i in range(31))
    r = await ag.post("/api/query", json={"query": f"SELECT * WHERE {{ {many} }}"})
    check(r.status_code == 400 and "patterns" in (await j(r)).get("error", ""), "sparql: pattern limit")
    r = await tb.post("/api/query", json={"query": "SELECT ?l WHERE { GRAPH ?g { <https://example.org/fw/moda/rail-up-gating> <http://www.w3.org/2000/01/rdf-schema#label> ?l } }", "version": 3})
    check((await j(r))["rows"][0][0]["value"] == "Core array clock gating, debug only", "sparql: as-of version")
    r = await tb.post("/api/query", json={"query": "SELECT ?l WHERE { ?x <http://www.w3.org/2000/01/rdf-schema#label> ?l } LIMIT 1", "version": "2026.11-rc1"})
    check(r.status_code == 200, "sparql: release name as version")

    up = 'INSERT DATA { GRAPH <https://example.org/fw/graph/feature/moda> { <https://example.org/fw/moda/rail-up-gating> <http://www.w3.org/2004/02/skos/core#note> "pilot note" } }'
    r = await tb.post("/sparql", content=up, headers={"Content-Type": "application/sparql-update"})
    b = await j(r)
    check(r.status_code == 202 and b["changeset"].startswith("CS-") and b["status"] == "proposed" and b["adds"] == 1, "sparql update: 202 change set, nothing applied")
    up_cs = b["changeset"]
    r = await tb.post("/api/query", json={"query": 'ASK { ?s <http://www.w3.org/2004/02/skos/core#note> "pilot note" }'})
    check((await j(r))["boolean"] is False, "sparql update: not visible before approval")
    r = await tb.post("/api/query", json={"query": 'ASK { ?s <http://www.w3.org/2004/02/skos/core#note> "pilot note" }', "changeset": up_cs})
    check((await j(r))["boolean"] is True, "sparql: preview with changeset staged")
    r = await ag.post("/sparql", content=up, headers={"Content-Type": "application/sparql-update"})
    check(r.status_code == 403, "sparql update: off for agent role")
    r = await tb.post("/sparql", content="LOAD <http://example.org/x.ttl>", headers={"Content-Type": "application/sparql-update"})
    check(r.status_code == 400 and "allowlist" in (await j(r))["error"], "sparql update: LOAD allowlist")
    r = await tb.post(f"/api/changesets/{up_cs}/approve", json={})
    check(r.status_code == 403, "approvals: author cannot approve")
    r = await A.as_("dev-fw-coverage").post(f"/api/changesets/{up_cs}/approve", json={})
    check(r.status_code == 403 and "agent approver" in (await j(r))["error"], "approvals: agent outside approval rule cannot approve")
    wd = await j(await tb.post(f"/api/changesets/{up_cs}/withdraw", json={}))
    check(wd["status"] == "withdrawn", "change set: author withdraws")

    r = await j(await ag.post("/api/changesets", json={"action": "fw.setRequirementValue", "params": {"requirement": "https://example.org/fw/moda/rail-up-gating",
        "property": "https://example.org/fw/settleLimitUs", "value": "2500", "source": "https://example.org/fw/moda/source/rail-up-clear-gating-override"}, "note": "pilot",
        "origin": {"app": "onto-demo", "client_ref": "pilot-1"}}))
    cs1 = r["ref"]
    check(r["author_kind"] == "agent" and r["origin"]["url"].endswith("/changes/pilot-1") and r["required"][0]["group"] == "moda-fw-owners",
          "propose: domain action from config, agent, origin link, steward routing")
    check(r["external_checks"] and r["external_checks"][0]["name"] == "fw-coverage", "required external check from rule")
    au = await j(await tb.get("/api/audit", params={"person": "moda-fw-agent"}))
    check(any(a["model"] == "pilot-model" and a["prompt_hash"] == "abc123" for a in au["items"]), "audit: agent model and prompt hash")
    am = await j(await ag.post(f"/api/changesets/{cs1}/amend", json={"params": {"requirement": "https://example.org/fw/moda/rail-up-gating", "property": "https://example.org/fw/settleLimitUs",
        "value": "2600", "source": "https://example.org/fw/moda/source/rail-up-clear-gating-override"}}))
    check(am["status"] == "proposed" and any("2600" in e["o"] for e in am["edits"]), "amend: author amends own set")
    ap = await j(await tb.post(f"/api/changesets/{cs1}/approve", json={"note": "ok"}))
    check(ap["status"] == "approved" and ap["waiting_on_checks"], "approve: approved, waiting on checks")
    ev0 = (await j(await tb.get("/api/events", params={"since": 0})))["cursor"]
    rr = await j(await ci.post(f"/api/changesets/{cs1}/checks", json={"name": "fw-coverage", "state": "success", "summary": "0 new gaps"}))
    check(rr["status"] == "applied" and rr["applied_version"] == head0 + 1, "external check success applies the set")
    ev = await j(await tb.get("/api/events", params={"since": ev0, "origin": "onto-demo"}))
    kinds = [e["kind"] for e in ev["events"]]
    check("cs.applied" in kinds and "head.moved" in kinds, "events: state changes and head moves filtered by origin")
    h = await j(await tb.get("/api/versions/head", params={"wait_after": head0}))
    check(h["version"] == head0 + 1 and h["ready"], "ready signal: versions/head wait_after")
    t = await j(await tb.get("/api/terms/facts", params={"iri": "https://example.org/fw/moda/rail-up-gating", "pred": "https://example.org/fw/settleLimitUs"}))
    check(any(f["p"]["iri"] == "https://example.org/fw/settleLimitUs" and f["value"]["value"] == "2600" for f in t["items"]), "applied value in term facts")

    T = "https://example.org/fw/moda/cg-fine"
    SK = "http://www.w3.org/2004/02/skos/core#"

    async def prop(action, p, v):
        return await j(await km.post("/api/changesets", json={"action": action, "params": {"term": T, "property": SK + p, "value": v}}))

    async def ok(ref):
        await tb.post(f"/api/changesets/{ref}/approve", json={})
        return await j(await ci.post(f"/api/changesets/{ref}/checks", json={"name": "fw-coverage", "state": "success"}))

    x1, x2 = await prop("addValue", "note", "a"), await prop("addValue", "editorialNote", "b")
    await ok(x1["ref"])
    y = await ok(x2["ref"])
    check(y["status"] == "applied" and y["base"] < y["applied_version"] - 1, "replay: base moved, same edits apply")
    x3, x4 = await prop("setValue", "note", "c"), await prop("setValue", "note", "d")
    await ok(x3["ref"])
    z = await ok(x4["ref"])
    check(z["status"] == "proposed" and z["review_note"] == "Edits differ on latest" and z["required"][0]["have"] == 0, "replay: changed edits return to review, approvals reset")
    r4 = x4
    ret = await j(await ci.post(f"/api/changesets/{r4['ref']}/checks", json={"name": "fw-coverage", "state": "failure", "summary": "gap"}))
    rt = await ci.post(f"/api/changesets/{r4['ref']}/return", json={"note": "coverage gap"})
    check(rt.status_code == 200 and (await j(rt))["review_note"] == "coverage gap", "check owner returns set to review")
    cnt = await j(await tb.get("/api/changesets/counts"))
    check(cnt["states"]["failing"] >= 1, "external failure counts under Checks failing")

    dep = await j(await km.post("/api/changesets", json={"action": "deprecate", "params": {"term": "https://example.org/fw/regdb/field:BLK_A.PWR_CTRL.PWR_CTRL0.PD_hard_reset_b",
        "replacedBy": "https://example.org/fw/regdb/field:BLK_A.PWR_CTRL.PWR_CTRL0.PD_DS", "reason": "pilot"}}))
    groups = {r["group"]: r["quorum"] for r in dep["required"]}
    check(dep["class"] == "breaking" and groups.get("regdb-owners") == 2 and "ontology-board" in groups, "breaking regdb change: quorum 2 and board")
    d1 = await j(await tb.post(f"/api/changesets/{dep['ref']}/approve", json={}))
    check(d1["status"] == "proposed", "quorum: one approval is not enough")
    rj = await j(await tb.post(f"/api/changesets/{dep['ref']}/reject", json={"note": "not yet"}))
    check(rj["status"] == "rejected", "reject")
    ro = await km.post("/api/changesets", json={"action": "addValue", "params": {"term": "https://example.org/lifecycle/Requirement", "property": "http://www.w3.org/2004/02/skos/core#note", "value": "x"}})
    rob = await j(ro)
    check(ro.status_code == 201 and any(c["name"] == "Rules" and c["state"] == "failure" for c in rob["checks"]) and any(x["group"] == "ontology-board" for x in rob["required"]),
          "external vocabulary graph is read-only and board-owned")
    rg1 = await j(await rg.post("/api/changesets", json={"action": "addValue", "params": {"term": "https://example.org/fw/regdb/register:BLK_A.PWR_CTRL.PWR_CTRL0",
        "property": "https://example.org/fw/reg/headerMnemonic", "value": "PWR_CTRL0_PILOT"}}))
    check(rg1["status"] == "applied" and rg1["standing_rule"], "standing rule: register ingest auto-applies within predicate allowlist")
    rg2 = await j(await rg.post("/api/changesets", json={"action": "addValue", "params": {"term": "https://example.org/fw/regdb/register:BLK_A.PWR_CTRL.PWR_CTRL0",
        "property": "http://www.w3.org/2004/02/skos/core#note", "value": "outside"}}))
    check(rg2["status"] == "proposed" and not rg2["standing_rule"], "standing rule: predicate outside allowlist needs review")
    ed = await j(await cl.post("/api/changesets", json={"edits": [["+", "<https://example.org/fw/graph/source/moda-code>", "<https://example.org/fw/moda/rail-up-gating>",
        "<https://example.org/lifecycle/fulfilledBy>", "<https://example.org/fw/moda/code/pilot-span>"]], "title": "Link pilot span"}))
    check(ed["status"] == "applied" and ed["rule_views"][0]["name"] == "Code links", "code links auto-apply under rule Code links (client edits)")

    parent = await j(await od.post("/api/changesets", json={"action": "attachSource", "params": {"term": "https://example.org/fw/moda/rail-up-gating",
        "source": "https://example.org/fw/moda/source/pilot-src"}, "origin": {"app": "onto-demo", "client_ref": "ws-1"}}))
    await tb.post(f"/api/changesets/{parent['ref']}/approve", json={})
    await ci.post(f"/api/changesets/{parent['ref']}/checks", json={"name": "fw-coverage", "state": "success"})
    pv = await j(await tb.get(f"/api/changesets/{parent['ref']}"))
    check(pv["status"] in ("applied", "approved"), "parent approved")
    der = await od.post(f"/api/changesets/{pv['ref']}/derived", json={"action": "addValue", "params": {"term": "https://example.org/fw/moda/rail-up-gating",
        "property": "http://www.w3.org/2004/02/skos/core#editorialNote", "value": "derived"}})
    if pv["status"] == "approved":
        dv = await j(der)
        check(dv["workspace"] == (await j(await tb.get(f"/api/changesets/{pv['ref']}")))["workspace"], "derived set joins parent's workspace")
    else:
        check(der.status_code == 400, "derived set on applied parent rejected")

    ws_parent = await j(await od.post("/api/changesets", json={"action": "attachSource", "params": {"term": "https://example.org/fw/moda/cg-fine",
        "source": "https://example.org/fw/moda/source/rail-up-clear-gating-override"}, "origin": {"app": "onto-demo", "client_ref": "ws-2"}}))
    await tb.post(f"/api/changesets/{ws_parent['ref']}/approve", json={})
    dv = await j(await od.post(f"/api/changesets/{ws_parent['ref']}/derived", json={"action": "addValue", "params": {"term": "https://example.org/fw/moda/cg-fine",
        "property": "http://www.w3.org/2004/02/skos/core#editorialNote", "value": "derived"}}))
    hb = (await j(await tb.get("/api/session")))["head"]
    await ci.post(f"/api/changesets/{ws_parent['ref']}/checks", json={"name": "fw-coverage", "state": "success"})
    p1 = await j(await tb.get(f"/api/changesets/{ws_parent['ref']}"))
    check(p1["status"] == "approved", "workspace: parent waits for derived member")
    await tb.post(f"/api/changesets/{dv['ref']}/approve", json={})
    await ci.post(f"/api/changesets/{dv['ref']}/checks", json={"name": "fw-coverage", "state": "success"})
    p2 = await j(await tb.get(f"/api/changesets/{ws_parent['ref']}"))
    p3 = await j(await tb.get(f"/api/changesets/{dv['ref']}"))
    check(p2["status"] == "applied" and p2["applied_version"] == p3["applied_version"] == hb + 1, "workspace applies as one version")

    rv = await j(await tb.post(f"/api/changesets/{cs1}/revert", json={}))
    check(rv["action"] == "revert" and rv["retires"] >= 1, "revert proposes the inverse")
    df = await j(await tb.get("/api/diff", params={"from": head0, "to": head0 + 1}))
    dc = await j(await tb.get("/api/diff/count", params={"from": head0, "to": head0 + 1}))
    check(len(df["items"]) >= 2 and df["next"] is None and dc["adds"] >= 2 and not dc["capped"], "diff lists the version's net facts")
    rl = await tb.post("/api/releases", json={"name": "pilot-rel", "version": head0 + 1})
    check(rl.status_code == 201, "release named")
    mg = await km.post("/api/admin/migrate", json={"items": []})
    check(mg.status_code == 403, "migration: board only")
    sc = await j(await tb.get("/api/schema", params={"module": "core"}))
    check(any(c["qname"] == "fw:Behavior" for c in sc["classes"]), "schema: classes per module")
    sim = await j(await tb.get("/api/similar", params={"text": "Core array clock gating"}))
    check(sim and sim[0]["iri"] == "https://example.org/fw/moda/rail-up-gating", "similar terms")
    im = await j(await tb.get("/api/impact", params={"iri": "https://example.org/fw/moda/rail-up-gating"}))
    check(any(c["kind"] == "code-span" for c in im["consumers"]), "impact: consumers from data")
    pr = await j(await av.post("/api/changesets", json={"action": "promote", "params": {"term": "https://example.org/team/spec/Component", "target": "https://example.org/fw/Component"}}))
    check(pr["class"] == "breaking" and any(r["group"] == "ontology-board" for r in pr["required"]), "promotion: board approval")
    async with tb.stream("GET", "/api/events", params={"since": 0}, headers={"Accept": "text/event-stream"}) as sse:
        got = None
        async for line in sse.aiter_lines():
            if line.startswith("event:"):
                got = line
                break
    check(got and got.startswith("event: "), "events: SSE stream")


def ix_build_sql():
    src = open(os.path.join(ROOT, "quadra", "ix.c")).read()
    body = src[src.index("#define IX_BUILD_SQL"):src.index("\n\n", src.index("#define IX_BUILD_SQL"))]
    return "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', body))


IX_PREDS = {"pilot": (["http://www.w3.org/2000/01/rdf-schema#label", "http://www.w3.org/2004/02/skos/core#prefLabel"],
                      ["http://www.w3.org/2004/02/skos/core#definition", "https://example.org/lifecycle/description", "http://www.w3.org/2000/01/rdf-schema#comment"])}


def ix_drift(db, schema="pilot"):
    import psycopg
    with psycopg.connect(db) as c:
        lib = c.execute(f"select val from {schema}.meta where key = 'lib'").fetchone()
        c.execute(f"set search_path = {schema}" + (f", {lib[0]}" if lib else "") + ", public")
        ids = lambda iris: [r[0] for r in c.execute("select id from term where kind = 1 and lex = any(%s) order by array_position(%s, lex)", (iris, iris)).fetchall()]
        lp, dp = IX_PREDS[schema]
        sub = {"{LP}": "'{%s}'::bigint[]" % ",".join(map(str, ids(lp))), "{DP}": "'{%s}'::bigint[]" % ",".join(map(str, ids(dp)))}
        for k, iri in (("{TY}", "http://www.w3.org/1999/02/22-rdf-syntax-ns#type"), ("{ST}", "http://www.w3.org/2003/06/sw-vocab-status/ns#term_status"),
                       ("{DE}", "http://www.w3.org/2002/07/owl#deprecated"), ("{RB}", "http://purl.org/dc/terms/isReplacedBy")):
            sub[k] = str((ids([iri]) or [-1])[0])
        sql = ix_build_sql()
        for k, v in sub.items():
            sql = sql.replace(k, v)
        live = c.execute("select count(*) from ix").fetchone()[0]
        c.execute("create temp table ix (like " + schema + ".ix)")
        c.execute("create temp table ix_todo as select distinct s as term from " + schema + ".quad_head")
        c.execute(sql)
        n = c.execute(f"""select count(*) from {schema}.ix a full join pg_temp.ix b using (term) where a.term is null or b.term is null
                          or (a.iri, a.qname, a.label, a.definition, a.types, a.prefix, a.graph, a.status, a.owner, a.marking, a.replaced_by, a.since, a.search::text)
                          is distinct from (b.iri, b.qname, b.label, b.definition, b.types, b.prefix, b.graph, b.status, b.owner, b.marking, b.replaced_by, b.since, b.search::text)""").fetchone()[0]
        c.rollback()
    return n, live


async def g_reindex(A, db):
    tb = A.as_("dev-admin")
    km = A.as_("dev-steward2")
    ci = A.as_("dev-coverage-ci")
    G = "https://example.org/fw/graph/feature/moda"
    C, X = "https://example.org/fw/moda/PilotProbeClass", "https://example.org/fw/moda/pilot-probe"
    RT, RL = "http://www.w3.org/1999/02/22-rdf-syntax-ns#type", "http://www.w3.org/2000/01/rdf-schema#label"

    async def apply(up):
        b = await j(await km.post("/sparql", content=up, headers={"Content-Type": "application/sparql-update"}))
        ref = b.get("changeset")
        await tb.post(f"/api/changesets/{ref}/approve", json={})
        r = await j(await ci.post(f"/api/changesets/{ref}/checks", json={"name": "fw-coverage", "state": "success"}))
        if r.get("status") != "applied":
            r = await j(await tb.get(f"/api/changesets/{ref}"))
        return r

    async def term(iri):
        return await j(await tb.get("/api/terms", params={"iri": iri}))

    async def sparql_n(cls):
        r = await j(await tb.post("/api/query", json={"query": "SELECT (COUNT(*) AS ?n) WHERE { GRAPH ?g { ?i a <%s> } }" % cls}))
        return int(r["rows"][0][0]["value"])

    n0, live0 = ix_drift(db)
    check(n0 == 0 and live0 > 1000, f"reindex: index matches a full rebuild before edits ({n0} rows differ of {live0})")
    r = await apply(f'INSERT DATA {{ GRAPH <{G}> {{ <{C}> a <http://www.w3.org/2002/07/owl#Class> ; <{RL}> "Pilot probe class" . <{X}> a <{C}> ; <{RL}> "Pilot reindex probe" }} }}')
    check(r.get("status") == "applied", f"reindex: add class and typed term applied {r.get('status')} {r.get('review_note', '')}")
    s = await j(await tb.get("/api/search", params={"q": "Pilot reindex probe"}))
    it = [i for i in s["items"] if i["iri"] == X]
    check(it and [t["iri"] for t in it[0]["types"]] == [C] and not it[0]["has_instances"], "reindex: new term searchable with its type right after apply")
    s = await j(await tb.get("/api/search", params={"q": "Pilot probe class"}))
    check(any(i["iri"] == C and i["has_instances"] for i in s["items"]), "reindex: new class row flags instances")
    check((await term(C))["has_instances"] and await sparql_n(C) == 1, "reindex: class page flags instances, SPARQL counts 1")
    check(ix_drift(db)[0] == 0, "reindex: index matches a full rebuild after add")
    r = await apply(f"DELETE DATA {{ GRAPH <{G}> {{ <{X}> <{RT}> <{C}> }} }}")
    check(r.get("status") == "applied", "reindex: remove type applied")
    t = await term(X)
    check(t["types"] == [] and not (await term(C))["has_instances"] and await sparql_n(C) == 0, "reindex: removing the type clears it from term and class")
    check(ix_drift(db)[0] == 0, "reindex: index matches a full rebuild after type removal")
    d0 = await j(await tb.get("/api/deprecations"))
    r = await apply(f'INSERT DATA {{ GRAPH <{G}> {{ <{X}> <http://www.w3.org/2002/07/owl#deprecated> true }} }}')
    t = await term(X)
    d1 = await j(await tb.get("/api/deprecations"))
    check(r.get("status") == "applied" and t["status"] == "deprecated" and d1["total"] == d0["total"] + 1, f"reindex: deprecate updates status and deprecations ({d0['total']} -> {d1['total']})")
    s = await j(await tb.get("/api/search", params={"status": "deprecated"}))
    check(any(i["iri"] == X for i in s["items"]) and any(f["value"] == "deprecated" for f in s["facets"]["status"]), "reindex: status filter finds deprecated term")
    check(ix_drift(db)[0] == 0, "reindex: index matches a full rebuild after deprecate")
    await tb.post("/api/admin/reset", json={"mark": "seed"})
    gone = await j(await tb.get("/api/search", params={"q": "Pilot reindex probe"}))
    n1, live1 = ix_drift(db)
    check(not any(i["iri"] in (X, C) for i in gone["items"]) and n1 == 0 and live1 == live0, f"reindex: reset to seed drops probe terms, index matches rebuild ({n1} differ, {live1} rows)")
    s = await j(await tb.get("/api/search"))
    check(s["total_capped"] is False and 1000 < s["total"] <= s["cap"] and all(f["capped"] is False for f in s["facets"]["status"]), "reindex: totals and facets below the cap are exact")


EMBED_DIR = os.path.join(ROOT, "pilot", "fixture", "embed")


def esc_line(s):
    return s.replace("\\", "\\\\").replace("\n", "\\n").replace("\t", "\\t").replace("\r", "\\r")


async def sh(args, inp=""):
    p = await asyncio.create_subprocess_exec(*args, cwd=ROOT, stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE)
    out, err = await p.communicate(inp.encode())
    return p.returncode, out.decode(), err.decode()


TLS_SAN = "subjectAltName=DNS:localhost,IP:127.0.0.1\nbasicConstraints=CA:FALSE\nextendedKeyUsage=serverAuth\n"


def tls_certs(d):
    def run(*a):
        subprocess.run(["openssl", *a], cwd=d, check=True, capture_output=True)
    run("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", "ca.key", "-out", "ca.pem", "-days", "2", "-subj", "/CN=Pilot Test CA")
    for name, san in (("srv", TLS_SAN), ("other", TLS_SAN.replace("DNS:localhost,IP:127.0.0.1", "DNS:other.test"))):
        open(os.path.join(d, f"{name}.ext"), "w").write(san)
        run("req", "-newkey", "rsa:2048", "-nodes", "-keyout", f"{name}.key", "-out", f"{name}.csr", "-subj", f"/CN={name}")
        run("x509", "-req", "-in", f"{name}.csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-CAcreateserial", "-out", f"{name}.pem", "-days", "2", "-extfile", f"{name}.ext")


def tls_server(d, cert, port):
    import http.server
    import ssl
    import threading

    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def do_GET(self):
            body = json.dumps({"tls": True, "path": self.path, "auth": self.headers.get("Authorization"), "mcp": {"tools": ["*"]}, "pad": "x" * 300000}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", port), H)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(os.path.join(d, f"{cert}.pem"), os.path.join(d, f"{cert}.key"))
    srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


async def mcp_tool(url, token, name, args, *flags):
    lines = [{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "pilot", "version": "1"}}},
             {"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": name, "arguments": args}}]
    exe, a = mcp_cmd()
    p = await asyncio.create_subprocess_exec(exe, *a, *flags, cwd=ROOT, env=dict(os.environ, ONTO_URL=url, ONTO_TOKEN=token), stdin=asyncio.subprocess.PIPE,
                                             stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE)
    out, err = await asyncio.wait_for(p.communicate("".join(json.dumps(x) + "\n" for x in lines).encode()), 30)
    for ln in out.decode().splitlines():
        try:
            m = json.loads(ln)
        except ValueError:
            continue
        if isinstance(m, dict) and m.get("id") == 2:
            txt = "".join(c.get("text", "") for c in m.get("result", {}).get("content", []))
            try:
                return json.loads(txt)
            except ValueError:
                return {"text": txt}
    return {"error": err.decode()[-300:]}


async def mcp_over(url, env):
    lines = [{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "pilot", "version": "1"}}},
             {"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": "onto_audit", "arguments": {}}}]
    exe, args = mcp_cmd()
    p = await asyncio.create_subprocess_exec(exe, *args, cwd=ROOT, env=dict(env, ONTO_URL=url, ONTO_TOKEN="pilot-tls"), stdin=asyncio.subprocess.PIPE,
                                             stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE)
    out, err = await asyncio.wait_for(p.communicate("".join(json.dumps(x) + "\n" for x in lines).encode()), 30)
    first = {}
    for ln in (out.decode() + "\n" + err.decode()).splitlines():
        try:
            m = json.loads(ln)
        except ValueError:
            continue
        if not first and isinstance(m, dict) and m.get("error") and "jsonrpc" not in m:
            first = m
        if m.get("id") == 2:
            txt = "".join(c.get("text", "") for c in m.get("result", {}).get("content", []))
            try:
                return json.loads(txt), err.decode()
            except ValueError:
                return {"text": txt}, err.decode()
    return first, err.decode()


async def g_tls():
    import tempfile
    d = tempfile.mkdtemp(prefix="pilot-tls-")
    await asyncio.to_thread(tls_certs, d)
    ports = []
    p = 18443
    while len(ports) < 2:
        if port_free(p):
            ports.append(p)
        p += 1
    good, other = tls_server(d, "srv", ports[0]), tls_server(d, "other", ports[1])
    env = {k: v for k, v in os.environ.items() if k != "SSL_CERT_FILE"}
    ca = dict(env, SSL_CERT_FILE=os.path.join(d, "ca.pem"))
    try:
        r = await asyncio.gather(mcp_over(f"https://127.0.0.1:{ports[0]}", ca), mcp_over(f"https://localhost:{ports[0]}", ca),
                                 mcp_over(f"https://127.0.0.1:{ports[0]}", env), mcp_over(f"https://127.0.0.1:{ports[1]}", ca))
        (ip, _), (host, _), (sysroots, _), (mism, _) = r
        check(ip.get("tls") is True and ip.get("path", "").startswith("/api/audit") and ip.get("auth") == "Bearer pilot-tls" and len(ip.get("pad", "")) == 300000,
              f"tls: the HTTP client fetches a 300 KB JSON body over https from a server whose IP is in the certificate {str(ip)[:200]}")
        check(host.get("tls") is True and len(host.get("pad", "")) == 300000, f"tls: https by host name verifies the DNS name in the certificate {str(host)[:200]}")
        check("certificate verify failed" in str(sysroots.get("error", "")) and "tls" not in sysroots,
              f"tls: a certificate from an unknown CA is rejected with the system roots {str(sysroots)[:300]}")
        check("certificate verify failed" in str(mism.get("error", "")) and "CN" in str(mism.get("error", "")) and "tls" not in mism,
              f"tls: a certificate for another host name is rejected {str(mism)[:300]}")
    finally:
        good.shutdown()
        other.shutdown()
        shutil.rmtree(d, ignore_errors=True)


def fake_embedder(dim):
    import http.server
    import threading

    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers.get("Content-Length") or 0)) or b"{}")
            data = []
            for i, t in enumerate(body.get("input", [])):
                seed = int(hashlib.sha256(t.encode()).hexdigest()[:8], 16)
                data.append({"index": i, "embedding": [((seed * (k + 7)) % 2003) / 2003.0 - 0.5 for k in range(dim)]})
            out = json.dumps({"data": data}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(out)))
            self.end_headers()
            self.wfile.write(out)

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def run_rss(args, env):
    p = subprocess.Popen(args, cwd=ROOT, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    out = p.stdout.read()
    p.stderr.read()
    _, status, ru = os.wait4(p.pid, 0)
    rss = ru.ru_maxrss if sys.platform == "darwin" else ru.ru_maxrss * 1024
    p.returncode = os.waitstatus_to_exitcode(status)
    try:
        res = json.loads(out.decode().strip().splitlines()[-1])
    except (ValueError, IndexError):
        res = {"raw": out.decode()[-300:]}
    return p.returncode, res, rss / 1048576


async def g_vecmem(db):
    dim = 768
    emb = fake_embedder(dim)
    d = os.path.join(SHOTS, "vecmem")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    cfg = os.path.join(d, "vecmem.yaml")
    src = open(os.path.join(ROOT, "pilot", "fixture", "vectors.yaml")).read()
    src = re.sub(r"embeddings:\n(  .*\n)+", f"embeddings:\n  url: http://127.0.0.1:{emb.server_address[1]}/v1\n  model: mem-768\n  dim: {dim}\n  document_prefix: \"\"\n  query_prefix: \"\"\n", src)
    open(cfg, "w").write(src)
    env = dict(os.environ, ONTO_PG_URL=db)
    env.pop("QUADRA_EMBED_MODEL", None)
    base = ["--schema", "vecmem", "--config", cfg]
    try:
        await asyncio.to_thread(subprocess.run, cli_cmd(*base, "init", "--reset"), cwd=ROOT, env=env, check=True, capture_output=True)

        def terms(a, b):
            f = os.path.join(d, f"terms-{a}-{b}.ttl")
            with open(f, "w") as fh:
                fh.write("@prefix t: <https://example.org/vec/ticket/> .\n@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .\n")
                for i in range(a, b):
                    fh.write(f't:M-{i} rdfs:label "Memory check ticket {i} about rail {i % 97} and widget {i % 13}" .\n')
            return f

        def vecs(n, tag):
            f = os.path.join(d, f"vec-{tag}.jsonl")
            with open(f, "w") as fh:
                for i in range(n):
                    fh.write(json.dumps({"node": f"https://example.org/vec/chunk/{tag}-{i}", "hash": f"h{i}", "vector": [round(((i * 31 + k * 17) % 1009) / 1009.0 - 0.5, 6) for k in range(dim)]}) + "\n")
            return f

        small_t, big_t = terms(0, 300), terms(300, 2100)
        small_v, big_v = vecs(2000, "a"), vecs(5000, "b")
        r = {}
        for name, args in (("load_small", ["load", small_t, "--graph", "tickets"]), ("embed_small", ["embed"]),
                           ("load_big", ["load", big_t, "--graph", "tickets"]), ("embed_big", ["embed"]),
                           ("vec_small", ["vectors", "load", "--model", "ext-768", small_v]), ("vec_big", ["vectors", "load", "--model", "ext-768", big_v])):
            r[name] = await asyncio.to_thread(run_rss, cli_cmd(*base, *args), env)
        es, eb, vs, vb = r["embed_small"], r["embed_big"], r["vec_small"], r["vec_big"]
        print(f"  vecmem peak RSS: embed 300 terms {es[2]:.1f} MB, 1800 more {eb[2]:.1f} MB; vectors load 2000 {vs[2]:.1f} MB, 5000 {vb[2]:.1f} MB", flush=True)
        check(es[0] == 0 and eb[0] == 0 and eb[1].get("terms", 0) >= 2100, f"vecmem: embed covers every term in batches {es[:2]} {eb[:2]}")
        check(eb[2] - es[2] < 12, f"vecmem: embedding 6x the terms keeps peak memory flat ({es[2]:.1f} MB vs {eb[2]:.1f} MB)")
        check(vs[0] == 0 and vb[0] == 0 and vb[1].get("inserted") == 5000 and vs[1].get("inserted") == 2000, f"vecmem: vectors load inserts every row {vs[:2]} {str(vb[:2])[:200]}")
        check(vb[2] - vs[2] < 12, f"vecmem: loading 2.5x the vectors keeps peak memory flat ({vs[2]:.1f} MB vs {vb[2]:.1f} MB)")
    finally:
        emb.shutdown()


def cosine(a, b):
    return sum(x * y for x, y in zip(a, b)) / math.sqrt(sum(x * x for x in a) * sum(y * y for y in b))


def vecs(out):
    return [[float(x) for x in ln.split()] for ln in out.splitlines()]


async def g_embed():
    t = time.monotonic()
    await asyncio.to_thread(subprocess.run, ["make", "-s", "-C", "embed", "all", "asan"], cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
    print(f"  embed build {time.monotonic() - t:.1f}s", flush=True)
    items = json.load(open(os.path.join(EMBED_DIR, "texts.json")))
    ref = json.load(open(os.path.join(EMBED_DIR, "ollama.json")))
    inp = "".join(f"{dict(document='d', query='q', none='r')[i['task']]}\t{esc_line(i['text'])}\n" for i in items)
    qb, asan = "build/bin/qembed", "build/embed/asan/qembed"
    bench = "".join(esc_line(f"Module {chr(65 + i % 26)} {i}\nReads rail_ctrl register {i * 7} and raises a voltage alarm past the limit set by widget {i % 13}.") + "\n" for i in range(200))
    runs = await asyncio.gather(
        sh([qb, "--info"]),
        sh([qb, "--task", "lines"], inp),
        sh([qb, "--task", "lines", "--cpu", "-j", "4"], inp),
        sh([qb, "--task", "lines", "--cpu", "-j", "4", "--batch", "1"], inp),
        sh([asan, "--task", "lines", "--cpu", "-j", "4"], inp),
        sh([qb, "--model", "build/models/absent.gguf"], "x\n"),
        sh([qb, "--dim", "512"], "x\n"),
        sh([qb, "--task", "lines"], "no task here\n"),
        sh([qb, "--bench", "3"], bench),
        sh([qb, "--help"]))
    info, dflt, cpu, one, san, absent, dim, notask, bn, hlp = runs
    d = json.loads(info[1] or "{}")
    check(d.get("dim") == 768 and d.get("model") == "nomic-embed-text", f"embed: info {info}")
    check(d.get("hash") == ref["blob"], f"embed: model hash {d.get('hash')} vs {ref['blob']}")
    for name, (rc, out, err) in (("default", dflt), ("cpu", cpu), ("asan", san)):
        vs = vecs(out)
        if not check(rc == 0 and len(vs) == len(items), f"embed: {name} run rc={rc} n={len(vs)} {err[-300:]}"):
            continue
        cs = [cosine(a, b) for a, b in zip(vs, ref["vectors"])]
        check(min(cs) >= 0.999, f"embed: {name} vs Ollama min cosine {min(cs):.6f} at {cs.index(min(cs))}")
        check(all(abs(math.sqrt(sum(x * x for x in v)) - 1) < 1e-4 for v in vs), f"embed: {name} vectors not unit length")
        print(f"  embed {name} vs Ollama min cosine {min(cs):.7f}", flush=True)
    check("runtime error" not in san[2] and "Sanitizer" not in san[2], f"embed: sanitizer finding {san[2][-600:]}")
    if cpu[0] == 0 and one[0] == 0:
        cs = [cosine(a, b) for a, b in zip(vecs(cpu[1]), vecs(one[1]))]
        check(len(cs) == len(items) and min(cs) >= 0.99999, f"embed: batched vs single min cosine {min(cs or [0]):.7f}")
    check(absent[0] == 1 and "cannot read model" in absent[2], f"embed: absent model {absent}")
    check(dim[0] == 1 and "dimensions" in dim[2], f"embed: dim mismatch {dim}")
    check(notask[0] == 2 and "no task" in notask[2], f"embed: line without task {notask}")
    check(hlp[0] == 0 and "usage: qembed" in hlp[1], "embed: --help")
    b = json.loads(bn[2].strip().splitlines()[-1]) if bn[0] == 0 else {}
    check(b.get("texts") == 200, f"embed: bench {bn}")
    print(f"  embed speed {b.get('texts_per_s')} texts/s on {b.get('backend')}, load {b.get('load_s')}s", flush=True)



async def g_rules(A, base):
    tb = A.as_("dev-admin")
    av = A.as_("dev-contributor")
    cl = A.as_("dev-code-linker")
    rl = await j(await tb.get("/api/rules", params={"q": "code"}))
    code = next(r for r in rl["items"] if r["name"] == "Code links")
    check(not code["review_required"] and code["writers"] == ["code-linker"] and code["applied"] >= 1, "rules: Code links no review, applied count")
    nr = await j(await tb.get("/api/rules", params={"state": "no_review"}))
    check(all(not r["review_required"] for r in nr["items"]) and nr["counts"]["all"] > nr["counts"]["no_review"], "rules: filter by review state")
    ch = await j(await av.post("/api/changesets", json={"action": "setRule", "params": {"id": code["id"], "review_required": True, "approver_group": "moda-fw-owners"}}))
    check(ch["status"] == "proposed" and ch["required"][0]["group"] == "ontology-board", "rule change needs board approval")
    pend = await j(await tb.get(f"/api/rules/{code['ref']}"))
    check(pend["pending"] == ch["ref"], "rule shows pending change")
    ok = await j(await cl.post("/api/changesets", json={"edits": [["+", "<https://example.org/fw/graph/source/moda-code>", "<https://example.org/fw/moda/cg-fine>",
        "<https://example.org/lifecycle/fulfilledBy>", "<https://example.org/fw/moda/code/pilot-span-2>"]]}))
    check(ok["status"] == "applied", "rule still in force while change is pending")
    await tb.post(f"/api/changesets/{ch['ref']}/approve", json={})
    after = await j(await tb.get(f"/api/rules/{code['ref']}"))
    check(after["review_required"] and after["approver_group"] == "moda-fw-owners" and not after["pending"], "approved rule change takes effect")
    ok2 = await j(await cl.post("/api/changesets", json={"edits": [["+", "<https://example.org/fw/graph/source/moda-code>", "<https://example.org/fw/moda/cg-fine>",
        "<https://example.org/lifecycle/fulfilledBy>", "<https://example.org/fw/moda/code/pilot-span-3>"]]}))
    check(ok2["status"] == "proposed" and ok2["required"][0]["group"] == "moda-fw-owners", "code links now need review")
    bad = await av.post("/api/changesets", json={"action": "setRule", "params": {"name": "x", "pattern": "feature/*", "review_required": True}})
    check(bad.status_code == 400, "rule validation: review needs approver group")

    ag = A.as_("dev-moda-fw-agent")
    fc = A.as_("dev-fw-coverage")
    rl = await j(await tb.get("/api/rules", params={"q": "Module A feature graph"}))
    moda = next(r for r in rl["items"] if r["name"] == "Module A feature graph")
    check(moda["agent_approvers"] == ["moda-fw-agent"], "rules: agent approvers seeded from config")
    nm = await j(await ag.get("/api/changesets", params={"state": "needs_me"}))
    refs = [c["ref"] for c in nm["items"]]
    check("CS-7" in refs and "CS-6" not in refs and "CS-5" not in refs, "agent queue: only sets its rules let it decide")
    own = await ag.post("/api/changesets/CS-5/approve", json={})
    check(own.status_code == 403, "agent cannot approve its own change set")
    no = await ag.post("/api/changesets/CS-6/approve", json={})
    nb = await j(no)
    check(no.status_code == 403 and "Register DB" in nb["error"] and "R-" in nb["error"], "agent refused outside its rules, rule named: " + nb.get("error", "")[:120])
    no2 = await fc.post("/api/changesets/CS-5/approve", json={})
    check(no2.status_code == 403 and moda["ref"] in (await j(no2))["error"], "unlisted agent refused under the rule")
    okv = await j(await ag.post("/api/changesets/CS-7/approve", json={"note": "citation matches the source"}))
    check("status" in okv, "agent approve response: " + str(okv)[:300])
    check(okv["status"] == "applied" and okv["agent_decision"] == "approve" and any("moda-fw-agent" in r["by_agent"] for r in okv["required"]),
          "agent approval counts toward quorum and applies")
    full = await j(await tb.get("/api/changesets/CS-7"))
    check(any(a["kind"] == "agent" and a["person"] == "moda-fw-agent" for a in full["approvals"]), "approval records agent kind")
    au = await j(await tb.get("/api/audit", params={"kind": "agent", "action": "changeset.approve"}))
    okrow = [x for x in au["items"] if x["result"] == "ok" and x["target"] == "CS-7"]
    norow = [x for x in au["items"] if x["result"] == "rejected" and x["target"] == "CS-6"]
    check(okrow and okrow[0]["rule"] == moda["ref"] and norow and norow[0]["rule"], "audit: agent decisions with rule")
    cand = await j(await av.post("/api/changesets", json={"action": "addValue", "params": {"term": "https://example.org/fw/moda/rail-switch",
        "property": "http://www.w3.org/2004/02/skos/core#note", "value": "pilot reject"}}))
    rjv = await j(await ag.post(f"/api/changesets/{cand['ref']}/reject", json={"note": "duplicate note"}))
    check(rjv["status"] == "rejected" and rjv["agent_decision"] == "reject", "agent rejects under its rule")
    bad2 = await av.post("/api/changesets", json={"action": "setRule", "params": {"id": moda["id"], "agent_approvers": ["admin"]}})
    check(bad2.status_code == 400, "rule validation: agent approvers must be agents")
    ch2 = await j(await av.post("/api/changesets", json={"action": "setRule", "params": {"id": moda["id"], "agent_approvers": ["moda-fw-agent", "fw-coverage"]}}))
    check((await ag.post(f"/api/changesets/{ch2['ref']}/approve", json={})).status_code == 403, "agents cannot approve rule changes")
    await tb.post(f"/api/changesets/{ch2['ref']}/approve", json={})
    ok5 = await fc.post("/api/changesets/CS-5/approve", json={})
    check(ok5.status_code == 200 and (await j(ok5))["agent_decision"] == "approve", "added agent approver may approve after rule change")


async def g_ui(browser, base, A):
    ctx = await browser.new_context(viewport={"width": 1440, "height": 900})
    ctx.set_default_timeout(8000)
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    await pg.goto(base + "/search")
    await wait_ready(pg, "login", 0)
    names = sorted(await pg.locator(".login .who b").all_inner_texts())
    check(names == ["Admin", "Contributor", "Second steward"], f"ui: sign-in lists humans only {names}")
    s = await seq(pg)
    await pg.click(".login .who:has-text('Admin')")
    await wait_ready(pg, "search", s)
    check("Example Firmware" in await pg.title(), "ui: instance name from config")
    card = await pg.get_attribute("#me", "aria-label")
    check(card == "Admin" and (await pg.inner_text("#me .qr-av")).strip() == "A", f"ui: rail account button names the person {card!r}")
    await pg.fill("#q", "rail")
    s = await seq(pg)
    await pg.press("#q", "Enter")
    await wait_ready(pg, "search", s)
    total = int((await pg.inner_text("#total")).replace(",", ""))
    check(total > 50, "ui 1A: search results count")
    s = await seq(pg)
    await pg.click(".fopt:has-text('moda:') input")
    await wait_ready(pg, "search", s)
    t2 = int((await pg.inner_text("#total")).replace(",", ""))
    check(0 < t2 < total and await pg.locator(".tag:has-text('moda:')").count() == 1, "ui 1A: namespace facet filters, chip shown")
    await pg.hover(".row >> nth=1")
    await pg.wait_for_selector("#preview h2")
    check(await pg.locator(".row.sel").count() == 1 and await pg.locator("#preview .kv .r").count() >= 1, "ui 1A: hover shows preview pane")
    await pg.focus("#results")
    await pg.keyboard.press("ArrowDown")
    await pg.wait_for_function("document.querySelectorAll('.row')[2].classList.contains('sel')")
    check(True, "ui 1A: arrow keys move selection")
    await pg.screenshot(path=os.path.join(SHOTS, "1A.png"))
    await nav(pg, base, "/term?iri=https://example.org/fw/moda/rail-up-gating", "term")
    check(await pg.inner_text(".th h1") == "Core array clock gating, debug only" and await pg.locator("table.facts tbody tr").count() >= 5, "ui 2A: term facts")
    check(await pg.locator(".cs-card").count() == 1, "ui 2A: open change set card")
    s = await seq(pg)
    await pg.click("[data-tab=history]")
    await wait_ready(pg, "term", s)
    check(await pg.locator("table.facts tbody tr").count() >= 2, "ui 2A: history tab")
    s = await seq(pg)
    await pg.click("[data-tab=consumers]")
    await wait_ready(pg, "term", s)
    check(await pg.locator("table.facts tbody tr").count() >= 1, "ui 2A: consumers tab")
    await pg.screenshot(path=os.path.join(SHOTS, "2A.png"))
    await pg.click("#edit")
    await pg.wait_for_selector(".sheet")
    await pg.select_option("#pa", "addValue")
    await pg.fill("[data-p=property]", "http://www.w3.org/2004/02/skos/core#example")
    await pg.fill("[data-p=value]", "ui example")
    await pg.click("#pcheck")
    await pg.wait_for_selector("#pv .diff .d.add")
    check("ui example" in await pg.inner_text("#pv"), "ui 2A: edit as proposal checks edits")
    s = await seq(pg)
    await pg.click("#psubmit")
    await wait_ready(pg, "approvals", s)
    ref = await pg.inner_text(".det-h .mono")
    check(ref.startswith("CS-") and "ui example" in await pg.inner_text(".diff"), "ui 3A: submitted set opens in review")
    check(await pg.locator(".det-f [data-a=withdraw]").count() == 1 and await pg.locator(".det-f [data-a=approve]").count() == 0, "ui 3A: author sees amend/withdraw, not approve")
    await nav(pg, base, "/approvals/CS-5", "approvals")
    check(await pg.locator(".csrow .chip.agent").count() >= 1, "ui 3A: Agent badge")
    check(await pg.locator(".csrow .chip:text-is('Human')").count() == 0, "ui 3A: no Human badge")
    check(await pg.locator(".det-b .qchip:has-text('Approval rule')").count() >= 1, "ui 3A: approval rule indicator")
    await pg.screenshot(path=os.path.join(SHOTS, "3A.png"))
    await pg.fill("#cnote", "looks right")
    s = await seq(pg)
    await pg.click("[data-a=approve]")
    await wait_ready(pg, "approvals", s)
    await nav(pg, base, "/approvals/CS-5?state=approved", "approvals")
    check((await pg.inner_text(".det-h .chip.approved")).strip() == "Approved" and await pg.locator(".det-f [data-a=approve]").count() == 0, "ui 3A: header badge Approved, Approve gone")
    await A.as_("dev-coverage-ci").post("/api/changesets/CS-5/checks", json={"name": "fw-coverage", "state": "success"})
    await nav(pg, base, "/changesets/CS-5/page", "changeset")
    check("Applied" in await pg.inner_text(".page"), "ui 3B: applied after external check")
    await A.as_("dev-moda-fw-agent").post("/api/changesets/CS-7/approve", json={})
    await nav(pg, base, "/approvals/CS-7?state=applied", "approvals")
    check(await pg.locator(".csrow [data-agent-decision]").count() >= 1 and await pg.locator(".det-b [data-agent-approver='moda-fw-agent']").count() == 1,
          "ui 3A: agent approval shown with Agent badge")
    await nav(pg, base, "/audit?kind=agent", "audit")
    check("changeset.approve" in await pg.inner_text("#view") and await pg.locator("tbody .chip.agent").count() >= 1, "ui: audit filtered to agents")
    await nav(pg, base, "/approvals?state=auto", "approvals")
    check(await pg.locator(".csrow").count() >= 1 and "Auto-applied" in await pg.inner_text(".csrow"), "ui 3A: Auto-applied filter")
    await nav(pg, base, "/changesets/CS-4/page", "changeset")
    body = await pg.inner_text(".page")
    check("Auto-applied" in body and "No review" in body and "Code links" in body, "ui 6B: auto-applied set shows its rule and steps")
    await pg.screenshot(path=os.path.join(SHOTS, "6B.png"))
    qreqs = []
    on_req = lambda rq: qreqs.append(rq.url) if rq.url.endswith("/api/query") else None
    pg.on("request", on_req)
    await pg.goto(base + "/query")
    await wait_ready(pg, "query", 0)
    check(not qreqs and await pg.locator("#qres *").count() == 0 and "SELECT" in await pg.input_value("#qtext"), "ui 4A: open loads saved query without running")
    sqs = pg.locator(".sq")
    if await sqs.count() > 1:
        s = await seq(pg)
        await sqs.nth(1).click()
        await wait_ready(pg, "query", s)
        name = await pg.inner_text(".sq.on .n")
        check(not qreqs and await pg.locator("#qres *").count() == 0 and await pg.input_value("#qname") == name, "ui 4A: selecting a saved query loads only")
        s = await seq(pg)
        await pg.locator(".sq").nth(0).click()
        await wait_ready(pg, "query", s)
    check(not qreqs, "ui 4A: no run request before Run")
    s = await seq(pg)
    await pg.click("#qrun")
    await wait_ready(pg, "query-result", s)
    pg.remove_listener("request", on_req)
    rows = await pg.inner_text(".rbar b")
    check(len(qreqs) == 1 and "rows" in rows and await pg.locator("table.res tbody tr").count() > 10, "ui 4A: Run executes saved query")
    await pg.fill("#qtext", "SELECT ?s WHERE { ?s ?p }")
    s = await seq(pg)
    await pg.click("#qrun")
    await wait_ready(pg, "query-error", s)
    check("1:" in await pg.inner_text(".qerr"), "ui 4A: error with position")
    await pg.fill("#qtext", "PREFIX fw: <https://example.org/fw/>\nSELECT ?r ?w WHERE { ?r a fw:Register ; <https://example.org/fw/reg/width> ?w } ORDER BY ?r")
    s = await seq(pg)
    await pg.click("#qrun")
    await wait_ready(pg, "query-result", s)
    check(await pg.locator("table.res tbody tr").count() > 20 and "low" in await pg.inner_text("#cost"), "ui 4A: run, cost shown")
    await pg.screenshot(path=os.path.join(SHOTS, "4A.png"))
    await nav(pg, base, "/versions", "versions")
    check(await pg.locator(".vrow").count() >= 5 and await pg.locator(".dsub").count() >= 1, "ui 5A: versions and diff")
    check(await pg.locator(".vrow .chip.rel").count() >= 1, "ui 5A: release tag")
    s = await seq(pg)
    await pg.click(".vrow >> nth=2")
    await wait_ready(pg, "versions", s)
    check(await pg.locator(".vrow.sel").count() == 1, "ui 5A: pick version")
    await pg.screenshot(path=os.path.join(SHOTS, "5A.png"))
    await nav(pg, base, "/rules", "rules")
    check(await pg.locator(".rrow").count() >= 10 and await pg.locator(".rrow:has-text('Code links')").count() == 1, "ui 6A: rules table")
    s = await seq(pg)
    await pg.click(".rrow:has-text('Code links')")
    await wait_ready(pg, "rules", s)
    check("No review" in await pg.inner_text("#rdet") and await pg.locator("#rdet .irow").count() >= 1, "ui 6A: drawer shows rule and applied sets")
    await pg.screenshot(path=os.path.join(SHOTS, "6A.png"))
    await pg.click("#me")
    await pg.wait_for_selector(".qr-menu")
    s = await seq(pg)
    await pg.click(".qr-menu button:has-text('Second steward')")
    await wait_ready(pg, "rules", s)
    check(await pg.get_attribute("#me", "aria-label") == "Second steward", "ui: switch fixture person")
    s = await seq(pg)
    await pg.click(".rrow:has-text('Register DB, breaking')")
    await wait_ready(pg, "rules", s)
    s = await seq(pg)
    await pg.click("#redit")
    await wait_ready(pg, "rules", s)
    await pg.fill("#rquo", "3")
    await pg.select_option("#radda", "fw-coverage")
    check(await pg.locator("#ragents .tag:has-text('fw-coverage')").count() == 1, "ui 6A: add agent approver")
    s = await seq(pg)
    await pg.click("#rsubmit")
    await wait_ready(pg, "approvals", s)
    db = await pg.inner_text(".det-b")
    check("rule" in (await pg.inner_text(".det-h h2")).lower() and "3" in db, "ui 6A: rule change submitted as change set")
    check("Agent approvers" in db and "fw-coverage" in db, "ui 6A: agent approvers in rule change")
    check(not errs, "ui: no page errors " + "; ".join(errs[:3]))
    await ctx.close()


SLOW_Q = ('SELECT (COUNT(*) AS ?n) WHERE { ?a <http://www.w3.org/2000/01/rdf-schema#label> ?c . '
          '?d <http://www.w3.org/2000/01/rdf-schema#label> ?f FILTER(STR(?c) < STR(?f)) }')


class Hold:
    def __init__(self):
        self.routes = []
        self.hit = asyncio.Event()

    async def __call__(self, route):
        self.routes.append(route)
        self.hit.set()

    async def release(self):
        for r in self.routes:
            try:
                await r.continue_()
            except Exception:
                pass
        self.routes = []


async def elapsed(pg, sel):
    t = (await pg.inner_text(sel)).strip()
    return float(t.split()[0])


async def g_detail(browser, base, A):
    tb = A.as_("dev-admin")
    c8 = await j(await tb.get("/api/changesets/CS-8"))
    sh = [c for c in c8["checks"] if c["name"] == "SHACL"][0]
    v = sh["details"][0] if sh["details"] else {}
    check(sh["state"] == "failure" and v.get("focus") == "spec:RailSettleLimit" and v.get("path") == "lc:contributesToSpec"
          and v.get("constraint") == "sh:minCount 1" and v.get("shape_label") and v.get("message") and v.get("lines"), f"detail: API violation fields ({v})")
    lined = [c8["edits"][i] for i in v.get("lines", [])]
    check(lined and all(e["s"] == v["focus"] for e in lined), "detail: violation lines point at the focus node's facts")
    ctx = await browser.new_context(viewport={"width": 1440, "height": 900})
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))

    async def panes(label):
        lv = await pg.is_visible(".csl") and await pg.locator(".csrow").count() > 0
        dv = await pg.is_visible("#det .det-h")
        check(lv and dv, f"detail: {label}: list and detail both visible")

    await nav(pg, base, "/approvals", "approvals")
    s = await seq(pg)
    await pg.click('.qr-sect a[data-sect="changesets"]')
    await wait_ready(pg, "changesets", s)
    on = await pg.eval_on_selector_all(".qchip.on", "els => els.map(e => e.dataset.st)")
    check(pg.url.endswith("/changesets") and on == ["open"], f"detail: nav Change sets defaults to Open chip ({pg.url}, {on})")
    for _ in range(3):
        lo = await j(await tb.get("/api/changesets?state=open"))
        refs = await pg.eval_on_selector_all(".csrow", "els => els.map(e => e.dataset.cs)")
        if refs == [x["ref"] for x in lo["items"]]:
            break
        s = await seq(pg)
        await pg.evaluate("location.reload()")
        await wait_ready(pg, "changesets", 0)
    check(lo["total"] > 0 and refs == [x["ref"] for x in lo["items"]], f"detail: default list is the open list ({refs})")
    for k in ("all", "applied", "open"):
        s = await seq(pg)
        await pg.click(f'.qchip[data-st="{k}"]')
        await wait_ready(pg, "changesets", s)
        on = await pg.eval_on_selector_all(".qchip.on", "els => els.map(e => e.dataset.st)")
        check(f"state={k}" in pg.url and on == [k], f"detail: {k} chip selectable, URL state={k} ({pg.url}, {on})")
    for base_path, kind, q in (("/approvals", "approvals", "?state=all"), ("/changesets", "changesets", "?state=all")):
        await nav(pg, base, base_path + q, kind)
        await panes(f"{base_path} load")
        rows = pg.locator(".csrow")
        cnt = await rows.count()
        refs = []
        for i in (1, 2):
            if i >= cnt:
                break
            ref = await rows.nth(i).get_attribute("data-cs")
            refs.append(ref)
            s = await seq(pg)
            await rows.nth(i).click()
            await wait_ready(pg, kind, s)
            await panes(f"{base_path} click {ref}")
            check(f"{base_path}/{ref}" in pg.url and await pg.locator(f'.csrow.sel[data-cs="{ref}"]').count() == 1
                  and ref in await pg.inner_text("#det .det-h"), f"detail: {base_path} click {ref}: URL, highlight, detail match")
        if len(refs) == 2:
            s = await seq(pg)
            await pg.go_back()
            await wait_ready(pg, kind, s)
            await panes(f"{base_path} back")
            check(pg.url.split("?")[0].endswith(refs[0]) and await pg.locator(f'.csrow.sel[data-cs="{refs[0]}"]').count() == 1, f"detail: {base_path} back selects {refs[0]}")
            s = await seq(pg)
            await pg.go_forward()
            await wait_ready(pg, kind, s)
            check(await pg.locator(f'.csrow.sel[data-cs="{refs[1]}"]').count() == 1 and refs[1] in await pg.inner_text("#det .det-h"), f"detail: {base_path} forward selects {refs[1]}")
            await pg.reload()
            await wait_ready(pg, kind, 0)
            await panes(f"{base_path} reload")
            check(refs[1] in await pg.inner_text("#det .det-h"), f"detail: {base_path} reload keeps {refs[1]}")
    await nav(pg, base, "/changesets/CS-8", "changesets")
    await panes("deep link /changesets/CS-8")
    check(await pg.locator('.csrow.sel[data-cs="CS-8"]').count() == 1 and "CS-8" in await pg.inner_text("#det .det-h"), "detail: deep link selects CS-8")
    check(await pg.locator("#det details.viol[open] .vrow").count() == len(sh["details"]), "detail: 3A pane lists violations, open")
    vt = await pg.inner_text("#det details.viol")
    check(all(x in vt for x in ("spec:RailSettleLimit", "lc:contributesToSpec", "sh:minCount 1", v.get("message", "?"))), "detail: 3A violation shows focus, path, constraint, message")
    check(await pg.locator("#det .diff .d.bad").count() == len(set(v["lines"])), "detail: offending fact lines highlighted")
    await pg.click("#det [data-line]")
    check(await pg.locator("#det .diff .d.flash").count() == 1, "detail: violation links to its line")
    await pg.screenshot(path=os.path.join(SHOTS, "detail-cs8.png"))
    check(v.get("focus_new") is True and await pg.locator('#det details.viol a[data-nav]').count() == 0, "detail: new-term focus marked new, no dead term link")
    await pg.click('#det details.viol .vv a[data-line]')
    check(await pg.locator("#det .diff .d.flash").count() == 1, "detail: new-term focus links to its fact line")
    await nav(pg, base, "/changesets/CS-8/page", "changeset")
    check(await pg.locator("details.viol[open] .vrow").count() >= 1 and await pg.locator(".diff .d.bad").count() >= 1, "detail: change set page lists violations")
    await nav(pg, base, "/rules", "rules")
    rr = pg.locator(".rrow")
    if await rr.count() > 1:
        s = await seq(pg)
        await rr.nth(1).click()
        await wait_ready(pg, "rules", s)
        check(await pg.is_visible(".rrow") and await pg.is_visible("#rdet .det-h"), "detail: rules row keeps list and drawer")
    await nav(pg, base, "/versions", "versions")
    s = await seq(pg)
    await pg.click(".vrow >> nth=1")
    await wait_ready(pg, "versions", s)
    check(await pg.is_visible(".vrow") and await pg.is_visible(".dhead"), "detail: versions row keeps list and diff")
    await ctx.close()
    m = await browser.new_context(viewport={"width": 390, "height": 844}, is_mobile=True, has_touch=True)
    await m.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    mp = await m.new_page()
    await nav(mp, base, "/changesets?state=all", "changesets")
    check(await mp.is_visible(".csrow") and not await mp.is_visible("#det"), "detail: narrow shows list only")
    s = await seq(mp)
    await mp.locator(".csrow").nth(1).click()
    await wait_ready(mp, "changesets", s)
    check(not await mp.is_visible(".csl") and await mp.is_visible("#det [data-back]"), "detail: narrow row opens detail with back")
    s = await seq(mp)
    await mp.click("#det [data-back]")
    await wait_ready(mp, "changesets", s)
    check(await mp.is_visible(".csrow") and not await mp.is_visible("#det"), "detail: narrow back returns to list")
    await m.close()
    check(not errs, f"detail: no page errors {errs[:2]}")


async def g_fmt(browser, base, A):
    tb = A.as_("dev-admin")
    c8 = (await tb.get("/api/changesets/CS-8")).json()
    raw = c8["update"]
    check("\n" not in raw.strip() and "<http://www.w3.org/2000/01/rdf-schema#label>" in raw, "fmt: stored update text unchanged")
    ctx = await browser.new_context(viewport={"width": 1440, "height": 900})
    await ctx.grant_permissions(["clipboard-read", "clipboard-write"], origin=base)
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    await nav(pg, base, "/changesets/CS-8", "changesets")
    await pg.click("#det details.upd summary")
    pre = pg.locator("#det details.upd pre.hl")
    txt = await pre.inner_text()
    lines = txt.split("\n")
    check(all(f"PREFIX {x}: <" in txt for x in ("rdfs", "lc", "spec", "skos", "vs")), "fmt: PREFIX lines for used prefixes")
    check("INSERT DATA {" in lines and any(l.startswith("  GRAPH <https://example.org/fw/graph/team/plat> {") for l in lines), "fmt: one GRAPH block per level, indented")
    sl = [l for l in lines if l.startswith("    spec:RailSettleLimit a lc:Requirement ;")]
    col = len("    spec:RailSettleLimit ")
    cont = [l for l in lines if l.startswith(" " * col) and l.strip()[:1].isalpha()]
    check(len(sl) == 1 and len(cont) == 3 and all(l[col] != " " for l in cont), "fmt: one predicate-object per line, predicates aligned")
    check(any(l.rstrip().endswith(" ;") for l in cont) and lines[[i for i, l in enumerate(lines) if l.strip()][-3]].rstrip().endswith("."), "fmt: ; and . terminate lines")
    check(any('"Maximum time firmware waits for a rail to reach regulation before reporting a fault."' in l for l in lines), "fmt: long literal kept whole")
    check("<http://www.w3.org/2000/01/rdf-schema#label>" not in txt and "rdfs:label" in txt, "fmt: IRIs compacted")
    cnt = {k: await pre.locator(f".{k}").count() for k in ("hl-k", "hl-pn", "hl-i", "hl-s", "hl-u", "hl-px")}
    check(all(v > 0 for v in cnt.values()), f"fmt: highlight spans {cnt}")
    await pg.click("#det details.upd [data-copy]")
    clip = await pg.evaluate("navigator.clipboard.readText()")
    check(clip == txt.rstrip("\n") or clip == txt, "fmt: Copy copies formatted text")
    check(await pg.locator("#det .diff .d .hl-pn").count() > 0, "fmt: facts diff highlighted")
    await pg.screenshot(path=os.path.join(SHOTS, "fmt-cs8.png"))
    await nav(pg, base, "/changesets/CS-8/page", "changeset")
    await pg.click("details.upd summary")
    check(await pg.locator("details.upd pre.hl .hl-k").count() > 0, "fmt: change set page shows formatted update")
    await nav(pg, base, "/query", "query")
    hl = await pg.evaluate("[document.querySelector('#hl').textContent, document.querySelector('#qtext').value]")
    check(hl[0] == hl[1] + "\n" and await pg.locator("#hl .hl-k").count() > 0 and await pg.locator("#hl .hl-v").count() > 0, "fmt: query editor highlighted, text identical")
    check(not errs, f"fmt: no page errors {errs[:2]}")
    m = await browser.new_context(viewport={"width": 390, "height": 844}, is_mobile=True, has_touch=True)
    await m.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    mp = await m.new_page()
    await nav(mp, base, "/changesets/CS-8", "changesets")
    await mp.click("#det details.upd summary")
    ov = await mp.evaluate("(() => { const p = document.querySelector('#det details.upd pre.hl'); return [p.scrollWidth, p.clientWidth, document.documentElement.scrollWidth, innerWidth]; })()")
    check(ov[0] <= ov[1] + 1 and ov[2] <= ov[3] + 1, f"fmt: narrow wraps without horizontal overflow {ov}")
    await mp.locator("#det details.upd").screenshot(path=os.path.join(SHOTS, "fmt-narrow.png"))
    await m.close()
    await ctx.close()


QBACK_Q = "SELECT ?s ?l WHERE { ?s <http://www.w3.org/2000/01/rdf-schema#label> ?l } ORDER BY ?s LIMIT 25"


async def g_sclear(browser, base):
    ctx = await browser.new_context(viewport={"width": 1440, "height": 900})
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    total = lambda: pg.inner_text("#total")
    shown = lambda: pg.is_visible("#qclear")
    await nav(pg, base, "/search", "search")
    t_all = await total()
    check(not await shown(), "sclear: clear control hidden when box empty")
    await nav(pg, base, "/search?q=rail", "search")
    t_q = await total()
    check(await pg.input_value("#q") == "rail" and await shown() and t_q != t_all, f"sclear: typed search shows clear control ({t_q} of {t_all})")
    s = await seq(pg)
    await pg.click("#qclear")
    await wait_ready(pg, "search", s)
    check("q=" not in pg.url and await pg.input_value("#q") == "" and await total() == t_all and not await shown(), "sclear: clear empties box and reruns search")
    check(await pg.evaluate("document.activeElement.id") == "q", "sclear: focus stays in box after clear")
    s = await seq(pg)
    await pg.go_back()
    await wait_ready(pg, "search", s)
    check(await pg.input_value("#q") == "rail" and await total() == t_q and await shown(), "sclear: Back restores typed search")
    s = await seq(pg)
    await pg.go_forward()
    await wait_ready(pg, "search", s)
    check(await pg.input_value("#q") == "" and await total() == t_all, "sclear: Forward returns to cleared search")
    await pg.fill("#q", "standby")
    s = await seq(pg)
    await pg.press("#q", "Enter")
    await wait_ready(pg, "search", s)
    t_l = await total()
    check("q=standby" in pg.url and t_l != t_all, "sclear: Enter runs search")
    s = await seq(pg)
    await pg.press("#q", "Escape")
    await wait_ready(pg, "search", s)
    check("q=" not in pg.url and await pg.input_value("#q") == "" and await total() == t_all, "sclear: Esc empties box and reruns search")
    s = await seq(pg)
    await pg.go_back()
    await wait_ready(pg, "search", s)
    check(await pg.input_value("#q") == "standby" and await total() == t_l, "sclear: Back after Esc restores search")
    await nav(pg, base, "/search?q=rail&status=active", "search")
    s = await seq(pg)
    await pg.click("#qclear")
    await wait_ready(pg, "search", s)
    check("status=active" in pg.url and "q=" not in pg.url, "sclear: clear keeps other filters")
    await nav(pg, base, "/versions", "versions")
    url = pg.url
    await pg.fill("#q", "abc")
    check(await shown(), "sclear: clear control appears while typing")
    await pg.press("#q", "Escape")
    check(await pg.input_value("#q") == "" and pg.url == url and not await shown(), "sclear: Esc off search page clears text only")
    await pg.set_viewport_size({"width": 390, "height": 844})
    await nav(pg, base, "/search?q=rail", "search")
    bx = await pg.locator(".sbox").bounding_box()
    cb = await pg.locator("#qclear").bounding_box()
    check(cb and bx and cb["x"] + cb["width"] <= bx["x"] + bx["width"] and bx["x"] + bx["width"] <= 390, "sclear: narrow clear control inside box")
    s = await seq(pg)
    await pg.click("#qclear")
    await wait_ready(pg, "search", s)
    check("q=" not in pg.url, "sclear: narrow clear reruns search")
    check(not errs, f"sclear: no page errors {errs[:2]}")
    await ctx.close()


async def g_inst(browser, base):
    ctx = await browser.new_context(viewport={"width": 1440, "height": 900})
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    qreqs = []
    pg.on("request", lambda rq: qreqs.append(rq.post_data) if rq.url.endswith("/api/query") else None)
    rows = lambda: pg.evaluate("[...document.querySelectorAll('table.res tbody tr')].map((r) => r.innerText)")
    await nav(pg, base, "/search", "search")
    api = lambda path: pg.evaluate("(u) => fetch(u, {credentials: 'same-origin'}).then((r) => r.json())", path)
    from urllib.parse import quote
    fac = (await api("/api/search?size=1"))["facets"]["type"]
    cls = max(fac, key=lambda o: o["n"])["value"]
    t = await api("/api/terms?iri=" + quote(cls, safe=""))
    cnt = await pg.evaluate("(q) => fetch('/api/session', {credentials: 'same-origin'}).then((r) => r.json()).then((s) => fetch('/api/query', {method: 'POST', credentials: 'same-origin', headers: {'Content-Type': 'application/json', 'X-CSRF-Token': s.csrf || ''}, body: JSON.stringify({query: q})})).then((r) => r.json())",
                            "SELECT (COUNT(*) AS ?n) WHERE { GRAPH ?g { ?i a <%s> } }" % cls)
    cn = int(cnt["rows"][0][0]["value"])
    qreqs.clear()
    check(t.get("has_instances") is True and "instances" not in t and cn > 100, f"inst: term API flags instances of {cls} without a count ({cn} in SPARQL)")
    label = t["label"]
    want = "SELECT ?instance ?g WHERE {\n  GRAPH ?g { ?instance a <%s> }\n}\nLIMIT 100" % cls
    await nav(pg, base, f"/search?q={quote(label)}", "search")
    row = pg.locator(f'.row[data-iri="{cls}"]')
    check(await row.count() == 1, f"inst: class {label} found by search")
    link = row.locator("a.inst")
    check(await link.count() == 1 and (await link.inner_text()).strip() == "Instances", "inst: class row shows Instances link, no count")
    check(await pg.locator(".row:not(:has(a.inst))").count() > 0, "inst: rows without instances have no Instances link")
    s = await seq(pg)
    await link.click()
    await wait_ready(pg, "query-result", s)
    check("/query" in pg.url and await pg.input_value("#qtext") == want, "inst: Instances opens Query with prefilled instance query")
    check(len(qreqs) == 1 and await pg.input_value("#qname") == "Instances of " + label, "inst: instance query runs right away")
    first = await rows()
    bar = await pg.inner_text(".rbar b")
    check(len(first) == 100 and bar.replace(",", "").startswith("100"), f"inst: instance query shows 100 rows ({bar})")
    s = await seq(pg)
    await pg.go_back()
    await wait_ready(pg, "search", s)
    check(await pg.input_value("#q") == label and await pg.locator(f'.row[data-iri="{cls}"] a.inst').count() == 1, "inst: Back returns to class search")
    s = await seq(pg)
    await pg.go_forward()
    await wait_ready(pg, "query", s)
    check(await rows() == first and len(qreqs) == 1, "inst: Forward restores instance results without re-running")
    await nav(pg, base, "/term?iri=" + quote(cls, safe=""), "term")
    tl = pg.locator("#instq")
    check(await tl.count() == 1 and (await tl.inner_text()).strip() == "Instances", "inst: class page has Instances link, no count")
    s = await seq(pg)
    await tl.click()
    await wait_ready(pg, "query-result", s)
    check(await pg.input_value("#qtext") == want and await rows() == first and len(qreqs) == 2, "inst: class page Instances runs instance query")
    s = await seq(pg)
    await pg.locator("table.res tbody tr a[data-nav]").first.click()
    await wait_ready(pg, "term", s)
    check("/term" in pg.url and await pg.locator("#instq").count() == 0, "inst: result link opens instance term without Instances link")
    s = await seq(pg)
    await pg.go_back()
    await wait_ready(pg, "query", s)
    check(await rows() == first and await pg.input_value("#qtext") == want and len(qreqs) == 2, "inst: Back restores instance query and results")
    s = await seq(pg)
    await pg.go_back()
    await wait_ready(pg, "term", s)
    check(await pg.locator("#instq").count() == 1 and pg.url.endswith(quote(cls, safe="")), "inst: Back returns to class page")
    s = await seq(pg)
    await pg.go_forward()
    await wait_ready(pg, "query", s)
    check(await rows() == first and len(qreqs) == 2, "inst: Forward to query keeps results")
    s = await seq(pg)
    await pg.locator(".sq").first.click()
    await wait_ready(pg, "query", s)
    check("run=" not in pg.url and "name=" not in pg.url and len(qreqs) == 2 and await pg.locator("#qres *").count() == 0, "inst: saved query from instance query loads only")
    await nav(pg, base, f"/search?q={quote(label)}&sel={quote(cls, safe='')}", "search")
    pv = pg.locator("#pvinst")
    check(await pv.count() == 1 and (await pv.inner_text()).strip() == "Instances", "inst: preview shows Instances link")
    await pg.set_viewport_size({"width": 390, "height": 844})
    await nav(pg, base, f"/search?q={quote(label)}", "search")
    nl = pg.locator(f'.row[data-iri="{cls}"] a.inst')
    nb = await nl.bounding_box()
    check(nb and nb["x"] + nb["width"] <= 390, "inst: narrow Instances link fits")
    s = await seq(pg)
    await nl.click()
    await wait_ready(pg, "query-result", s)
    check(await rows() == first, "inst: narrow Instances link runs instance query")
    check(not errs, f"inst: no page errors {errs[:2]}")
    await ctx.close()


SELECT_JS = """() => [...document.querySelectorAll('select')].filter((e) => e.offsetParent).map((e) => {
  const cs = getComputedStyle(e);
  return {id: e.id || e.dataset.flt || e.dataset.p || e.className, app: cs.appearance, img: cs.backgroundImage.includes('svg'), x: cs.backgroundPositionX,
          y: cs.backgroundPositionY, pr: parseFloat(cs.paddingRight), boxed: parseFloat(cs.borderRightWidth) > 0, w: e.getBoundingClientRect().width};
})"""


NET_SQL = """with e as (select * from pilot.edit where version > %(lo)s and version <= %(hi)s),
f as (select distinct on (g, s, p, o) g, s, p, o, op from e order by g, s, p, o, version, seq),
l as (select distinct on (g, s, p, o) g, s, p, o, op from e order by g, s, p, o, version desc, seq desc)
select count(*) filter (where l.op = 1) as a, count(*) filter (where l.op <> 1) as r from l join f using (g, s, p, o) where l.op = f.op"""


async def g_vdiff(browser, base, A, db):
    import psycopg
    tb = A.as_("dev-admin")
    with psycopg.connect(db) as c:
        net = {k: c.execute(NET_SQL, {"lo": lo, "hi": hi}).fetchone() for k, (lo, hi) in {"v1": (0, 1), "v3": (0, 3), "v23": (2, 4)}.items()}

    async def walk(lo, hi, size):
        items, after, pages = [], None, 0
        while True:
            d = await j(await tb.get("/api/diff", params={"from": lo, "to": hi, "size": size, **({"after": after} if after else {})}))
            items += d["items"]
            pages += 1
            after = d["next"]
            if not after:
                return items, pages

    def runs(items):
        seen, prev = set(), None
        for x in items:
            if x["s_iri"] != prev:
                if x["s_iri"] in seen:
                    return False
                seen.add(x["s_iri"])
                prev = x["s_iri"]
        return True

    one, _ = await walk(0, 1, 200)
    c1 = await j(await tb.get("/api/diff/count", params={"from": 0, "to": 1}))
    check(len(one) == net["v1"][0] and net["v1"][1] == 0 and all(x["op"] == "+" for x in one) and (c1["adds"], c1["retires"], c1["capped"]) == (net["v1"][0], 0, False),
          f"vdiff: v1 against empty v0 lists every v1 fact as added ({len(one)} of {net['v1'][0]}, count {c1})")
    for (lo, hi), k in (((0, 3), "v3"), ((2, 4), "v23")):
        items, pages = await walk(lo, hi, 100)
        ca = sum(x["op"] == "+" for x in items)
        check(pages > 3 and (ca, len(items) - ca) == tuple(net[k]) and runs(items) and len({(x["op"], x["s"], x["p"], x["o"]) for x in items}) == len(items),
              f"vdiff: v{lo}->v{hi} keyset pages ({pages}) add up to the net diff, grouped by subject ({ca}/{len(items) - ca} vs {tuple(net[k])})")
    vs = await j(await tb.get("/api/versions", params={"size": 50}))
    errs = []
    for w, h in ((1440, 900), (390, 844)):
        ctx = await browser.new_context(viewport={"width": w, "height": h})
        await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
        pg = await ctx.new_page()
        pg.on("pageerror", lambda e: errs.append(str(e)))
        await nav(pg, base, "/versions?a=0&b=1", "versions")
        await pg.wait_for_function("(document.querySelector('#dcnt') || {}).textContent")
        cnt = (await pg.inner_text("#dcnt")).strip()
        nadd, ndel = await pg.locator("#vdiff .dsub .d.add").count(), await pg.locator("#vdiff .dsub .d.del").count()
        checked = await pg.evaluate("[...document.querySelectorAll('.vrow')].filter((r) => r.querySelector('input').checked).map((r) => +r.dataset.v)")
        check(nadd == net["v1"][0] and ndel == 0 and cnt == f"+{net['v1'][0]} −0" and checked == [1] and await pg.locator("#vdiff .dsub").count() >= 1
              and await pg.is_visible("#vdiff .dsub .sh a"), f"vdiff {w}: only v1 checked shows v1 against empty v0, all added ({nadd}+ {ndel}- '{cnt}' checked {checked})")
        rel = (await pg.inner_text(".vhead .t")).replace("\n", " ")
        want = f"{vs['releases']} release" + ("" if vs["releases"] == 1 else "s")
        check(re.search(rf"\b{want}\b(?!s)", rel) is not None, f"vdiff {w}: release count wording '{rel}'")
        await pg.screenshot(path=os.path.join(SHOTS, f"vdiff-{w}.png"))
        await nav(pg, base, "/versions?a=0&b=3", "versions")
        n1 = await pg.locator("#vdiff .dsub .d").count()
        check(await pg.get_attribute("#dlist", "data-pages") == "1" and 200 <= n1 < 400 and await pg.is_visible("#dnext"), f"vdiff {w}: large diff loads its first page only ({n1} facts)")
        s = await seq(pg)
        await pg.evaluate("document.querySelector('#dnext').click()")
        await wait_ready(pg, "diff-page", s)
        n2 = await pg.locator("#vdiff .dsub .d").count()
        subs = await pg.evaluate("[...document.querySelectorAll('#vdiff .dsub')].map((x) => x.dataset.s)")
        check(await pg.get_attribute("#dlist", "data-pages") == "2" and n2 > n1 and len(subs) == len(set(subs)), f"vdiff {w}: More appends the next page, subjects stay grouped ({n1}->{n2})")
        s = await seq(pg)
        await pg.evaluate("document.querySelector('#dlist').scrollTop = document.querySelector('#dlist').scrollHeight")
        await wait_ready(pg, "diff-page", s)
        check(await pg.get_attribute("#dlist", "data-pages") == "3", f"vdiff {w}: scrolling to the end loads the next page")
        wide = await pg.evaluate("document.documentElement.scrollWidth <= window.innerWidth")
        check(wide, f"vdiff {w}: no horizontal overflow")
        await pg.screenshot(path=os.path.join(SHOTS, f"vdiff-paged-{w}.png"))
        if w > 400:
            await nav(pg, base, "/versions?a=2&b=3", "versions")
            s = await seq(pg)
            await pg.click(".vrow[data-v='2'] input")
            await wait_ready(pg, "versions", s)
            q = parse_qs(urlparse(pg.url).query)
            checked = await pg.evaluate("[...document.querySelectorAll('.vrow')].filter((r) => r.querySelector('input').checked).map((r) => +r.dataset.v)")
            ft = (await pg.inner_text("#vdiff .dhead .ft")).replace(" ", "")
            check(q.get("a") == ["3"] and q.get("b") == ["3"] and checked == [3] and "v2" in ft and "v3" in ft, f"vdiff {w}: unchecking leaves one version, diffed against its previous ({pg.url} {checked} {ft})")
        await ctx.close()
    check(not errs, f"vdiff: no page errors {errs[:2]}")


async def g_rowclick(browser, base):
    errs = []

    async def opens(pg, i, label):
        row = pg.locator(f".row >> nth={i}")
        iri = await row.get_attribute("data-iri")
        s = await seq(pg)
        await row.click()
        await wait_ready(pg, "term", s)
        got = parse_qs(urlparse(pg.url).query).get("iri", [""])[0]
        check(urlparse(pg.url).path == "/term" and got == iri and await pg.is_visible(".th h1"), f"rowclick: {label} ({pg.url})")

    for w, h in ((1440, 900), (1024, 768)):
        ctx = await browser.new_context(viewport={"width": w, "height": h})
        await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
        pg = await ctx.new_page()
        pg.on("pageerror", lambda e: errs.append(str(e)))
        await nav(pg, base, "/search?q=rail", "search")
        check(await pg.locator(".row").count() >= 3, f"rowclick {w}: search rows")
        await opens(pg, 0, f"{w} one click opens the term page")
        if w == 1440:
            await nav(pg, base, "/search?q=rail", "search")
            lab1 = (await pg.inner_text(".row >> nth=1 >> .lbl")).strip()
            await pg.hover(".row >> nth=1")
            await pg.wait_for_function("(l) => (document.querySelector('#preview h2') || {}).textContent === l", arg=lab1)
            check(await pg.locator(".row.sel").count() == 1 and urlparse(pg.url).path == "/search", "rowclick: hover previews without leaving search")
            await opens(pg, 2, "one click on another row while a preview shows")
            await nav(pg, base, "/search?q=rail", "search")
            await pg.hover(".row >> nth=1")
            await pg.wait_for_function("(l) => (document.querySelector('#preview h2') || {}).textContent === l", arg=lab1)
            await opens(pg, 1, "one click on the previewed row")
            await nav(pg, base, "/search?q=rail", "search")
            await pg.focus("#results")
            await pg.keyboard.press("ArrowDown")
            await pg.wait_for_function("document.querySelectorAll('.row')[1].classList.contains('sel')")
            check(urlparse(pg.url).path == "/search", "rowclick: arrow keys move selection in place")
            s = await seq(pg)
            await pg.keyboard.press("Enter")
            await wait_ready(pg, "term", s)
            check(urlparse(pg.url).path == "/term", "rowclick: Enter opens the selected row")
        await ctx.close()
    check(not errs, f"rowclick: no page errors {errs[:2]}")


async def g_approve(A, base):
    from playwright.async_api import async_playwright
    tb, demo, ci = A.as_("dev-admin"), A.as_("dev-onto-demo"), A.as_("dev-coverage-ci")
    F = "<https://example.org/fw/moda/rail-up-gating>"
    errs = []
    async with async_playwright() as p:
        browser = await p.chromium.launch(headless=True)
        for w, h in ((1440, 900), (390, 844)):
            edits = [["+", "", F, "<http://www.w3.org/2004/02/skos/core#altLabel>", f'"pilot approve {w}"']]
            r = await demo.post("/api/changesets", json={"action": "edits", "edits": edits, "title": f"pilot approve {w}", "origin": {"app": "onto-demo", "client_ref": f"ap-{w}"}})
            c = await j(r)
            check(r.status_code == 201 and c["status"] == "proposed", f"approve {w}: proposed {r.status_code}")
            h0 = (await j(await tb.get("/api/session"))).get("head")
            ctx = await browser.new_context(viewport={"width": w, "height": h})
            await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
            pg = await ctx.new_page()
            pg.on("pageerror", lambda e: errs.append(str(e)))
            await nav(pg, base, f"/approvals/{c['ref']}", "approvals")
            btn = pg.locator(".det-f [data-a=approve]")
            check(await btn.count() == 1 and await btn.is_visible(), f"approve {w}: Approve shown before approving")
            s = await seq(pg)
            await btn.click()
            await wait_ready(pg, "approvals", s)
            await pg.wait_for_selector(".det-h .chip.approved")
            body = " ".join([await pg.inner_text(x) for x in (".det-h", ".det-b", ".det-f")]).lower()
            check(await pg.locator(".det-f [data-a=approve]").count() == 0 and (await pg.inner_text(".det-h .chip.approved")).strip() == "Approved",
                  f"approve {w}: header badge Approved, Approve gone")
            check("waiting on checks" not in body and "you approved" not in body and body.count("approved") == 1
                  and await pg.locator(".det-f [data-a=reject]").count() == 1, f"approve {w}: approval status stated once, Reject kept")
            check(await pg.locator(".ctile:has-text('waiting')").count() >= 1, f"approve {w}: pending check shown in its card")
            await pg.screenshot(path=os.path.join(SHOTS, f"approve-{w}.png"))
            r2 = await tb.post(f"/api/changesets/{c['ref']}/approve", json={})
            check(r2.status_code == 409 and "already approved" in (await j(r2)).get("error", ""), f"approve {w}: second approve is a real error {r2.status_code}")
            await ci.post(f"/api/changesets/{c['ref']}/checks", json={"name": "fw-coverage", "state": "pending", "summary": "Regenerated · +121 −107", "details_url": base + "/"})
            await nav(pg, base, f"/approvals/{c['ref']}", "approvals")
            lay = await pg.evaluate("""() => { const t = [...document.querySelectorAll('.ctile')].find((x) => x.textContent.includes('+121')); if (!t) return null;
              const seg = [...t.querySelectorAll('.ct-seg')].find((x) => x.textContent.includes('+121')); const a = t.querySelector('a');
              const lines = (e) => new Set([...e.getClientRects()].map((r) => Math.round(r.top))).size;
              const lh = parseFloat(getComputedStyle(a).lineHeight) || 16;
              return { seg: lines(seg), link: lines(a), linkh: a.getBoundingClientRect().height, lh, over: t.scrollWidth > t.clientWidth + 1 }; }""")
            check(lay is not None and lay["seg"] == 1 and lay["link"] == 1 and lay["linkh"] <= lay["lh"] * 1.5 and not lay["over"], f"approve {w}: check card keeps diff counts and Details on one line {lay}")
            await pg.screenshot(path=os.path.join(SHOTS, f"ctile-{w}.png"))
            await ci.post(f"/api/changesets/{c['ref']}/checks", json={"name": "fw-coverage", "state": "failure", "summary": "pilot gap"})
            await nav(pg, base, f"/approvals/{c['ref']}", "approvals")
            check(await pg.locator(".ctile.failure").count() >= 1 and await pg.locator(".det-f [data-a=approve]").count() == 0, f"approve {w}: failed check shown, no dead Approve")
            await ci.post(f"/api/changesets/{c['ref']}/checks", json={"name": "fw-coverage", "state": "success", "summary": "0 new gaps"})
            m = await j(await tb.get(f"/api/changesets/{c['ref']}"))
            h1 = (await j(await tb.get("/api/session"))).get("head")
            check(m["status"] == "applied" and m.get("applied_version") == h1 == h0 + 1, f"approve {w}: applies as a new version {m['status']} {h0}->{h1}")
            await nav(pg, base, f"/approvals/{c['ref']}?state=applied", "approvals")
            check("applied" in (await pg.inner_text(".det-h")).lower() and await pg.locator(".det-f [data-a=approve]").count() == 0, f"approve {w}: page shows Applied")
            await ctx.close()
        await browser.close()
    check(not errs, f"approve: no page errors {errs[:2]}")


async def g_termload(browser, base, A):
    from urllib.parse import quote
    tb = A.as_("dev-admin")
    T = "https://example.org/fw/moda/rail-up-gating"
    t = await j(await tb.get("/api/terms", params={"iri": T}))
    gone = [k for k in ("incoming", "incoming_capped", "consumers_n", "watchers", "comments_n", "history", "sources", "mappings", "open_changesets") if k in t]
    check(not gone and "total" not in t["facts"] and "capped" not in t["facts"], f"termload: term load has no counts or tab data ({gone})")
    check(t["label"] and t["types"] and "release" in t and "redirects_in" in t and isinstance(t["watching"], bool) and len(t["facts"]["items"]) <= 50,
          "termload: term load is header, release, redirects, watching and first facts")
    allf = await j(await tb.get("/api/terms/facts", params={"iri": T, "size": 500}))
    walk, cur, pages = [], None, 0
    while True:
        pr = {"iri": T, "size": 2}
        if cur:
            pr["after"] = cur
        pg_ = await j(await tb.get("/api/terms/facts", params=pr))
        walk += pg_["items"]
        pages += 1
        cur = pg_["next"]
        if not cur or pages > 100:
            break
    key = lambda f: (f["p"]["iri"], f["value"].get("nt"), f["graph"])
    check(len(allf["items"]) >= 5 and [key(f) for f in walk] == [key(f) for f in allf["items"]] and pages == (len(allf["items"]) + 1) // 2,
          f"termload: facts keyset pages of 2 walk every fact once ({len(walk)} in {pages} pages)")
    cls = max((await j(await tb.get("/api/search", params={"size": 1})))["facets"]["type"], key=lambda o: o["n"])["value"]
    l1 = await j(await tb.get("/api/terms/facts", params={"iri": cls, "dir": "in"}))
    l2 = await j(await tb.get("/api/terms/facts", params={"iri": cls, "dir": "in", "after": l1["next"]}))
    k1, k2 = {key(f) for f in l1["items"]}, {key(f) for f in l2["items"]}
    check(len(l1["items"]) == 50 and l1["next"] and len(l2["items"]) > 0 and not (k1 & k2), "termload: links page 2 continues after page 1 without overlap")
    h1 = await j(await tb.get("/api/terms/history", params={"iri": T, "size": 1}))
    h2 = await j(await tb.get("/api/terms/history", params={"iri": T, "size": 1, "before": h1["next"]})) if h1["next"] else {"items": []}
    hall = await j(await tb.get("/api/terms/history", params={"iri": T}))
    check(len(h1["items"]) == 1 and h2["items"] and h2["items"][0]["version"] < h1["items"][0]["version"] and [h["version"] for h in hall["items"]] == sorted([h["version"] for h in hall["items"]], reverse=True),
          "termload: history newest first, pages by version")
    cs = await j(await tb.get("/api/terms/changesets", params={"iri": T}))
    check(any(c["ref"] == "CS-5" for c in cs["items"]) and "next" in cs, "termload: change sets tab lists change sets touching the term")
    co = await j(await tb.get("/api/terms/consumers", params={"iri": T}))
    check(any(c["kind"] == "code-span" for c in co["items"]) and "next" in co, "termload: consumers tab lists consumers")
    pv = await j(await tb.get("/api/terms/preview", params={"iri": T}))
    check(pv["label"] == t["label"] and pv["types"] and 0 < len(pv["facts"]) <= 6 and "has_instances" in pv and "watching" in pv
          and not any(f["p"]["qname"] in ("rdf:type", "rdfs:label") for f in pv["facts"]), "termload: preview is term row, types and a few facts")
    ctx = await browser.new_context(viewport={"width": 1440, "height": 900})
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    reqs = []
    pg.on("request", lambda rq: reqs.append(rq.url.split("?")[0].replace(base, "")) if "/api/" in rq.url else None)
    await nav(pg, base, "/search", "search")
    reqs.clear()
    s = await seq(pg)
    await pg.hover(".row >> nth=1")
    await pg.wait_for_selector("#preview h2")
    check("/api/terms/preview" in reqs and "/api/terms" not in reqs, f"termload: search preview uses the light endpoint ({sorted(set(reqs))})")
    reqs.clear()
    await nav(pg, base, "/term?iri=" + quote(T, safe=""), "term")
    tail = [r for r in reqs if r.startswith("/api/terms") or r.startswith("/api/impact") or r.startswith("/api/comments")]
    check(tail == ["/api/terms", "/api/terms/count"], f"termload: term page load makes the term request, then the open tab's count ({tail})")
    tabs = await pg.evaluate("[...document.querySelectorAll('.tabs button')].map((b) => [b.dataset.tab, (b.querySelector('.n') || {}).textContent || ''])")
    fc = await j(await tb.get("/api/terms/count", params={"iri": T, "tab": "facts"}))
    check([x for x in tabs if x[1]] == [["facts", f"{fc['n']:,}"]] and fc["n"] == len(allf["items"]) and not fc["capped"],
          f"termload: only the open Facts tab shows its count ({tabs}, {fc})")
    ph = await pg.evaluate("(document.querySelector('#tmain .tph') || {}).innerText || ''")
    check("Facts" in ph and f"{fc['n']:,}" in ph, f"termload: Facts panel header shows the count ({ph!r})")
    exp = {"links": ("facts", {"dir": "in"}), "history": ("history", {}), "changesets": ("changesets", {}), "consumers": ("consumers", {}), "comments": None}
    for tab, spec in exp.items():
        c = await j(await tb.get("/api/terms/count", params={"iri": T, "tab": tab}))
        if spec:
            ep, extra = spec
            got, cur = 0, None
            for _ in range(50):
                pr = {"iri": T, **extra, **({("after" if ep in ("facts", "consumers") else "before"): cur} if cur else {})}
                pg_ = await j(await tb.get(f"/api/terms/{ep}", params=pr))
                got += len(pg_["items"])
                cur = pg_["next"]
                if not cur:
                    break
            check(c["n"] == got and not c["capped"], f"termload: {tab} count matches its rows ({c['n']} vs {got})")
        else:
            cm = await j(await tb.get("/api/comments", params={"target": T, "limit": 200}))
            check(c["n"] == len(cm), f"termload: comments count matches ({c['n']} vs {len(cm)})")
    for tab in ("sources", "mappings"):
        c = await j(await tb.get("/api/terms/count", params={"iri": T, "tab": tab}))
        rows = await j(await tb.get("/api/terms/facts", params={"iri": T, "set": tab, "size": 500}))
        check(c["n"] == len(rows["items"]), f"termload: {tab} count matches ({c['n']} vs {len(rows['items'])})")
    bad = await tb.get("/api/terms/count", params={"iri": T, "tab": "nope"})
    check(bad.status_code == 400, f"termload: unknown tab count is 400 ({bad.status_code})")
    big = await j(await tb.get("/api/terms/count", params={"iri": cls, "tab": "links"}))
    check(big["n"] > 50 and big["cap"] >= 10000, f"termload: links count of a class spans pages ({big})")
    want = {"links": "/api/terms/facts", "sources": "/api/terms/facts", "mappings": "/api/terms/facts", "history": "/api/terms/history",
            "changesets": "/api/terms/changesets", "consumers": "/api/terms/consumers", "comments": "/api/comments"}
    for tab, ep in want.items():
        reqs.clear()
        s = await seq(pg)
        await pg.click(f"[data-tab={tab}]")
        await wait_ready(pg, "term", s)
        got = [r for r in reqs if r.startswith("/api/terms") or r.startswith("/api/comments") or r.startswith("/api/impact")]
        check(sorted(got) == sorted([ep, "/api/terms/count"]), f"termload: {tab} tab queries {ep} and its count only when opened ({got})")
        lab = await pg.evaluate("[...document.querySelectorAll('.tabs button')].filter((b) => b.querySelector('.n')).map((b) => b.dataset.tab)")
        hd = await pg.evaluate("(document.querySelector('#tmain .tph .n') || {}).textContent || ''")
        lt = await pg.evaluate(f"(document.querySelector('.tabs [data-tab={tab}] .n') || {{}}).textContent || ''")
        check(tab in lab and hd and hd == lt, f"termload: {tab} tab label and panel header show its count ({lab}, {hd!r}, {lt!r})")
    s = await seq(pg)
    await pg.click("[data-tab=changesets]")
    await wait_ready(pg, "term", s)
    check(await pg.locator("table[data-list=changesets] a:has-text('CS-5')").count() == 1, "termload: change sets tab shows CS-5")
    await nav(pg, base, "/term?tab=links&iri=" + quote(cls, safe=""), "term")
    ln = await pg.evaluate("(document.querySelector('.tabs [data-tab=links] .n') || {}).textContent || ''")
    lh = await pg.evaluate("(document.querySelector('#tmain .tph') || {}).innerText || ''")
    check(ln == f"{big['n']:,}" + ("+" if big["capped"] else "") and "Links" in lh and ln in lh, f"termload: ?tab=links URL shows the links count ({ln!r}, {lh!r})")
    n1 = await pg.locator("table[data-list=links] tbody tr").count()
    reqs.clear()
    s = await seq(pg)
    await pg.click("[data-more]")
    await wait_ready(pg, "term-more", s)
    n2 = await pg.locator("table[data-list=links] tbody tr").count()
    check(n1 == 50 and n2 > 50 and reqs == ["/api/terms/facts"], f"termload: More appends the next links page ({n1} -> {n2})")
    await pg.set_viewport_size({"width": 390, "height": 844})
    await nav(pg, base, "/term?tab=history&iri=" + quote(T, safe=""), "term")
    await pg.screenshot(path=os.path.join(SHOTS, "termload-390.png"))
    check(await pg.locator("table[data-list=history] tbody tr").count() >= 2, "termload: narrow history tab")
    check(not errs, f"termload: no page errors {errs[:2]}")
    await ctx.close()

TK9 = "urn:pilot:ticket:T-9001"
JR = "urn:pilot:jira#"
T9_DESC = ("h2. Summary\nRail sequencing hangs after *resume*.\nSecond line {{rail_ctrl}}\n\nh3. Steps\n# Suspend the board\n# Resume it\n## Watch the rail\n"
           "* see [log|https://example.org/log/1]\n\n{code:c}\nwhile (!ready) {}\n{code}\n\n" + "\n".join(f"Observation {i}: rail held high for {i * 10} ms" for i in range(1, 25)))


def nt_lit(v):
    return '"' + v.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n") + '"'


TERMS_NONE = "".join(f'<urn:pilot:none:{k}> <http://www.w3.org/2000/01/rdf-schema#label> "Unprefixed {k}" .\n' for k in ("alpha", "beta", "gamma")) + "".join(f"{s} {p} {o} .\n" for s, p, o in [
    (f"<{TK9}>", "<http://www.w3.org/1999/02/22-rdf-syntax-ns#type>", "<https://example.org/lifecycle/JiraIssue>"),
    (f"<{TK9}>", "<http://www.w3.org/2000/01/rdf-schema#label>", nt_lit("T-9001 Rail sequencing hangs")),
    (f"<{TK9}>", "<https://example.org/lifecycle/description>", nt_lit(T9_DESC)),
    (f"<{TK9}>", f"<{JR}environment>", nt_lit("Board: A0\nFirmware: 1.2.3")),
    (f"<{TK9}>", f"<{JR}priority>", nt_lit("High")),
    (f"<{TK9}>", f"<{JR}hasComment>", f"<{TK9}/c1>"),
    (f"<{TK9}>", f"<{JR}hasComment>", f"<{TK9}/c2>"),
    (f"<{TK9}/c1>", "<http://www.w3.org/1999/02/22-rdf-syntax-ns#type>", f"<{JR}Comment>"),
    (f"<{TK9}/c1>", f"<{JR}body>", nt_lit("Reproduced on A0.\nLog attached.")),
    (f"<{TK9}/c1>", f"<{JR}author>", nt_lit("Ana Diaz")),
    (f"<{TK9}/c1>", f"<{JR}created>", nt_lit("2026-01-02T10:00:00Z")),
    (f"<{TK9}/c2>", "<http://www.w3.org/1999/02/22-rdf-syntax-ns#type>", f"<{JR}Comment>"),
    (f"<{TK9}/c2>", f"<{JR}body>", nt_lit("*Fixed* in build 7")),
    (f"<{TK9}/c2>", f"<{JR}author>", "<urn:pilot:person:ben>"),
    (f"<{TK9}/c2>", f"<{JR}created>", nt_lit("2026-01-03T09:30:00Z")),
    ("<urn:pilot:person:ben>", "<http://www.w3.org/2000/01/rdf-schema#label>", nt_lit("Ben Ortiz")),
    (f"<{TK9}/c3>", "<http://www.w3.org/1999/02/22-rdf-syntax-ns#type>", f"<{JR}Comment>"),
    (f"<{TK9}/c3>", f"<{JR}issue>", f"<{TK9}>"),
    (f"<{TK9}/c3>", f"<{JR}body>", nt_lit("First look: rail stays high")),
    (f"<{TK9}/c3>", f"<{JR}author>", nt_lit("Cy")),
    (f"<{TK9}/c3>", f"<{JR}created>", nt_lit("2026-01-01T08:00:00Z")),
])


def fsorted(lst):
    keys = [((o.get("label") or "").encode().lower(), (o.get("value") or "").encode()) for o in lst]
    return keys == sorted(keys)


async def rects(pg, sels):
    return await pg.evaluate("(ss) => ss.map((s) => { const e = document.querySelector(s); if (!e) return null; const r = e.getBoundingClientRect(); return [Math.round(r.left), Math.round(r.top), Math.round(r.width)]; })", sels)


async def g_terms(browser, base, A, db=None):
    c = A.as_("dev-admin")
    for q in ("", "rail", "register"):
        r = await j(await c.get("/api/search", params={"q": q} if q else {}))
        fs = r.get("facets") or {}
        for d in ("prefix", "type", "status", "owner"):
            check(fsorted(fs.get(d) or []), f"terms: {d} facet sorted by label for q={q!r} {[o.get('label') for o in (fs.get(d) or [])][:8]}")
    r = await j(await c.get("/api/search"))
    check(all(len(r["facets"][d]) >= 2 for d in ("prefix", "type", "owner")), f"terms: facets list several values {[len(r['facets'][d]) for d in r['facets']]}")
    none = next((o for o in r["facets"]["prefix"] if o["value"] == ""), None)
    check(none and none["label"] == "(none)" and none["n"] > 0, f"terms: namespace facet lists (none) {none}")
    nr = await j(await c.get("/api/search", params={"prefix": ""}))
    check(none and nr["total"] == none["n"] and all(i["prefix"] == "" for i in nr["items"]), f"terms: (none) namespace filters to terms without a prefix ({nr.get('total')} vs {none})")
    mix = next((o for o in r["facets"]["prefix"] if o["value"]), None)
    mr = await j(await c.get("/api/search", params=[("prefix", ""), ("prefix", mix["value"])]))
    check(none and mr["total"] == min(none["n"] + mix["n"], mr["cap"]), f"terms: (none) combines with a namespace ({mr.get('total')} vs {none['n'] if none else 0}+{mix['n']})")
    ctx = await browser.new_context(viewport={"width": 1440, "height": 520})
    ctx.set_default_timeout(8000)
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    await nav(pg, base, "/search", "search")
    if none:
        s = await seq(pg)
        await pg.click('.fgroup[data-fg=prefix] .fopt[data-v=""] input')
        await wait_ready(pg, "search", s)
        tot = int((await pg.inner_text("#total")).replace(",", "").rstrip("+"))
        chips = [x.strip() for x in await pg.locator(".rhead .tag").all_inner_texts()]
        check(tot == none["n"] and chips == ["(none)"], f"terms: UI (none) namespace shows {tot} terms (facet {none['n']}), chip {chips}")
        s = await seq(pg)
        await pg.click(".rhead .tag [data-rm]")
        await wait_ready(pg, "search", s)
        check(await pg.locator(".rhead .tag").count() == 0 and "prefix=" not in pg.url, "terms: (none) chip x clears the filter")
    await nav(pg, base, "/search?more=1", "search")
    ui = await pg.evaluate("() => Object.fromEntries([...document.querySelectorAll('.fgroup')].map((g) => [g.dataset.fg, [...g.querySelectorAll('.fopt .k')].map((k) => k.textContent)]))")
    keyed = lambda xs: [x.encode().lower() for x in xs]
    check(all(keyed(ui.get(d) or []) == sorted(keyed(ui.get(d) or [])) for d in ("prefix", "type", "owner")), f"terms: UI facet lists alphabetical {ui}")
    scroll = await pg.evaluate("() => { const f = document.querySelector('.facets'); f.__mark = 1; f.scrollTop = f.scrollHeight; return [f.scrollTop, f.scrollHeight - f.clientHeight]; }")
    check(scroll[0] > 40, f"terms: facet column scrolls {scroll}")
    fstate = "() => { const f = document.querySelector('.facets'); return {top: f.scrollTop, mark: f.__mark || 0, vals: [...f.querySelectorAll('.fopt')].map((l) => l.dataset.v)}; }"
    rowtop = "(v) => { const l = [...document.querySelectorAll('.fopt')].find((x) => x.dataset.v === v); return l ? Math.round(l.getBoundingClientRect().top) : null; }"
    picks = await pg.evaluate("() => { const out = []; for (const g of ['owner', 'status', 'prefix']) { const l = [...document.querySelectorAll(`.fgroup[data-fg=${g}] .fopt`)].reverse().find((x) => { const r = x.getBoundingClientRect(); return r.top > 0 && r.bottom < innerHeight; }); if (l) out.push([g, l.dataset.v]); } return out; }")
    check(len(picks) >= 2, f"terms: visible facet rows to toggle {picks}")
    seq_ = [picks[0], picks[1] if len(picks) > 1 else picks[0], picks[0]]
    for i, (g, v) in enumerate(seq_):
        b = await pg.evaluate(fstate)
        y0 = await pg.evaluate(rowtop, v)
        sel = f".fgroup[data-fg={g}] .fopt[data-v=\"{v}\"] input"
        was = await pg.is_checked(sel)
        s = await seq(pg)
        await pg.click(sel)
        await wait_ready(pg, "search", s)
        a = await pg.evaluate(fstate)
        y1 = await pg.evaluate(rowtop, v)
        check(a["top"] == b["top"] and a["mark"] == 1, f"terms: facet toggle {i} keeps column node and scrollTop {b['top']} -> {a['top']} mark={a['mark']}")
        check(y0 == y1 and y0 is not None, f"terms: toggled row {g}={v} stays put {y0} -> {y1}")
        check(a["vals"] == b["vals"], f"terms: facet rows keep order and set on toggle {i}")
        check(await pg.is_checked(sel) != was, f"terms: toggle {i} applied {pg.url}")
    hold = Hold()
    await pg.route("**/api/search?*", hold)
    g, v = picks[0]
    b = await pg.evaluate(fstate)
    r0 = await rects(pg, ["#view", ".rhead", f".fopt[data-v=\"{v}\"]"])
    s = await seq(pg)
    await pg.click(f".fgroup[data-fg={g}] .fopt[data-v=\"{v}\"] input")
    await wait_ready(pg, "nav-busy", s)
    r1 = await rects(pg, ["#view", ".rhead", f".fopt[data-v=\"{v}\"]"])
    check(r0 == r1 and await pg.is_visible("#navbusy"), f"terms: busy strip overlays, layout unchanged {r0} -> {r1}")
    await hold.release()
    await pg.unroute("**/api/search?*")
    await wait_ready(pg, "search", s)
    a = await pg.evaluate(fstate)
    check(a["top"] == b["top"] and await rects(pg, ["#view", ".rhead", f".fopt[data-v=\"{v}\"]"]) == r0, "terms: held facet toggle keeps scroll and layout")
    await nav(pg, base, "/term?iri=https://example.org/fw/moda/rail-up-gating", "term")
    await pg.evaluate("() => { const p = document.querySelector('.page'); p.scrollTop = 60; }")
    ptop = await pg.evaluate("document.querySelector('.page').scrollTop")
    tsel = [".tabs", "#tmain"]
    for tab in ("history", "links", "facts"):
        r0 = await rects(pg, tsel)
        hold = Hold()
        await pg.route("**/api/terms/**", hold)
        s = await seq(pg)
        await pg.click(f".tabs [data-tab={tab}]")
        await wait_ready(pg, "tab-busy", s)
        r1 = await rects(pg, tsel)
        busy = await pg.is_visible("#tmain > .tbusy")
        await hold.release()
        await pg.unroute("**/api/terms/**")
        await wait_ready(pg, "term", s)
        r2 = await rects(pg, tsel)
        check(busy and r0 == r1 and [x[:2] for x in r0] == [x[:2] for x in r2], f"terms: tab {tab} loading overlays, tab bar and panel stay put {r0} {r1} {r2}")
        check(await pg.evaluate("document.querySelector('.page').scrollTop") == ptop and f"tab={tab}" in pg.url and await pg.locator(f".tabs [data-tab={tab}].on").count() == 1,
              f"terms: tab {tab} keeps page scroll {ptop}")
        check(await pg.locator(f"table.facts[data-list={tab}], #tmain .empty").count() >= 1, f"terms: tab {tab} content shown")
    await pg.screenshot(path=os.path.join(SHOTS, "terms-tabs.png"))
    check(not errs, f"terms: no page errors {errs[:2]}")
    await ctx.close()
    from urllib.parse import quote
    cls = max(r["facets"]["type"], key=lambda o: o["n"])["value"]
    label = (await j(await c.get("/api/terms", params={"iri": cls})))["label"]
    for w, h in ((1440, 900), (390, 844)):
        for theme in ("dark", "light"):
            await terms_inst(browser, base, cls, label, w, h, theme)
    th = await j(await c.get("/api/terms/thread", params={"iri": TK9}))
    its = th.get("items") or []
    check([i["iri"].rsplit("/", 1)[1] for i in its] == ["c3", "c1", "c2"] and th["total"] == 3 and th["next"] is None, f"terms text: thread lists comments by created date {[i.get('iri') for i in its]} {th.get('total')}")
    check([i["author"] for i in its] == ["Cy", "Ana Diaz", "Ben Ortiz"] and its[2]["author_iri"] == "urn:pilot:person:ben" and "\n" in its[1]["body"] and its[0]["created"] == "2026-01-01T08:00:00Z",
          f"terms text: comment author, body and date {its}")
    p1 = await j(await c.get("/api/terms/thread", params={"iri": TK9, "size": 2}))
    p2 = await j(await c.get("/api/terms/thread", params={"iri": TK9, "size": 2, "after": p1.get("next") or ""}))
    check(len(p1["items"]) == 2 and p1["next"] == "2" and [i["iri"] for i in p2["items"]] == [its[2]["iri"]] and p2["next"] is None, f"terms text: thread pages {p1.get('next')} {len(p2.get('items', []))}")
    plain = await j(await c.get("/api/terms/thread", params={"iri": "https://example.org/fw/moda/rail-up-gating"}))
    check(plain["items"] == [] and plain["total"] == 0, "terms text: plain term has no thread")
    sess = await j(await c.get("/api/session"))
    check("https://example.org/lifecycle/description" in (sess["instance"].get("text_preds") or []), "terms text: text predicates come from config")
    for w, h, theme in ((1440, 900, "dark"), (390, 844, "light")):
        await terms_text(browser, base, w, h, theme)
    if db:
        await terms_scale(browser, db, int(base.rsplit(":", 1)[1]) + 950)


async def terms_text(browser, base, w, h, theme):
    from urllib.parse import quote
    tag = f"{w} {theme}"
    ctx = await browser.new_context(viewport={"width": w, "height": h})
    ctx.set_default_timeout(8000)
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    await ctx.add_init_script(f"try {{ localStorage.setItem('quadra.theme', '{theme}') }} catch (_) {{}}")
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    await nav(pg, base, "/term?iri=" + quote(TK9, safe=""), "term")
    keys = await pg.evaluate("[...document.querySelectorAll('.tsec[data-sec=text] .titem')].map((x) => x.dataset.p)")
    check(sorted(keys) == sorted(["https://example.org/lifecycle/description", JR + "environment"]), f"terms text {tag}: Text section holds description and multi-line values {keys}")
    d = '.titem[data-p="https://example.org/lifecycle/description"]'
    st = await pg.evaluate("""(d) => { const e = document.querySelector(d); const b = e.querySelector('.txb');
      return {h: e.querySelectorAll('.jh').length, li: e.querySelectorAll('ol li').length, code: (e.querySelector('pre.tcode') || {}).textContent || '', link: !!e.querySelector('a[href="https://example.org/log/1"]'),
              strong: !!e.querySelector('strong'), raw: b.textContent.includes('h2.') || b.textContent.includes('{code'), folded: e.querySelector('.tx').classList.contains('folded'), clip: b.scrollHeight > b.clientHeight + 2,
              more: !!e.querySelector('.txmore')}; }""", d)
    check(st["h"] >= 2 and st["li"] >= 3 and "while (!ready)" in st["code"] and st["link"] and st["strong"] and not st["raw"], f"terms text {tag}: Jira markup rendered {st}")
    check(st["folded"] and st["clip"] and st["more"], f"terms text {tag}: long text folds with a control {st}")
    await pg.screenshot(path=os.path.join(SHOTS, f"terms-text-{w}-{theme}.png"))
    await pg.click(d + " .txmore")
    op = await pg.evaluate("(d) => { const e = document.querySelector(d); const b = e.querySelector('.txb'); return {open: e.querySelector('.tx').classList.contains('open'), clip: b.scrollHeight > b.clientHeight + 2, btn: e.querySelector('.txmore').textContent}; }", d)
    check(op["open"] and not op["clip"] and op["btn"] == "Show less", f"terms text {tag}: expand shows the full text {op}")
    env = await pg.evaluate(f"document.querySelector('.titem[data-p=\"{JR}environment\"] .txb').innerHTML")
    check("<br>" in env and "Firmware: 1.2.3" in env, f"terms text {tag}: line breaks kept {env[:80]}")
    cms = await pg.evaluate("[...document.querySelectorAll('.tsec[data-sec=comments] .tcm')].map((x) => [x.dataset.cm.split('/').pop(), x.querySelector('.tcmh b').textContent, x.querySelector('.txb').innerHTML])")
    check([x[0] for x in cms] == ["c3", "c1", "c2"] and [x[1] for x in cms] == ["Cy", "Ana Diaz", "Ben Ortiz"] and "<br>" in cms[1][2] and "<strong>Fixed</strong>" in cms[2][2],
          f"terms text {tag}: comments listed in order with author and body {cms}")
    ps = await pg.evaluate("[...document.querySelectorAll('table[data-list=facts] tbody td.p')].map((x) => x.textContent)")
    check(not any(("description" in x or "environment" in x or "hasComment" in x) for x in ps) and any("priority" in x for x in ps), f"terms text {tag}: text and comment links stay out of Facts rows {ps}")
    ov = await pg.evaluate("[document.scrollingElement.scrollWidth, innerWidth, (() => { const p = document.querySelector('.page'); return p.scrollWidth - p.clientWidth; })()]")
    check(ov[0] <= ov[1] and ov[2] <= 1, f"terms text {tag}: no horizontal overflow {ov}")
    await pg.screenshot(path=os.path.join(SHOTS, f"terms-text-open-{w}-{theme}.png"), full_page=True)
    if w >= 1240:
        await nav(pg, base, "/search?q=" + quote("T-9001 Rail"), "search")
        await pg.hover(f'.row[data-iri="{TK9}"]')
        await pg.wait_for_selector("#preview .tx")
        pv = await pg.evaluate("[document.querySelectorAll('#preview .tx .jh').length, [...document.querySelectorAll('#preview .kv .k')].map((x) => x.textContent), (document.querySelector(`.row[data-iri=\"%s\"] .def`) || {}).textContent || '']" % TK9)
        check(pv[0] >= 1 and not any("description" in k.lower() or "environment" in k.lower() for k in pv[1]) and "h2." not in pv[2] and "{code" not in pv[2], f"terms text {tag}: preview renders the text once, row shows plain text {pv}")
    check(not errs, f"terms text {tag}: no page errors {errs[:2]}")
    await ctx.close()


INST_STYLE = """(el) => { const b = document.createElement('button'); b.className = 'btn'; document.body.append(b); const ref = getComputedStyle(b).borderTopLeftRadius; b.remove();
  el.getAnimations().forEach((a) => a.finish()); const s = getComputedStyle(el); const chip = el.closest('.row').querySelector('.chip'); const c = chip ? getComputedStyle(chip) : {};
  return {radius: s.borderTopLeftRadius, ref, h: el.getBoundingClientRect().height, border: s.borderTopStyle, bw: parseFloat(s.borderTopWidth), cursor: s.cursor, bg: s.backgroundColor, bc: s.borderTopColor,
          chipBorder: c.borderTopStyle, chipRadius: c.borderTopLeftRadius, chipBg: c.backgroundColor, tab: el.tabIndex, fv: el.matches(':focus-visible'), outline: s.outlineStyle, visible: el.getBoundingClientRect().width > 0}; }"""


async def terms_inst(browser, base, cls, label, w, h, theme):
    from urllib.parse import quote
    tag = f"{w} {theme}"
    ctx = await browser.new_context(viewport={"width": w, "height": h})
    ctx.set_default_timeout(8000)
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    await ctx.add_init_script(f"try {{ localStorage.setItem('quadra.theme', '{theme}') }} catch (_) {{}}")
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    await nav(pg, base, f"/search?q={quote(label)}", "search")
    check(await pg.evaluate("document.documentElement.dataset.theme || 'dark'") == theme, f"terms inst {tag}: theme applied")
    link = pg.locator(f'.row[data-iri="{cls}"] a.inst')
    check(await link.count() == 1, f"terms inst {tag}: class row has an Instances button")
    st = await link.evaluate(INST_STYLE)
    check(st["visible"] and st["radius"] == st["ref"] and float(st["radius"][:-2]) < st["h"] / 2 and st["h"] >= 26, f"terms inst {tag}: button radius matches .btn, not a pill {st}")
    check(st["border"] == "solid" and st["bw"] >= 1 and st["cursor"] == "pointer" and st["tab"] >= 0, f"terms inst {tag}: bordered, pointer, focusable {st}")
    check((st["chipBorder"], st["chipRadius"]) != (st["border"], st["radius"]) and st["chipBg"] != st["bg"], f"terms inst {tag}: button differs from the badges {st}")
    await pg.screenshot(path=os.path.join(SHOTS, f"terms-inst-{w}-{theme}.png"))
    await link.hover()
    hv = await link.evaluate(INST_STYLE)
    check(hv["bg"] != st["bg"] and hv["bc"] != st["bc"], f"terms inst {tag}: hover changes background and border ({st['bg']} {st['bc']} -> {hv['bg']} {hv['bc']})")
    await pg.mouse.move(0, h - 1)
    await link.focus()
    await pg.keyboard.press("Shift+Tab")
    await pg.keyboard.press("Tab")
    fv = await link.evaluate(INST_STYLE)
    check(await link.evaluate("(el) => document.activeElement === el") and fv["fv"] and fv["outline"] == "solid", f"terms inst {tag}: keyboard focus shows an outline {fv}")
    s = await seq(pg)
    await pg.keyboard.press("Enter")
    await wait_ready(pg, "query-result", s)
    check("/query" in pg.url and await pg.input_value("#qname") == "Instances of " + label, f"terms inst {tag}: Enter opens instances")
    await nav(pg, base, f"/search?q={quote(label)}", "search")
    s = await seq(pg)
    await pg.locator(f'.row[data-iri="{cls}"] a.inst').click()
    await wait_ready(pg, "query-result", s)
    check("/query" in pg.url and await pg.input_value("#qname") == "Instances of " + label, f"terms inst {tag}: click opens instances")
    check(not errs, f"terms inst {tag}: no page errors {errs[:2]}")
    await ctx.close()


async def g_selects(browser, base):
    from urllib.parse import quote
    views = [("search", "/search", "search", None), ("approvals", "/approvals", "approvals", None), ("changesets", "/changesets", "changesets", None),
             ("query", "/query", "query", None), ("versions", "/versions", "versions", None), ("rules", "/rules", "rules", None),
             ("rule-edit", "/rules?sel=R-001&edit=1", "rules", "#rgrp"), ("audit", "/audit", "audit", None),
             ("propose", "/term?iri=" + quote("https://example.org/fw/moda/rail-up-gating", safe=""), "term", "#edit")]
    seen = set()
    for w, h in ((1440, 900), (390, 844)):
        ctx = await browser.new_context(viewport={"width": w, "height": h})
        await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
        pg = await ctx.new_page()
        for name, path, ready, extra in views:
            await nav(pg, base, path, ready)
            if extra == "#edit":
                await pg.click("#edit")
                await pg.wait_for_selector("#pa")
            elif extra:
                await pg.wait_for_selector(extra)
            sels = await pg.evaluate(SELECT_JS)
            await pg.screenshot(path=os.path.join(SHOTS, f"selects-{name}-{w}.png"))
            for x in sels:
                seen.add(x["id"])
                inset = "12px" if x["boxed"] else "0px"
                want_x = ("calc(100% - 12px)", "right 12px") if x["boxed"] else ("100%", "right 0px", "right 0%")
                ok = x["app"] == "none" and x["img"] and x["x"] in want_x and x["y"] in ("50%", "center") and x["pr"] >= (30 if x["boxed"] else 14)
                check(ok, f"selects: {name} {w}px {x['id']} chevron inset {inset}, text clear of it ({x})")
        await ctx.close()
    for want in ("sort", "pa", "qat", "vns", "rgrp", "radda", "kind", "result"):
        check(want in seen, f"selects: {want} select checked")


async def g_qback(browser, base):
    ctx = await browser.new_context(viewport={"width": 1440, "height": 900})
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    qreqs = []
    pg.on("request", lambda rq: qreqs.append(rq.url) if rq.url.endswith("/api/query") else None)
    rows = lambda: pg.evaluate("[...document.querySelectorAll('table.res tbody tr')].map((r) => r.innerText)")
    await nav(pg, base, "/query", "query")
    await pg.fill("#qtext", QBACK_Q)
    await pg.fill("#qname", "Labels")
    s = await seq(pg)
    await pg.click("#qrun")
    await wait_ready(pg, "query-result", s)
    before = await rows()
    bar = await pg.inner_text(".rbar b")
    check(len(before) == 25 and len(qreqs) == 1, f"qback: query ran {len(before)} rows")
    link = pg.locator("table.res tbody tr a[data-nav]").first
    href = await link.get_attribute("href")
    s = await seq(pg)
    await link.click()
    await wait_ready(pg, "term", s)
    check("/term" in pg.url, f"qback: result link opens term {href}")
    s = await seq(pg)
    await pg.go_back()
    await wait_ready(pg, "query", s)
    after = await rows()
    check(after == before and await pg.inner_text(".rbar b") == bar, "qback: Back restores results table with same rows")
    check(await pg.input_value("#qtext") == QBACK_Q and await pg.input_value("#qname") == "Labels", "qback: Back restores query text and name")
    check(len(qreqs) == 1, "qback: Back restores without re-running")
    await pg.fill("#qtext", QBACK_Q.replace("LIMIT 25", "LIMIT 5"))
    s = await seq(pg)
    await pg.locator("table.res tbody tr a[data-nav]").nth(1).click()
    await wait_ready(pg, "term", s)
    s = await seq(pg)
    await pg.go_back()
    await wait_ready(pg, "query", s)
    check("LIMIT 5" in await pg.input_value("#qtext") and await rows() == before, "qback: edited text kept across link and Back")
    s = await seq(pg)
    await pg.go_forward()
    await wait_ready(pg, "term", s)
    s = await seq(pg)
    await pg.go_back()
    await wait_ready(pg, "query", s)
    check(await rows() == before and len(qreqs) == 1, "qback: Forward then Back keeps results")
    s = await seq(pg)
    await pg.locator(".sq").first.click()
    await wait_ready(pg, "query", s)
    name = await pg.inner_text(".sq.on .n")
    check(len(qreqs) == 1 and await pg.locator("#qres *").count() == 0 and await pg.input_value("#qname") == name, "qback: selecting a saved query loads only")
    s = await seq(pg)
    await pg.go_back()
    await wait_ready(pg, "query", s)
    check(await rows() == before and len(qreqs) == 1, "qback: Back from saved query restores results")
    s = await seq(pg)
    await pg.go_forward()
    await wait_ready(pg, "query", s)
    check(await pg.locator("#qres *").count() == 0, "qback: Forward to saved query shows it unrun")
    s = await seq(pg)
    await pg.click("#qrun")
    await wait_ready(pg, "query-result", s)
    srows = await rows()
    check(len(qreqs) == 2 and len(srows) > 0, "qback: Run executes saved query")
    s = await seq(pg)
    await pg.locator("table.res tbody tr a[data-nav]").first.click()
    await wait_ready(pg, "term", s)
    s = await seq(pg)
    await pg.go_back()
    await wait_ready(pg, "query", s)
    check(await rows() == srows and len(qreqs) == 2, "qback: saved query results restored on Back")
    await pg.reload()
    await wait_ready(pg, "query", -1)
    check(await rows() == srows, "qback: reload keeps results")
    check(not errs, f"qback: no page errors {errs[:2]}")
    await ctx.close()


async def g_offline(browser, base):
    ctx = await browser.new_context(viewport={"width": 1440, "height": 900})
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    pg = await ctx.new_page()
    await nav(pg, base, "/audit", "audit")
    s = await seq(pg)
    await pg.route("**/api/**", lambda r: r.abort("connectionrefused"))
    await pg.evaluate("history.pushState(null, '', '/audit?page=1'); dispatchEvent(new PopStateEvent('popstate'))")
    await wait_ready(pg, "unreachable", s)
    t = await pg.inner_text("#view")
    check("Server unreachable" in t and "Failed to fetch" not in t and await pg.locator("#view [data-retry]").count() == 1, "offline: route shows Server unreachable with Retry")
    await pg.screenshot(path=os.path.join(SHOTS, "offline.png"))
    await pg.unroute("**/api/**")
    s = await seq(pg)
    await pg.click("#view [data-retry]")
    await wait_ready(pg, "audit", s)
    check(await pg.locator("#view [data-unreachable]").count() == 0, "offline: Retry reloads the view")
    pg2 = await ctx.new_page()
    await pg2.route("**/api/**", lambda r: r.abort("connectionrefused"))
    await pg2.goto(base + "/audit")
    await wait_ready(pg2, "unreachable", -1)
    check("Server unreachable" in await pg2.inner_text("#app") and await pg2.locator("#app [data-retry]").count() == 1, "offline: first load shows Server unreachable with Retry")
    await pg2.unroute("**/api/**")
    await pg2.click("#app [data-retry]")
    await wait_ready(pg2, "audit", -1)
    check(await pg2.locator("#view").count() == 1, "offline: Retry boots the app")
    await ctx.close()


async def g_busy(browser, base, A, db):
    import psycopg
    tb = A.as_("dev-admin")
    t0 = time.monotonic()
    task = asyncio.ensure_future(tb.post("/api/query", json={"query": SLOW_Q, "run": "slow1"}))
    seen = False
    while time.monotonic() - t0 < 5 and not seen:
        with psycopg.connect(db, autocommit=True) as c:
            seen = bool(c.execute("select 1 from pg_stat_activity where application_name like %s and state = 'active' and query not like '%%pg_stat_activity%%'", (engine_app("slow1"),)).fetchone())
        if not seen:
            await asyncio.sleep(0.02)
    check(seen, "busy: slow query reaches Postgres")
    cr = await tb.post("/api/query/cancel", json={"run": "slow1"})
    r = await task
    dt = time.monotonic() - t0
    check(cr.status_code == 200 and cr.json().get("was_running") and r.status_code == 400 and r.json().get("cancelled") and dt < 5,
          f"busy: cancel stops the running Postgres query ({dt:.1f}s)")
    r = await tb.post("/api/query", json={"query": "SELECT ?s WHERE { ?s ?p ?o } LIMIT 1", "run": "after"})
    check(r.status_code == 200 and r.json().get("total") == 1, "busy: engine usable after cancel")
    await tb.post("/api/query/cancel", json={"run": "early"})
    r = await tb.post("/api/query", json={"query": SLOW_Q, "run": "early"})
    check(r.status_code == 400 and r.json().get("cancelled"), "busy: cancel before start refuses the run")

    ctx = await browser.new_context(viewport={"width": 1440, "height": 900}, accept_downloads=True)
    ctx.set_default_timeout(8000)
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    await pg.clock.install()
    cancels = []
    pg.on("request", lambda rq: cancels.append(rq.post_data_json) if rq.url.endswith("/api/query/cancel") else None)

    hold = Hold()
    await pg.route("**/api/query", hold)
    await pg.goto(base + "/query?text=" + urllib.parse.quote("SELECT ?s ?p ?o WHERE { GRAPH ?g { ?s ?p ?o } } LIMIT 5"))
    await wait_ready(pg, "query", 0)
    check(not hold.routes and await pg.locator("#qres *").count() == 0, "busy: query link loads without running")
    await pg.clock.pause_at((await pg.evaluate("Date.now()") + 1000) / 1000)
    s = await seq(pg)
    await pg.click("#qrun")
    await wait_ready(pg, "query-running", s)
    check(await pg.is_disabled("#qrun") and await pg.locator("#qrun .spin").count() == 1 and "Running" in await pg.inner_text("#qrun"),
          "busy: Run shows spinner and is disabled")
    check(await pg.locator("#qres .rbar .spin").count() == 1 and await pg.locator("#qres [data-cancel]").count() == 1, "busy: running bar with Cancel")
    e0 = await elapsed(pg, "#qres .rbar .el")
    await pg.clock.run_for(2000)
    e1 = await elapsed(pg, "#qres .rbar .el")
    check(e0 < 1 and 1.85 <= e1 - e0 <= 2.15, f"busy: elapsed time follows the clock ({e0}→{e1})")
    await pg.screenshot(path=os.path.join(SHOTS, "busy-query.png"))
    await pg.clock.resume()
    body = (hold.routes[0].request.post_data_json or {}) if hold.routes else {}
    s = await seq(pg)
    await pg.click("#qres [data-cancel]")
    await wait_ready(pg, "query-cancelled", s)
    check("Cancelled" in await pg.inner_text("#qres .rbar") and not await pg.is_disabled("#qrun") and await pg.locator("#qrun .spin").count() == 0,
          "busy: Cancel stops the run and re-enables Run")
    check(any(c and c.get("run") == body.get("run") for c in cancels) and body.get("run"), "busy: Cancel tells the server which run to stop")
    await hold.release()
    await pg.unroute("**/api/query")
    s = await seq(pg)
    await pg.click("#qrun")
    await wait_ready(pg, "query-result", s)
    bar = await pg.inner_text("#qres .rbar")
    check("5 rows" in bar and " ms" in bar, f"busy: finish shows row count and duration ({bar.strip()[:40]})")
    await pg.fill("#qtext", "SELEC ?s WHERE { ?s ?p ?o }")
    s = await seq(pg)
    await pg.click("#qrun")
    await wait_ready(pg, "query-error", s)
    check(await pg.is_visible("#qerr .qerr") and not await pg.is_disabled("#qrun") and await pg.locator(".spin").count() == 0, "busy: error shown inline, Run ready again")

    hold = Hold()
    await pg.route("**/api/search?*", hold)
    s = await seq(pg)
    await pg.fill("#q", "rail")
    await pg.press("#q", "Enter")
    await wait_ready(pg, "nav-busy", s)
    check("Searching" in await pg.inner_text("#navbusy") and await pg.locator(".sbox.busy").count() == 1 and await pg.locator("#navbusy [data-cancel]").count() == 1,
          "busy: search shows Searching, spinner and Cancel")
    await pg.screenshot(path=os.path.join(SHOTS, "busy-search.png"))
    s = await seq(pg)
    await pg.click("#navbusy [data-cancel]")
    await wait_ready(pg, "nav-cancelled", s)
    check("Cancelled" in await pg.inner_text("#navbusy") and await pg.locator(".sbox.busy").count() == 0, "busy: search cancelled")
    await hold.release()
    await pg.unroute("**/api/search?*")
    s = await seq(pg)
    await pg.press("#q", "Enter")
    await wait_ready(pg, "search", s)
    check(not await pg.is_visible("#navbusy") and await pg.locator(".row").count() >= 1, "busy: search finishes, strip cleared")

    hold = Hold()
    await pg.route("**/api/diff?*", hold)
    await pg.goto(base + "/versions")
    await wait_ready(pg, "diff-running", 0)
    check("Comparing" in await pg.inner_text("#dbusy") and await pg.locator("#dbusy .spin").count() == 1, "busy: diff shows Comparing with spinner")
    s = await seq(pg)
    await pg.click("#dbusy [data-cancel]")
    await wait_ready(pg, "diff-cancelled", s)
    check("Cancelled" in await pg.inner_text("#dbusy"), "busy: diff cancelled")
    await hold.release()
    await pg.unroute("**/api/diff?*")
    await nav(pg, base, "/versions", "versions")
    check(await pg.locator("#vdiff .dsub").count() >= 1, "busy: diff loads after cancel")

    await pg.screenshot(path=os.path.join(SHOTS, "busy.png"))
    check(not errs, "busy: no page errors " + "; ".join(errs[:3]))
    await ctx.close()


NAV_ROUTES = [("/", "wb", "workbench", None), ("/graph", "gv", "graph", None), ("/search", "search", "terms", None), ("/query", "query", "workbench", None),
              ("/approvals", "approvals", "review", "approvals"), ("/changesets", "changesets", "review", "changesets"), ("/workspaces", "workspaces", "review", "workspaces"),
              ("/promotions", "promotions", "review", "promotions"), ("/versions", "versions", "history", "versions"), ("/audit", "audit", "history", "audit"),
              ("/deprecations", "deprecations", "history", "deprecations"), ("/rules", "rules", "admin", "rules"), ("/settings/access", "access", "admin", "access"),
              ("/settings/users", "users", "admin", "users"), ("/settings/roles", "roles", "admin", "roles")]
NAV_SHOTS = ("/", "/graph", "/changesets", "/settings/users")
NAV_JS = """() => {
  const vis = (e) => !!e && getComputedStyle(e).display !== 'none' && e.getBoundingClientRect().width > 0;
  const rail = document.querySelector('.qr-rail'), tabs = document.querySelector('.qr-tabs');
  return { rail: vis(rail), tabs: vis(tabs), on: [...document.querySelectorAll('.qr-rail .qr-it.on')].map((e) => e.dataset.rail),
    tab: [...document.querySelectorAll('.qr-tabs .qr-tab.on')].map((e) => e.dataset.rail || 'more'),
    sect: [...document.querySelectorAll('.qr-sect .qr-si.on')].map((e) => e.dataset.sect), sects: document.querySelectorAll('.qr-sect').length,
    sectVis: vis(document.querySelector('.qr-sect')), switchers: document.querySelectorAll('.gv-nav, .au-tabs, [data-burger], .side, .tabbar').length,
    railW: rail ? rail.getBoundingClientRect().width : 0, over: document.documentElement.scrollWidth - innerWidth,
    badge: (document.querySelector((vis(rail) ? '.qr-rail' : '.qr-tabs') + ' [data-rail=review] .qr-badge') || {}).textContent || '',
    theme: document.documentElement.dataset.theme };
}"""


async def g_nav(browser, base, A):
    out = os.path.join(SHOTS, "nav")
    os.makedirs(out, exist_ok=True)
    async def one(w, h, theme):
        ctx = await browser.new_context(viewport={"width": w, "height": h})
        ctx.set_default_timeout(8000)
        await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
        await ctx.add_init_script(f"if (!sessionStorage.getItem('pilot-init')) {{ sessionStorage.setItem('pilot-init', '1'); localStorage.setItem('quadra.theme', '{theme}'); }}")
        pg = await ctx.new_page()
        errs = []
        pg.on("pageerror", lambda e: errs.append(str(e)[:200]))
        tag = f"{w} {theme}"
        phone = w <= 760
        try:
            await nav(pg, base, "/", "wb")
            sess = await pg.evaluate("fetch('/api/session').then((r) => r.json())")
            admin = bool((sess.get("me") or sess.get("person") or {}).get("admin"))
            routes = [r for r in NAV_ROUTES if admin or not r[0].startswith("/settings")]
            for path, ready_n, rail, item in (routes if theme == "dark" else [r for r in routes if r[0] in NAV_SHOTS or (not admin and r[0] == "/rules")]):
                need0 = (await pg.evaluate("fetch('/api/session').then((r) => r.json())"))["counts"]["needs_me"]
                await nav(pg, base, path, ready_n)
                r = await pg.evaluate(NAV_JS)
                need = (await pg.evaluate("fetch('/api/session').then((r) => r.json())"))["counts"]["needs_me"]
                check(r["rail"] != phone and r["tabs"] == phone, f"nav {tag} {path}: {'tab bar' if phone else 'rail'} shown {r}")
                if phone:
                    check(r["tab"] == [rail if rail in ("workbench", "graph", "terms", "review") else "more"], f"nav {tag} {path}: tab {r['tab']}")
                else:
                    check(r["on"] == [rail] and r["railW"] == 76, f"nav {tag} {path}: rail marks {rail} {r['on']} {r['railW']}")
                check(r["sect"] == ([item] if item else []) and r["sects"] == (1 if item else 0) and r["sectVis"] == bool(item), f"nav {tag} {path}: section list {r['sect']} {r['sects']}")
                check(r["switchers"] == 0, f"nav {tag} {path}: no top-level switcher ({r['switchers']})")
                check(r["over"] <= 1, f"nav {tag} {path}: fits the viewport ({r['over']})")
                check(r["badge"] in {(f"{n:,}" if n else "") for n in (need0, need)}, f"nav {tag} {path}: Review badge {r['badge']!r} vs {need0}/{need}")
                if path in NAV_SHOTS:
                    await pg.screenshot(path=os.path.join(out, f"{path.strip('/').replace('/', '-') or 'workbench'}-{w}-{theme}.png"))
            if theme != "dark":
                return
            if phone:
                s = await seq(pg)
                await pg.click(".qr-tabs [data-qrmore]")
                await wait_ready(pg, "more", s)
                links = await pg.eval_on_selector_all(".qr-sheet a[data-nav] > span:first-child", "els => els.map((e) => e.textContent)")
                check(links == ["Versions", "Audit", "Deprecations", "Approval rules"] + (["Access", "Users", "Roles"] if admin else []), f"nav {tag}: More lists History and Admin {links}")
                await pg.screenshot(path=os.path.join(out, f"more-{w}-{theme}.png"))
                s = await seq(pg)
                await pg.click(".qr-sheet a[href='/versions']")
                await wait_ready(pg, "versions", s)
                r = await pg.evaluate(NAV_JS)
                check(r["tab"] == ["more"] and r["sect"] == ["versions"] and await pg.locator(".qr-sheet").count() == 0, f"nav {tag}: More opens Versions {r}")
                s = await seq(pg)
                await pg.click(".qr-tabs [data-rail=graph]")
                await wait_ready(pg, "gv", s)
                check(await pg.locator(".qr-tabs [data-rail=graph].on").count() == 1 and "/graph" in pg.url, f"nav {tag}: Graph tab opens the graph")
            else:
                for rail, href, ready_n in (("graph", "/graph", "gv"), ("review", "/approvals", "approvals"), ("history", "/versions", "versions"), ("admin", "/rules", "rules"), ("workbench", "/", "wb")):
                    s = await seq(pg)
                    await pg.click(f".qr-rail a[data-rail={rail}]")
                    await wait_ready(pg, ready_n, s)
                    check(pg.url.split("?")[0] == base + href and await pg.locator(f".qr-rail a[data-rail={rail}].on").count() == 1, f"nav {tag}: rail {rail} opens {href} ({pg.url})")
                s = await seq(pg)
                await pg.click(".qr-rail a[data-rail=admin]")
                await wait_ready(pg, "rules", s)
                sects = await pg.eval_on_selector_all(".qr-sect a[data-sect]", "els => els.map((e) => e.dataset.sect)")
                check(sects == ["rules"] + (["access", "users", "roles"] if admin else []), f"nav {tag}: Admin section lists {sects}")
                await pg.click("#qrtheme")
                check(await pg.get_attribute("html", "data-theme") == "light" and await pg.locator(".qr-rail a[data-rail=admin].on").count() == 1, f"nav {tag}: theme toggle keeps the rail")
                await pg.click("#qrtheme")
            check(not errs, f"nav {tag}: no page errors {errs[:3]}")
        finally:
            await ctx.close()
    await asyncio.gather(*[one(w, h, th) for (w, h) in ((1440, 900), (1024, 768), (390, 844)) for th in ("dark", "light")])


async def g_narrow(browser, base, A):
    ctx = await browser.new_context(viewport={"width": 390, "height": 844}, is_mobile=True, has_touch=True)
    ctx.set_default_timeout(8000)
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    await nav(pg, base, "/search?q=rail", "search")
    check(not await pg.is_visible(".qr-rail") and await pg.is_visible(".qr-tabs") and await pg.is_visible(".mfacets"), "narrow: tab bar and facet chips, no rail")
    check(not await pg.is_visible("#preview") and await pg.is_visible(".row"), "narrow: results only")
    sw = await pg.evaluate("document.documentElement.scrollWidth")
    check(sw <= 392, f"narrow: no horizontal overflow ({sw})")
    await pg.screenshot(path=os.path.join(SHOTS, "narrow-search.png"))
    await pg.click(".mfacets [data-mf=prefix]")
    await pg.wait_for_selector(".sheet")
    await pg.click(".sheet .fopt:has-text('moda:') input")
    s = await seq(pg)
    await pg.click("[data-apply]")
    await wait_ready(pg, "search", s)
    check("Namespace 1" in await pg.inner_text(".mfacets"), "narrow: facet sheet applies filter")
    s = await seq(pg)
    await pg.click(".row >> nth=0")
    await wait_ready(pg, "term", s)
    check(await pg.is_visible(".th h1"), "narrow: row opens term")
    await pg.screenshot(path=os.path.join(SHOTS, "narrow-term.png"))
    await nav(pg, base, "/approvals", "approvals")
    check(await pg.is_visible(".csrow") and not await pg.is_visible("#det"), "narrow: queue list first")
    sw = await pg.evaluate("document.documentElement.scrollWidth")
    check(sw <= 392, f"narrow: approvals fit ({sw})")
    for path, view in (("/versions", "versions"), ("/query", "query"), ("/rules", "rules")):
        await nav(pg, base, path, view)
        sw = await pg.evaluate("document.documentElement.scrollWidth")
        check(sw <= 392, f"narrow: {path} fits ({sw})")
    ctx2 = await browser.new_context(viewport={"width": 1024, "height": 768})
    await ctx2.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    p2 = await ctx2.new_page()
    await nav(p2, base, "/search?q=rail", "search")
    check(not await p2.is_visible("#preview") and await p2.is_visible(".facets"), "1024: preview drops, facets stay")
    await ctx2.close()
    check(not errs, "narrow: no page errors " + "; ".join(errs[:3]))
    await ctx.close()


async def g_mcp(base):
    from mcp import ClientSession, StdioServerParameters
    from mcp.client.stdio import stdio_client

    async def tools_for(token, **env):
        e = dict(os.environ, ONTO_URL=base, ONTO_TOKEN=token, **env)
        params = StdioServerParameters(command=mcp_cmd()[0], args=mcp_cmd()[1], env=e, cwd=ROOT)
        return params

    params = await tools_for("dev-admin")
    async with stdio_client(params) as (r, w):
        async with ClientSession(r, w) as s:
            await s.initialize()
            names = {t.name for t in (await s.list_tools()).tools}
            check("onto_sparql_update" in names and "onto_rule_change" in names, "mcp: steward gets SPARQL Update and rule changes")
            res = await s.call_tool("onto_sparql_update", {"update": 'INSERT DATA { GRAPH <https://example.org/fw/graph/feature/moda> { <https://example.org/fw/moda/rail-switch> <http://www.w3.org/2004/02/skos/core#note> "mcp" } }'})
            data = json.loads(res.content[0].text)
            check(data.get("status") == "proposed" and data.get("adds") == 1, "mcp: onto_sparql_update makes a change set")
            cs_mcp = data.get("ref")
            check(names >= {"onto_release", "onto_audit", "onto_admin_reset", "onto_approve", "onto_rule"} and len(names) >= 50, f"mcp: steward gets every op ({len(names)})")
            res = await s.call_tool("onto_changeset_status", {"changeset": "CS-8"})
            v8 = [v for c in json.loads(res.content[0].text).get("checks", []) if c["name"] == "SHACL" for v in c.get("details", [])]
            check(v8 and all(v8[0].get(k) for k in ("focus", "path", "constraint", "shape", "message", "lines")), f"mcp: change set status lists shape violations ({v8[:1]})")
            res = await s.call_tool("onto_audit", {"kind": "agent"})
            check("items" in json.loads(res.content[0].text), "mcp: onto_audit")
            for args, param in [({"from_version": 0, "to_version": 99999}, "to"), ({"from_version": -1, "to_version": 1}, "from"), ({"from_version": 0, "to_version": 1, "after": "zz"}, "after"),
                                ({"from_version": 0, "to_version": 1, "size": 0}, "size")]:
                res = await s.call_tool("onto_diff", args)
                data = json.loads(res.content[0].text)
                check(not res.is_error and data.get("error") and data.get("param") == param, f"mcp: onto_diff {args} -> error param={param} ({data})")
            res = await s.call_tool("onto_diff", {"from_version": "x", "to_version": 1})
            check(res.is_error and "from_version" in res.content[0].text, f"mcp: onto_diff non-integer version refused ({res.content[0].text[:120]})")
            res = await s.call_tool("onto_diff", {"from_version": 0, "to_version": 1, "size": 5})
            data = json.loads(res.content[0].text)
            check("items" in data and len(data["items"]) <= 5, "mcp: onto_diff pages")

    params = await tools_for("dev-moda-fw-agent", ONTO_MODEL="pilot-mcp", ONTO_PROMPT_HASH="feed01")
    async with stdio_client(params) as (r, w):
        async with ClientSession(r, w) as s:
            await s.initialize()
            names = {t.name for t in (await s.list_tools()).tools}
            check("onto_sparql" in names and "onto_propose" in names and "onto_sparql_update" not in names and "onto_rule_change" not in names,
                  "mcp: agent tools follow config, SPARQL Update off")
            check({"onto_approve", "onto_reject", "onto_revert", "onto_versions", "onto_rules", "onto_amend"} <= names
                  and not names & {"onto_release", "onto_admin_reset", "onto_migrate", "onto_audit"}, "mcp: agent role list filters ops")
            res = await s.call_tool("onto_approve", {"changeset": cs_mcp})
            data = json.loads(res.content[0].text)
            check(data.get("status") == "approved" and data.get("waiting_on_checks") and any(a["kind"] == "agent" and a["rule"] for a in data.get("approvals", [])), "mcp: agent approves under its rule")
            res = await s.call_tool("onto_approve", {"changeset": "CS-6"})
            data = json.loads(res.content[0].text)
            check("Register DB" in data.get("error", ""), "mcp: agent approve refused, rule named")
            res = await s.call_tool("onto_versions", {"size": 3})
            check(len(json.loads(res.content[0].text)["items"]) == 3, "mcp: onto_versions")
            res = await s.call_tool("onto_changesets", {"state": "needs_me"})
            check("total" in json.loads(res.content[0].text), "mcp: onto_changesets")
            res = await s.call_tool("onto_search", {"q": "rail", "size": 3})
            data = json.loads(res.content[0].text)
            check(data["total"] > 0, "mcp: onto_search")
            res = await s.call_tool("onto_sparql", {"query": "SELECT (COUNT(*) AS ?n) WHERE { GRAPH ?g { ?s a <https://example.org/lifecycle/Requirement> } }"})
            data = json.loads(res.content[0].text)
            check(data["form"] == "select" and int(data["rows"][0][0]["value"]) > 200, "mcp: onto_sparql")
            res = await s.call_tool("onto_propose", {"action": "attachSource", "params": {"term": "https://example.org/fw/moda/rail-switch", "source": "https://example.org/fw/moda/source/rail-up-clear-gating-override"}})
            data = json.loads(res.content[0].text)
            check(data.get("author_kind") == "agent" and data.get("model") == "pilot-mcp", "mcp: onto_propose records agent model")
            res = await s.call_tool("onto_rules", {"q": "code"})
            data = json.loads(res.content[0].text)
            check(any(x["name"] == "Code links" for x in data["items"]), "mcp: onto_rules")
            prompts = {p.name for p in (await s.list_prompts()).prompts}
            check("requirements-by-spec" in prompts, "mcp: saved queries as prompts")


def cl_tree(work):
    import shutil
    if os.path.isdir(work):
        shutil.rmtree(work)
    fw = os.path.join(work, "fw")
    os.makedirs(os.path.join(fw, "src"))
    os.makedirs(os.path.join(work, "code"))
    os.makedirs(os.path.join(work, "base"))
    g = lambda *a: subprocess.run(["git", "-C", fw, *a], check=True, capture_output=True)
    g("init", "-q")
    g("config", "user.email", "pilot@example.org")
    g("config", "user.name", "pilot")
    foot = [f"int f{i};" for i in range(1, 7)]
    v1 = ["int a0;", "void boot(void)", "{", "  x = 1;", "  y = 2;", "}", "void down(void)", "{", "  z = 3;", "}", "void idle(void)", "{", "  w = 4;", "}", *foot]
    v2 = ["int pre1;", "int pre2;", "int a0;", "void boot(void)", "{", "  x = 1;", "  y = 2;", "}", "void down(void)", "{", "  z = 5;", "}", *foot, "void idle(void)", "{", "  w = 4;", "}"]
    for v, m in ((v1, "one"), (v2, "two")):
        open(os.path.join(fw, "src", "a.c"), "w").write("\n".join(v) + "\n")
        g("add", "-A")
        g("commit", "-qm", m)
    open(os.path.join(work, "shipmap.src.yaml"), "w").write("aliases: {}\nrefs:\n  boot: [src/a.c:4-5]\n  down: [src/a.c:9-9]\n  idle: [src/a.c:11-14]\n  gone: [src/a.c:1-1]\nnone: {}\n")
    open(os.path.join(work, "onto.ttl"), "w").write("""@prefix pf: <urn:pilot:fw:> .
@prefix owl: <http://www.w3.org/2002/07/owl#> .
@prefix dct: <http://purl.org/dc/terms/> .
@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .
pf:boot rdfs:label "Boot" .
pf:down rdfs:label "Down" .
pf:idle rdfs:label "Idle" .
pf:added rdfs:label "Added" .
pf:new-name rdfs:label "New name" .
pf:old-name owl:deprecated true ; dct:isReplacedBy pf:new-name .
pf:retired owl:deprecated true .
""")
    base = ["void f(void)", "{", "  a = 1; /* @fact pf:boot */", "}"]
    new = ["void f(void)", "{", "  a = 1; /* @fact pf:boot */", "  b = 2; /* @fact pf:old-name */", "  c = 3;", "  d = 4; /* @fact pf:retired */", "  e = 5; /* @fact pf:nope */", "}"]
    open(os.path.join(work, "base", "gen.c"), "w").write("\n".join(base) + "\n")
    open(os.path.join(work, "code", "gen.c"), "w").write("\n".join(new) + "\n")
    return fw


async def g_codelinks(base):
    work = os.path.join(SHOTS, "codelinks")
    fw = cl_tree(work)
    env = dict(os.environ, ONTO_CONFIG=os.path.join(ROOT, FIXTURE_CONFIG))

    def cli(*a):
        r = subprocess.run(cli_cmd("code", *a, "--repo", "pilot-fw", "--work", work), cwd=ROOT, env=env, capture_output=True, text=True)
        try:
            return r.returncode, json.loads(r.stdout.strip().splitlines()[-1])
        except (ValueError, IndexError):
            return r.returncode, {"error": (r.stderr or r.stdout)[-300:]}

    rc, l0 = cli("lint", "--base", os.path.join(work, "base"))
    rules = lambda d: sorted(f["rule"] for f in d.get("failures", []))
    check(rc == 3 and rules(l0) == ["code-tag-dangling", "code-tag-deprecated", "code-tag-renamed", "code-untagged"], f"codelinks: lint before link reports untagged, dangling, deprecated and renamed tags ({rc} {rules(l0)} {l0.get('error', '')})")
    check(all(f["by"] == "code" and f.get("hint") for f in l0.get("failures", [])) and any(f["line"] == 5 and f["rule"] == "code-untagged" for f in l0.get("failures", [])), "codelinks: code failures carry by=code, the line and a hint for the generator")
    rc, k = cli("link", "--from-tree", f"git:{fw}@HEAD~1", "--to-tree", f"git:{fw}@HEAD", "--exempt", "pf:added")
    sh = k.get("shipping") or {}
    gen = open(os.path.join(work, "code", "gen.c")).read()
    check(rc == 0 and [(r["old"], r["new"]) for r in k.get("renames", [])] == [("pf:old-name", "pf:new-name")] and "@fact pf:new-name" in gen and "pf:old-name" not in gen,
          f"codelinks: link applies the old to new IRI map to tags ({k.get('error') or k.get('renames')})")
    mv = {m["key"]: (m["to"], m["how"]) for m in sh.get("moves", [])}
    check(mv.get("boot") == ("src/a.c:6-7", "git diff") and mv.get("idle") == ("src/a.c:19-22", "stored text") and [g["key"] for g in sh.get("gaps", [])] == ["down"] and sh.get("pruned") == ["gone"] and sh.get("exempted") == ["added"],
          f"codelinks: link moves shipping ranges by git diff, falls back to stored text, flags the edited range as a gap ({mv} gaps {[g['key'] for g in sh.get('gaps', [])]} pruned {sh.get('pruned')})")
    sm = open(os.path.join(work, "shipmap.yaml")).read()
    lt = open(os.path.join(work, "links.ttl")).read()
    check("src/a.c:6-7" in sm and "reanchor_gaps" in sm and "added:" in sm and "<urn:pilot:fw:new-name> <https://example.org/lifecycle/fulfilledBy>" in lt and k.get("tags") == 4,
          f"codelinks: link writes the moved map and rebuilds the gutter map from @fact tags ({k.get('summary')})")
    rc, l1 = cli("lint", "--base", os.path.join(work, "base"))
    check(rc == 3 and rules(l1) == ["code-tag-dangling", "code-tag-deprecated", "code-untagged", "ship-range-gap"], f"codelinks: lint after link drops the renamed tag and reports the shipping gap ({rules(l1)})")
    rc, l2 = cli("lint", "--base", os.path.join(work, "base"), "--tree", f"git:{fw}@HEAD~1")
    check(sum(1 for f in l2.get("failures", []) if f["rule"] == "ship-range-stale") == 2 and all(f["by"] == "map" for f in l2["failures"] if f["rule"].startswith("ship-")), f"codelinks: lint flags shipping ranges whose firmware text changed since link ({rules(l2)})")
    open(os.path.join(work, "code", "gen.c"), "w").write("void f(void)\n{\n  a = 1; /* @fact pf:boot */\n  b = 2; /* @fact pf:new-name */\n}\n")
    open(os.path.join(work, "shipmap.yaml"), "w").write(sm.split("reanchor_gaps")[0])
    rc, l3 = cli("lint", "--base", os.path.join(work, "base"))
    check(rc == 0 and l3.get("failures") == [] and l3.get("summary", "").startswith("0 failures"), f"codelinks: clean code and map lint with 0 failures ({l3.get('summary')})")
    snap = {p: open(os.path.join(work, p)).read() for p in ("shipmap.yaml", "code/gen.c")}
    cli("lint")
    check(all(open(os.path.join(work, p)).read() == v for p, v in snap.items()), "codelinks: lint leaves code and map untouched")

    from mcp import ClientSession, StdioServerParameters
    from mcp.client.stdio import stdio_client
    for tok, who in (("dev-admin", "steward"), ("dev-moda-fw-agent", "agent")):
        params = StdioServerParameters(command=mcp_cmd()[0], args=mcp_cmd()[1], env=dict(env, ONTO_URL=base, ONTO_TOKEN=tok), cwd=ROOT)
        async with stdio_client(params) as (r, w):
            async with ClientSession(r, w) as s:
                await s.initialize()
                names = {t.name for t in (await s.list_tools()).tools}
                check({"onto_code_lint", "onto_code_link"} <= names, f"codelinks: {who} MCP lists onto_code_lint and onto_code_link")
                res = json.loads((await s.call_tool("onto_code_lint", {"repo": "pilot-fw", "work": work, "base": os.path.join(work, "base")})).content[0].text)
                check(res.get("failures") == [] and "summary" in res, f"codelinks: {who} MCP onto_code_lint matches the CLI ({res.get('summary') or res.get('error')})")
    params = StdioServerParameters(command=mcp_cmd()[0], args=mcp_cmd()[1], env=dict(env, ONTO_URL=base, ONTO_TOKEN="dev-admin"), cwd=ROOT)
    async with stdio_client(params) as (r, w):
        async with ClientSession(r, w) as s:
            await s.initialize()
            res = json.loads((await s.call_tool("onto_code_link", {"repo": "pilot-fw", "work": work, "renames": {"pf:boot": "pf:idle"}})).content[0].text)
            check([(x["old"], x["new"]) for x in res.get("renames", [])] == [("pf:boot", "pf:idle")] and "spans" not in res, f"codelinks: MCP onto_code_link applies an explicit rename map ({res.get('error') or res.get('summary')})")


UP = "https://example.org/onto/upper#"
CEO = "https://example.org/onto/ce#"
FWO = "https://example.org/onto/firmware#"
TK = "https://example.org/data/ce/ticket/"
FWD = "https://example.org/data/firmware/"
REL = FWD + "release/"
RDFS_LABEL = "http://www.w3.org/2000/01/rdf-schema#label"


def free_port(p):
    while not port_free(p):
        p += 1
    return p


async def wait_http(url, proc=None, n=600, log=None):
    path = urllib.parse.urlparse(url).path
    async with httpx.AsyncClient() as c:
        for _ in range(n):
            if proc is not None and proc.poll() is not None:
                return False
            try:
                if (await c.get(url)).status_code < 500 and (not log or f"api GET {path} " in open(log).read()):
                    return True
            except httpx.HTTPError:
                pass
            await asyncio.sleep(0.025)
    return False


class Teams:
    def __init__(self, db, port):
        self.db = db
        self.procs = {}
        self.repos = os.path.join(SHOTS, "ontologies")
        self.cat_port = free_port(port)
        self.fw_port = free_port(self.cat_port + 1)
        self.ce_port = free_port(self.fw_port + 1)
        self.cat = f"http://127.0.0.1:{self.cat_port}"
        self.fw = f"http://127.0.0.1:{self.fw_port}"
        self.ce = f"http://127.0.0.1:{self.ce_port}"
        self.env = dict(os.environ, ONTO_PG_URL=db, DGS_ONTOLOGY_REPOS=self.repos, DGS_ONTOLOGY_CACHE=os.path.join(SHOTS, "ontology-cache"),
                        DGS_CATALOG_URL=self.cat, DGS_CATALOG_TOKEN="pilot-catalog", DGS_PEER_TOKEN="dev-peer",
                        DGS_FIRMWARE_URL=self.fw, DGS_CE_URL=self.ce)

    async def cli(self, *args, env=None):
        return await asyncio.to_thread(subprocess.run, cli_cmd(*args), cwd=ROOT, env=env or self.env, capture_output=True, text=True)

    def spawn(self, name, args, env=None):
        log = open(os.path.join(SHOTS, f"server-{name}.log"), "w")
        self.procs[name] = subprocess.Popen(cli_cmd(*args), cwd=ROOT, env=env or self.env, stdout=log, stderr=subprocess.STDOUT)
        return self.procs[name]

    def stop(self, name):
        p = self.procs.pop(name, None)
        if p:
            p.terminate()
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()

    async def serve(self, name, schema, cfg, port, env=None):
        p = self.spawn(name, ["--schema", schema, "--config", cfg, "serve", "--port", str(port)], env)
        ok = await wait_http(f"http://127.0.0.1:{port}/api/login/fixtures", p)
        if not ok:
            raise RuntimeError(f"{name} server did not start: {open(os.path.join(SHOTS, f'server-{name}.log')).read()[-800:]}")

    async def start(self):
        r = await self.cli("example-repos", "--out", self.repos)
        check(r.returncode == 0 and "v1.1.0" in r.stdout, f"teams: example-repos builds tagged ontology repos {r.stdout[-300:]} {r.stderr[-300:]}")
        self.spawn("catalog", ["catalog", "--port", str(self.cat_port), "--catalog-schema", "pilot_catalog", "--token", "pilot-catalog"])
        await wait_http(self.cat + "/catalog", self.procs["catalog"])
        async with httpx.AsyncClient() as c:
            for sid in ("firmware", "ce"):
                await c.request("DELETE", f"{self.cat}/catalog/{sid}", headers={"Authorization": "Bearer pilot-catalog"})
        fw_seeded = await ensure_seed(self.env, self.db, "dgs_fw")
        await self.serve("firmware", "dgs_fw", "examples/two-teams/firmware.yaml", self.fw_port)
        ce_seeded = await ensure_seed(self.env, self.db, "dgs_ce")
        await self.serve("ce", "dgs_ce", "examples/two-teams/ce.yaml", self.ce_port)
        self.A = Api(self.fw)
        self.B = Api(self.ce)
        for api, tok in ((self.A, "dev-fw-lead"), (self.B, "dev-ce-lead")):
            r = await api.as_(tok).post("/api/admin/reset", json={"mark": "seed"})
            check(r.status_code == 200, f"teams: reset {api.base} to seed ({r.status_code} {r.text[:200]})")
        await self.registered()
        return fw_seeded or ce_seeded

    async def registered(self, want=("ce", "firmware"), n=400):
        async with httpx.AsyncClient() as c:
            for _ in range(n):
                d = (await c.get(self.cat + "/catalog")).json()
                eps = {e["server"]: e["endpoint"] for e in d["servers"]}
                if all(eps.get(s, "").startswith(self.fw if s == "firmware" else self.ce) for s in want):
                    return d
                await asyncio.sleep(0.025)
        check(False, f"teams: both servers register in the catalog {d}")
        return d

    async def close(self):
        for api in (getattr(self, "A", None), getattr(self, "B", None)):
            if api:
                await api.close()
        for n in list(self.procs):
            self.stop(n)


async def propose(c, action, params, **kw):
    r = await c.post("/api/changesets", json={"action": action, "params": params, **kw})
    return r.status_code, await j(r)


async def g_ontology(T):
    ce = T.B.as_("dev-ce-lead")
    o = await j(await ce.get("/api/ontology"))
    pins = {p["name"]: (p["ref"], p["upper"]) for p in o.get("pins", [])}
    check(pins == {"ce": ("v1.0.0", False), "upper": ("v1.0.0", True)} and o["terms"]["classes"] == 6, f"ontology: CE pins ce@v1.0.0 and the upper ontology it imports {pins} {o.get('terms')}")
    g = await j(await ce.get("/api/graphs"))
    ro = {x["key"]: x["read_only"] for x in g["items"]}
    check(ro == {"logs": False, "tickets": False, "ontology/ce": True, "ontology/upper": True}, f"ontology: ontology graphs listed read-only beside data graphs {ro}")
    q = await j(await ce.post("/api/query", json={"query": f"ASK {{ GRAPH ?g {{ <{CEO}Ticket> <http://www.w3.org/2000/01/rdf-schema#subClassOf> <{UP}Ticket> }} }}"}))
    check(q.get("boolean") is True, f"ontology: pinned ontology is queryable with SPARQL {q}")
    cases = [
        ("createTerm", {"iri": TK + "Kind", "type": "http://www.w3.org/2002/07/owl#Class", "label": "Kind"}, "schema"),
        ("sparqlUpdate", {"update": f"INSERT DATA {{ GRAPH <https://example.org/data/ce/graph/tickets> {{ <{CEO}Escalated> <http://www.w3.org/2000/01/rdf-schema#subClassOf> <{CEO}Ticket> }} }}"}, "schema"),
        ("sparqlUpdate", {"update": f"INSERT DATA {{ GRAPH <https://example.org/data/ce/graph/ontology/ce> {{ <{CEO}High> <{RDFS_LABEL}> \"Urgent\" }} }}"}, "read-only"),
        ("addValue", {"term": TK + "T-1001", "property": CEO + "priority", "value": "P1"}, "not defined"),
        ("setValue", {"term": TK + "T-1002", "property": CEO + "severity", "value": CEO + "Critical"}, "not defined"),
        ("createTerm", {"iri": TK + "T-1009", "type": CEO + "Escalation", "label": "x"}, "not defined"),
    ]
    for action, params, why in cases:
        st, d = await propose(ce, action, params)
        check(st == 400 and why in (d.get("error") or ""), f"ontology: {action} {why} rejected ({st} {str(d)[:240]})")
    st, d = await propose(ce, "sparqlUpdate", {"update": f"INSERT DATA {{ GRAPH <https://example.org/data/ce/graph/tickets> {{ <{TK}T-1004> a <{CEO}Ticket> ; <{RDFS_LABEL}> \"Fan curve ignores profile\" ; <{CEO}severity> <{CEO}Low> }} }}"})
    shacl = [c for c in d.get("checks", []) if c["name"] == "SHACL"]
    check(st == 201 and shacl and shacl[0]["state"] == "failure" and any("observed in" in v.get("message", "") for v in shacl[0]["details"]),
          f"ontology: a ticket without a release fails the pinned SHACL shape ({st} {str(shacl)[:300]})")
    art = await j(await ce.post("/api/artifacts", content=f"<{TK}T-1005> a <{CEO}Ticket> ; <{RDFS_LABEL}> \"x\" ; <{CEO}severity> <{CEO}Low> .\n".encode(),
                                 headers={"content-type": "application/octet-stream"}))
    st, d = await propose(ce, "importRdf", {"artifact": art.get("artifact"), "filename": "bad.nt"})
    check(st == 400 and "observed in" in (d.get("error") or ""), f"ontology: a load that breaks a shape is refused whole ({st} {str(d)[:240]})")
    r = await ce.post("/api/admin/migrate", json={"items": [{"message": "bad", "update": f"INSERT DATA {{ GRAPH <https://example.org/data/ce/graph/tickets> {{ <{TK}T-1006> <{CEO}flavor> \"x\" }} }}"}]})
    check(r.status_code == 400 and "not defined" in r.text, f"ontology: admin bulk loads are validated too ({r.status_code} {r.text[:200]})")
    t = await j(await ce.get("/api/terms", params={"iri": CEO + "Ticket"}))
    d = await j(await ce.get("/api/terms", params={"iri": TK + "T-1001"}))
    check(t.get("read_only") is True and d.get("read_only") is False, f"ontology: ontology terms are read-only, data terms editable {t.get('read_only')} {d.get('read_only')}")
    s = await j(await ce.get("/api/session"))
    check(s["instance"]["prefixes"].get("ce") == CEO and s["instance"]["prefixes"].get("up") == UP, "ontology: ontology prefixes come from the ontology repos")
    await ce.post("/api/admin/reset", json={"mark": "seed"})


async def g_graphs(T):
    fw = T.A.as_("dev-fw-lead")
    g = await j(await fw.get("/api/graphs", params={"kind": "release"}))
    check([x["key"] for x in g["items"]] == ["release/1.2.2", "release/1.2.3", "release/1.2.4"] and all(x["triples"] > 0 for x in g["items"])
          and [x["label"] for x in g["items"]] == ["Release 1.2.2", "Release 1.2.3", "Release 1.2.4"], f"graphs: one data graph per release, labels from config {g['items']}")
    check(g["kinds"] == [{"kind": "release", "label": "Release", "multiple": True}], f"graphs: graph kinds from config {g['kinds']}")
    q = await j(await fw.post("/api/query", json={"query": f"SELECT ?g (COUNT(?f) AS ?n) WHERE {{ GRAPH ?g {{ ?f a <{FWO}Function> }} }} GROUP BY ?g ORDER BY ?g"}))
    counts = [int(r[1]["value"]) for r in q.get("rows", [])]
    check(counts == [2, 3, 4], f"graphs: the same feature map differs per release graph {counts}")
    st, d = await propose(fw, "setValue", {"term": FWD + "feature-rail-gating", "property": RDFS_LABEL, "value": "x"})
    check(st == 400 and "name the graph" in (d.get("error") or ""), f"graphs: edits to per-release data name their graph ({st} {str(d)[:200]})")
    st, d = await propose(T.A.as_("dev-fw-engineer"), "setValue", {"graph": "release/1.2.3", "term": FWD + "feature-rail-gating", "property": RDFS_LABEL, "value": "Rail gating v2"})
    check(st == 201 and d.get("graphs") == ["release/1.2.3"] and [r["group"] for r in d.get("required", [])] == ["firmware-leads"],
          f"graphs: engineer's edit touches only release/1.2.3 and needs the release steward ({st} {d.get('graphs')} {d.get('required')})")
    a = await j(await fw.post(f"/api/changesets/{d.get('ref')}/approve", json={}))
    check(a.get("status") == "applied", f"graphs: steward approval applies the edit ({a.get('status')})")
    q = await j(await fw.post("/api/query", json={"query": f"SELECT ?g ?l WHERE {{ GRAPH ?g {{ <{FWD}feature-rail-gating> <{RDFS_LABEL}> ?l }} }} ORDER BY ?g"}))
    labels = [r[1]["value"] for r in q["rows"]]
    check(labels == ["Rail gating", "Rail gating v2", "Rail gating"], f"graphs: other release graphs keep their label {labels}")
    nt = (f"<{REL}1.2.5> a <{FWO}FirmwareRelease> ; <{RDFS_LABEL}> \"Release 1.2.5\" ; <{FWO}version> \"1.2.5\" .\n"
          f"<{FWD}feature-rail-gating> a <{FWO}Feature> ; <{RDFS_LABEL}> \"Rail gating\" .\n").encode()
    bot = T.A.as_("dev-fw-release-bot")
    art = await j(await bot.post("/api/artifacts", content=nt, headers={"content-type": "application/octet-stream"}))
    sha = art.get("artifact")
    st, d = await propose(bot, "importRdf", {"artifact": sha, "graph": "release/1.2.5", "filename": "release-1.2.5.nt"})
    check(st == 201 and d.get("status") == "applied" and d.get("graphs") == ["release/1.2.5"], f"graphs: release bot loads a new release graph without review ({st} {d.get('status')} {d.get('graphs')} {str(d.get('error'))[:200]})")
    g = await j(await fw.get("/api/graphs", params={"kind": "release"}))
    check("release/1.2.5" in [x["key"] for x in g["items"]], "graphs: the new release graph is listed")
    cat = await T.registered()
    fwe = next((e for e in cat["servers"] if e["server"] == "firmware"), {})
    for _ in range(200):
        if "release/1.2.5" in [x["key"] for x in fwe.get("graphs", [])]:
            break
        await asyncio.sleep(0.025)
        cat = (await httpx.AsyncClient().get(T.cat + "/catalog")).json()
        fwe = next((e for e in cat["servers"] if e["server"] == "firmware"), {})
    check("release/1.2.5" in [x["key"] for x in fwe.get("graphs", [])], f"graphs: catalog lists the new release graph {[x['key'] for x in fwe.get('graphs', [])]}")
    bad = f"<{REL}1.2.6> a <{FWO}FirmwareRelease> ; <{RDFS_LABEL}> \"Release 1.2.6\" ; <{FWO}version> \"v1.2\" .\n".encode()
    art = await j(await bot.post("/api/artifacts", content=bad, headers={"content-type": "application/octet-stream"}))
    st, d = await propose(bot, "importRdf", {"artifact": art.get("artifact"), "graph": "release/1.2.6"})
    check(st == 400 and "pattern" in (d.get("error") or "").lower() + str(d.get("checks")), f"graphs: a release whose version breaks the shape is refused ({st} {str(d)[:240]})")
    st, d = await propose(bot, "importRdf", {"artifact": sha, "graph": "release/bad name"})
    check(st == 400, f"graphs: graph names are checked ({st})")
    await fw.post("/api/admin/reset", json={"mark": "seed"})
    g = await j(await fw.get("/api/graphs", params={"kind": "release"}))
    check([x["key"] for x in g["items"]] == ["release/1.2.2", "release/1.2.3", "release/1.2.4"], f"graphs: reset to seed drops graphs created after it {[x['key'] for x in g['items']]}")


async def g_catalog(T):
    async with httpx.AsyncClient() as c:
        d = (await c.get(T.cat + "/catalog")).json()
        r = await c.put(T.cat + "/catalog/x", json={"server": "x"})
        check(r.status_code == 401, f"catalog: registration needs the catalog token ({r.status_code})")
        rz = (await c.get(T.cat + "/catalog/resolve", params={"iri": REL + "1.2.3"})).json()
    by = {e["server"]: e for e in d["servers"]}
    check(set(by) == {"firmware", "ce"} and by["firmware"]["endpoint"] == T.fw + "/sparql" and by["ce"]["endpoint"] == T.ce + "/sparql",
          f"catalog: both servers list their SPARQL endpoints {[(k, v.get('endpoint')) for k, v in by.items()]}")
    check([g["key"] for g in by["ce"]["graphs"]] == ["logs", "tickets"] and by["firmware"]["namespaces"] == [FWD], f"catalog: graphs and namespaces per server {[g['key'] for g in by['ce']['graphs']]} {by['firmware']['namespaces']}")
    check({(p["name"], p["ref"], p["upper"]) for p in by["ce"]["ontology"]} == {("ce", "v1.0.0", False), ("upper", "v1.0.0", True)}
          and {p["commit"] for p in by["ce"]["ontology"] if p["name"] == "upper"} == {p["commit"] for p in by["firmware"]["ontology"] if p["name"] == "upper"},
          "catalog: both teams pin the same upper ontology commit")
    check(rz.get("server") == "firmware", f"catalog: resolves an IRI to the server that owns it {rz}")
    ce = T.B.as_("dev-ce-lead")
    api = await j(await ce.get("/api/catalog"))
    check(api.get("registered") is True and len(api.get("servers", [])) == 2, f"catalog: /api/catalog shows registration and peers {str(api)[:200]}")
    cases = [(REL + "1.9.9", "does not exist in Firmware"), ("https://elsewhere.example.net/release/1", "no namespace listed in the catalog")]
    for iri, why in cases:
        st, d = await propose(ce, "addValue", {"term": TK + "T-1003", "property": UP + "fixedIn", "value": iri})
        check(st == 400 and why in (d.get("error") or ""), f"catalog: link to {iri} refused ({st} {str(d)[:200]})")
    st, d = await propose(ce, "addValue", {"term": TK + "T-1003", "property": UP + "fixedIn", "value": REL + "1.2.4"})
    links = [x for x in d.get("checks", []) if x["name"] == "Links"]
    check(st == 201 and links and links[0]["state"] == "success", f"catalog: link to a release the firmware server holds passes ({st} {links})")
    st, d = await propose(ce, "addValue", {"term": TK + "T-1003", "property": CEO + "similarTo", "value": TK + "T-1001"})
    check(st == 201, f"catalog: links inside the team need no catalog ({st} {str(d)[:200]})")
    T.stop("firmware")
    st, d = await propose(ce, "addValue", {"term": TK + "T-1002", "property": UP + "about", "value": FWD + "feature-clock-ramp"})
    check(st == 400 and "did not answer" in (d.get("error") or ""), f"catalog: link checks fail closed when the owner is down ({st} {str(d)[:200]})")
    await T.serve("firmware", "dgs_fw", "examples/two-teams/firmware.yaml", T.fw_port)
    await ce.post("/api/admin/reset", json={"mark": "seed"})


FED_Q = f"""PREFIX up: <{UP}>
PREFIX fw: <{FWO}>
SELECT ?t ?rel ?fn ?file WHERE {{
  ?t up:observedIn ?rel ; up:about ?feat .
  SERVICE <%s> {{ GRAPH ?g {{ ?rel a fw:FirmwareRelease . ?fn fw:implements ?feat ; fw:sourceFile ?file }} }}
}} ORDER BY ?t ?fn"""


async def g_federate(T):
    ce = T.B.as_("dev-ce-lead")
    r = await j(await ce.post("/api/query", json={"query": FED_Q % (T.fw + "/sparql")}))
    rows = [(x[0]["iri"].rsplit("/", 1)[1], x[1]["iri"].rsplit("/", 1)[1], x[2]["iri"].rsplit("-", 1)[-1]) for x in r.get("rows", [])]
    check(rows == [("T-1001", "1.2.3", "rail_enable"), ("T-1001", "1.2.3", "rail_gate_wake"), ("T-1002", "1.2.2", "rail_enable"),
                   ("T-1003", "1.2.4", "clk_ramp_limit"), ("T-1003", "1.2.4", "clk_ramp_step")],
          f"federate: SERVICE joins each ticket to the functions of the release it was seen on {rows} {r.get('error')}")
    r = await j(await ce.post("/api/query", json={"query": FED_Q % "http://127.0.0.1:9/sparql"}))
    check("not a catalog endpoint" in (r.get("error") or ""), f"federate: SERVICE only reaches catalog endpoints {r.get('error')}")
    q = FED_Q.replace("SERVICE <%s>", "SERVICE SILENT <%s>") % "http://127.0.0.1:9/sparql"
    r = await j(await ce.post("/api/query", json={"query": q}))
    check(len(r.get("rows") or []) == 3 and all(x[2] is None for x in r["rows"]) and not r.get("error"), f"federate: SERVICE SILENT on a failing endpoint joins as one empty solution {str(r)[:200]}")
    q = f"PREFIX up: <{UP}> SELECT ?t ?n WHERE {{ ?t up:observedIn ?rel . OPTIONAL {{ SERVICE <{T.fw}/sparql> {{ ?rel <{FWO}version> ?n . FILTER(?n = \"1.2.3\") }} }} }} ORDER BY ?t"
    r = await j(await ce.post("/api/query", json={"query": q}))
    got = [(x[0]["iri"].rsplit("/", 1)[1], (x[1] or {}).get("value")) for x in r.get("rows", [])]
    check(got == [("T-1001", "1.2.3"), ("T-1002", None), ("T-1003", None)], f"federate: SERVICE inside OPTIONAL keeps unmatched tickets {got} {r.get('error')}")
    async with httpx.AsyncClient() as c:
        r = await c.post(T.ce + "/sparql", data={"query": FED_Q % (T.fw + "/sparql")}, headers={"Authorization": "Bearer dev-peer", "Accept": "application/sparql-results+json"})
        b = r.json() if r.status_code == 200 else {}
        check(len(b.get("results", {}).get("bindings", [])) == 5, f"federate: the SPARQL endpoint answers federated queries for peers ({r.status_code} {r.text[:200]})")
        r = await c.post(T.ce + "/sparql", data={"update": f"INSERT DATA {{ GRAPH <https://example.org/data/ce/graph/tickets> {{ <{TK}T-1001> <{RDFS_LABEL}> \"x\" }} }}"},
                         headers={"Authorization": "Bearer dev-peer"})
        check(r.status_code == 403, f"federate: peer token reads only ({r.status_code} {r.text[:120]})")
    q = f"SELECT ?n WHERE {{ SERVICE <{T.ce}/sparql> {{ SERVICE <{T.fw}/sparql> {{ <{REL}1.2.4> <{FWO}version> ?n }} }} }}"
    r = await j(await ce.post("/api/query", json={"query": q}))
    check([x[0]["value"] for x in r.get("rows", [])] == ["1.2.4"], f"federate: nested SERVICE runs at the remote {str(r)[:200]}")


async def g_teamui(T):
    from playwright.async_api import async_playwright
    async with async_playwright() as pw:
        browser = await pw.chromium.launch(headless=True)
        ctx = await browser.new_context(viewport={"width": 1440, "height": 900})
        await ctx.add_cookies([{"name": "onto_token", "value": "dev-ce-lead", "url": T.ce}])
        pg = await ctx.new_page()
        errs = []
        pg.on("pageerror", lambda e: errs.append(str(e)))
        await nav(pg, T.ce, "/term?iri=" + urllib.parse.quote(CEO + "Ticket"), "term")
        check(await pg.locator("#edit").count() == 0 and await pg.is_visible(".th h1"), "teamui: ontology class page offers no edit")
        await nav(pg, T.ce, "/term?iri=" + urllib.parse.quote(TK + "T-1001"), "term")
        check(await pg.locator("#edit").count() == 1, "teamui: ticket page keeps Edit as proposal")
        await pg.screenshot(path=os.path.join(SHOTS, "teamui-ticket.png"))
        await nav(pg, T.ce, "/search?q=rail", "search")
        check(await pg.locator(".row").count() >= 2, "teamui: search finds tickets")
        await ctx.close()
        await browser.close()
        check(not errs, f"teamui: no page errors {errs[:3]}")


WB_CONTRAST_JS = r"""
() => {
  const cv = document.createElement('canvas'); cv.width = cv.height = 1;
  const cx = cv.getContext('2d', { willReadFrequently: true });
  const cache = new Map();
  const rgba = (c) => {
    if (cache.has(c)) return cache.get(c);
    cx.clearRect(0, 0, 1, 1); cx.fillStyle = '#000'; cx.fillStyle = c; cx.fillRect(0, 0, 1, 1);
    const d = cx.getImageData(0, 0, 1, 1).data;
    const v = [d[0], d[1], d[2], d[3] / 255];
    cache.set(c, v);
    return v;
  };
  const over = (top, bot) => { const a = top[3] + bot[3] * (1 - top[3]); if (!a) return [0, 0, 0, 0]; return [0, 1, 2].map((i) => (top[i] * top[3] + bot[i] * bot[3] * (1 - top[3])) / a).concat([a]); };
  const lum = (c) => { const f = (v) => { v /= 255; return v <= 0.03928 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4); }; return 0.2126 * f(c[0]) + 0.7152 * f(c[1]) + 0.0722 * f(c[2]); };
  const bgOf = (el) => {
    const layers = [];
    for (let e = el; e && e.nodeType === 1; e = e.parentElement) {
      const c = rgba(getComputedStyle(e).backgroundColor);
      if (c[3] > 0) layers.push(c);
      if (c[3] >= 1) break;
    }
    let acc = rgba(getComputedStyle(document.body).backgroundColor);
    if (acc[3] < 1) acc = over(acc, [255, 255, 255, 1]);
    for (let i = layers.length - 1; i >= 0; i--) acc = over(layers[i], acc);
    return acc;
  };
  const fails = [];
  let n = 0;
  const walker = document.createTreeWalker(document.body, NodeFilter.SHOW_TEXT);
  const seen = new Set();
  while (walker.nextNode()) {
    const t = walker.currentNode;
    if (!t.nodeValue.trim()) continue;
    const el = t.parentElement;
    if (!el || seen.has(el) || el.closest('svg, [disabled], [aria-hidden="true"], option, .hidden')) continue;
    seen.add(el);
    if (!el.checkVisibility({ opacityProperty: true, visibilityProperty: true })) continue;
    const r = el.getBoundingClientRect();
    if (!r.width || !r.height || r.bottom < 0 || r.top > innerHeight || r.right < 0 || r.left > innerWidth) continue;
    const cs = getComputedStyle(el);
    if (cs.color === 'rgba(0, 0, 0, 0)' || parseFloat(cs.opacity) < 1) continue;
    const bg = bgOf(el);
    const fg = over(rgba(cs.color), bg);
    const a = lum(fg), b = lum(bg);
    const ratio = (Math.max(a, b) + 0.05) / (Math.min(a, b) + 0.05);
    const size = parseFloat(cs.fontSize), bold = +cs.fontWeight >= 700;
    const need = size >= 24 || (size >= 18.66 && bold) ? 3 : 4.5;
    n++;
    if (ratio < need - 0.005) fails.push({ text: t.nodeValue.trim().slice(0, 40), ratio: +ratio.toFixed(2), need, cls: (el.className && el.className.baseVal === undefined ? el.className : '') || el.tagName, color: cs.color });
  }
  return { n, fails };
}
"""

WB_FORM_JS = r"""
() => {
  const cv = document.createElement('canvas'); cv.width = cv.height = 1;
  const cx = cv.getContext('2d', { willReadFrequently: true });
  const rgba = (c) => { cx.clearRect(0, 0, 1, 1); cx.fillStyle = '#000'; cx.fillStyle = c; cx.fillRect(0, 0, 1, 1); const d = cx.getImageData(0, 0, 1, 1).data; return [d[0], d[1], d[2], d[3] / 255]; };
  const over = (t, b) => { const a = t[3] + b[3] * (1 - t[3]); if (!a) return [0, 0, 0, 0]; return [0, 1, 2].map((i) => (t[i] * t[3] + b[i] * b[3] * (1 - t[3])) / a).concat([a]); };
  const lum = (c) => { const f = (v) => { v /= 255; return v <= 0.03928 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4); }; return 0.2126 * f(c[0]) + 0.7152 * f(c[1]) + 0.0722 * f(c[2]); };
  const ratio = (a, b) => { const x = lum(a), y = lum(b); return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05); };
  const bgOf = (el) => { const L = []; for (let e = el; e && e.nodeType === 1; e = e.parentElement) { const c = rgba(getComputedStyle(e).backgroundColor); if (c[3] > 0) L.push(c); if (c[3] >= 1) break; } let acc = rgba(getComputedStyle(document.body).backgroundColor); if (acc[3] < 1) acc = over(acc, [255, 255, 255, 1]); for (let i = L.length - 1; i >= 0; i--) acc = over(L[i], acc); return acc; };
  const gray = (c) => c[3] > 0 && Math.max(c[0], c[1], c[2]) - Math.min(c[0], c[1], c[2]) <= 3 && c[0] < 250;
  const accent = rgba(getComputedStyle(document.documentElement).getPropertyValue('--accent').trim());
  const fails = [];
  let n = 0, focused = 0;
  const els = [...document.querySelectorAll('input:not([type=hidden]), select, textarea')].filter((e) => e.checkVisibility({ opacityProperty: true, visibilityProperty: true }) && e.getBoundingClientRect().width > 0);
  for (const el of els) {
    n++;
    const id = el.id || el.getAttribute('placeholder') || el.className || el.tagName;
    const cs = getComputedStyle(el);
    const own = rgba(cs.backgroundColor);
    if (gray(own)) fails.push({ id, what: 'gray background', c: cs.backgroundColor });
    const box = el.type === 'checkbox' || el.type === 'radio';
    if (box) { if (cs.appearance !== 'none') fails.push({ id, what: 'native ' + el.type }); continue; }
    const bg = bgOf(el);
    if (gray(bg)) fails.push({ id, what: 'gray field', c: bg.join(',') });
    const fg = rgba(cs.color);
    if (!el.disabled && fg[3] > 0 && (el.value || el.tagName === 'SELECT')) { const r = ratio(over(fg, bg), bg); if (r < 4.495) fails.push({ id, what: 'text', r: +r.toFixed(2) }); }
    if (!el.disabled && el.placeholder && !el.value) { const pc = rgba(getComputedStyle(el, '::placeholder').color); const r = ratio(over(pc, bg), bg); if (r < 4.495) fails.push({ id, what: 'placeholder', r: +r.toFixed(2) }); }
    if (!el.disabled && parseFloat(cs.borderTopWidth) > 0 && cs.borderTopStyle !== 'none' && !el.style.border) {
      el.focus({ preventScroll: true });
      const b = rgba(getComputedStyle(el).borderTopColor);
      el.blur();
      focused++;
      if ([0, 1, 2].some((i) => Math.abs(b[i] - accent[i]) > 2)) fails.push({ id, what: 'focus border', c: b.join(',') });
    }
  }
  return { n, focused, fails };
}
"""


WB_VIEWS = [("workbench", "/", "wb"), ("search", "/search?q=rail", "search"), ("term", "/term?iri=" + urllib.parse.quote("https://example.org/data/ce/ticket/T-1001"), "term"),
            ("approvals", "/approvals", "approvals"), ("changesets", "/changesets", "changesets"), ("query", "/query", "query"), ("versions", "/versions", "versions"),
            ("rules", "/rules", "rules"), ("workspaces", "/workspaces", "workspaces"), ("deprecations", "/deprecations", "deprecations"), ("audit", "/audit", "audit")]
WB_SIZES = [(1440, 900), (1024, 768), (390, 844)]


async def pseq(pg, p):
    return int(await pg.evaluate(f"+(document.querySelector('[data-p={p}]') || {{dataset: {{}}}}).dataset.seq || 0"))


async def wait_p(pg, p, after, timeout=8000):
    await pg.wait_for_function(f"([a]) => +(document.querySelector('[data-p={p}]') || {{dataset: {{}}}}).dataset.seq > a", arg=[after], timeout=timeout)


async def wb_ctx(browser, base, w, h, theme):
    ctx = await browser.new_context(viewport={"width": w, "height": h}, accept_downloads=True)
    ctx.set_default_timeout(8000)
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-ce-lead", "url": base}])
    await ctx.add_init_script(f"if (!sessionStorage.getItem('pilot-init')) {{ sessionStorage.setItem('pilot-init', '1'); localStorage.clear(); localStorage.setItem('quadra.theme', '{theme}'); }}")
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    return ctx, pg, errs


async def wb_open(pg, base, path="/"):
    s = await seq(pg)
    await pg.goto(base + path)
    await wait_ready(pg, "wb", 0 if s == 0 else -1)


async def wb_cells(pg, col=0):
    return await pg.eval_on_selector_all(f"#wbout tbody tr td:nth-child({col + 1})", "els => els.map(e => e.textContent.trim())")


async def g_wb_flow(browser, base, ce):
    ctx, pg, errs = await wb_ctx(browser, base, 1440, 900, "dark")
    try:
        await wb_open(pg, base)
        check(await pg.get_attribute("html", "data-theme") == "dark", "wb: dark theme is the default")
        stats = await pg.inner_text("#wbstats")
        g = await j(await ce.get("/api/graphs"))
        want = sum(x.get("triples", 0) for x in g.get("items", []))
        check(stats == f"{want:,} triples · {len(g['items'])} graphs", f"wb: header counts triples and graphs from /api/graphs {stats!r}")
        check((await pg.inner_text("#wbdsid")) == "ce" and (await pg.inner_text("#wbdsat")).startswith("@ v"), "wb: dataset pill shows the server and version")

        async def api_count(qs):
            r = await j(await ce.post("/api/query", json={"query": qs}))
            return int(r["rows"][0][0]["value"])
        n_cls = await api_count('SELECT (COUNT(DISTINCT ?x) AS ?n) WHERE { { ?x a <http://www.w3.org/2002/07/owl#Class> } UNION { ?x a <http://www.w3.org/2000/01/rdf-schema#Class> } UNION { ?i a ?x FILTER(!STRSTARTS(STR(?x), "http://www.w3.org/")) } }')
        n_ind = await api_count('SELECT (COUNT(DISTINCT ?x) AS ?n) WHERE { ?x a ?c FILTER(!STRSTARTS(STR(?c), "http://www.w3.org/") && isIRI(?x)) }')
        sec = await pg.eval_on_selector_all("#wbcat .wb-sec", "els => Object.fromEntries(els.map(e => [e.dataset.sec, +e.querySelector('[data-count]').textContent.replace(/,/g, '')]))")
        check(sec.get("classes") == n_cls and sec.get("individuals") == n_ind and int((await pg.inner_text("#wbcattotal")).replace(",", "")) == sum(sec.values()),
              f"wb: catalog section counts match SPARQL counts and add up to the header {sec} {n_cls} {n_ind}")
        tk = pg.locator(f"#wbcat [data-kind=classes][data-item='{CEO}Ticket'] .n")
        check(await tk.count() == 1 and (await tk.inner_text()) == "3", "wb: ce:Ticket lists its 3 instances")
        peek = await pg.locator("#wbcat [data-sec=individuals] .wb-item").count()
        check(peek == min(5, n_ind) and (n_ind <= 5 or await pg.locator("#wbcat [data-all=individuals]").count() == 1), f"wb: sections show the first rows and an All link {peek}")
        s = await pseq(pg, "catalog")
        await pg.click("#wbcat [data-all=individuals]")
        await wait_p(pg, "catalog", s)
        check(await pg.locator("#wbcat .wb-item").count() == min(n_ind, 50) and await pg.locator("#wbcat [data-back]").count() == 1, "wb: All opens the full section list")
        s = await pseq(pg, "catalog")
        await pg.click("#wbcat [data-back]")
        await wait_p(pg, "catalog", s)
        s = await pseq(pg, "catalog")
        await pg.fill("#wbcatq", "ticket")
        await wait_p(pg, "catalog", s)
        names = await pg.eval_on_selector_all("#wbcat .wb-item", "els => els.map(e => e.title.toLowerCase())")
        check(names and all("ticket" in x for x in names), f"wb: catalog search filters every section {names[:4]}")
        s = await pseq(pg, "catalog")
        await pg.fill("#wbcatq", "")
        await wait_p(pg, "catalog", s)
        s = await pseq(pg, "catalog")
        await pg.click("#wbpfx")
        await pg.click(".wb-menu.pfx [data-pv='log']")
        await wait_p(pg, "catalog", s)
        names = await pg.eval_on_selector_all("#wbcat .wb-item .nm", "els => els.map(e => e.textContent)")
        check(names and all(x.startswith("log:") for x in names), f"wb: prefix choice keeps that namespace {names[:4]}")
        s = await pseq(pg, "catalog")
        await pg.click("#wbpfx")
        await pg.click(".wb-menu.pfx [data-pv='!unused']")
        await wait_p(pg, "catalog", s)
        check(await pg.locator("#wbcat [data-sec=individuals]").count() == 0 and await pg.locator("#wbcat [data-sec=classes]").count() == 1, "wb: Unused lists declared terms only")
        s = await pseq(pg, "catalog")
        await pg.click("#wbpfx")
        await pg.click(".wb-menu.pfx [data-pv='']")
        await wait_p(pg, "catalog", s)

        s = await pseq(pg, "query")
        await pg.click(f"#wbcat [data-kind=classes][data-item='{CEO}Ticket']")
        await wait_p(pg, "query", s)
        active = await pg.inner_text("#wbtabs .wb-tab.on .nm")
        rows = await wb_cells(pg)
        check(active == "Instances of ce:Ticket" and sorted(rows) == ["t:T-1001", "t:T-1002", "t:T-1003"] and (await pg.inner_text("#wbcnt")) == "3 rows",
              f"wb: a catalog class opens and runs its instance query {active!r} {rows}")

        s = await pseq(pg, "query")
        await pg.click("#wbnew")
        await wait_p(pg, "query", s)
        tabs = await pg.locator("#wbtabs .wb-tab").count()
        await pg.fill("#wbsrc", "SELECT ?s ?p ?o WHERE { ?s ?p ?o }")
        check(await pg.locator("#wbhl .hl-k").count() >= 2 and (await pg.inner_text("#wbgut")).strip() == "1", "wb: editor highlights SPARQL with line numbers")
        s = await pseq(pg, "query")
        await pg.press("#wbsrc", "Control+Enter")
        await wait_p(pg, "query", s)
        total = int((await pg.inner_text("#wbcnt")).split()[0].replace(",", ""))
        r = await j(await ce.post("/api/query", json={"query": "SELECT (COUNT(*) AS ?n) WHERE { ?s ?p ?o }"}))
        check(total == int(r["rows"][0][0]["value"]) and await pg.locator("#wbout tbody tr").count() == 50 and tabs >= 2,
              f"wb: Ctrl+Enter runs the query; total from the server, 50 rows a page {total}")
        check((await pg.inner_text("#wbpager [data-range]")) == f"1–50 of {total:,}" and await pg.locator("#wbpager [data-pg]").count() >= 4, "wb: results pager shows the range and pages")
        s = await pseq(pg, "query")
        await pg.click("#wbpager [data-pg='2']")
        await wait_p(pg, "query", s)
        check((await pg.inner_text("#wbpager [data-range]")).startswith("51–"), "wb: page 2 shows rows 51 onward")
        s = await pseq(pg, "query")
        await pg.click("#wbout th [data-sort=s]")
        await wait_p(pg, "query", s)
        col = await pg.eval_on_selector_all("#wbout tbody tr td:first-child a", "els => els.map(e => e.title)")
        check(col == sorted(col) and (await pg.inner_text("#wbpager [data-range]")).startswith("1–"), f"wb: a column header sorts on the server from page 1 {col[:3]}")
        s = await pseq(pg, "query")
        await pg.fill("#wbfilter", "t-100")
        await wait_p(pg, "query", s)
        fr = await pg.eval_on_selector_all("#wbout tbody tr", "els => els.map(e => e.textContent.toLowerCase())")
        n_f = int((await pg.inner_text("#wbcnt")).split()[0].replace(",", ""))
        check(fr and n_f < total and all("t-100" in x for x in fr), f"wb: Filter rows filters the whole result on the server {n_f}")
        await pg.click("#wbview [data-v=json]")
        js = json.loads(await pg.inner_text("#wbout .wb-json"))
        check(js["head"]["vars"] == ["s", "p", "o"] and len(js["results"]["bindings"]) == min(n_f, 50), "wb: JSON view shows SPARQL JSON bindings")
        await pg.click("#wbview [data-v=graph]")
        await pg.wait_for_selector("#wbout .wb-graph canvas")
        gs = await pg.evaluate("document.querySelector('#wbout .wb-graph').__qg.state()")
        check(gs["shown"] >= 2 and gs["edges"] >= 1 and all(l and not l.startswith("?") for l in gs["labels"]), f"wb: Graph view draws nodes and predicate-labelled edges {gs['labels'][:4]}")
        await pg.click("#wbview [data-v=table]")
        async with pg.expect_download() as dl:
            await pg.click("#wbcsv")
        d = await dl.value
        csv = open(await d.path()).read().splitlines()
        check(csv[0].strip() == "s,p,o" and len(csv) - 1 == n_f, f"wb: CSV downloads the filtered result {csv[:2]} {len(csv)}")
        s = await pseq(pg, "query")
        await pg.fill("#wbsrc", "SELECT ?x WHERE { ?x ?y }")
        await pg.click("#wbrun")
        await wait_p(pg, "query", s)
        check(await pg.locator("#wbout .wb-err").count() == 1, "wb: a parse error shows in the results")
        await pg.dblclick("#wbtabs .wb-tab.on")
        await pg.fill("#wbtabs .wb-rename", "Scratch")
        await pg.press("#wbtabs .wb-rename", "Enter")
        check((await pg.inner_text("#wbtabs .wb-tab.on .nm")) == "Scratch", "wb: double-click renames a tab")

        await ce.post("/api/admin/embed")
        emb = await j(await ce.get("/api/embeddings"))
        check((await pg.inner_text("#wbmodel")) == f"{emb['model']} · {emb['dim']}d", "wb: vector panel names the embedding model")
        s = await pseq(pg, "vector")
        await pg.fill("#wbvq", "the power rail does not switch off when the device sleeps")
        await pg.press("#wbvq", "Enter")
        await wait_p(pg, "vector", s)
        ids = await pg.eval_on_selector_all("#wbmatches .wb-match", "els => els.map(e => e.dataset.m)")
        sc = [float(x) for x in await pg.eval_on_selector_all("#wbmatches .sc", "els => els.map(e => e.textContent)")]
        vt = int((await pg.inner_text("#wbvcount")).replace(",", ""))
        check(ids[:2] and {i.rsplit("/", 1)[1] for i in ids[:2]} == {"T-1001", "T-1002"} and sc == sorted(sc, reverse=True) and vt >= len(ids),
              f"wb: vector search ranks the rail tickets first by quadra:similar() {ids[:3]} {sc[:3]}")
        check(await pg.locator("#wbmatches .wb-match.first").count() == 1, "wb: the best match is marked")
        s = await pseq(pg, "query")
        await pg.click("#wbmatches .wb-match >> nth=0 >> .sc")
        await wait_p(pg, "query", s)
        nm0 = (ids[0].rsplit("/", 1)[1])
        tab = await pg.inner_text("#wbtabs .wb-tab.on .nm")
        cells = await wb_cells(pg) + await wb_cells(pg, 2)
        check(tab.startswith("Node ") and nm0 in tab and len(cells) > 0 and any(nm0 in x for x in cells) and await pg.locator("#wbmatches .wb-match.sel").count() == 1,
              f"wb: clicking a match opens its node triples in a query tab and selects the row {tab} {len(cells)}")
        s = await pseq(pg, "query")
        await pg.focus("#wbmatches .wb-match >> nth=1")
        await pg.keyboard.press("Enter")
        await wait_p(pg, "query", s)
        nm1 = ids[1].rsplit("/", 1)[1]
        check(nm1 in await pg.inner_text("#wbtabs .wb-tab.on .nm") and await pg.get_attribute("#wbmatches .wb-match >> nth=1", "aria-selected") == "true", "wb: Enter on a focused match opens its node")
        await pg.screenshot(path=os.path.join(SHOTS, "wb", "match-select-1440.png"))
        s = await pseq(pg, "vector")
        await pg.click("#wbvsort")
        await wait_p(pg, "vector", s)
        sc2 = [float(x) for x in await pg.eval_on_selector_all("#wbmatches .sc", "els => els.map(e => e.textContent)")]
        check(sc2 == sorted(sc2) and (await pg.inner_text("#wbvsort")) == "Score ↑", "wb: Score toggles ascending")
        s = await pseq(pg, "vector")
        await pg.click("#wbvsort")
        await wait_p(pg, "vector", s)
        await pg.click("#wbvchips [data-addf]")
        await pg.wait_for_selector(f".wb-menu [data-pick='{CEO}Ticket']")
        s = await pseq(pg, "vector")
        await pg.click(f".wb-menu [data-pick='{CEO}Ticket']")
        await wait_p(pg, "vector", s)
        ids = await pg.eval_on_selector_all("#wbmatches .wb-match", "els => els.map(e => e.dataset.m)")
        check(len(ids) == 3 and all(i.startswith(TK) for i in ids) and "Class = ce:Ticket" in await pg.inner_text("#wbvchips"), f"wb: Class filter keeps tickets {ids}")
        await pg.click("#wbvchips [data-addf]")
        await pg.click(".wb-menu [data-ft=min]")
        await pg.fill(".wb-menu [data-min]", "0.6")
        s = await pseq(pg, "vector")
        await pg.press(".wb-menu [data-min]", "Enter")
        await wait_p(pg, "vector", s)
        sc = [float(x) for x in await pg.eval_on_selector_all("#wbmatches .sc", "els => els.map(e => e.textContent)")]
        check(sc and all(x >= 0.595 for x in sc) and len(sc) < 3, f"wb: Score filter drops weak matches {sc}")
        s = await pseq(pg, "query")
        await pg.click("#wbvpager [data-openq]")
        await wait_p(pg, "query", s)
        src = await pg.input_value("#wbsrc")
        check("quadra:similar(?node" in src and "FILTER(?class = <" in src and len(await wb_cells(pg)) == len(sc), "wb: Open as query opens the vector SPARQL in a tab and runs it")
        s = await pseq(pg, "vector")
        await pg.click(".wb-vtabs [data-vt=indexes]")
        await wait_p(pg, "vector", s)
        check(emb["model"] in await pg.inner_text("#wbvindexes"), "wb: Indexes lists the embedding models")
        await pg.click(".wb-vtabs [data-vt=search]")
        await pg.screenshot(path=os.path.join(SHOTS, "wb", "flow-1440.png"))

        await pg.click("#wbds")
        await pg.wait_for_selector(".wb-menu [data-ver='2']")
        s = await pseq(pg, "catalog")
        await pg.click(".wb-menu [data-ver='2']")
        await wait_p(pg, "catalog", s)
        tk = pg.locator(f"#wbcat [data-kind=classes][data-item='{CEO}Ticket'] .n")
        check((await pg.inner_text("#wbdsat")) == "@ v2" and (await tk.count() == 0 or (await tk.inner_text()) == "0"), "wb: picking a version re-reads the catalog at that version")
        await pg.click("#wbds")
        s = await pseq(pg, "catalog")
        await pg.click(".wb-menu [data-ver='']")
        await wait_p(pg, "catalog", s)

        await pg.click("#qrtheme")
        check(await pg.get_attribute("html", "data-theme") == "light", "wb: theme toggle switches to light")
        await wb_open(pg, base)
        check(await pg.get_attribute("html", "data-theme") == "light" and (await pg.inner_text("#wbtabs .wb-tab.on .nm")).startswith("Similar to"), "wb: theme and tabs survive a reload")
        await pg.click("#qrtheme")
        s = await seq(pg)
        await pg.click(".qr-rail a[data-rail=terms]")
        await wait_ready(pg, "search", s)
        check(await pg.locator(".qr-rail a[data-rail=terms].on").count() == 1, "wb: Terms opens the term views with the rail kept")
        s = await seq(pg)
        await pg.click(".qr-rail a[data-rail=workbench]")
        await wait_ready(pg, "wb", s)
        check(await pg.locator(".wb").count() == 1, "wb: the Workbench nav item returns to the workbench")
        check(not errs, f"wb: no page errors {errs[:3]}")
    finally:
        await ctx.close()


def wb_form_states(refs):
    term = "/term?iri=" + urllib.parse.quote("https://example.org/data/ce/ticket/T-1001")
    return [("comment", term + "&tab=comments", "term", "#cmt"), ("review", f"/approvals/{refs['cs']}", "approvals", "#cnote"),
            ("propose", term, "term", "#edit"), ("rule", f"/rules?sel={refs['rule']}&edit=1", "rules", "#rgrp"),
            ("facets", "/search?q=rail", "search", "#q"), ("score", "/", "wb", "score")]


async def g_wb_combo(browser, base, theme, w, h):
    tag = f"wb combo {theme} {w}"
    ctx, pg, errs = await wb_ctx(browser, base, w, h, theme)
    try:
        await wb_open(pg, base)
        if w < 820:
            await pg.click("#wbswitch [data-to=catalog]")
        await pg.wait_for_function("+(document.querySelector('[data-p=catalog]') || {dataset: {}}).dataset.seq > 0")
        box = await pg.evaluate("""() => { const f = document.querySelector('.wb-catf'), q = document.querySelector('.wb-catf .wb-sbox').getBoundingClientRect(), b = document.querySelector('#wbpfx').getBoundingClientRect(), p = document.querySelector('.wb-cat').getBoundingClientRect();
          return {h: f.getBoundingClientRect().height, row: Math.abs(q.top - b.top) < 2 && Math.abs(q.bottom - b.bottom) < 2, inside: b.right <= p.right + 1 && b.left >= p.left, pills: document.querySelectorAll('.wb-catf .wb-chip, #wbchips').length, label: document.querySelector('#wbpfxv').textContent}; }""")
        check(box["h"] <= 64 and box["row"] and box["inside"] and box["pills"] == 0 and box["label"] == "All", f"{tag}: one-row search and prefix combo {box}")
        await pg.click("#wbpfx")
        m = await pg.evaluate("""() => { const m = document.querySelector('.wb-menu.pfx'); if (!m) return null; const l = m.querySelector('[data-pl]');
          return {focus: document.activeElement === m.querySelector('[data-pq]'), opts: [...l.querySelectorAll('[data-pv]')].map((b) => b.dataset.pv), on: (l.querySelector('[data-pv].on') || {}).dataset?.pv, exp: document.querySelector('#wbpfx').getAttribute('aria-expanded'),
                  scroll: getComputedStyle(l).overflowY, right: m.getBoundingClientRect().right <= innerWidth}; }""")
        check(m and m["focus"] and m["opts"][0] == "" and m["opts"][-1] == "!unused" and "log" in m["opts"] and m["on"] == "" and m["exp"] == "true" and m["scroll"] == "auto" and m["right"],
              f"{tag}: combo opens a filterable list with All first and Unused last {m}")
        await pg.screenshot(path=os.path.join(SHOTS, "wb", f"combo-{w}-{theme}.png"))
        await pg.keyboard.type("lo")
        f = await pg.eval_on_selector_all(".wb-menu.pfx [data-pv]", "els => els.map((b) => b.dataset.pv)")
        check(f and all("lo" in x for x in f) and "log" in f, f"{tag}: typing filters the prefixes {f}")
        i = f.index("log")
        for _ in range(i):
            await pg.keyboard.press("ArrowDown")
        s = await pseq(pg, "catalog")
        await pg.keyboard.press("Enter")
        await wait_p(pg, "catalog", s)
        names = await pg.eval_on_selector_all("#wbcat .wb-item .nm", "els => els.map(e => e.textContent)")
        st = await pg.evaluate("[document.querySelector('#wbpfxv').textContent, !!document.querySelector('.wb-menu.pfx'), document.activeElement.id, document.querySelector('#wbpfx').getAttribute('aria-expanded')]")
        check(st == ["log", False, "wbpfx", "false"] and names and all(x.startswith("log:") for x in names), f"{tag}: arrows and Enter pick a prefix and filter the catalog {st} {names[:3]}")
        await pg.keyboard.press("ArrowDown")
        await pg.wait_for_selector(".wb-menu.pfx")
        await pg.keyboard.type("unu")
        s = await pseq(pg, "catalog")
        await pg.keyboard.press("Enter")
        await wait_p(pg, "catalog", s)
        check(await pg.inner_text("#wbpfxv") == "log · Unused" and await pg.locator("#wbcat [data-sec=individuals]").count() == 0, f"{tag}: Unused combines with the prefix")
        await pg.click("#wbpfx")
        await pg.keyboard.press("Escape")
        st = await pg.evaluate("[!!document.querySelector('.wb-menu.pfx'), document.activeElement.id]")
        check(st == [False, "wbpfx"], f"{tag}: Esc closes the list and returns focus {st}")
        await pg.click("#wbpfx")
        s = await pseq(pg, "catalog")
        await pg.click(".wb-menu.pfx [data-pv='']")
        await wait_p(pg, "catalog", s)
        check(await pg.inner_text("#wbpfxv") == "All", f"{tag}: All clears the prefix and Unused")
        await pg.click("#wbpfx")
        await pg.click(".wb-cat .wb-ph .wb-h")
        check(await pg.locator(".wb-menu.pfx").count() == 0 and await pg.get_attribute("#wbpfx", "aria-expanded") == "false", f"{tag}: outside click closes the list")
        check(not errs, f"{tag}: no page errors {errs[:2]}")
    finally:
        await ctx.close()


async def g_wb_sizes(browser, base, theme, w, h, refs):
    ctx, pg, errs = await wb_ctx(browser, base, w, h, theme)
    out = {}
    try:
        for name, path, view in WB_VIEWS:
            s = await seq(pg)
            await pg.goto(base + path)
            await wait_ready(pg, view, -1)
            if name == "workbench":
                over = await pg.evaluate("document.scrollingElement.scrollWidth - innerWidth")
                vis = await pg.eval_on_selector_all(".wb-panel", "els => els.filter(e => e.checkVisibility()).map(e => e.dataset.p)")
                want = ["query", "catalog", "vector"] if w >= 1240 else ["query", "catalog"] if w >= 820 else ["query"]
                check(over <= 0 and vis == want, f"wb {theme} {w}: panels {vis} fit without horizontal scroll ({over})")
                if w < 820:
                    await pg.click("#wbswitch [data-to=vector]")
                    vis = await pg.eval_on_selector_all(".wb-panel", "els => els.filter(e => e.checkVisibility()).map(e => e.dataset.p)")
                    check(vis == ["vector"], f"wb {theme} {w}: the switch shows one panel at a time {vis}")
                    await pg.click("#wbswitch [data-to=query]")
                elif w < 1240:
                    await pg.click("#wbswitch [data-to=vector]")
                    vis = await pg.eval_on_selector_all(".wb-panel", "els => els.filter(e => e.checkVisibility()).map(e => e.dataset.p)")
                    check(vis == ["query", "vector"], f"wb {theme} {w}: the switch swaps the side panel {vis}")
                    await pg.click("#wbswitch [data-to=catalog]")
            f = os.path.join(SHOTS, "wb", f"{name}-{w}-{theme}.png")
            await pg.screenshot(path=f)
            fm = await pg.evaluate(WB_FORM_JS)
            check(not fm["fails"], f"wb forms {name} {theme} {w}: {fm['n']} controls use theme fields {fm['fails'][:4]}")
            if w == 1440:
                c = await pg.evaluate(WB_CONTRAST_JS)
                out[name] = c
        for name, path, view, sel in wb_form_states(refs):
            await nav(pg, base, path, view)
            if sel == "#edit":
                await pg.click("#edit")
                sel = "#pa"
            elif sel == "score":
                if w < 1240:
                    await pg.click("#wbswitch [data-to=vector]")
                await pg.click("#wbvchips [data-addf]")
                await pg.click(".wb-menu [data-ft=min]")
                sel = ".wb-menu [data-min]"
            try:
                await pg.wait_for_selector(sel, state="visible")
            except Exception as e:
                check(False, f"wb forms {name} {theme} {w}: {sel} shows {str(e)[:80]}")
                continue
            fm = await pg.evaluate(WB_FORM_JS)
            check(fm["n"] > 0 and not fm["fails"], f"wb forms {name} {theme} {w}: {fm['n']} controls, {fm['focused']} focus borders, theme fields and AA text {fm['fails'][:4]}")
            await pg.screenshot(path=os.path.join(SHOTS, "wb", f"form-{name}-{w}-{theme}.png"))
            if w == 1440:
                out["form-" + name] = await pg.evaluate(WB_CONTRAST_JS)
        auto = await pg.evaluate("[...document.styleSheets].flatMap((s) => { try { return [...s.cssRules]; } catch (e) { return []; } }).some((r) => (r.selectorText || '').includes('-webkit-autofill') && r.style.boxShadow.includes('--field'))")
        check(auto, f"wb {theme} {w}: autofilled fields keep the theme field color")
        check(not errs, f"wb {theme} {w}: no page errors {errs[:3]}")
    finally:
        await ctx.close()
    return out


async def g_wb_cols(browser, base, theme, w, h):
    ctx, pg, errs = await wb_ctx(browser, base, w, h, theme)
    widths = "() => Object.fromEntries(['q', 'cat', 'vec'].map((k) => { const e = document.querySelector('.wb-' + k); return [k, e.checkVisibility() ? Math.round(e.getBoundingClientRect().width) : 0]; }))"
    rzs = "() => [...document.querySelectorAll('.wb-rz')].filter((e) => e.checkVisibility()).length"
    try:
        await wb_open(pg, base)
        if w < 820:
            check(await pg.evaluate(rzs) == 0, f"wb cols {theme} {w}: stacked layout hides the resize handles")
            await pg.screenshot(path=os.path.join(SHOTS, "wb", f"cols-{w}-{theme}.png"))
            return
        right = await pg.evaluate("Math.max(...[...document.querySelectorAll('.wb-panel')].filter((e) => e.checkVisibility()).map((e) => e.getBoundingClientRect().right))")
        check(right <= w - 8, f"wb cols {theme} {w}: the rightmost column fits in the window ({right})")
        want = 2 if w >= 1240 else 1
        check(await pg.evaluate(rzs) == want, f"wb cols {theme} {w}: {want} resize handles")
        h0 = pg.locator(".wb-rz").nth(want - 1)
        a = await pg.evaluate(widths)
        b = await h0.bounding_box()
        x, y = b["x"] + b["width"] / 2, b["y"] + b["height"] / 2
        await pg.mouse.move(x, y)
        await pg.mouse.down()
        await pg.mouse.move(x - 60, y, steps=4)
        await pg.mouse.up()
        c = await pg.evaluate(widths)
        if w >= 1240:
            check(abs((c["cat"] - a["cat"]) + 60) <= 2 and abs((c["vec"] - a["vec"]) - 60) <= 2 and abs(c["q"] - a["q"]) <= 2, f"wb cols {theme} {w}: dragging the Catalog/Vector handle moves width between them {a} {c}")
        else:
            check(abs((c["cat"] - a["cat"]) - 60) <= 2 and abs((c["q"] - a["q"]) + 60) <= 2, f"wb cols {theme} {w}: dragging the handle widens the side column {a} {c}")
        await wb_open(pg, base)
        d = await pg.evaluate(widths)
        check(all(abs(d[k] - c[k]) <= 2 for k in d), f"wb cols {theme} {w}: widths persist after reload {c} {d}")
        await h0.focus()
        await pg.keyboard.press("ArrowRight")
        await pg.keyboard.press("ArrowRight")
        e = await pg.evaluate(widths)
        moved = (e["cat"] - d["cat"]) if w >= 1240 else (d["cat"] - e["cat"])
        check(moved == 32, f"wb cols {theme} {w}: arrow keys resize by 16px steps {d} {e}")
        h1 = pg.locator(".wb-rz").nth(0)
        b = await h1.bounding_box()
        x, y = b["x"] + b["width"] / 2, b["y"] + b["height"] / 2
        await pg.mouse.move(x, y)
        await pg.mouse.down()
        await pg.mouse.move(x - 3000, y, steps=3)
        await pg.mouse.up()
        f = await pg.evaluate(widths)
        check(f["q"] >= 359, f"wb cols {theme} {w}: the query column keeps its minimum width {f}")
        b = await h1.bounding_box()
        x = b["x"] + b["width"] / 2
        await pg.mouse.move(x, y)
        await pg.mouse.down()
        await pg.mouse.move(x + 3000, y, steps=3)
        await pg.mouse.up()
        g = await pg.evaluate(widths)
        check(g["cat"] >= 239 and (w < 1240 or g["cat"] <= 241) and (w >= 1240 or g["cat"] <= 261), f"wb cols {theme} {w}: the side column stops at its minimum width {g}")
        await h1.hover()
        await pg.screenshot(path=os.path.join(SHOTS, "wb", f"cols-{w}-{theme}.png"))
        await h1.dblclick()
        r = await pg.evaluate(widths)
        await pg.evaluate("localStorage.removeItem('quadra.cols')")
        await wb_open(pg, base)
        dflt = await pg.evaluate(widths)
        check(all(abs(r[k] - dflt[k]) <= 2 for k in r), f"wb cols {theme} {w}: double-click resets the default widths {r} {dflt}")
        check(not errs, f"wb cols {theme} {w}: no page errors {errs[:3]}")
    finally:
        await ctx.close()


WBQG = "document.querySelector('#wbout .wb-graph').__qg.state()"


async def g_wb_graph(browser, base, theme, w, h):
    ctx = await browser.new_context(viewport={"width": w, "height": h}, has_touch=w < 820)
    ctx.set_default_timeout(8000)
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-ce-lead", "url": base}])
    await ctx.add_init_script(f"if (!sessionStorage.getItem('pilot-init')) {{ sessionStorage.setItem('pilot-init', '1'); localStorage.clear(); localStorage.setItem('quadra.theme', '{theme}'); }}")
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    tag = f"wb graph {theme} {w}"
    try:
        await wb_open(pg, base)
        s = await pseq(pg, "query")
        await pg.fill("#wbsrc", "SELECT ?subject ?object WHERE { ?subject a ?object } LIMIT 40")
        await pg.click("#wbrun")
        await wait_p(pg, "query", s)
        await pg.click("#wbview [data-v=graph]")
        await pg.wait_for_selector("#wbout .wb-graph canvas")
        a = await pg.evaluate(WBQG)
        bw, bh = a["box"][2] - a["box"][0], a["box"][3] - a["box"][1]
        check(a["labels"] == ["rdf:type"], f"{tag}: edges carry the query predicate {a['labels']}")
        check(not a["moved"] and (bw >= a["w"] * 0.45 or bh >= a["h"] * 0.45) and a["box"][0] >= 0 and a["box"][1] >= 0 and a["box"][2] <= a["w"] and a["box"][3] <= a["h"], f"{tag}: the layout fits and fills the panel {a['box']} {a['w']}x{a['h']}")
        cb = await pg.locator("#wbout .wb-graph canvas").bounding_box()
        empty = await pg.evaluate("""([s]) => { const pts = Object.values(s.nodes); let best = null, bd = 0; for (let x = 20; x < s.w - 60; x += 10) for (let y = 40; y < s.h - 40; y += 10) { const d = Math.min(...pts.map(([px, py]) => Math.hypot(px - x, py - y))); if (d > bd) { bd = d; best = [x, y]; } } return best; }""", [a])
        ex, ey = cb["x"] + empty[0], cb["y"] + empty[1]
        if w >= 820:
            await pg.mouse.move(ex, ey)
            await pg.mouse.down()
            await pg.mouse.move(ex + 60, ey + 30, steps=4)
            await pg.mouse.up()
        else:
            cdp = await ctx.new_cdp_session(pg)
            await cdp.send("Input.dispatchTouchEvent", {"type": "touchStart", "touchPoints": [{"x": ex, "y": ey}]})
            for i in range(1, 5):
                await cdp.send("Input.dispatchTouchEvent", {"type": "touchMove", "touchPoints": [{"x": ex + 15 * i, "y": ey + 7.5 * i}]})
            await cdp.send("Input.dispatchTouchEvent", {"type": "touchEnd", "touchPoints": []})
        b = await pg.evaluate(WBQG)
        check(abs(b["tx"] - a["tx"] - 60) < 2 and abs(b["ty"] - a["ty"] - 30) < 2 and b["k"] == a["k"], f"{tag}: dragging the background pans {a['tx']:.0f},{a['ty']:.0f} -> {b['tx']:.0f},{b['ty']:.0f}")
        nid = max(b["nodes"], key=lambda k: (b["nodes"][k][1], k))
        nx, ny = b["nodes"][nid]
        other = next(k for k in b["nodes"] if k != nid)
        await pg.mouse.move(cb["x"] + nx, cb["y"] + ny)
        await pg.mouse.down()
        await pg.mouse.move(cb["x"] + nx + 40, cb["y"] + ny - 30, steps=4)
        await pg.mouse.up()
        c = await pg.evaluate(WBQG)
        check(abs(c["nodes"][nid][0] - nx - 40) < 2 and abs(c["nodes"][nid][1] - ny + 30) < 2 and c["nodes"][other] == b["nodes"][other] and c["tx"] == b["tx"], f"{tag}: dragging a node moves only that node")
        if w >= 820:
            await pg.mouse.move(cb["x"] + cb["width"] / 2, cb["y"] + cb["height"] / 2)
            await pg.mouse.wheel(0, -400)
            d = await pg.evaluate(WBQG)
            check(d["k"] > c["k"] * 1.5, f"{tag}: the wheel zooms in {c['k']:.2f} -> {d['k']:.2f}")
        else:
            mx, my = cb["x"] + cb["width"] / 2, cb["y"] + cb["height"] / 2
            await cdp.send("Input.dispatchTouchEvent", {"type": "touchStart", "touchPoints": [{"x": mx - 30, "y": my, "id": 1}, {"x": mx + 30, "y": my, "id": 2}]})
            for i in range(1, 5):
                await cdp.send("Input.dispatchTouchEvent", {"type": "touchMove", "touchPoints": [{"x": mx - 30 - 7.5 * i, "y": my, "id": 1}, {"x": mx + 30 + 7.5 * i, "y": my, "id": 2}]})
            await cdp.send("Input.dispatchTouchEvent", {"type": "touchEnd", "touchPoints": []})
            d = await pg.evaluate(WBQG)
            check(abs(d["k"] / c["k"] - 2) < 0.1, f"{tag}: pinch zooms {c['k']:.2f} -> {d['k']:.2f}")
        await pg.click("#wbout .qg-ctl [data-z=in]")
        e = await pg.evaluate(WBQG)
        check(abs(e["k"] / d["k"] - 1.4) < 0.01, f"{tag}: + zooms in")
        await pg.click("#wbout .qg-ctl [data-z=out]")
        e2 = await pg.evaluate(WBQG)
        check(abs(e2["k"] - d["k"]) < 1e-6, f"{tag}: − zooms out")
        if e2["k"] < 1:
            for _ in range(6):
                if (await pg.evaluate(WBQG))["k"] >= 1:
                    break
                await pg.click("#wbout .qg-ctl [data-z=in]")
        z = await pg.evaluate(WBQG)
        check(z["nodeLabels"] > 0, f"{tag}: node labels show when zoomed in ({z['nodeLabels']})")
        await pg.click("#wbout .qg-ctl [data-z=fit]")
        f = await pg.evaluate(WBQG)
        check(not f["moved"] and f["box"][0] >= 0 and f["box"][2] <= f["w"] and f["box"][3] <= f["h"], f"{tag}: Fit brings every node back into view")
        ox, oy = f["nodes"][other]
        await pg.mouse.click(cb["x"] + ox, cb["y"] + oy)
        g = await pg.evaluate(WBQG)
        check(g["sel"] == other and await pg.locator("#wbout .qg-sel a[data-nav]").count() == 2, f"{tag}: clicking a node selects it {g['sel']}")
        await pg.screenshot(path=os.path.join(SHOTS, "wb", f"graph-{w}-{theme}.png"))
        await pg.click("#wbview [data-v=json]")
        await pg.wait_for_selector("#wbout .wb-json .js-k")
        kinds = await pg.evaluate("Object.fromEntries(['js-k', 'js-s', 'js-p', 'js-iri'].map((c) => [c, document.querySelectorAll('#wbout .wb-json .' + c).length]))")
        cols = await pg.evaluate("[...new Set(['.js-k', '.js-s', '.js-p', 'a.js-iri'].map((c) => getComputedStyle(document.querySelector('#wbout .wb-json ' + c)).color))].length")
        check(all(kinds.values()) and cols == 4, f"wb json {theme} {w}: keys, strings, punctuation and IRIs are highlighted in distinct colors {kinds} {cols}")
        if w == 1440:
            ct = await pg.evaluate(WB_CONTRAST_JS)
            check(ct["n"] > 0 and not ct["fails"], f"wb json {theme} {w}: highlighted JSON meets WCAG AA {ct['fails'][:4]}")
        await pg.screenshot(path=os.path.join(SHOTS, "wb", f"json-{w}-{theme}.png"))
        u = await pg.get_attribute("#wbout a.js-iri >> nth=0", "data-node")
        s = await pseq(pg, "query")
        await pg.click("#wbout a.js-iri >> nth=0")
        await wait_p(pg, "query", s)
        check((await pg.inner_text("#wbtabs .wb-tab.on .nm")).startswith("Node ") and u.rsplit("/", 1)[-1].rsplit("#", 1)[-1] in await pg.inner_text("#wbtabs .wb-tab.on .nm"), f"wb json {theme} {w}: an IRI value opens its node tab {u}")
        check(not errs, f"{tag}: no page errors {errs[:3]}")
    finally:
        await ctx.close()


async def g_wb(T):
    from playwright.async_api import async_playwright
    import base64
    d = os.path.join(SHOTS, "wb")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    ce = T.B.as_("dev-ce-lead")
    async with async_playwright() as pw:
        browser = await pw.chromium.launch(headless=True)
        cs = await j(await ce.get("/api/changesets", params={"state": "open"}))
        rl = await j(await ce.get("/api/rules"))
        check(cs["items"] and rl["items"], f"wb forms: CE has an open change set and a rule {len(cs['items'])} {len(rl['items'])}")
        refs = {"cs": cs["items"][0]["ref"], "rule": rl["items"][0]["ref"]}
        jobs = [g_wb_flow(browser, T.ce, ce)] + [g_wb_sizes(browser, T.ce, th, w, h, refs) for th in ("dark", "light") for (w, h) in WB_SIZES] + [g_wb_cols(browser, T.ce, th, w, h) for th in ("dark", "light") for (w, h) in WB_SIZES + [(1280, 800), (1366, 768)]] + [g_wb_graph(browser, T.ce, th, w, h) for th in ("dark", "light") for (w, h) in WB_SIZES]
        combo = [g_wb_combo(browser, T.ce, th, w, h) for th in ("dark", "light") for (w, h) in ((1440, 900), (390, 844))]
        sem = asyncio.Semaphore(6)
        async def one(co):
            async with sem:
                return await co
        res = await asyncio.gather(*[one(co) for co in jobs + combo], return_exceptions=True)
        for r in res:
            if isinstance(r, Exception):
                import traceback
                check(False, f"wb raised {type(r).__name__}: {str(r)[:300]} at {[f.lineno for f in traceback.extract_tb(r.__traceback__) if f.filename.endswith('pilot.py')][-1:]}")
        contrast = {}
        for (th, (w, h)), r in zip([(th, s) for th in ("dark", "light") for s in WB_SIZES], res[1:]):
            if isinstance(r, dict):
                for v, c in r.items():
                    contrast[(v, th)] = c
        for (v, th), c in sorted(contrast.items()):
            check(c["n"] > 0 and not c["fails"], f"wb contrast {v} {th}: {c['n']} text runs meet WCAG AA {c['fails'][:4]}")
        ctx = await browser.new_context(viewport={"width": 1600, "height": 600})
        pg = await ctx.new_page()
        for path, mt in (("/favicon.ico", "image/x-icon"), ("/apple-touch-icon.png", "image/png"), ("/web/favicon.svg", "image/svg+xml"), ("/web/favicon-32.png", "image/png"), ("/web/favicon-16.png", "image/png")):
            r = await ce.get(path)
            check(r.status_code == 200 and r.headers.get("content-type", "").split(";")[0] == mt and len(r.content) > 100, f"wb favicon: {path} serves {mt} ({r.status_code} {r.headers.get('content-type')})")
        idx = (await ce.get("/")).text
        check(all(x in idx for x in ('rel="icon" href="/favicon.ico"', 'rel="icon" href="/web/favicon.svg" type="image/svg+xml"', 'rel="apple-touch-icon" href="/apple-touch-icon.png"')), "wb favicon: index.html links the icons")
        await pg.set_viewport_size({"width": 560, "height": 460})
        cells = "".join(f"<div style='display:flex;align-items:center;gap:24px;padding:20px;background:{bg}'>" + "".join(f"<img src='{T.ce}{src}' width={sz} height={sz} style='image-rendering:auto'>" for src, sz in (("/web/favicon-16.png", 16), ("/web/favicon.svg", 16), ("/web/favicon-32.png", 32), ("/web/favicon.svg", 32), ("/apple-touch-icon.png", 180))) + "</div>" for bg in ("#FFFFFF", "#202124"))
        await pg.set_content(f"<body style='margin:0'>{cells}</body>")
        await pg.wait_for_function("[...document.images].every((i) => i.complete && i.naturalWidth > 0)")
        await pg.screenshot(path=os.path.join(d, "favicon.png"), full_page=True)
        for name in [v[0] for v in WB_VIEWS] + ["form-" + v[0] for v in wb_form_states(refs)]:
            for w, h in WB_SIZES:
                a, b = (os.path.join(d, f"{name}-{w}-{th}.png") for th in ("dark", "light"))
                if not (os.path.exists(a) and os.path.exists(b)):
                    continue
                src = [base64.b64encode(open(x, "rb").read()).decode() for x in (a, b)]
                await pg.set_viewport_size({"width": w * 2 + 24, "height": h})
                await pg.set_content(f"<body style='margin:0;display:flex;gap:24px;background:#777'>{''.join(f'<img src=\"data:image/png;base64,{s}\" width={w} height={h}>' for s in src)}</body>")
                await pg.screenshot(path=os.path.join(d, f"pair-{name}-{w}.png"))
        await ctx.close()
        await browser.close()


async def g_teammcp(T):
    from mcp import ClientSession, StdioServerParameters
    from mcp.client.stdio import stdio_client
    for tok, want, deny in (("dev-ce-lead", {"onto_ontology", "onto_ontology_check", "onto_graphs", "onto_catalog", "onto_sparql"}, set()),
                            ("dev-peer", {"onto_sparql", "onto_ontology", "onto_graphs"}, {"onto_propose", "onto_catalog"})):
        e = dict(os.environ, ONTO_URL=T.ce, ONTO_TOKEN=tok, ONTO_CONFIG=os.path.join(ROOT, "examples/two-teams/ce.yaml"))
        async with stdio_client(StdioServerParameters(command=mcp_cmd()[0], args=mcp_cmd()[1], env=e, cwd=ROOT)) as (r, w):
            async with ClientSession(r, w) as s:
                await s.initialize()
                names = {t.name for t in (await s.list_tools()).tools}
                check(names >= want and not names & deny, f"teammcp: {tok} tools {sorted(names & (want | deny))}")
                if tok == "dev-ce-lead":
                    o = json.loads((await s.call_tool("onto_ontology", {})).content[0].text)
                    check({p["name"] for p in o.get("pins", [])} == {"ce", "upper"}, "teammcp: onto_ontology lists the pins")
                    c = json.loads((await s.call_tool("onto_catalog", {})).content[0].text)
                    check({x["server"] for x in c.get("servers", [])} == {"ce", "firmware"}, "teammcp: onto_catalog lists both servers")
                    k = json.loads((await s.call_tool("onto_ontology_check", {"tag": "v1.1.0"})).content[0].text)
                    check(k.get("ok") is False and k.get("undefined_total") == 1, f"teammcp: onto_ontology_check dry-runs a tag {str(k)[:200]}")
                    q = json.loads((await s.call_tool("onto_sparql", {"query": FED_Q % (T.fw + "/sparql")})).content[0].text)
                    check(len(q.get("rows", q.get("results", {}).get("bindings", []))) == 5, f"teammcp: agents run federated SPARQL {str(q)[:200]}")


async def g_pin(T):
    T.stop("ce")
    r = await T.cli("--schema", "dgs_ce", "--config", "examples/two-teams/ce.yaml", "ontology", "check", "--tag", "v1.1.0")
    rep = json.loads(r.stdout) if r.stdout.strip().startswith("{") else {}
    und = [(u["term"].rsplit("#", 1)[1], u["uses"]) for u in rep.get("undefined", [])]
    sh = [(v["focus"], v["path"], v["kind"]) for v in rep.get("shacl", [])]
    check(r.returncode == 3 and und == [("status", 3)] and sh == [("t:T-1002", "ce:hasLog", "minCount")],
          f"pin: check v1.1.0 reports the dropped property and the ticket without a log ({r.returncode} {und} {sh} {r.stderr[-300:]})")
    e2 = dict(T.env, DGS_CE_TAG="v1.1.0")
    await T.serve("ce", "dgs_ce", "examples/two-teams/ce.yaml", T.ce_port, env=e2)
    ce = T.B.as_("dev-ce-lead")
    o = await j(await ce.get("/api/ontology"))
    check({p["name"]: p["ref"] for p in o["pins"]}.get("ce") == "v1.0.0" and o.get("blocked") and o["blocked"].get("undefined_total") == 1
          and o["config"]["tag"] == "v1.1.0", f"pin: a server configured for v1.1.0 keeps v1.0.0 and reports the breakage {[(p['name'], p['ref']) for p in o['pins']]} {str(o.get('blocked'))[:300]}")
    k = await j(await ce.post("/api/ontology/check", json={"tag": "v1.1.0"}))
    check(k.get("ok") is False and k.get("shacl_total") == 1, f"pin: /api/ontology/check dry-runs a tag {str(k)[:200]}")
    k = await j(await T.B.as_("dev-ce-triager").post("/api/ontology/check", json={"tag": "v1.1.0"}))
    check(k.get("error"), "pin: contributors cannot run pin checks")
    T.stop("ce")
    r = await T.cli("--schema", "dgs_ce", "--config", "examples/two-teams/ce.yaml", "ontology", "apply", env=e2)
    check(r.returncode == 3, f"pin: apply refuses a breaking pin ({r.returncode} {r.stdout[-200:]} {r.stderr[-200:]})")
    r = await T.cli("--schema", "dgs_ce", "--config", "examples/two-teams/ce.yaml", "ontology", "apply", "--accept-breaking", env=e2)
    out = json.loads(r.stdout) if r.stdout.strip().startswith("{") else {}
    check(r.returncode == 0 and out.get("applied") is True, f"pin: --accept-breaking moves the pin ({r.returncode} {r.stdout[-200:]} {r.stderr[-300:]})")
    r = await T.cli("--schema", "dgs_ce", "--config", "examples/two-teams/ce.yaml", "ontology", "show", env=e2)
    sh = json.loads(r.stdout) if r.stdout.strip().startswith("{") else {}
    check({p["name"]: p["ref"] for p in sh.get("pins", [])}.get("ce") == "v1.1.0" and sh.get("last_check", {}).get("applied"), f"pin: show reports v1.1.0 pinned {str(sh)[:200]}")
    r = await T.cli("--schema", "dgs_ce", "--config", "examples/two-teams/ce.yaml", "ontology", "apply")
    out = json.loads(r.stdout) if r.stdout.strip().startswith("{") else {}
    check(r.returncode == 0 and out.get("applied") is True and out.get("report", {}).get("ok") is True, f"pin: moving back to v1.0.0 rechecks clean ({r.returncode} {r.stdout[-300:]} {r.stderr[-300:]})")


async def g_deploy(T):
    r = subprocess.run(cli_cmd("--help"), cwd=ROOT, capture_output=True, text=True)
    check(all(x in r.stdout for x in ("serve", "init", "ontology", "catalog", "example-repos")), "deploy: --help lists the commands")
    if not shutil.which("docker"):
        check(False, "deploy: docker CLI available for compose config")
        return
    r = subprocess.run(["docker", "compose", "config", "--format", "json"], cwd=ROOT, capture_output=True, text=True)
    d = json.loads(r.stdout) if r.returncode == 0 else {}
    sv = d.get("services", {})
    check(set(sv) == {"postgres", "catalog", "firmware", "ce"} and sv["ce"]["depends_on"].get("firmware", {}).get("condition") == "service_healthy"
          and sv["catalog"].get("build") and not sv["catalog"]["build"].get("additional_contexts") and all("build" not in sv[k] and sv[k]["image"] == sv["catalog"]["image"] for k in ("firmware", "ce")), f"deploy: compose runs Postgres, the catalog and both team servers {sorted(sv)} {r.stderr[-200:]}")


SIM_PFX = f"PREFIX quadra: <urn:quadra:> PREFIX ce: <{CEO}> PREFIX t: <{TK}> "


async def g_vector(T):
    ce = T.B.as_("dev-ce-lead")
    r = await j(await ce.get("/api/embeddings"))
    check(r.get("on") is True and r.get("model") == "nomic-embed-text" and r.get("dim") == 768 and r.get("function") == "urn:quadra:similar",
          f"vector: embeddings on with nomic-embed-text at 768 dimensions {r}")
    r = await j(await ce.post("/api/admin/embed"))
    check(not r.get("error") and r.get("terms", 0) >= 3, f"vector: every indexed term gets an embedding {r}")

    async def rows(q):
        r = await j(await ce.post("/api/query", json={"query": SIM_PFX + q}))
        return [[(c or {}).get("iri", (c or {}).get("value")) for c in x] for x in r.get("rows", [])], r

    got, r = await rows('SELECT ?t ?s WHERE { ?t a ce:Ticket . BIND(quadra:similar(?t, "the power rail does not switch off when the device sleeps") AS ?s) } ORDER BY DESC(?s)')
    ids = [x[0].rsplit("/", 1)[1] for x in got]
    sc = [float(x[1]) for x in got if x[1] is not None]
    check(len(ids) == 3 and ids[-1] == "T-1003" and len(sc) == 3 and sc == sorted(sc, reverse=True) and all(0 < x <= 1 for x in sc),
          f"vector: similar() to a text ranks the rail tickets above the clock ticket {got} {r.get('error')}")
    got, r = await rows('SELECT ?t WHERE { ?t a ce:Ticket ; ce:status "open" . FILTER(quadra:similar(?t, "clock frequency overshoots when busy") > 0.5) } ORDER BY DESC(quadra:similar(?t, "clock frequency overshoots when busy"))')
    check([x[0].rsplit("/", 1)[1] for x in got][:1] == ["T-1003"] and all(x[0].rsplit("/", 1)[1] != "T-1002" for x in got),
          f"vector: triple patterns and similar() filter and order in one query {got} {r.get('error')}")
    got, r = await rows("SELECT ?t ?s WHERE { ?t a ce:Ticket . FILTER(?t != t:T-1001) BIND(quadra:similar(?t, t:T-1001) AS ?s) } ORDER BY DESC(?s)")
    check([x[0].rsplit("/", 1)[1] for x in got] == ["T-1002", "T-1003"], f"vector: similar() between two terms ranks the related ticket first {got} {r.get('error')}")
    got, r = await rows('SELECT ?s WHERE { BIND("x" AS ?q) BIND(quadra:similar(t:T-1001, ?q) AS ?s) }')
    check(not r.get("error") and got == [[None]], f"vector: a text without an embedding leaves the score unbound {got} {r.get('error')}")
    q = SIM_PFX + 'SELECT ?t WHERE { ?t a ce:Ticket ; ce:severity ?v . FILTER(quadra:similar(?t, "rail") > 0.1) }'
    pr = subprocess.run([quadra_bin(), "--db", T.db, "--schema", "dgs_ce", "--config", os.path.join(ROOT, "examples/two-teams/ce.yaml"), "sql", q], capture_output=True, env=T.env)
    head, sql = (b"0 " if pr.returncode == 0 else b"1 "), pr.stdout.decode()
    check(head.startswith(b"0 ") and "quadra_similar(" in sql and "quad" in sql and ";" not in sql.strip().rstrip(";"),
          f"vector: the translation emits one SQL statement joining quads with quadra_similar() {head} {sql[:200]}")
    before = (await j(await ce.get("/api/embeddings"))).get("terms", 0)
    ttl = (f"@prefix ce: <{CEO}> . @prefix t: <{TK}> . @prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> . @prefix up: <https://example.org/onto/upper#> .\n"
           't:T-2001 a ce:Ticket ; rdfs:label "Fan speed stuck at maximum after resume" ; ce:severity ce:Low ; ce:status "open" ;\n'
           '  up:observedIn <https://example.org/data/firmware/release/1.2.4> ; ce:hasLog <https://example.org/data/ce/log/L-2001> .\n')
    r = await ce.post("/api/load?graph=tickets", content=ttl.encode(), headers={"Content-Type": "text/turtle"})
    ld = await j(r)
    st = {}
    for _ in range(200):
        st = await j(await ce.get("/api/embeddings"))
        if st.get("terms", 0) > before:
            break
        await asyncio.sleep(0.05)
    got, rq = await rows('SELECT ?t WHERE { ?t a ce:Ticket } ORDER BY DESC(quadra:similar(?t, "cooling fan runs at full speed")) LIMIT 1')
    check(r.status_code == 201 and ld.get("adds") == 6 and st.get("terms", 0) > before and [x[0].rsplit("/", 1)[1] for x in got] == ["T-2001"],
          f"vector: terms from a bulk load get embedded by the background queue {r.status_code} {str(ld)[:200]} {before} {st} {got}")
    await ce.post("/api/admin/reset", json={"mark": "seed"})
    r = await j(await T.A.as_("dev-fw-lead").post("/api/query", json={"query": "PREFIX quadra: <urn:quadra:> SELECT ?s WHERE { BIND(quadra:similar(<urn:x>, \"rail\") AS ?s) }"}))
    check(not r.get("error") and r.get("rows") == [[None]], f"vector: a term without an embedding leaves the score unbound {r}")
    d = json.loads(subprocess.run(["docker", "compose", "config", "--format", "json"], cwd=ROOT, capture_output=True, text=True).stdout or "{}") if shutil.which("docker") else {}
    sv = d.get("services", {})
    check(sv.get("postgres", {}).get("image", "").startswith("pgvector/pgvector:") and "QUADRA_EMBED_MODEL" in sv.get("ce", {}).get("environment", {}),
          f"vector: compose runs Postgres with pgvector and passes the embedding model {sv.get('postgres', {}).get('image')}")


async def run_teams(groups, db, port):
    T = Teams(db, port)
    seeded = False
    try:
        t = time.monotonic()
        seeded = await T.start()
        print(f"teams setup {time.monotonic() - t:.1f}s{' (seeded)' if seeded else ''}, firmware {T.fw}, ce {T.ce}", flush=True)
        first = [g for g in ("ontology", "catalog", "federate", "teamui", "wb", "teammcp", "deploy", "vector") if g in groups]
        fns = {"vector": g_vector, "ontology": g_ontology, "catalog": g_catalog, "federate": g_federate, "teamui": g_teamui, "wb": g_wb, "teammcp": g_teammcp, "deploy": g_deploy,
               "graphs": g_graphs, "pin": g_pin}
        for g in first:
            t = time.monotonic()
            try:
                await fns[g](T)
            except Exception as e:
                import traceback
                check(False, f"group {g} raised {type(e).__name__}: {str(e)[:300]} at {[f.lineno for f in traceback.extract_tb(e.__traceback__) if f.filename.endswith('pilot.py')][-1:]}")
            print(f"group {g} {time.monotonic() - t:.1f}s", flush=True)
        last = [g for g in ("graphs", "pin") if g in groups]
        if last:
            t = time.monotonic()
            res = await asyncio.gather(*[fns[g](T) for g in last], return_exceptions=True)
            for g, r in zip(last, res):
                if isinstance(r, Exception):
                    import traceback
                    check(False, f"group {g} raised {type(r).__name__}: {str(r)[:300]} at {[f.lineno for f in traceback.extract_tb(r.__traceback__) if f.filename.endswith('pilot.py')][-1:]}")
            print(f"groups {','.join(last)} {time.monotonic() - t:.1f}s", flush=True)
    finally:
        await T.close()
    return seeded


COMP = "https://example.org/fw/component/"
SHP = "https://example.org/fw/shapes/"
BULK_N = 20000
BULK_SHAPES = f"""@prefix sh: <http://www.w3.org/ns/shacl#> .
@prefix comp: <{COMP}> .
@prefix shapes: <{SHP}> .
@prefix xsd: <http://www.w3.org/2001/XMLSchema#> .
shapes:WidgetShape a sh:NodeShape ; sh:targetClass comp:Widget ;
  sh:property [ sh:path comp:name ; sh:minCount 1 ; sh:maxCount 1 ] ;
  sh:property [ sh:path comp:size ; sh:datatype xsd:integer ] ;
  sh:property [ sh:path comp:part ; sh:class comp:Part ] ;
  sh:property [ sh:path comp:code ; sh:pattern "^W-[0-9]+$" ] .
"""
RDF_T = "<http://www.w3.org/1999/02/22-rdf-syntax-ns#type>"
XINT = "http://www.w3.org/2001/XMLSchema#integer"


def bulk_data(d):
    os.makedirs(d, exist_ok=True)
    p = os.path.join(d, "widgets.nt")
    with open(p, "w") as f:
        for k in range(100):
            f.write(f"<{COMP}P-{k}> {RDF_T} <{COMP}Part> .\n")
        for i in range(BULK_N):
            w = f"<{COMP}W-{i}>"
            f.write(f'{w} {RDF_T} <{COMP}Widget> .\n{w} <{COMP}name> "Widget {i}" .\n{w} <{COMP}size> "{i % 97}"^^<{XINT}> .\n'
                    f'{w} <{COMP}code> "W-{i}" .\n{w} <{COMP}part> <{COMP}P-{i % 100}> .\n')
    files = {"shapes.ttl": BULK_SHAPES,
             "bad.ttl": f"""@prefix comp: <{COMP}> .
comp:W-bad1 a comp:Widget ; comp:size "big" ; comp:code "X-1" .
comp:W-bad2 a comp:Widget ; comp:name "Two" ; comp:name "Zwei" ; comp:part comp:W-0 .
""",
             "syntax.ttl": f"@prefix comp: <{COMP}> .\ncomp:W-x comp:name \"open\n",
             "a.ttl": f"@prefix comp: <{COMP}> .\ncomp:K-1 a comp:Part ; comp:name \"Part one\"@en .\ncomp:K-2 a comp:Part .\ncomp:K-3 a comp:Part ; comp:name \"Größe ✓\" .\n",
             "b.ttl": f"@prefix comp: <{COMP}> .\ncomp:K-1 a comp:Part ; comp:name \"Part one\"@en .\ncomp:K-4 a comp:Part .\n"}
    for n, t in files.items():
        with open(os.path.join(d, n), "w") as f:
            f.write(t)
    return p


def rss_kb(pid):
    r = subprocess.run(["ps", "-o", "rss=", "-p", str(pid)], capture_output=True, text=True)
    return int(r.stdout.strip() or 0)


class Bulk:
    def __init__(self, db, port):
        self.db = db
        self.port = free_port(port)
        self.base = f"http://127.0.0.1:{self.port}"
        self.dir = os.path.join(SHOTS, "bulk")
        self.env = dict(os.environ, ONTO_PG_URL=db, ONTO_SCHEMA="pilot_bulk", ONTO_CONFIG=os.path.join(ROOT, FIXTURE_CONFIG))
        self.proc = None

    async def cli(self, *args):
        return await asyncio.to_thread(subprocess.run, cli_cmd("--schema", "pilot_bulk", *args), cwd=ROOT, env=self.env,
                                       capture_output=True, text=True)

    async def start(self):
        self.nt = await asyncio.to_thread(bulk_data, self.dir)
        r = await self.cli("init", "--reset")
        check(r.returncode == 0, f"bulk: init scratch schema {r.stderr[-300:]}")
        self.proc = subprocess.Popen(cli_cmd("--schema", "pilot_bulk", "serve", "--port", str(self.port)), cwd=ROOT, env=self.env,
                                     stdout=open(os.path.join(SHOTS, "server-bulk.log"), "w"), stderr=subprocess.STDOUT)
        if not await wait_http(self.base + "/api/login/fixtures", self.proc):
            raise RuntimeError("bulk server did not start " + open(os.path.join(SHOTS, "server-bulk.log")).read()[-500:])
        self.A = Api(self.base)
        self.c = self.A.as_("dev-admin")
        gs = (await j(await self.c.get("/api/graphs"))).get("graphs") or (await j(await self.c.get("/api/graphs"))).get("items") or []
        self.giri = {g["key"]: g["iri"] for g in gs if isinstance(g, dict) and "key" in g and "iri" in g}

    async def close(self):
        if getattr(self, "A", None):
            await self.A.close()
        if self.proc:
            self.proc.terminate()
            try:
                self.proc.wait(5)
            except subprocess.TimeoutExpired:
                self.proc.kill()

    async def count(self, q):
        r = await self.c.post("/sparql", content=q, headers={"Content-Type": "application/sparql-query", "Accept": "application/sparql-results+json"})
        b = r.json()["results"]["bindings"]
        return int(b[0]["n"]["value"]) if b else None


async def g_bulk(B):
    c = B.c
    r = await B.cli("load", "--help")
    check(r.returncode == 0 and "--replace" in r.stdout and "--graph" in r.stdout, "bulk: load --help lists --graph and --replace")
    with open(os.path.join(B.dir, "shapes.ttl"), "rb") as f:
        r = await c.post("/api/load?graph=core/shapes", content=f.read(), headers={"Content-Type": "text/turtle"})
    sh = await j(r)
    check(r.status_code == 201 and sh.get("applied") and sh.get("adds", 0) >= 14, f"bulk: API load of the shapes graph {r.status_code} {str(sh)[:300]}")
    t = time.monotonic()
    r = await B.cli("load", B.nt, "--graph", "hw/power")
    wall = time.monotonic() - t
    res = json.loads(r.stdout.strip().splitlines()[-1]) if r.returncode == 0 and r.stdout.strip() else {}
    want = BULK_N * 5 + 100
    ok = check(res.get("applied") and res.get("statements") == want and res.get("adds") == want and res.get("retires") == 0,
               f"bulk: CLI load of {want} quads applies as one version {r.stdout[-300:]} {r.stderr[-300:]}")
    if ok:
        ms = res["ms"]
        B.rate = want / (ms["total"] / 1000)
        print(f"  bulk load: {want} quads, engine {ms['total'] / 1000:.2f}s (parse {ms['parse']}ms, write {ms['write']}ms, shacl {ms['check']}ms) "
              f"= {B.rate:,.0f} quads/s; ix {ms.get('index', 0)}ms; CLI wall {wall:.2f}s = {want / wall:,.0f} quads/s", flush=True)
    import psycopg
    with psycopg.connect(B.db, autocommit=True) as db:
        row = db.execute("""select c.action, jsonb_array_length(c.edits), c.adds, c.edit_hash, m.kind, m.adds, v.adds, encode(ch.edit_hash, 'hex'),
                                   (select count(*) from pilot_bulk.feed f where f.version = v.id), (select count(*) from pilot_bulk.edit e where e.version = v.id),
                                   (select count(*) from pilot_bulk.import_version i where i.version = v.id), c.params->>'source'
                            from pilot_bulk.cs c join pilot_bulk.vmeta m on m.cs = c.id join pilot_bulk.version v on v.id = m.version
                            join pilot_bulk.changeset ch on ch.id = v.id where c.applied_version = %s""", (res.get("version", -1),)).fetchone()
        esize, erows = db.execute("select pg_total_relation_size('pilot_bulk.edit'), (select count(*) from pilot_bulk.edit)").fetchone()
    print(f"  edit log after a {want}-quad import: {erows} rows, {esize / 1024:.0f} KB", flush=True)
    check(row and row[0] == "bulkLoad" and row[1] == 0 and row[2] == want and row[3] == res.get("hash") and row[4] == "load" and row[5] == want
          and row[6] == want and row[7] == res.get("hash") and row[8] == 1 and row[9] == 0 and row[10] == 1 and (row[11] or "").endswith(".nt"),
          f"bulk: one history entry with counts, source and the streamed hash, and no per-quad edit rows {row}")
    v = res.get("version", -1)
    im = await j(await c.get("/api/imports?kind=quads"))
    top = (im.get("items") or [{}])[0]
    check(top.get("version") == v and top.get("adds") == want and top.get("retires") == 0 and top.get("source", "").endswith(".nt") and top.get("author") == "cli"
          and top.get("rows") == f"/api/diff?from={v - 1}&to={v}", f"bulk: /api/imports lists the import as one entry {str(top)[:300]}")
    df = await j(await c.get(f"/api/diff?from={v - 1}&to={v}&size=3"))
    check(len(df.get("items") or []) == 3 and df.get("next"), f"bulk: the import's rows page through /api/diff from the data {str(df)[:300]}")
    hi = await j(await c.get(f"/api/terms/history?iri={urllib.parse.quote(COMP + 'W-19999')}"))
    check([x.get("version") for x in hi.get("items", [])][:1] == [v] and (hi.get("items") or [{}])[0].get("adds") == 5,
          f"bulk: term history shows the import with the term's adds {str(hi)[:300]}")
    vs = await j(await c.get("/api/versions?size=1"))
    top = (vs.get("items") or [{}])[0]
    check(top.get("action") == "bulkLoad" and top.get("adds") == want and top.get("kind") == "load", f"bulk: versions list shows the load {top}")
    n = await B.count(f"SELECT (COUNT(?w) AS ?n) WHERE {{ ?w a <{COMP}Widget> }}")
    check(n == BULK_N, f"bulk: SPARQL sees every loaded widget {n}")
    s = await j(await c.get("/api/search?q=W-19999"))
    check(any(i.get("iri") == f"{COMP}W-19999" for i in s.get("items", [])), f"bulk: the term index catches up with the load {[i.get('iri') for i in s.get('items', [])][:3]}")
    r = await B.cli("load", B.nt, "--graph", "hw/power")
    again = json.loads(r.stdout.strip().splitlines()[-1]) if r.returncode == 0 and r.stdout.strip() else {}
    check(again.get("applied") and again.get("adds") == 0 and again.get("hash") == res.get("hash"), f"bulk: reloading the same file adds nothing and hashes the same {str(again)[:200]}")
    head = (await j(await c.get("/api/versions/head"))).get("version")
    with open(os.path.join(B.dir, "bad.ttl"), "rb") as f:
        r = await c.post("/api/load?graph=hw/power", content=f.read(), headers={"Content-Type": "text/turtle"})
    bad = await j(r)
    det = ((bad.get("checks") or [{}])[0]).get("details") or []
    kinds = sorted({(d.get("focus_iri", "").rsplit("/", 1)[-1], d.get("kind")) for d in det})
    check(r.status_code == 422 and kinds == [("W-bad1", "datatype"), ("W-bad1", "minCount"), ("W-bad1", "pattern"), ("W-bad2", "class"), ("W-bad2", "maxCount")],
          f"bulk: SHACL in SQL rejects the load with each violation {r.status_code} {kinds} {str(bad)[:300]}")
    head2 = (await j(await c.get("/api/versions/head"))).get("version")
    n = await B.count(f"SELECT (COUNT(*) AS ?n) WHERE {{ <{COMP}W-bad2> ?p ?o }}")
    check(head2 == head and n == 0, f"bulk: a rejected load rolls back {head} {head2} {n}")
    with open(os.path.join(B.dir, "syntax.ttl"), "rb") as f:
        r = await c.post("/api/load?graph=hw/power", content=f.read(), headers={"Content-Type": "text/turtle"})
    check(r.status_code == 400 and "syntax error" in r.text, f"bulk: a syntax error rejects the load {r.status_code} {r.text[:200]}")
    r = await B.cli("load", os.path.join(B.dir, "a.ttl"), "--graph", "source/moda-code")
    a1 = json.loads(r.stdout.strip().splitlines()[-1]) if r.stdout.strip() else {}
    r = await B.cli("load", os.path.join(B.dir, "b.ttl"), "--graph", "source/moda-code", "--replace")
    b1 = json.loads(r.stdout.strip().splitlines()[-1]) if r.stdout.strip() else {}
    check(a1.get("adds") == 5 and b1.get("adds") == 1 and b1.get("retires") == 3, f"bulk: --replace retires what the new file leaves out {str(a1)[:120]} {str(b1)[:160]}")
    dc = await j(await c.get(f"/api/diff/count?from={b1.get('version', 0) - 1}&to={b1.get('version', 0)}"))
    check(dc.get("adds") == 1 and dc.get("retires") == 3, f"bulk: a replace import's adds and retires come from the data {dc}")
    av = a1.get("version", -1)
    with psycopg.connect(B.db, autocommit=True) as db:
        db.execute("delete from pilot_bulk.import_version where version = %s", (av,))
        db.execute("""insert into pilot_bulk.edit (changeset, version, op, quad, g, s, p, o)
                      select %(v)s, %(v)s, 1, id, g, s, p, o from pilot_bulk.quad_head where added_in = %(v)s
                      union all select %(v)s, %(v)s, 1, id, g, s, p, o from pilot_bulk.quad_hist where added_in = %(v)s""", {"v": av})
        legacy = db.execute("select count(*) from pilot_bulk.edit where version = %s", (av,)).fetchone()[0]
    r = await B.cli("init")
    with psycopg.connect(B.db, autocommit=True) as db:
        left, iv = db.execute("select (select count(*) from pilot_bulk.edit where version = %(v)s), (select count(*) from pilot_bulk.import_version where version = %(v)s)",
                              {"v": av}).fetchone()
    dc = await j(await c.get(f"/api/diff/count?from={av - 1}&to={av}"))
    check(legacy == 5 and r.returncode == 0 and left == 0 and iv == 1 and dc.get("adds") == 5,
          f"bulk: startup compacts per-row edit entries of earlier imports into one import entry {legacy} {left} {iv} {dc} {r.stderr[-200:]}")
    gi = B.giri.get("source/moda-code", "")
    old = await B.count(f"SELECT (COUNT(*) AS ?n) WHERE {{ GRAPH <{gi}> {{ ?s ?p ?o }} }}")
    r = await c.post(f"/sparql?version={a1.get('version')}", content=f"SELECT (COUNT(*) AS ?n) WHERE {{ GRAPH <{gi}> {{ ?s ?p ?o }} }}",
                     headers={"Content-Type": "application/sparql-query", "Accept": "application/sparql-results+json"})
    was = int(r.json()["results"]["bindings"][0]["n"]["value"]) if r.status_code == 200 else None
    check(old == 3 and was == 5, f"bulk: retired quads stay queryable as of the earlier version {old} {was}")
    nq = os.path.join(B.dir, "q.nq")
    with open(nq, "w") as f:
        f.write(f'<{COMP}K-9> {RDF_T} <{COMP}Part> <{B.giri.get("hw/power", "")}> .\n')
    r = await B.cli("load", nq)
    q1 = json.loads(r.stdout.strip().splitlines()[-1]) if r.stdout.strip() else {}
    with open(nq, "w") as f:
        f.write(f'<{COMP}K-8> {RDF_T} <{COMP}Part> <https://example.org/elsewhere> .\n')
    r = await B.cli("load", nq)
    q2 = json.loads(r.stdout.strip().splitlines()[-1]) if r.stdout.strip() else {}
    check(q1.get("adds") == 1 and "outside its target graphs" in (q2.get("error") or ""), f"bulk: N-Quads keep their graph and only configured graphs take writes {str(q1)[:120]} {q2}")
    r = await B.A.as_("dev-contributor").post("/api/load?graph=hw/power", content=b"<urn:a> <urn:b> <urn:c> .", headers={"Content-Type": "application/n-triples"})
    check(r.status_code == 403, f"bulk: only the board bulk-loads {r.status_code}")
    pg = B.giri.get("hw/power", "")
    up = (f'INSERT {{ GRAPH <{pg}> {{ ?w <{COMP}tag> "t" }} }} WHERE {{ ?w a <{COMP}Widget> }} ; '
          f'INSERT DATA {{ GRAPH <{pg}> {{ <{COMP}Z-zzzzz> a <{COMP}Widget> }} }}')
    r = await c.post("/api/validate", json={"action": "sparqlUpdate", "params": {"update": up}})
    v = await j(r)
    shc = next((x for x in v.get("checks", []) if x.get("name") == "SHACL"), {})
    foc = [d.get("focus_iri") for d in shc.get("details", [])]
    check(shc.get("state") == "failure" and foc == [f"{COMP}Z-zzzzz"], f"bulk: change-set SHACL checks every subject past 2,000 {shc.get('summary')} {foc[:3]}")


async def g_stream(B):
    c = B.c
    sel = f"SELECT ?w ?name WHERE {{ ?w a <{COMP}Widget> ; <{COMP}name> ?name }}"
    hq = {"Content-Type": "application/sparql-query"}
    r = await c.post("/sparql", content=sel, headers=dict(hq, Accept="application/sparql-results+json"))
    b = r.json()["results"]["bindings"] if r.status_code == 200 else []
    check(r.headers.get("x-onto-streamed") == "1" and len(b) == BULK_N and b[0]["w"]["type"] == "uri",
          f"stream: SPARQL JSON returns all {BULK_N} rows past the 10,000-row page {r.status_code} {len(b)} {r.text[:200]}")
    r = await c.post("/sparql", content=sel, headers=dict(hq, Accept="text/csv"))
    lines = r.text.split("\r\n")
    check(lines[0] == "w,name" and len([x for x in lines if x]) == BULK_N + 1, f"stream: CSV streams every row {lines[:2]} {len(lines)}")
    r = await c.post("/sparql", content=sel, headers=dict(hq, Accept="text/tab-separated-values"))
    lines = r.text.split("\n")
    check(lines[0] == "?w\t?name" and len([x for x in lines if x]) == BULK_N + 1, f"stream: TSV streams every row {lines[:2]}")
    r = await c.post("/sparql", content=sel + " LIMIT 5", headers=dict(hq, Accept="application/sparql-results+xml"))
    import xml.etree.ElementTree as ET
    try:
        n = len(ET.fromstring(r.content).findall(".//{http://www.w3.org/2005/sparql-results#}result"))
    except ET.ParseError:
        n = -1
    check(n == 5, f"stream: SPARQL XML parses {n} {r.text[:200]}")
    r = await c.post("/sparql", content=f"ASK {{ <{COMP}W-7> a <{COMP}Widget> }}", headers=dict(hq, Accept="application/sparql-results+json"))
    check(r.status_code == 200 and r.json().get("boolean") is True, f"stream: ASK answers true {r.text[:200]}")
    r = await c.post("/sparql", content=f"ASK {{ <{COMP}W-x> a <{COMP}Widget> }}", headers=dict(hq, Accept="text/csv"))
    check(r.text == "false\n", f"stream: ASK as CSV answers false {r.text[:50]}")
    one = f"CONSTRUCT {{ ?w ?p ?o }} WHERE {{ VALUES ?w {{ <{COMP}W-3> <{COMP}W-4> }} ?w ?p ?o }}"
    import rdflib
    got = {}
    for acc, fmt in (("text/turtle", "turtle"), ("application/n-triples", "nt"), ("application/n-quads", "nquads"), ("application/ld+json", "json-ld")):
        r = await c.post("/sparql", content=one, headers=dict(hq, Accept=acc))
        try:
            got[fmt] = len(rdflib.Dataset().parse(data=r.text, format=fmt)) if fmt in ("nquads", "json-ld") else len(rdflib.Graph().parse(data=r.text, format=fmt))
        except Exception as e:
            got[fmt] = f"{type(e).__name__}: {str(e)[:80]}"
    check(all(v == 10 for v in got.values()), f"stream: CONSTRUCT parses as Turtle, N-Triples, N-Quads and JSON-LD {got}")
    exp = f"CONSTRUCT {{ ?s ?p ?o }} WHERE {{ GRAPH <{B.giri.get('hw/power', '')}> {{ ?s ?p ?o }} }}"
    base = rss_kb(B.proc.pid)
    peak = [base]
    stop = asyncio.Event()

    async def sample():
        while not stop.is_set():
            peak[0] = max(peak[0], await asyncio.to_thread(rss_kb, B.proc.pid))
            await asyncio.sleep(0.01)

    st = asyncio.ensure_future(sample())
    t = time.monotonic()
    n = size = 0
    async with httpx.AsyncClient(base_url=B.base, headers={"Authorization": "Bearer dev-admin", "Accept-Encoding": "identity"}, timeout=120) as cl:
        async with cl.stream("POST", "/sparql", content=exp, headers=dict(hq, Accept="application/n-triples")) as r:
            async for chunk in r.aiter_bytes():
                size += len(chunk)
                n += chunk.count(b"\n")
    dt = time.monotonic() - t
    stop.set()
    await st
    want = BULK_N * 5 + 101
    grow = (peak[0] - base) / 1024
    print(f"  stream export: {n} triples, {size / 1e6:.1f} MB in {dt:.2f}s ({n / dt:,.0f} triples/s); server RSS {base / 1024:.0f} MB -> peak {peak[0] / 1024:.0f} MB (+{grow:.1f} MB)", flush=True)
    check(n == want and grow < max(24.0, size / 1e6 / 4), f"stream: a {n}-triple CONSTRUCT export streams with flat server memory (+{grow:.1f} MB for {size / 1e6:.1f} MB)")
    r = await c.post("/api/query", json={"query": sel, "size": 100, "page": 2})
    u = await j(r)
    check(u.get("truncated") is True and u.get("total") == 10000 and len(u.get("rows", [])) == 100 and u.get("page") == 2,
          f"stream: the UI query keeps its 10,000-row cap and pages {u.get('total')} {u.get('truncated')} {len(u.get('rows', []))}")
    r = await c.post("/sparql", content=sel, headers=hq)
    check(r.headers.get("x-onto-truncated") == "1" and "x-onto-streamed" not in r.headers, f"stream: clients without a SPARQL Accept keep the capped answer {dict(r.headers)}")


async def run_bulk(groups, db, port):
    B = Bulk(db, port)
    try:
        t = time.monotonic()
        await B.start()
        print(f"bulk setup {time.monotonic() - t:.1f}s, server {B.base}", flush=True)
        for g, fn in (("bulk", g_bulk), ("stream", g_stream)):
            if g not in groups and not (g == "bulk" and "stream" in groups):
                continue
            t = time.monotonic()
            try:
                await fn(B)
            except Exception as e:
                import traceback
                check(False, f"group {g} raised {type(e).__name__}: {str(e)[:300]} at {[f.lineno for f in traceback.extract_tb(e.__traceback__) if f.filename.endswith('pilot.py')][-1:]}")
            print(f"group {g} {time.monotonic() - t:.1f}s", flush=True)
    finally:
        await B.close()


GV_FW = "https://example.org/fw/"
GV_M = "https://example.org/fw/moda/"
GV_C = "https://example.org/fw/moda/code/"
GV_R = "https://example.org/fw/component/"
GV_S = "https://example.org/fw/moda/source/"
GV_LBL = "<http://www.w3.org/2000/01/rdf-schema#label>"
RDFS_SEE = "http://www.w3.org/2000/01/rdf-schema#seeAlso"
GV_FNS = ["clk_ramp_init", "clk_ramp_step", "clk_set_target", "clk_limit_check", "clk_ramp_core", "clk_ramp_abort", "clk_ramp_done", "rail_ramp_hook",
          "clk_ramp_tick", "clk_ramp_wait", "clk_ramp_cfg", "clk_ramp_dbg"]
GV_TICKETS = 1206
GV_OBS = "SWDEV-0001"
GV_OB = "https://example.org/fw/moda/observation/SWDEV-0001/"
GV_LT = "https://example.org/fw/moda/ticket/LT-4952"
GV_LT_T = "'Assertion Failed' popup observed intermittently during first launch for Module A power-up sequence: The Long Title Edition"
GV_LT_C = ("The memory allocation related issue observed in Module A on the first launch, though the board recovers by ignoring the popup. "
           "The repro rate is 2/5 for each fresh image download. The issue is not observed from the second boot once the shader cache is warm. "
           "Observed on mobile platforms (verified with board rev B, rev C and rev D). Not observed on desktop platforms with discrete graphics.")
GV_LT_SMALL = [("observedTicket", "in", 4), ("used", "out", 2), ("placedTicket", "in", 2), ("linkFrom", "out", 1), ("reportingTicket", "in", 1), ("commentOn", "in", 1)]
GV_LT_BIG = ["relatedTo", "blocks", "duplicates", "mentions", "attachedLog", "testedOn", "assignedTeam", "linkedChange"]
GV_LT_WORDS = ["Observation Application", "Program", "Regression", "Event", "Handoff", "Build", "Sighting", "Review"]


def gv_data(d):
    os.makedirs(d, exist_ok=True)
    fw = lambda x: f"<{GV_FW}{x}>"
    m = lambda x: f"<{GV_M}{x}>"
    c = lambda x: f"<{GV_C}{x}>"
    r = lambda x: f"<{GV_R}{x}>"
    sp = lambda x: f"<{GV_S}{x}>"
    lit = lambda x: '"' + str(x) + '"'
    out = {"feature/moda": [], "source/moda-code": [], "hw/power": [], "source/moda-docs": []}
    def t(g, s, p, o):
        out[g].append(f"{s} {p} {o} .")
    T = RDF_T
    t("feature/moda", m("module-a"), T, fw("Module"))
    t("feature/moda", m("module-a"), GV_LBL, lit("Module A"))
    fa = m("feature-a")
    t("feature/moda", fa, T, fw("Feature"))
    t("feature/moda", fa, GV_LBL, lit("Feature A"))
    t("feature/moda", fa, "<http://www.w3.org/2000/01/rdf-schema#comment>", lit("Clock ramp"))
    t("feature/moda", fa, fw("partOf"), m("module-a"))
    t("feature/moda", fa, fw("owner"), lit("Power team"))
    for i in range(30):
        f = m(f"feature-{i:02d}")
        t("feature/moda", f, T, fw("Feature"))
        t("feature/moda", f, GV_LBL, lit(f"Feature {i:02d}"))
        t("feature/moda", f, fw("partOf"), m("module-a"))
        for k in range(6):
            fn = c(f"fn_{i:02d}_{k}")
            t("source/moda-code", fn, T, fw("Function"))
            t("source/moda-code", fn, GV_LBL, lit(f"fn_{i:02d}_{k}"))
            t("feature/moda", f, fw("implementedBy"), fn)
            t("source/moda-code", fn, fw("calls"), c(f"fn_{(i + 1) % 30:02d}_{(k + 1) % 6}"))
    for i, n in enumerate(GV_FNS):
        fn = c(n)
        t("source/moda-code", fn, T, fw("Function"))
        t("source/moda-code", fn, GV_LBL, lit(n))
        t("source/moda-code", fn, fw("file"), lit("src/power/rail_ctrl.c"))
        t("source/moda-code", fn, fw("line"), lit(100 + i * 28))
        t("source/moda-code", fn, fw("owner"), lit("Power team"))
        t("feature/moda", fa, fw("implementedBy"), fn)
        for k in range(i % 4):
            t("source/moda-code", fn, fw("calls"), c(GV_FNS[(i + k + 1) % len(GV_FNS)]))
    step = c("clk_ramp_step")
    regs = ["RAMP_CTRL", "RAMP_STEP", "CLK_STATUS", "CLK_DIV", "CLK_SRC", "PLL_LOCK", "VOLT_TGT", "RAIL_EN", "RAMP_LIM"]
    for i, n in enumerate(regs):
        rg = r(n)
        t("hw/power", rg, T, fw("Register"))
        t("hw/power", rg, GV_LBL, lit(n))
        t("hw/power", rg, fw("address"), lit(f"0x{0x1A0 + i * 4:X}"))
        t("hw/power", rg, fw("width"), lit(32))
        t("source/moda-code", step if i < 3 else c(GV_FNS[i % len(GV_FNS)]), fw("writes"), rg)
    for n in regs[3:9]:
        t("source/moda-code", step, fw("reads"), r(n))
    for k in range(14):
        t("source/moda-code", step, fw("calls"), c(f"fn_{k:02d}_{k % 6}"))
    for k in range(9):
        t("source/moda-code", c(f"fn_{k + 10:02d}_{k % 6}"), fw("calls"), step)
    for n in ("4.2", "4.3", "7.1"):
        s_ = sp("spec-" + n.replace(".", "-"))
        t("source/moda-docs", s_, T, fw("SpecSection"))
        t("source/moda-docs", s_, GV_LBL, lit("Spec " + n))
        t("feature/moda", fa, "<http://www.w3.org/ns/prov#wasDerivedFrom>", s_)
    for k in range(41):
        dd = sp(f"doc-{k:02d}")
        t("source/moda-docs", dd, T, fw("Document"))
        t("source/moda-docs", dd, GV_LBL, lit(f"Doc {k:02d}"))
        t("feature/moda", fa, "<http://www.w3.org/2000/01/rdf-schema#seeAlso>", dd)
    for k in range(GV_TICKETS):
        tk = m(f"ticket/T-{1000 + k}")
        t("feature/moda", tk, T, fw("Ticket"))
        t("feature/moda", tk, GV_LBL, lit(f"T-{1000 + k}"))
        t("feature/moda", tk, fw("affects"), fa)
        t("feature/moda", tk, fw("affects"), m(f"feature-{k % 30:02d}"))
        if k < 38:
            t("feature/moda", tk, fw("affects"), step)
    ot = m("ticket/" + GV_OBS)
    t("feature/moda", ot, T, fw("Ticket"))
    t("feature/moda", ot, GV_LBL, lit(GV_OBS))
    for k, (kd, kl) in enumerate((("hang", "Hang"), ("timeout", "Timeout"))):
        t("feature/moda", fw("kind/" + kd), T, fw("ObservationKind"))
        t("feature/moda", fw("kind/" + kd), GV_LBL, lit(kl))
    for k in range(4):
        ob = f"<{GV_OB}{21231 + k}>"
        t("feature/moda", ob, T, fw("Observation"))
        t("feature/moda", ob, fw("observedTicket"), ot)
        t("feature/moda", ob, fw("observationKind"), fw("kind/" + ("hang", "timeout")[k % 2]))
        t("feature/moda", ob, fw("observedValue"), lit(f"{3.2 + k / 10:.1f} ms"))
    lt = f"<{GV_LT}>"
    t("feature/moda", lt, T, fw("Ticket"))
    t("feature/moda", lt, GV_LBL, lit(GV_LT_T))
    t("feature/moda", lt, "<http://www.w3.org/2000/01/rdf-schema#comment>", lit(GV_LT_C))
    t("feature/moda", lt, fw("status"), lit("Open"))
    kk = 0
    for p_, d_, cnt in GV_LT_SMALL + [(b, "out", 30) for b in GV_LT_BIG]:
        for i in range(cnt):
            kk += 1
            x = m(f"long/{p_}-{i:02d}")
            word = GV_LT_WORDS[kk % len(GV_LT_WORDS)]
            t("feature/moda", x, T, fw(word.split()[0]))
            t("feature/moda", x, GV_LBL, lit(f"{word}: 2026-05-{1 + kk % 28:02d}T03:42:{kk % 60:02d}Z-LT-4952-{p_}-{i:02d} first launch regression after resume on board rev {chr(66 + kk % 3)}"))
            t("feature/moda", lt if d_ == "out" else x, fw(p_), x if d_ == "out" else lt)
    files = {}
    for g, lines in out.items():
        fp = os.path.join(d, g.replace("/", "-") + ".nt")
        with open(fp, "w") as f:
            f.write("\n".join(lines) + "\n")
        files[g] = fp
    return files


GV_GROUPS = ["gview", "gvnav", "gvtype"]
GV_SIZES = [(1440, 900), (1024, 768), (390, 844)]
GV_F = GV_M + "feature-a"
GV_STEP = GV_C + "clk_ramp_step"
GV_HOOD = {"in https://example.org/fw/affects": GV_TICKETS, "out http://www.w3.org/2000/01/rdf-schema#seeAlso": 41,
           "out https://example.org/fw/implementedBy": len(GV_FNS), "out http://www.w3.org/ns/prov#wasDerivedFrom": 3, "out https://example.org/fw/partOf": 1}
GV_IDLE = "() => window.__gv && !document.querySelector('#gvbody.loading, #gvstage[data-anim], #gvbusy.on, #gvpanel[data-pend], .gv-res[data-pend], .gv-uses[data-pend], #gvleg[data-pend], #gvtp[data-pend]') && ![...document.querySelectorAll('#gvcnt, [data-hn]')].some((e) => e.textContent.includes('…'))"
GV_K = lambda d, p: f"{d} {p}"


class GView:
    def __init__(self, db, port):
        self.db = db
        self.port = free_port(port)
        self.eport = free_port(self.port + 1)
        self.base = f"http://127.0.0.1:{self.port}"
        self.ebase = f"http://127.0.0.1:{self.eport}"
        self.dir = os.path.join(SHOTS, "gview")
        self.env = dict(os.environ, ONTO_PG_URL=db, ONTO_CONFIG=os.path.join(ROOT, FIXTURE_CONFIG))
        self.procs = []

    async def cli(self, schema, *args):
        return await asyncio.to_thread(subprocess.run, cli_cmd("--schema", schema, *args), cwd=ROOT, env=self.env, capture_output=True, text=True)

    async def start(self):
        files = await asyncio.to_thread(gv_data, self.dir)
        rs = await asyncio.gather(self.cli("pilot_gview", "init", "--reset"), self.cli("pilot_gview0", "init", "--reset"))
        check(all(r.returncode == 0 for r in rs), f"gview: init scratch schemas {[r.stderr[-200:] for r in rs]}")
        for g, fp in files.items():
            r = await self.cli("pilot_gview", "load", fp, "--graph", g)
            res = json.loads(r.stdout.strip().splitlines()[-1]) if r.returncode == 0 and r.stdout.strip() else {}
            check(res.get("applied"), f"gview: load {g} {r.stdout[-200:]} {r.stderr[-200:]}")
        for schema, name in (("pilot_gview", "gview"), ("pilot_gview0", "gview0")):
            log = os.path.join(SHOTS, f"server-{name}.log")
            port = self.port if name == "gview" else self.eport
            for _ in range(5):
                p = subprocess.Popen(cli_cmd("--schema", schema, "serve", "--port", str(port)), cwd=ROOT, env=self.env, stdout=open(log, "w"), stderr=subprocess.STDOUT)
                if await wait_http(f"http://127.0.0.1:{port}/api/login/fixtures", p, log=log):
                    break
                if p.poll() is None:
                    p.kill()
                port = free_port(port + 2)
            else:
                raise RuntimeError(f"{name} server did not start " + open(log).read()[-500:])
            self.procs.append(p)
            if name == "gview":
                self.port, self.base = port, f"http://127.0.0.1:{port}"
            else:
                self.eport, self.ebase = port, f"http://127.0.0.1:{port}"
        self.A = Api(self.base)
        self.c = self.A.as_("dev-admin")
        self.E = Api(self.ebase)

    async def close(self):
        for a in (getattr(self, "A", None), getattr(self, "E", None)):
            if a:
                await a.close()
        for p in self.procs:
            p.terminate()
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()

    async def count(self, text):
        r = await j(await self.c.post("/api/query", json={"query": text, "size": 1}))
        return int(r["rows"][0][0]["value"]) if r.get("rows") else None

    async def hood(self, u, ex):
        f = " && ".join(f"?x != <{e}>" for e in ex)
        q = f"SELECT ?p ?d (COUNT(DISTINCT ?x) AS ?n) WHERE {{ {{ <{u}> ?p ?x FILTER(isIRI(?x) && ?p != {RDF_T}) BIND(\"out\" AS ?d) }} UNION {{ ?x ?p <{u}> BIND(\"in\" AS ?d) }} FILTER({f}) }} GROUP BY ?p ?d"
        r = await j(await self.c.post("/api/query", json={"query": q, "size": 300}))
        return {f"{row[1]['value']} {row[0]['iri']}": int(row[2]["value"]) for row in r.get("rows", [])}


async def gv_ctx(browser, base, w, h, theme):
    ctx = await browser.new_context(viewport={"width": w, "height": h})
    ctx.set_default_timeout(8000)
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    await ctx.add_init_script(f"if (!sessionStorage.getItem('pilot-init')) {{ sessionStorage.setItem('pilot-init', '1'); localStorage.clear(); localStorage.setItem('quadra.theme', '{theme}'); }}")
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    return ctx, pg, errs


async def gv_wait(pg, after):
    await wait_ready(pg, "gv", after)
    await pg.wait_for_function(GV_IDLE)


async def gv_open(pg, base, path):
    s = await seq(pg)
    await pg.goto(base + path)
    await gv_wait(pg, 0 if s == 0 else -1)


async def gv_do(pg, fn, view="gv"):
    s = await seq(pg)
    await fn()
    if view == "gv":
        await gv_wait(pg, s)
    else:
        await wait_ready(pg, view, s)


async def gv_st(pg):
    return await pg.evaluate("window.__gv")


GV_AT_JS = """(u) => new Promise((ok) => { let last = '', n = 0; const go = () => requestAnimationFrame(() => { const cv = document.querySelector('#gvstage canvas'); const xy = QuadraGraphView.state.qg.screen(u); if (!cv || !xy) { if (++n > 600) ok(null); else go(); return; } const b = cv.getBoundingClientRect(); const x = b.left + xy[0], y = b.top + xy[1]; const k = [x, y, b.width, b.height].map(Math.round).join(','); if (k === last && document.elementFromPoint(x, y) === cv) ok([x, y]); else if (++n > 600) ok(null); else { last = k; go(); } }); go(); })"""


async def gv_click_node(pg, iri):
    xy = await pg.evaluate(GV_AT_JS, iri)
    if not xy:
        raise RuntimeError(f"node {iri} never settled on the canvas")
    await pg.mouse.click(xy[0], xy[1])


async def gv_select(pg, mode, iri):
    if mode == "a":
        await gv_do(pg, lambda: gv_click_node(pg, iri))
    elif mode == "b":
        await gv_do(pg, lambda: pg.click(f".gv-ring [data-id='{iri}']"))
    else:
        await gv_do(pg, lambda: pg.click(f".gv-cg[data-key='{GV_K('out', GV_FW + 'implementedBy')}']"))
        await gv_do(pg, lambda: pg.click(f".gv-ci[data-pick='{iri}']"))


GV_FIT_JS = """() => { const r = document.documentElement; const over = [...document.querySelectorAll('.gv *')].filter((e) => { const b = e.getBoundingClientRect(); return b.width > 0 && (b.right > innerWidth + 1 || b.left < -1) && !e.closest('.gv-cols, .gv-path, .gv-fchips, .gv-stage, .gv-res, .gv-legc'); }).map((e) => typeof e.className === 'string' ? e.className : e.tagName).slice(0, 5); return { sw: r.scrollWidth, w: innerWidth, over }; }"""


async def g_gv_mode(browser, G, mode, theme, w, h, step_edges):
    ctx, pg, errs = await gv_ctx(browser, G.base, w, h, theme)
    tag = f"gview {mode} {theme} {w}"
    try:
        await gv_open(pg, G.base, "/graph?" + urllib.parse.urlencode({"iri": GV_F, "mode": mode}))
        st = await gv_st(pg)
        check(st["mode"] == mode and st["focus"] == GV_F and await pg.locator(f".gv-modes [data-mode={mode}].on").count() == 1, f"{tag}: opens on the focus node with its mode tab on {st['mode']} {st['focus']}")
        check(await pg.get_attribute("html", "data-theme") == theme, f"{tag}: theme {theme}")
        fit = await pg.evaluate(GV_FIT_JS)
        check(fit["sw"] <= fit["w"] and not fit["over"], f"{tag}: nothing overflows the viewport {fit}")
        if mode == "c":
            got = await pg.evaluate("Object.fromEntries([...document.querySelectorAll('.gv-col.gv-nd .gv-cg')].map((b) => [b.dataset.key, +b.querySelector('.n').textContent.replace(/,/g, '')]))")
            check(got == GV_HOOD, f"{tag}: the root column counts each predicate group {got}")
        else:
            groups = {g["key"]: (g["n"], g["state"], g["shown"]) for g in st["groups"]}
            check({k: v[0] for k, v in groups.items()} == GV_HOOD, f"{tag}: predicate groups carry neighbor counts {groups}")
            aff = groups.get(GV_K("in", GV_FW + "affects"), (0, ""))
            check(aff[1] == "count", f"{tag}: the 1,206-ticket group starts collapsed to a count {aff}")
            cnt = (await pg.inner_text("#gvcnt")) if await pg.locator("#gvcnt").count() else ""
            hood = sum(GV_HOOD.values())
            check(" ".join(cnt.split()).endswith(f"of {hood:,} {'drawn' if mode == 'b' else 'nodes'}") and cnt.split()[0] == str(len([u for u in st["drawn"] if u != st["focus"]])), f"{tag}: the count shows drawn neighbors of {hood:,} {cnt!r} {len(st['drawn'])}")
            if mode == "a":
                q = await pg.evaluate("QuadraGraphView.state.qg.state()")
                ids = set(q["nodes"])
                check(f"chip:{GV_K('in', GV_FW + 'affects')}" in ids and f"chip:{GV_K('out', GV_FW + 'implementedBy')}" in ids, f"{tag}: count and +N chips are drawn {sorted(i for i in ids if i.startswith('chip:'))}")
                bx = q["box"]
                check(bx[0] >= 0 and bx[1] >= 0 and bx[2] <= q["w"] and bx[3] <= q["h"], f"{tag}: the neighborhood fits the canvas {bx} {q['w']}x{q['h']}")
            else:
                n = await pg.locator(".gv-ring [data-id]").count()
                chip = await pg.text_content(f".gv-ring .gv-chip[data-chip='{GV_K('in', GV_FW + 'affects')}']") or ""
                hops = await pg.eval_on_selector_all("[data-hn]", "els => els.map((e) => e.textContent)")
                check(n == len(st["drawn"]) and "1,206" in chip, f"{tag}: rings draw every node and a 1,206 ticket band {n} {chip!r}")
                check(hops[0] == f"{hood:,}" and hops[1:] == ["", ""], f"{tag}: hop chips count 1 hop and leave 2 and 3 hops until opened {hops}")
                await gv_do(pg, lambda: pg.click("#gvhops [data-hop='3']"))
                hops = await pg.eval_on_selector_all("[data-hn]", "els => els.map((e) => e.textContent)")
                n3 = int(hops[2].replace(",", "").rstrip("+") or 0)
                check(hops[0] == f"{hood:,}" and hops[1] == "" and n3 > hood, f"{tag}: opening 3 hops counts the 3-hop ball {hops}")
                await gv_do(pg, lambda: pg.click("#gvhops [data-hop='1']"))
        await gv_select(pg, mode, GV_STEP)
        st = await gv_st(pg)
        title = (await pg.inner_text("#gvpanel .gv-dt")) if mode != "c" or w >= 820 else (await pg.inner_text(".gv-nhead .gv-dt"))
        check(st["sel"] == GV_STEP and title == "clk_ramp_step", f"{tag}: selecting a node opens its panel {st['sel']} {title!r}")
        if w >= 820:
            tot = await pg.inner_text("#gvpanel .gv-edges .gv-sh .mono")
            check(tot == f"{step_edges:,}", f"{tag}: the panel counts the node's edges {tot} want {step_edges}")
        acts = await pg.eval_on_selector_all("#gvpanel .gv-acts .gv-btn, .gv-cbar .gv-btn", "els => els.filter((e) => e.offsetParent).map((e) => e.textContent)")
        check(acts[-4:] == ["Focus", "Expand", "Query", "Open term"], f"{tag}: Focus, Expand, Query and Open term in the panel {acts}")
        fit = await pg.evaluate(GV_FIT_JS)
        check(fit["sw"] <= fit["w"] and not fit["over"], f"{tag}: nothing overflows with the panel open {fit}")
        await pg.screenshot(path=os.path.join(SHOTS, "gv", f"{mode}-{w}-{theme}.png"))
        res = None
        if w == 1440:
            res = await pg.evaluate(WB_CONTRAST_JS)
            check(res["n"] > 0 and not res["fails"], f"{tag}: text meets WCAG AA {res['fails'][:4]}")
        check(not errs, f"{tag}: no page errors {errs[:3]}")
    finally:
        await ctx.close()


async def g_gv_labels(browser, G, theme, w, h):
    ctx, pg, errs = await gv_ctx(browser, G.base, w, h, theme)
    ot, ob = GV_M + "ticket/" + GV_OBS, GV_OB + "21231"
    want = ("Hang: 3.2 ms", "Observation", "21231")
    tag = f"gview labels {theme} {w}"
    row_js = "(e) => [e.querySelector('.nm').textContent, (e.querySelector('.gv-ty') || {}).textContent, (e.querySelector('.gv-ln') || {}).textContent]"
    try:
        await gv_open(pg, G.base, "/graph?" + urllib.parse.urlencode({"iri": ot, "mode": "c"}))
        e = await pg.evaluate("(q) => fetch('/api/graph/nb?' + q).then((r) => r.json())", urllib.parse.urlencode({"iri": ot, "p": GV_FW + "observedTicket", "dir": "in", "size": 10}))
        labs = sorted(r["x"]["label"] for r in e["rows"])
        check(labs == ["Observation · Hang: 3.2 ms", "Observation · Hang: 3.4 ms", "Observation · Timeout: 3.3 ms", "Observation · Timeout: 3.5 ms"],
              f"{tag}: unlabeled nodes get class plus kind and value labels from the server {labs}")
        await gv_do(pg, lambda: pg.click(f".gv-col.gv-nd .gv-cg[data-key='in {GV_FW}observedTicket']"))
        rows = await pg.eval_on_selector_all(".gv-col.gv-lst .gv-ci", f"els => els.map({row_js})")
        check(len(rows) == 4 and all(r[1] == "Observation" and r[2] and r[2].isdigit() and ":" in r[0] for r in rows), f"{tag}: Columns rows show kind and value, a type tag and the local name {rows}")
        await gv_do(pg, lambda: pg.click(f".gv-col.gv-lst .gv-ci[data-pick='{ob}']"))
        hd = await pg.eval_on_selector_all(".gv-col.gv-nd .gv-ct", f"els => els.map((e) => [e.querySelector('.t').textContent, (e.querySelector('.gv-ty') || {{}}).textContent])")
        check(["Hang: 3.2 ms", "Observation"] in hd, f"{tag}: the node column header shows the label and type tag {hd}")
        sel = "#gvpanel .gv-dt" if w >= 820 else ".gv-nhead .gv-dt"
        if await pg.locator(sel).count():
            dt = await pg.inner_text(sel)
            check(dt == "Hang: 3.2 ms", f"{tag}: the detail header names the node by kind and value {dt!r}")
        chips = await pg.eval_on_selector_all(".gv-path .gv-pn", f"els => els.map({row_js})")
        await pg.screenshot(path=os.path.join(SHOTS, "gv", f"labels-{w}-{theme}.png"))
        check(list(want) in [list(c) for c in chips], f"{tag}: the path chip shows label, local name and type tag {chips}")
        await gv_open(pg, G.base, "/graph?" + urllib.parse.urlencode({"iri": ot, "mode": "b"}))
        ring = await pg.eval_on_selector_all(".gv-ring .gv-n:not(.focus)", "els => els.map((e) => [e.querySelector('.nl').textContent, e.dataset.ty])")
        check(sum(1 for r in ring if r[1] == "Observation" and ("Hang: " in r[0] or "Timeout: " in r[0])) == 4, f"{tag}: Rings labels show kind and value with a type tag {ring}")
        await gv_open(pg, G.base, "/graph?" + urllib.parse.urlencode({"iri": ob, "mode": "a"}))
        txt = await pg.evaluate("() => QuadraGraphView.state.qg.state().text")
        check(txt.get(ob) == ["Hang: 3.2 ms", "Observation"] and txt.get(ot, [""])[1] == "Ticket", f"{tag}: Canvas labels carry the label and type tag {txt.get(ob)} {txt.get(ot)}")
        await gv_do(pg, lambda: pg.fill(".gv-search input", "timeout 3.5"))
        res = await pg.eval_on_selector_all(".gv-res [data-pick]", f"els => els.map({row_js})")
        check(res[:1] == [["Timeout: 3.5 ms", "Observation", "21234"]], f"{tag}: search results show the derived label with type tag and local name {res[:2]}")
        fit = await pg.evaluate(GV_FIT_JS)
        check(fit["sw"] <= fit["w"] + 1 and not fit["over"], f"{tag}: labels and tags fit the width {fit}")
        check(not errs, f"{tag}: no page errors {errs[:2]}")
    finally:
        await ctx.close()


async def g_gv_busy(browser, G, theme, w, h):
    ctx, pg, errs = await gv_ctx(browser, G.base, w, h, theme)
    tag = f"gview busy {theme} {w}"
    held, arm, got, failed = [], {"pat": None}, asyncio.Event(), []
    async def gate(route):
        if arm["pat"] and arm["pat"] in route.request.url:
            f = asyncio.get_running_loop().create_future()
            held.append((route.request.url, f))
            got.set()
            await f
        try:
            await route.continue_()
        except Exception:
            pass
    await pg.route("**/api/**", gate)
    pg.on("requestfailed", lambda r: failed.append(r.url))
    BUSY = "() => { const b = document.querySelector('#gvbusy'); if (!b) return null; const c = getComputedStyle(b); return b.classList.contains('on') && c.visibility === 'visible' && c.position === 'absolute' && +c.opacity > 0; }"
    BOX = "() => { const e = document.querySelector('#gvbody'); const r = e.getBoundingClientRect(); const v = e.querySelector('#gvstage canvas, #gvstage svg, .gv-cols'); return [Math.round(r.x), Math.round(r.y), Math.round(r.width), Math.round(r.height), e.firstElementChild ? e.firstElementChild.className : '', !!v]; }"
    def release(match=None):
        for u, f in list(held):
            if (match is None or match in u) and not f.done():
                f.set_result(None)
                held.remove((u, f))
    async def hold(what, act, pat="/api/graph/"):
        await pg.evaluate("() => QuadraGraphView.state.cache.clear()")
        b0 = await pg.evaluate(BOX)
        got.clear()
        arm["pat"] = pat
        s = await seq(pg)
        await act()
        await asyncio.wait_for(got.wait(), 8)
        on, b1 = await pg.evaluate(BUSY), await pg.evaluate(BOX)
        check(on and b1 == b0 and b1[5], f"{tag}: {what} shows the loading overlay over the current view, layout unchanged {on} {b0} {b1}")
        arm["pat"] = None
        release()
        await gv_wait(pg, s)
        check(await pg.evaluate(BUSY) is False, f"{tag}: {what} clears the loading overlay")
    async def pick(text, iri):
        await pg.fill(".gv-search input", text)
        await pg.wait_for_function("(u) => { const r = document.querySelector('.gv-res'); return r && r.dataset.pend === undefined && (r.querySelector('[data-pick]') || {}).dataset?.pick === u; }", arg=iri)
        await pg.press(".gv-search input", "Enter")
    try:
        await gv_open(pg, G.base, "/graph?" + urllib.parse.urlencode({"iri": GV_F, "mode": "a"}))
        check(await pg.evaluate(BUSY) is False, f"{tag}: idle view shows no loading overlay")
        node = next(u for u in (await gv_st(pg))["drawn"] if u != GV_F)
        await hold("node click", lambda: gv_click_node(pg, node))
        if await pg.locator("#gvrail [data-hop='2']").count():
            await hold("hop change", lambda: pg.click("#gvrail [data-hop='2']"))
        await hold("switch to Rings", lambda: pg.click(".gv-modes [data-mode=b]"))
        await hold("3-hop count chip", lambda: pg.click("#gvhops [data-hop='3']"))
        await hold("switch to Columns", lambda: pg.click(".gv-modes [data-mode=c]"))
        await hold("opening a neighbor list", lambda: pg.click(f".gv-col.gv-nd .gv-cg[data-key='in {GV_FW}affects']"))
        await hold("neighbor paging", lambda: pg.click(".gv-col.gv-lst [data-cpg][data-to='1']"))
        await hold("path chip", lambda: pg.click(".gv-path .gv-pn.root"))
        await hold("switch to Canvas", lambda: pg.click(".gv-modes [data-mode=a]"))
        await hold("search", lambda: pg.fill(".gv-search input", "Feature 0"), "/api/search")
        a, b = GV_M + "feature-03", GV_M + "feature-04"
        await hold("focus from search", lambda: pick("Feature 03", a))
        await pg.evaluate("() => QuadraGraphView.state.cache.clear()")
        got.clear()
        arm["pat"] = "/api/graph/"
        await pick("Feature 05", GV_M + "feature-05")
        await asyncio.wait_for(got.wait(), 8)
        s = await seq(pg)
        await pick("Feature 04", b)
        release(urllib.parse.quote(b, safe=""))
        arm["pat"] = None
        await pg.wait_for_function("(u) => window.__gv && window.__gv.focus === u && !document.querySelector('#gvbody.loading')", arg=b)
        release()
        await gv_wait(pg, s)
        st = await gv_st(pg)
        nm = await pg.evaluate("() => QuadraGraphView.state.model && QuadraGraphView.state.model.f.name")
        check(st["focus"] == b and nm == "Feature 04" and await pg.evaluate(BUSY) is False, f"{tag}: a stale response never overwrites the newer focus {st['focus']} {nm}")
        check(any("feature-05" in u for u in failed), f"{tag}: the superseded request is aborted {[u[-60:] for u in failed][:3]}")
        check(not errs, f"{tag}: no page errors {errs[:2]}")
    finally:
        release()
        await ctx.close()


async def g_gv_flow(browser, G):
    ctx, pg, errs = await gv_ctx(browser, G.base, 1440, 900, "dark")
    T = lambda x: GV_K("out", GV_FW + x)
    try:
        await gv_open(pg, G.base, "/graph")
        st = await gv_st(pg)
        check(bool(st["focus"]) and st["mode"] == "a", f"gview flow: with no focus the view opens on a node in Canvas {st['focus']} {st['mode']}")
        await gv_do(pg, lambda: pg.fill(".gv-search input", "clk_ramp_st"))
        first = await pg.get_attribute(".gv-res [data-pick] >> nth=0", "data-pick")
        check(first == GV_STEP, f"gview flow: node search lists matches {first}")
        await gv_do(pg, lambda: pg.press(".gv-search input", "Enter"))
        st = await gv_st(pg)
        check(st["focus"] == GV_STEP and urllib.parse.quote(GV_STEP, safe="") in pg.url, f"gview flow: Enter focuses the first match {st['focus']} {pg.url}")
        await gv_do(pg, lambda: pg.fill(".gv-search input", "zzqx"))
        check("0 matches" in await pg.inner_text(".gv-res"), "gview flow: a search with no hits shows 0 matches")
        await gv_open(pg, G.base, "/graph?" + urllib.parse.urlencode({"iri": GV_F}))
        n1 = len((await gv_st(pg))["drawn"])
        await gv_do(pg, lambda: pg.click("#gvrail [data-hop='2']"))
        st = await gv_st(pg)
        check(st["hops"] == 2 and len(st["drawn"]) > n1, f"gview flow: 2 hops adds second-hop nodes {n1} -> {len(st['drawn'])}")
        await gv_do(pg, lambda: pg.click(f"#gvleg [data-tcls='{GV_FW}Function']"))
        st = await gv_st(pg)
        fns = [u for u in st["drawn"] if u.startswith(GV_C)]
        check(st["cls"].get(GV_FW + "Function") is False and not fns, f"gview flow: turning a class off hides its nodes {fns[:3]}")
        await gv_do(pg, lambda: pg.click("#gvrail [data-dir='out']"))
        st = await gv_st(pg)
        check(all(g["state"] == "off" for g in st["groups"] if g["key"].startswith("in ")), f"gview flow: Out hides incoming groups {[(g['key'], g['state']) for g in st['groups']]}")
        for m in ("b", "c"):
            await gv_do(pg, lambda: pg.click(f".gv-modes [data-mode={m}]"))
            s2 = await gv_st(pg)
            check(s2["mode"] == m and s2["focus"] == GV_F and s2["hops"] == 2 and s2["dir"] == "out" and s2["cls"] == st["cls"], f"gview flow: switching to {m} keeps focus and filters {s2['mode']} {s2['hops']} {s2['dir']} {s2['cls']}")
        await pg.reload()
        await gv_wait(pg, 0)
        s2 = await gv_st(pg)
        check(s2["mode"] == "c" and s2["cls"] == st["cls"] and s2["focus"] == GV_F, f"gview flow: mode and filters persist across reload {s2['mode']} {s2['cls']}")
        await gv_do(pg, lambda: pg.click(".gv-modes [data-mode=a]"))
        await gv_do(pg, lambda: pg.click(f"#gvleg [data-tcls='{GV_FW}Function']"))
        await gv_do(pg, lambda: pg.click("#gvrail [data-dir='both']"))
        await gv_do(pg, lambda: pg.click("#gvrail [data-hop='1']"))
        st = await gv_st(pg)
        g = {x["key"]: x for x in st["groups"]}[T("implementedBy")]
        check(g["shown"] == 8 and g["rest"] == len(GV_FNS) - 8, f"gview flow: a group shows 8 neighbors and a +N chip {g}")
        await gv_do(pg, lambda: gv_click_node(pg, "chip:" + T("implementedBy")))
        g = {x["key"]: x for x in (await gv_st(pg))["groups"]}[T("implementedBy")]
        check(g["shown"] == len(GV_FNS) and g["rest"] == 0, f"gview flow: the +N chip draws the rest {g}")
        await gv_do(pg, lambda: gv_click_node(pg, "chip:" + GV_K("in", GV_FW + "affects")))
        st = await gv_st(pg)
        check(st["mode"] == "c" and st["cols"][-1].get("key") == GV_K("in", GV_FW + "affects"), f"gview flow: the 1,206 count chip opens the paged list {st['mode']} {st['cols']}")
        rng = await pg.inner_text(".gv-col.gv-lst .gv-colf .mono")
        size = int(rng.split("–")[1].split()[0].replace(",", ""))
        check(rng == f"1–{size} of 1,206" and size >= 8 and await pg.locator(".gv-col.gv-lst .gv-ci").count() == size, f"gview flow: the list pages 1,206 neighbors {rng!r}")
        await gv_do(pg, lambda: pg.click(".gv-col.gv-lst [data-cpg] >> nth=1"))
        rng2 = await pg.inner_text(".gv-col.gv-lst .gv-colf .mono")
        check(rng2.startswith(f"{size + 1:,}–"), f"gview flow: next page {rng2!r}")
        await gv_do(pg, lambda: pg.fill(".gv-col.gv-lst [data-cfilter]", "t-11"))
        rng3 = await pg.inner_text(".gv-col.gv-lst .gv-colf .mono")
        check(rng3.endswith("of 100"), f"gview flow: the column filter counts matches {rng3!r}")
        await gv_do(pg, lambda: pg.click(".gv-col.gv-lst .gv-ci >> nth=0"))
        st = await gv_st(pg)
        path = await pg.eval_on_selector_all(".gv-path .gv-pn .nm", "els => els.map((e) => e.textContent)")
        check(len(st["cols"]) == 3 and len(path) == 2 and path[0] == "Feature A" and path[1].startswith("T-11"), f"gview flow: picking a neighbor extends the path {path}")
        await gv_do(pg, lambda: pg.click("#gvsparql"), "wb")
        tab = await pg.inner_text("#wbtabs .wb-tab.on .nm")
        src = await pg.input_value("#wbsrc")
        check(tab.startswith("Path from") and f"<{GV_FW}affects>" in src and "?n1" in src, f"gview flow: As SPARQL opens the path query in the workbench {tab!r}")
        await gv_open(pg, G.base, "/graph?" + urllib.parse.urlencode({"iri": GV_F, "mode": "a"}))
        await gv_select(pg, "a", GV_STEP)
        await gv_do(pg, lambda: pg.click("#gvpanel [data-act=expand]"))
        st = await gv_st(pg)
        check(GV_R + "RAMP_CTRL" in st["drawn"] and {"iri": GV_STEP, "key": None} in st["exp"], f"gview flow: Expand adds the selected node's neighbors {len(st['drawn'])}")
        await gv_do(pg, lambda: pg.click(f"#gvpanel [data-ek='{T('writes')}']"))
        st = await gv_st(pg)
        check({"iri": GV_STEP, "key": T("writes")} in st["exp"], f"gview flow: an edge row expands that predicate {st['exp']}")
        await gv_do(pg, lambda: pg.click("#gvpanel [data-act=query]"), "wb")
        tab = await pg.inner_text("#wbtabs .wb-tab.on .nm")
        await pg.wait_for_selector("#wbgraph:not(.hidden)")
        check(tab == "Node code:clk_ramp_step", f"gview flow: Query opens the node in a workbench tab {tab!r}")
        check(await pg.locator(".qr-rail a[data-rail=graph]").count() == 1, "gview flow: the rail links to Graph")
        await gv_do(pg, lambda: pg.click("#wbgraph"))
        st = await gv_st(pg)
        check(st["focus"] == GV_STEP and "/graph" in pg.url, f"gview flow: the Node tab's Graph view link focuses the node {st['focus']}")
        check(not errs, f"gview flow: no page errors {errs[:3]}")
    finally:
        await ctx.close()


async def g_gv_narrow(browser, G):
    ctx, pg, errs = await gv_ctx(browser, G.base, 390, 844, "dark")
    try:
        await gv_open(pg, G.base, "/graph?" + urllib.parse.urlencode({"iri": GV_F, "mode": "a"}))
        await pg.click(".gv-fc[data-sheet=pred]")
        await pg.wait_for_selector("#gvsheet:not(.hidden) [data-pred]")
        check(await pg.locator("#gvsheet:not(.hidden) [data-pred]").count() == len(GV_HOOD), "gview narrow: the Predicates chip opens a sheet of predicate toggles")
        await gv_do(pg, lambda: pg.click(f"#gvsheet [data-pred='{GV_K('out', RDFS_SEE)}']"))
        st = await gv_st(pg)
        g = {x["key"]: x for x in st["groups"]}[GV_K("out", RDFS_SEE)]
        check(g["state"] == "show" and await pg.locator("#gvsheet:not(.hidden)").count() == 1, f"gview narrow: a sheet toggle shows the group and the sheet stays open {g}")
        await gv_do(pg, lambda: pg.click("#gvsheet [data-close]"))
        links = await pg.eval_on_selector_all(".qr-tabs .qr-l", "els => els.map((e) => e.textContent)")
        check(links == ["Workbench", "Graph", "Terms", "Review", "More"] and await pg.locator(".qr-tabs [data-rail=graph].on").count() == 1, f"gview narrow: the tab bar links the views {links}")
        await gv_do(pg, lambda: pg.click(".gv-modes [data-mode=b]"))
        check(await pg.locator(".gv-sectors.gv-sht").is_visible(), "gview narrow: Rings shows the sectors sheet")
        await gv_do(pg, lambda: pg.click(".gv-modes [data-mode=c]"))
        await gv_do(pg, lambda: pg.click(f".gv-cg[data-key='{GV_K('out', GV_FW + 'implementedBy')}']"))
        await gv_do(pg, lambda: pg.click(f".gv-ci[data-pick='{GV_STEP}']"))
        await gv_do(pg, lambda: pg.click(".gv-path [data-back]"))
        st = await gv_st(pg)
        check(len(st["cols"]) == 2 and await pg.locator(".gv-col.gv-lst").count() == 1, f"gview narrow: Back returns to the list column {st['cols']}")
        check(not errs, f"gview narrow: no page errors {errs[:3]}")
    finally:
        await ctx.close()


GV_LASTCOL_JS = "(sel) => { const c = [...document.querySelectorAll(sel)].pop(); return c ? Object.fromEntries([...c.querySelectorAll('.gv-cg')].map((b) => [b.dataset.key, +b.querySelector('.n').textContent.replace(/,/g, '')])) : null; }"
GV_PICKS_JS = "() => { const c = [...document.querySelectorAll('.gv-col.gv-lst')].pop(); return c ? { picks: [...c.querySelectorAll('[data-pick]')].map((b) => b.dataset.pick), head: +c.querySelector('.gv-hopl span:last-child').textContent.replace(/,/g, ''), foot: c.querySelector('.gv-colf .mono').textContent } : null; }"


async def g_gv_cycle(browser, G, theme, w, h):
    ctx, pg, errs = await gv_ctx(browser, G.base, w, h, theme)
    tag = f"gview cycle {theme} {w}"
    K = lambda d, p: GV_K(d, GV_FW + p)
    T0 = GV_M + "ticket/T-1000"
    F0 = GV_M + "feature-00"
    ALT = GV_C + GV_FNS[0]
    lastnd = lambda: pg.evaluate(GV_LASTCOL_JS, ".gv-col.gv-nd")
    async def path_ok(want_len):
        st = await gv_st(pg)
        nodes = [c["iri"] for c in st["cols"] if not c.get("key")]
        names = await pg.eval_on_selector_all(".gv-path .gv-pn .nm", "els => els.map((e) => e.textContent)")
        check(len(nodes) == want_len and len(set(nodes)) == len(nodes) and len(set(names)) == len(names), f"{tag}: the path holds each node once {nodes} {names}")
        return st
    try:
        await gv_open(pg, G.base, "/graph?" + urllib.parse.urlencode({"iri": GV_F, "mode": "c"}))
        await gv_do(pg, lambda: pg.click(f".gv-cg[data-key='{K('out', 'implementedBy')}']"))
        await gv_do(pg, lambda: pg.click(f".gv-ci[data-pick='{GV_STEP}']"))
        got, want = await lastnd(), await G.hood(GV_STEP, [GV_F, GV_STEP])
        check(K("in", "implementedBy") not in got and got == want, f"{tag}: the hop-2 column hides the predicate back to the focus and counts the rest {got} want {want}")
        await gv_do(pg, lambda: pg.click(f".gv-col.gv-nd[data-ci='2'] .gv-cg[data-key='{K('in', 'affects')}']"))
        L = await pg.evaluate(GV_PICKS_JS)
        check(GV_F not in L["picks"] and GV_STEP not in L["picks"] and L["head"] == want[K("in", "affects")] and L["foot"].endswith(f"of {want[K('in', 'affects')]:,}"), f"{tag}: the list leaves out path nodes and its counts match {L['head']} {L['foot']!r}")
        await gv_do(pg, lambda: pg.click(f".gv-col.gv-lst .gv-ci[data-pick='{T0}']"))
        got, want = await lastnd(), await G.hood(T0, [GV_F, GV_STEP, T0])
        check(got == want and want.get(K("out", "affects")) == 1, f"{tag}: the hop-3 column counts only nodes off the path {got} want {want}")
        await gv_do(pg, lambda: pg.click(f".gv-col.gv-nd[data-ci='4'] .gv-cg[data-key='{K('out', 'affects')}']"))
        L = await pg.evaluate(GV_PICKS_JS)
        check(L["picks"] == [F0] and L["head"] == 1, f"{tag}: the hop-3 list offers no path node {L}")
        await gv_do(pg, lambda: pg.click(f".gv-col.gv-lst .gv-ci[data-pick='{F0}']"))
        await path_ok(4)
        await pg.screenshot(path=os.path.join(SHOTS, "gv", f"cpath-{w}-{theme}.png"))
        if w == 1440 and theme == "dark":
            await gv_do(pg, lambda: pg.click("#gvsparql"), "wb")
            src = await pg.input_value("#wbsrc")
            r = await j(await G.c.post("/api/query", json={"query": src, "size": 100}))
            rows = r.get("rows") or []
            dup = [x for x in rows if len({c.get("iri") for c in x}) != len(x)]
            check("FILTER(" in src and rows and not dup, f"gview cycle: the path query returns only paths without repeats {len(rows)} rows, {len(dup)} with repeats")
            await pg.evaluate(f"() => {{ const s = JSON.parse(localStorage.getItem('quadra.gv')); s.cols = s.cols.concat([{{ iri: '{F0}', key: 'in {GV_FW}affects', page: 0 }}, {{ iri: '{T0}' }}]); localStorage.setItem('quadra.gv', JSON.stringify(s)); }}")
            await gv_open(pg, G.base, "/graph?" + urllib.parse.urlencode({"iri": GV_F, "mode": "c"}))
            await path_ok(4)
        if w >= 820:
            await gv_do(pg, lambda: pg.click(f".gv-col.gv-lst[data-ci='1'] .gv-ci[data-pick='{ALT}']"))
        else:
            for _ in range(5):
                await gv_do(pg, lambda: pg.click(".gv-path [data-back]"))
            await gv_do(pg, lambda: pg.click(f".gv-col.gv-lst .gv-ci[data-pick='{ALT}']"))
        st = await path_ok(2)
        got, want = await lastnd(), await G.hood(ALT, [GV_F, ALT])
        check(len(st["cols"]) == 3 and got == want, f"{tag}: changing an earlier pick drops later columns and recounts {len(st['cols'])} {got} want {want}")
        check(not errs, f"{tag}: no page errors {errs[:3]}")
    finally:
        await ctx.close()


async def g_gv_empty(browser, G, w, h):
    ctx, pg, errs = await gv_ctx(browser, G.ebase, w, h, "dark")
    tag = f"gview empty {w}"
    try:
        for i, m in enumerate(("a", "b", "c")):
            if i == 0:
                await gv_open(pg, G.ebase, "/graph?mode=a")
            else:
                await gv_do(pg, lambda: pg.click(f".gv-modes [data-mode={m}]"))
            st = await gv_st(pg)
            check(st["focus"] is None and st["mode"] == m and not st["drawn"], f"{tag} {m}: an empty database opens with no focus {st['focus']} {st['mode']}")
            fit = await pg.evaluate(GV_FIT_JS)
            check(fit["sw"] <= fit["w"] and not fit["over"], f"{tag} {m}: nothing overflows {fit}")
            if m != "c":
                cnt = await pg.inner_text("#gvcnt")
                check(cnt.startswith("0 of 0"), f"{tag} {m}: counts read 0 {cnt!r}")
            if m == "b":
                hops = await pg.eval_on_selector_all("[data-hn]", "els => els.map((e) => e.textContent)")
                check(hops == ["0", "0", "0"], f"{tag}: hop chips read 0 {hops}")
            if m == "a" and w >= 820:
                sh = await pg.eval_on_selector_all("#gvrail .gv-sh", "els => els.map((e) => [...e.children].map((c) => c.textContent.trim()).join(' '))")
                check(sh[0] == "Predicates 0" and sh[1].startswith("Named graphs 0 of"), f"{tag}: rail sections count 0 {sh}")
            if await pg.locator(".gv-search input").count():
                await gv_do(pg, lambda: pg.fill(".gv-search input", "clk"))
                check("0 matches" in await pg.inner_text(".gv-res"), f"{tag} {m}: search finds 0 matches")
                await pg.fill(".gv-search input", "")
            await pg.screenshot(path=os.path.join(SHOTS, "gv", f"empty-{m}-{w}.png"))
        check(not errs, f"{tag}: no page errors {errs[:3]}")
    finally:
        await ctx.close()


GV_OVL_JS = r"""() => {
  const svg = document.querySelector('.gv-ring');
  if (!svg) return { err: 'no rings svg' };
  const P = [];
  const vis = (e) => { for (let x = e; x && x !== svg; x = x.parentNode) if (x.style && x.style.display === 'none') return false; return true; };
  const tf = (m) => ([x, y]) => [m.a * x + m.c * y + m.e, m.b * x + m.d * y + m.f];
  const quad = (el, b) => [[b.x, b.y], [b.x + b.width, b.y], [b.x + b.width, b.y + b.height], [b.x, b.y + b.height]].map(tf(el.getScreenCTM()));
  const own = (el) => { const g = el.closest('[data-id], [data-chip]'); return g ? (g.dataset.id || 'chip ' + g.dataset.chip) : '?'; };
  for (const t of svg.querySelectorAll('.gv-n .nl')) { if (!vis(t) || !t.textContent) continue; const b = t.getBBox(); if (b.width) P.push({ o: own(t), k: 'label', s: t.textContent, q: quad(t, b) }); }
  for (const t of svg.querySelectorAll('.gv-hub text')) { const b = t.getBBox(); if (b.width) P.push({ o: own(t), k: 'hub', s: t.textContent, q: quad(t, b) }); }
  for (const r of svg.querySelectorAll('.gv-chip rect')) if (vis(r)) P.push({ o: own(r), k: 'chip', s: r.parentNode.textContent, q: quad(r, r.getBBox()) });
  for (const sh of svg.querySelectorAll('.gv-n:not(.focus) .fill')) P.push({ o: own(sh), k: 'node', s: own(sh).split('/').pop(), q: quad(sh, sh.getBBox()) });
  const plate = svg.querySelector('.gv-hub .plate');
  if (plate) { const R = +plate.getAttribute('r'); const q = []; for (let i = 0; i < 24; i++) { const a = i * Math.PI / 12; q.push([Math.cos(a) * R, Math.sin(a) * R]); } P.push({ o: own(plate), k: 'plate', s: '', q: q.map(tf(plate.getScreenCTM())) }); }
  let slabs = 0;
  svg.querySelectorAll('.gv-slab').forEach((t, i) => {
    if (!vis(t)) return;
    slabs++;
    const n = t.getNumberOfChars(), fs = parseFloat(getComputedStyle(t).fontSize), f = tf(t.getScreenCTM()), txt = t.textContent;
    for (let c = 0; c < n; c++) {
      if (/\s/.test(txt[c])) continue;
      let s0, e0;
      try { s0 = t.getStartPositionOfChar(c); e0 = t.getEndPositionOfChar(c); } catch (_) { continue; }
      const dx = e0.x - s0.x, dy = e0.y - s0.y, L = Math.hypot(dx, dy) || 1, ux = dy / L, uy = -dx / L, a = fs * 0.75, d = fs * 0.2;
      P.push({ o: 'slab' + i, k: 'slab', s: txt, q: [f([s0.x + ux * a, s0.y + uy * a]), f([e0.x + ux * a, e0.y + uy * a]), f([e0.x - ux * d, e0.y - uy * d]), f([s0.x - ux * d, s0.y - uy * d])] });
    }
  });
  const shrink = (q) => { const cx = q.reduce((a, p) => a + p[0], 0) / q.length, cy = q.reduce((a, p) => a + p[1], 0) / q.length; return q.map(([x, y]) => { const dx = x - cx, dy = y - cy, l = Math.hypot(dx, dy) || 1, k = Math.max(0, l - 0.75) / l; return [cx + dx * k, cy + dy * k]; }); };
  const proj = (q, nx, ny) => { let lo = Infinity, hi = -Infinity; for (const p of q) { const v = p[0] * nx + p[1] * ny; lo = Math.min(lo, v); hi = Math.max(hi, v); } return [lo, hi]; };
  const sep = (a, b) => { for (const q of [a, b]) for (let i = 0; i < q.length; i++) { const p1 = q[i], p2 = q[(i + 1) % q.length], nx = p2[1] - p1[1], ny = p1[0] - p2[0]; const [a0, a1] = proj(a, nx, ny), [b0, b1] = proj(b, nx, ny); if (a1 <= b0 || b1 <= a0) return true; } return false; };
  P.forEach((p) => { p.q = shrink(p.q); const xs = p.q.map((v) => v[0]), ys = p.q.map((v) => v[1]); p.bb = [Math.min(...xs), Math.min(...ys), Math.max(...xs), Math.max(...ys)]; });
  const G = new Map(), C = 48, bad = [], seen = new Set();
  P.forEach((p, i) => {
    for (let x = Math.floor(p.bb[0] / C); x <= Math.floor(p.bb[2] / C); x++) for (let y = Math.floor(p.bb[1] / C); y <= Math.floor(p.bb[3] / C); y++) {
      const key = x + ',' + y, l = G.get(key) || [];
      for (const j of l) {
        const q = P[j];
        if (q.o === p.o || seen.has(j + ' ' + i)) continue;
        seen.add(j + ' ' + i);
        if (p.bb[0] >= q.bb[2] || q.bb[0] >= p.bb[2] || p.bb[1] >= q.bb[3] || q.bb[1] >= p.bb[3]) continue;
        if (!sep(p.q, q.q)) bad.push(q.k + ':' + q.s.slice(0, 32) + ' x ' + p.k + ':' + p.s.slice(0, 32));
      }
      l.push(i); G.set(key, l);
    }
  });
  return { n: P.length, labels: P.filter((p) => p.k === 'label').length, slabs, nbad: bad.length, bad: bad.slice(0, 6) };
}"""
GV_CUT_JS = r"""() => {
  const sep = /[\s\-_/:.#·,;]/;
  const chk = (lines, full) => { let p = 0; for (let i = 0; i < lines.length; i++) { let L = lines[i]; const ell = L.endsWith('…') && !full.startsWith(L, p); if (ell) L = L.slice(0, -1); while (/\s/.test(full[p] || '')) p++; if (!full.startsWith(L, p)) return 'mismatch ' + L; p += L.length; const nx = full[p], last = L[L.length - 1]; if (nx !== undefined && !/\s/.test(nx) && !sep.test(last) && !sep.test(nx)) return 'mid-word ' + L + '|' + full.slice(p, p + 6); if (ell) return null; } return p >= full.trimEnd().length ? null : 'short ' + lines.join('/'); };
  const bad = [];
  let cut = 0;
  for (const g of document.querySelectorAll('.gv-ring .gv-n:not(.focus)')) { const t = g.querySelector('.nl').textContent; if (!t) continue; if (t !== g.dataset.full) cut++; const e = chk([t], g.dataset.full); if (e) bad.push(e); }
  const hub = document.querySelector('.gv-ring .gv-hub');
  const lines = hub ? [...hub.querySelectorAll('.fl tspan')].map((e) => e.textContent) : [];
  const he = hub ? chk(lines, hub.dataset.full) : 'no hub';
  if (he) bad.push('hub ' + he);
  return { bad: bad.slice(0, 6), cut, hub: lines };
}"""
GV_BREAKS_JS = r"""(sel) => { const out = []; for (const el of document.querySelectorAll(sel)) { if (!el.offsetParent) continue; const w = document.createTreeWalker(el, NodeFilter.SHOW_TEXT); const ch = []; let n; while ((n = w.nextNode())) for (let i = 0; i < n.data.length; i++) { const r = document.createRange(); r.setStart(n, i); r.setEnd(n, i + 1); const b = r.getClientRects()[0]; if (b && b.width) ch.push([n.data[i], b.top]); else if (/\s/.test(n.data[i]) && ch.length) ch.push([n.data[i], ch[ch.length - 1][1]]); } for (let i = 1; i < ch.length; i++) if (ch[i][1] > ch[i - 1][1] + 4 && !/[\s\-_/:.#·,;]/.test(ch[i - 1][0]) && !/[\s\-_/:.#·,;]/.test(ch[i][0])) out.push(el.className + ' ' + ch.slice(Math.max(0, i - 10), i).map((c) => c[0]).join('') + '|' + ch.slice(i, i + 10).map((c) => c[0]).join('')); } return out; }"""
GV_PROSE_JS = r"""() => { const p = document.querySelector('#gvpanel .kv.long .gv-pv'); if (!p) return null; const k = p.closest('.gv-kv'), cs = getComputedStyle(p), ks = getComputedStyle(k); const ty = document.querySelector('#gvpanel .gv-tyn'); return { label: p.previousElementSibling.textContent, font: cs.fontFamily, size: parseFloat(cs.fontSize), w: p.getBoundingClientRect().width, avail: k.getBoundingClientRect().width - parseFloat(ks.paddingLeft) - parseFloat(ks.paddingRight), tyRects: ty ? ty.getClientRects().length : 0, tyH: ty ? ty.getBoundingClientRect().height : 0, ty: ty ? ty.textContent : '' }; }"""
GV_QGBOX_JS = r"""() => { const b = QuadraGraphView.state.qg.state().boxes; const bad = []; for (let i = 0; i < b.length; i++) for (let j = i + 1; j < b.length; j++) { const p = b[i], q = b[j]; if (p[0] < q[2] - 1 && q[0] < p[2] - 1 && p[1] < q[3] - 1 && q[1] < p[3] - 1) bad.push([p, q]); } return { n: b.length, bad: bad.slice(0, 4), nbad: bad.length }; }"""
GV_PILLS_JS = r"""() => [...document.querySelectorAll('.gv-path .gv-pn .nm')].map((e) => ({ t: e.textContent, ti: e.getAttribute('title') || '', over: e.scrollWidth > e.clientWidth + 1 }))"""


async def g_gv_rings(browser, G, theme, w, h):
    ctx, pg, errs = await gv_ctx(browser, G.base, w, h, theme)
    tag = f"gview rings {theme} {w}"
    wide = w >= 820
    url = "/graph?" + urllib.parse.urlencode({"iri": GV_LT, "mode": "b"})
    try:
        await gv_open(pg, G.base, url)
        for kind in ("small", "dense"):
            if kind == "dense":
                await pg.evaluate("() => { const k = 'quadra.gv'; const s = JSON.parse(localStorage.getItem(k)); for (const g of window.__gv.groups) { s.pred[g.key] = 'show'; s.more[g.key] = g.n; } s.sel = null; localStorage.setItem(k, JSON.stringify(s)); }")
                await gv_open(pg, G.base, url)
            st = await gv_st(pg)
            want = 11 if kind == "small" else 11 + 30 * len(GV_LT_BIG)
            check(st["focus"] == GV_LT and len(st["drawn"]) - 1 == want, f"{tag} {kind}: rings draw {want} neighbours {len(st['drawn']) - 1}")
            lab = await pg.evaluate("() => QuadraGraphView.state.ringLab")
            ov = await pg.evaluate(GV_OVL_JS)
            check(ov.get("nbad") == 0 and ov.get("labels", 0) >= ((8 if wide else 4) if kind == "small" else (30 if wide else 20)), f"{tag} {kind}: no label, node, chip or hub text overlaps {ov.get('nbad')} {ov.get('bad')} labels {ov.get('labels')} {lab}")
            cut = await pg.evaluate(GV_CUT_JS)
            check(not cut["bad"] and len(cut["hub"]) >= 2, f"{tag} {kind}: labels and the wrapped hub title end at word boundaries {cut['bad']} hub {cut['hub']}")
            if kind == "small" and wide:
                check(ov.get("slabs", 0) >= 2, f"{tag}: sector labels run along the ring {ov.get('slabs')}")
            if wide:
                pick = await pg.evaluate("() => { const g = [...document.querySelectorAll('.gv-ring .gv-n:not(.focus)')].find((g) => g.querySelector('.nl').textContent !== g.dataset.full); return g ? [g.dataset.id, g.dataset.full] : null; }")
                check(pick is not None, f"{tag} {kind}: some long label is shortened")
                if pick:
                    await pg.hover(f".gv-ring [data-id='{pick[0]}'] .fill")
                    tip = await pg.evaluate("() => { const t = document.querySelector('.gv-tip'); return t && !t.hidden ? t.querySelector('.t').textContent : null; }")
                    check(tip == pick[1], f"{tag} {kind}: hovering a node shows its full name {tip!r}")
                    await pg.mouse.move(2, h - 2)
            await pg.screenshot(path=os.path.join(SHOTS, "gv", f"rings-{kind}-{w}-{theme}.png"))
        await gv_do(pg, lambda: pg.click(".gv-ring .gv-hub .fill"))
        dt = await pg.inner_text("#gvpanel .gv-dt")
        check(" ".join(dt.split()) == GV_LT_T, f"{tag}: the panel names the focus in full {dt!r}")
        br = await pg.evaluate(GV_BREAKS_JS, "#gvpanel .gv-dt, #gvpanel .gv-di, #gvpanel .gv-dg, #gvpanel .gv-dh, #gvpanel .gv-er .nm")
        check(not br, f"{tag}: panel title, IRI and type never break mid-word {br[:4]}")
        if wide:
            pr = await pg.evaluate(GV_PROSE_JS)
            check(pr and pr["label"] == "comment" and "mono" not in pr["font"].lower() and pr["size"] >= 13 and pr["w"] >= pr["avail"] - 2, f"{tag}: the comment spans the panel width in the text font {pr}")
            check(pr and pr["tyRects"] == 1 and pr["tyH"] <= 20 and pr["ty"] == "Ticket", f"{tag}: the type label sits on one line {pr}")
            await pg.screenshot(path=os.path.join(SHOTS, "gv", f"rings-panel-{w}-{theme}.png"))
        await pg.evaluate("() => { const s = JSON.parse(localStorage.getItem('quadra.gv')); s.pred = {}; s.more = {}; s.sel = null; localStorage.setItem('quadra.gv', JSON.stringify(s)); }")
        await gv_open(pg, G.base, "/graph?" + urllib.parse.urlencode({"iri": GV_LT, "mode": "a"}))
        qb = await pg.evaluate(GV_QGBOX_JS)
        check(qb["n"] >= 4 and qb["nbad"] == 0, f"{tag}: Canvas labels never overlap {qb}")
        await pg.screenshot(path=os.path.join(SHOTS, "gv", f"canvas-long-{w}-{theme}.png"))
        await gv_open(pg, G.base, "/graph?" + urllib.parse.urlencode({"iri": GV_LT, "mode": "c"}))
        await gv_do(pg, lambda: pg.click(f".gv-cg[data-key='{GV_K('in', GV_FW + 'observedTicket')}']"))
        first = await pg.get_attribute(".gv-col.gv-lst .gv-ci", "data-pick")
        await gv_do(pg, lambda: pg.click(f".gv-col.gv-lst .gv-ci[data-pick='{first}']"))
        br = await pg.evaluate(GV_BREAKS_JS, ".gv-ci .nm, .gv-ct .t, .gv-cg .nm, .gv-nhead .gv-dt, #gvpanel .gv-dt, #gvpanel .gv-di")
        check(not br, f"{tag}: Columns names wrap at word boundaries {br[:4]}")
        pills = await pg.evaluate(GV_PILLS_JS)
        check(pills and all(not p["over"] and (p["t"] == (p["ti"] or p["t"]) or (p["t"].endswith("…") and p["ti"].startswith(p["t"][:-1]))) for p in pills), f"{tag}: path chips shorten at word boundaries with the full name on hover {pills}")
        await pg.screenshot(path=os.path.join(SHOTS, "gv", f"columns-long-{w}-{theme}.png"))
        check(not errs, f"{tag}: no page errors {errs[:3]}")
    finally:
        await ctx.close()


async def g_gview(G):
    from playwright.async_api import async_playwright
    import base64
    d = os.path.join(SHOTS, "gv")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    e = await j(await G.E.as_("dev-admin").get("/api/graphs"))
    check(sum(x.get("triples", 0) for x in e.get("items", [])) == 0, "gview: the empty server holds 0 triples")
    step = await G.count(f"SELECT (COUNT(*) AS ?n) WHERE {{ {{ <{GV_STEP}> ?p ?x FILTER(isIRI(?x) && ?p != {RDF_T}) }} UNION {{ ?x ?p <{GV_STEP}> }} }}")
    stepc = await G.count(f"SELECT (COUNT(*) AS ?n) WHERE {{ {{ <{GV_STEP}> ?p ?x FILTER(isIRI(?x) && ?p != {RDF_T}) }} UNION {{ ?x ?p <{GV_STEP}> }} FILTER(?x != <{GV_F}>) }}")
    async with async_playwright() as pw:
        browser = await pw.chromium.launch(headless=True)
        jobs = [g_gv_mode(browser, G, m, th, w, h, stepc if m == "c" else step) for m in ("a", "b", "c") for th in ("dark", "light") for (w, h) in GV_SIZES]
        jobs += [g_gv_cycle(browser, G, th, w, h) for th in ("dark", "light") for (w, h) in ((1440, 900), (390, 844))]
        jobs += [g_gv_labels(browser, G, th, w, h) for th, (w, h) in (("dark", (1440, 900)), ("light", (390, 844)))]
        jobs += [g_gv_busy(browser, G, th, w, h) for th, (w, h) in (("dark", (1440, 900)), ("light", (390, 844)))]
        jobs += [g_gv_rings(browser, G, th, w, h) for th in ("dark", "light") for (w, h) in ((1440, 900), (390, 844))]
        jobs += [g_gv_flow(browser, G), g_gv_narrow(browser, G)] + [g_gv_empty(browser, G, w, h) for (w, h) in ((1440, 900), (390, 844))]
        res = await asyncio.gather(*jobs, return_exceptions=True)
        for r in res:
            if isinstance(r, Exception):
                import traceback
                check(False, f"gview raised {type(r).__name__}: {str(r)[:300]} at {[f.lineno for f in traceback.extract_tb(r.__traceback__) if f.filename.endswith('pilot.py')][-4:]}")
        ctx = await browser.new_context(viewport={"width": 800, "height": 600})
        pg = await ctx.new_page()
        for m in ("a", "b", "c"):
            for w, h in GV_SIZES:
                a, b = (os.path.join(d, f"{m}-{w}-{th}.png") for th in ("dark", "light"))
                if not (os.path.exists(a) and os.path.exists(b)):
                    continue
                src = [base64.b64encode(open(x, "rb").read()).decode() for x in (a, b)]
                await pg.set_viewport_size({"width": w * 2 + 24, "height": h})
                await pg.set_content(f"<body style='margin:0;display:flex;gap:24px;background:#777'>{''.join(f'<img src=\"data:image/png;base64,{s}\" width={w} height={h}>' for s in src)}</body>")
                await pg.screenshot(path=os.path.join(d, f"pair-{m}-{w}.png"))
        await ctx.close()
        await browser.close()


GVV_ROWS_JS = "() => [...document.querySelectorAll('.wb-menu.vis [data-vk]')].map((b) => [b.querySelector('.gv-vo').textContent || (b.querySelector('.gv-vo i') ? '' : '?'), b.querySelector('.t').textContent, b.classList.contains('on')])"
GVV_LIST_JS = "() => { const l = document.querySelector('.wb-menu.vis .wb-ml'), r = [...l.querySelectorAll('[data-vk]')]; const mo = document.querySelector('.wb-menu.vis [data-more]'); return { n: r.length, foot: document.querySelector('.gv-vft span').textContent, scroll: l.scrollHeight > l.clientHeight + 4, more: !mo.hidden, first: r[0] && r[0].querySelector('.gv-vo').textContent, last: r.length ? r[r.length - 1].querySelector('.t').textContent : '' }; }"
GVV_SEED_JS = "(us) => { const L = JSON.parse(sessionStorage.getItem('quadra.gvlog')); const old = Array.from({ length: 300 }, (_, i) => ({ k: 'seed' + i, seg: 9000, iri: us[i % 3], mode: 'b', hops: 2, v: null, n: 'Visited ' + String(i).padStart(4, '0') })); L.log = old.concat(L.log); sessionStorage.setItem('quadra.gvlog', JSON.stringify(L)); }"
GVN_JS = "(a) => (" + GV_IDLE + ")() && Object.entries(a).every(([k, v]) => window.__gv[k] === v)"


async def g_gvnav(G):
    from playwright.async_api import async_playwright
    R = GV_R + "RAMP_CTRL"
    qs = lambda u: urllib.parse.parse_qs(urllib.parse.urlparse(u).query)
    async with async_playwright() as pw:
        browser = await pw.chromium.launch(headless=True)
        ctx, pg, errs = await gv_ctx(browser, G.base, 1440, 900, "light")
        try:
            async def to(fn, tag, **want):
                await fn()
                try:
                    await pg.wait_for_function(GVN_JS, arg=want, timeout=8000)
                except Exception:
                    st = await gv_st(pg)
                    check(False, f"gvnav: {tag} want {want} got {({k: st.get(k) for k in want})} {pg.url}")
                    raise
                q = qs(pg.url)
                check(all(q.get(k) == [str(v)] for k, v in (("iri", want.get("focus")), ("mode", want.get("mode")), ("hops", want.get("hops"))) if v is not None), f"gvnav: {tag} URL carries the state {pg.url}")

            async def dbl(u):
                xy = await pg.evaluate(GV_AT_JS, u)
                if not xy:
                    raise RuntimeError(f"node {u} never settled on the canvas")
                await pg.mouse.dblclick(xy[0], xy[1])

            back = lambda: pg.evaluate("history.back()")
            fwd = lambda: pg.evaluate("history.forward()")
            await gv_open(pg, G.base, "/graph?" + urllib.parse.urlencode({"iri": GV_F, "mode": "a"}))
            await to(lambda: dbl(GV_STEP), "canvas double-click focuses", focus=GV_STEP, mode="a", hops=1)
            w0 = await pg.evaluate("() => [QuadraGraphView.state.qg.world(), QuadraGraphView.state.qg.view().k]")
            await to(lambda: dbl(R), "second double-click focuses", focus=R, mode="a", hops=1)
            w1 = await pg.evaluate("() => [QuadraGraphView.state.qg.world(), QuadraGraphView.state.qg.view().k, QuadraGraphView.state.qg.state().moved]")
            kept = [u for u in w0[0] if u in w1[0]]
            moved = [u for u in kept if abs(w0[0][u][0] - w1[0][u][0]) > 0.5 or abs(w0[0][u][1] - w1[0][u][1]) > 0.5]
            check(R in kept and GV_STEP in kept and not moved, f"gvnav: double-click keeps placed nodes in place {len(kept)} kept, moved {moved[:3]}")
            check(w1[1] <= w0[1] + 1e-6 and not w1[2], f"gvnav: the new neighbourhood joins without zooming in {w0[1]}->{w1[1]}")
            tg = await pg.evaluate("() => { const q = QuadraGraphView.state.qg; return [q.trail(), q.ghosts()]; }")
            check(all(u in w1[0] for u in w0[0]) and tg[1] and all(u in w0[0] for u in tg[1]), f"gvnav: the earlier neighbourhood stays in place faded {len(tg[1])} ghosts")
            check(GV_STEP in tg[0]["nodes"] and [GV_STEP, R] in tg[0]["edges"] and R not in tg[1], f"gvnav: the path to the focus is marked {tg[0]}")
            await to(lambda: pg.click("#gvrail [data-hop='2']"), "hops", focus=R, hops=2)
            await to(lambda: pg.click(".gv-modes [data-mode=b]"), "mode", focus=R, mode="b", hops=2)
            x = await pg.evaluate("(skip) => [...document.querySelectorAll('.gv-ring [data-id]')].map((e) => e.dataset.id).find((u) => !skip.includes(u) && !u.startsWith('chip:'))", [GV_F, GV_STEP, R])
            check(bool(x), "gvnav: rings draw a fresh neighbour")
            tr = await pg.evaluate("() => [[...document.querySelectorAll('.gv-ring .gv-n.tr')].map((e) => e.dataset.id), [...document.querySelectorAll('.gv-ring .gv-sp.tr')].map((e) => e.dataset.e)]")
            check(GV_STEP in tr[0] and R not in tr[0] and tr[1] == [GV_STEP], f"gvnav: rings mark the path {tr}")
            await to(lambda: pg.dblclick(f".gv-ring [data-id='{x}']"), "rings double-click focuses", focus=x, mode="b", hops=2)
            await to(back, "Back 1 returns to the previous focus", focus=R, mode="b", hops=2)
            await to(back, "Back 2 restores the mode", focus=R, mode="a", hops=2)
            await to(back, "Back 3 restores the hops", focus=R, mode="a", hops=1)
            await to(back, "Back 4 undoes the double-click", focus=GV_STEP, mode="a", hops=1)
            await to(fwd, "Forward redoes the double-click", focus=R, mode="a", hops=1)
            await to(lambda: pg.keyboard.press("Alt+ArrowLeft"), "Alt+Left goes back", focus=GV_STEP, mode="a")
            await to(lambda: pg.keyboard.press("Alt+ArrowRight"), "Alt+Right goes forward", focus=R, mode="a")
            await pg.reload()
            await gv_wait(pg, 0)
            await to(lambda: asyncio.sleep(0), "reload keeps the focus", focus=R, mode="a", hops=1)
            await to(back, "Back after reload", focus=GV_STEP, mode="a", hops=1)
            await gv_do(pg, lambda: gv_click_node(pg, R))
            check((await gv_st(pg))["sel"] == R and (await gv_st(pg))["focus"] == GV_STEP, "gvnav: a single click selects without moving focus")
            await to(lambda: pg.keyboard.press("Enter"), "Enter focuses the selected node", focus=R, mode="a")
            cr = await pg.eval_on_selector_all(".gv-crumbs [data-go]", "els => els.map((e) => [e.dataset.go, e.dataset.gi])")
            check([c[0] for c in cr] == [GV_F, GV_STEP], f"gvnav: crumbs list the visited trail {cr}")
            await to(lambda: pg.click(f".gv-crumbs [data-go='{GV_F}']"), "crumb focuses", focus=GV_F)
            n = await pg.locator(".gv-crumbs [data-go]").count()
            check(n == 0, f"gvnav: a crumb click cuts the trail after it {n}")
            await to(back, "Back from a crumb", focus=R, mode="a")
            n = await pg.locator(".gv-crumbs [data-go]").count()
            check(n == 2, f"gvnav: Back restores the trail {n}")
            at0 = await pg.inner_text("#gvat")
            await pg.click("#gvds")
            await pg.wait_for_selector(".wb-menu.ver [data-ver]:not([data-ver=''])")
            v = await pg.get_attribute(".wb-menu.ver [data-ver]:not([data-ver='']):not(.on) >> nth=-1", "data-ver")
            await to(lambda: pg.click(f".wb-menu.ver [data-ver='{v}']"), "version pick", focus=R)
            await pg.wait_for_function("(v) => document.querySelector('#gvat').textContent === '@ v' + v", arg=v)
            check(qs(pg.url).get("v") == [v], f"gvnav: the version is in the URL {pg.url}")
            await back()
            await pg.wait_for_function("(t) => document.querySelector('#gvat').textContent === t", arg=at0)
            await pg.wait_for_function(GV_IDLE)
            check("v" not in qs(pg.url) and (await gv_st(pg))["focus"] == R, f"gvnav: Back restores the version {pg.url}")
            rows = lambda: pg.evaluate(GVV_ROWS_JS)
            await pg.click(".gv-vis")
            await pg.wait_for_selector(".wb-menu.vis [data-vk]")
            vr = await rows()
            check([r[0] for r in vr] == ["+1", "", "-1", "-2"] and [r[2] for r in vr] == [False, True, False, False], f"gvnav: Visited lists the trail newest first with offsets {vr}")
            check(await pg.get_attribute(".gv-vis", "aria-expanded") == "true", "gvnav: Visited button shows open")
            await to(lambda: pg.click(".wb-menu.vis [data-vk] >> nth=3"), "Visited jumps back two", focus=GV_F, mode="a", hops=1)
            check(await pg.locator(".wb-menu.vis").count() == 0, "gvnav: Visited closes after a pick")
            check(await pg.is_disabled(".gv-nb[data-nav='-1']") and not await pg.is_disabled(".gv-nb[data-nav='1']"), "gvnav: Back disabled at the start of the trail")
            await to(lambda: pg.click(".gv-nb[data-nav='1']"), "Forward button", focus=GV_STEP, mode="a")
            await to(lambda: pg.click(".gv-nb[data-nav='-1']"), "Back button", focus=GV_F, mode="a")
            await pg.evaluate(GVV_SEED_JS, [GV_F, GV_STEP, R])
            await pg.click(".gv-vis")
            await pg.wait_for_selector(".wb-menu.vis [data-vk]")
            vl = await pg.evaluate(GVV_LIST_JS)
            check(vl["n"] == 50 and vl["foot"] == "1–50 of 304" and vl["scroll"] and vl["more"], f"gvnav: a long trail pages 50 at a time and scrolls {vl}")
            check(vl["first"] == "+3" and vl["last"].startswith("Visited 02"), f"gvnav: newest entries first {vl}")
            await pg.click(".wb-menu.vis [data-more]")
            vl = await pg.evaluate(GVV_LIST_JS)
            check(vl["n"] == 100 and vl["foot"] == "1–100 of 304", f"gvnav: More adds a page {vl}")
            await pg.fill(".wb-menu.vis input", "visited 01")
            vl = await pg.evaluate(GVV_LIST_JS)
            check(vl["foot"] == "1–50 of 100" and vl["last"].startswith("Visited 01"), f"gvnav: Filter narrows the trail {vl}")
            await to(lambda: pg.click(".wb-menu.vis [data-vk] >> nth=0"), "Visited reopens an older trail entry", focus=GV_STEP, mode="b", hops=2)
            await to(back, "Back after an older trail entry", focus=GV_F, mode="a", hops=1)
            await pg.set_viewport_size({"width": 390, "height": 844})
            await pg.wait_for_function("() => innerWidth === 390 && document.querySelector('.gv-ntop .gv-vis')")
            await pg.wait_for_function(GV_IDLE)
            await pg.click(".gv-vis")
            await pg.wait_for_selector(".wb-menu.vis [data-vk]")
            fit = await pg.evaluate("() => { const b = document.querySelector('.wb-menu.vis').getBoundingClientRect(); return [b.left >= 0 && b.right <= innerWidth && b.bottom <= innerHeight, document.documentElement.scrollWidth <= innerWidth]; }")
            check(all(fit), f"gvnav: Visited fits at 390px {fit}")
            await pg.keyboard.press("Escape")
            for m in ("b", "c"):
                await to(lambda: pg.click(f".gv-modes [data-mode={m}]"), f"mode {m} at 390px", mode=m)
                check(await pg.is_visible(".gv-vis") and await pg.is_visible(".gv-nb[data-nav='-1']"), f"gvnav: history controls in mode {m} at 390px")
            await pg.set_viewport_size({"width": 1440, "height": 900})
            await pg.wait_for_function("() => innerWidth === 1440")
            for m in ("b", "a"):
                await to(lambda: pg.click(f".gv-modes [data-mode={m}]"), f"mode {m} at 1440px", mode=m)
                check(await pg.is_visible(".gv-vis"), f"gvnav: history controls in mode {m} at 1440px")
            await to(lambda: dbl(GV_STEP), "canvas double-click before columns", focus=GV_STEP, mode="a")
            await to(lambda: pg.click(".gv-modes [data-mode=c]"), "columns", focus=GV_STEP, mode="c")
            hit = []
            for i in range(await pg.locator(".gv-col[data-ci='0'] .gv-cg").count()):
                await gv_do(pg, lambda: pg.click(f".gv-col[data-ci='0'] .gv-cg >> nth={i}"))
                hit = await pg.evaluate("(u) => [...document.querySelectorAll('.gv-ci[data-pick]')].filter((e) => e.dataset.pick === u).map((e) => e.classList.contains('tr'))", GV_F)
                if hit:
                    break
            check(hit == [True], f"gvnav: columns mark the earlier focus {hit}")
            check(not errs, f"gvnav: no page errors {errs[:3]}")
        finally:
            await ctx.close()
            await browser.close()


GVT_LEG_JS = "() => { const l = document.querySelector('#gvleg'); if (!l) return null; const cs = [...l.querySelectorAll('.gv-lc')]; const m = l.querySelector('.gv-legm'); return { chips: cs.map((c) => [c.dataset.tcls, c.getAttribute('aria-pressed') === 'true', +c.querySelector('.n').textContent.replace(/,/g, ''), !c.hidden]), more: m && !m.hidden ? +m.textContent.replace(/[^0-9]/g, '') : 0, all: (l.querySelector('[data-tall]') || {}).textContent || '', btn: l.querySelector('.gv-lega').textContent.trim(), fits: l.querySelector('.gv-legc').scrollWidth <= l.querySelector('.gv-legc').clientWidth + 1 || innerWidth < 820, rect: l.getBoundingClientRect().toJSON() }; }"
GVT_TP_JS = "() => { const t = document.querySelector('#gvtp'); if (!t) return null; return { rows: [...t.querySelectorAll('.gv-tr')].map((r) => [r.dataset.tcls, r.getAttribute('aria-pressed') === 'true', +r.querySelector('.n').textContent.replace(/,/g, '')]), sum: t.querySelector('[data-tsum]').textContent, foot: t.querySelector('[data-tft]').textContent, next: !t.querySelector('[data-tpg=\"1\"]').disabled, prev: !t.querySelector('[data-tpg=\"-1\"]').disabled, rect: t.getBoundingClientRect().toJSON(), vw: innerWidth, vh: innerHeight }; }"
GVT_HIT_JS = "(sels) => { const l = document.querySelector('#gvleg').getBoundingClientRect(); return sels.map((s) => { const e = document.querySelector(s); if (!e) return false; const b = e.getBoundingClientRect(); return b.width > 0 && !(b.right <= l.left || l.right <= b.left || b.bottom <= l.top || l.bottom <= b.top); }); }"


async def g_gvtype(G):
    from playwright.async_api import async_playwright
    d = os.path.join(SHOTS, "gvtype")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    FN = GV_FW + "Function"
    full = []
    off = 0
    while True:
        r = await j(await G.c.get("/api/graph/classes", params={"size": 4, "off": off}))
        full += r.get("rows", [])
        off += 4
        if off >= r.get("total", 0) or not r.get("rows"):
            break
    allc = r.get("all", -1)
    check(len(full) == allc == r.get("total") and allc >= 10, f"gvtype: classes API pages through every class {len(full)} {allc}")
    ns = [x["n"] for x in full]
    check(ns == sorted(ns, reverse=True), f"gvtype: classes API sorts by count {ns}")
    want = {}
    for c in [x["c"]["iri"] for x in full]:
        want[c] = await G.count(f"SELECT (COUNT(DISTINCT ?s) AS ?n) WHERE {{ ?s a <{c}> }}")
    got = {x["c"]["iri"]: x["n"] for x in full}
    check(got == want, f"gvtype: classes API counts match SPARQL {[(k, got[k], want[k]) for k in got if got[k] != want.get(k)][:4]}")
    r = await j(await G.c.get("/api/graph/classes", params={"sort": "name", "size": 500}))
    nm = [(x["c"].get("label") or x["c"]["qname"].split(":")[-1]).lower() for x in r["rows"]]
    check(nm == sorted(nm), f"gvtype: classes API sorts by name {nm}")
    r = await j(await G.c.get("/api/graph/classes", params={"text": "FUNC"}))
    check([x["c"]["iri"] for x in r["rows"]] == [FN] and r["total"] == 1 and r["all"] == allc, f"gvtype: classes API filters by text {r}")
    r = await j(await G.c.get("/api/graph/nb", params={"iri": GV_F, "p": GV_FW + "implementedBy", "dir": "out", "cls_inv": 1, "cls_on": GV_FW + "Module", "size": 50}))
    check(r.get("total") == 0, f"gvtype: nb with cls_inv keeps only the listed classes {r.get('total')}")
    r = await j(await G.c.get("/api/graph/nb", params={"iri": GV_F, "p": GV_FW + "implementedBy", "dir": "out", "cls_inv": 1, "cls_on": FN, "size": 50}))
    check(r.get("total") == len(GV_FNS), f"gvtype: nb with cls_inv shows a listed class {r.get('total')}")
    node = await j(await G.c.get("/api/graph/node", params={"iri": GV_F}))
    view = {x["c"]["iri"]: x["n"] for x in node["classes"]}

    async with async_playwright() as pw:
        browser = await pw.chromium.launch(headless=True)
        ctx, pg, errs = await gv_ctx(browser, G.base, 1440, 900, "dark")
        try:
            leg = lambda: pg.evaluate(GVT_LEG_JS)
            tp = lambda: pg.evaluate(GVT_TP_JS)
            fns = lambda st: [u for u in st["drawn"] if u.startswith(GV_C)]
            await gv_open(pg, G.base, "/graph?" + urllib.parse.urlencode({"iri": GV_F, "mode": "a"}))
            L = await leg()
            check({c[0]: c[2] for c in L["chips"]} == view and all(c[1] for c in L["chips"]), f"gvtype: legend lists the types in view with counts {L['chips']} {view}")
            check(L["all"] == f"{allc:,}" and L["fits"], f"gvtype: All types shows the class total {L['all']}")
            check(await pg.locator("#gvrail [data-cls]").count() == 0, "gvtype: the rail has no Classes list")
            st0 = await gv_st(pg)
            check(fns(st0), "gvtype: functions drawn before the filter")
            await gv_do(pg, lambda: pg.click(f"#gvleg [data-tcls='{FN}']"))
            st = await gv_st(pg)
            L = await leg()
            check(not fns(st) and st["cls"].get(FN) is False, f"gvtype: a legend chip hides its type on Canvas {fns(st)[:3]}")
            check([c for c in L["chips"] if c[0] == FN][0][1] is False and await pg.locator(f"#gvleg .gv-lc.off[data-tcls='{FN}']").count() == 1, "gvtype: the hidden chip stays in the legend, off")
            await gv_do(pg, lambda: pg.click(".gv-modes [data-mode=b]"))
            st = await gv_st(pg)
            ring = await pg.eval_on_selector_all(".gv-ring [data-id]", "els => els.map((e) => e.dataset.id)")
            check(not fns(st) and not [u for u in ring if u.startswith(GV_C)] and len(ring) > 1, f"gvtype: Rings drops the hidden type {[u for u in ring if u.startswith(GV_C)][:3]}")
            hit = await pg.evaluate(GVT_HIT_JS, ["#gvrail", ".gv-zbar", ".gv-bs"])
            check(not any(hit), f"gvtype: Rings legend clears the sectors, zoom and search cards {hit}")
            await gv_do(pg, lambda: pg.click(".gv-modes [data-mode=c]"))
            await gv_do(pg, lambda: pg.click(f".gv-col [data-key='out {GV_FW}implementedBy']"))
            pk = await pg.evaluate(GV_PICKS_JS)
            check(pk and pk["picks"] == [] and pk["head"] == 0, f"gvtype: Columns drops the hidden type {pk}")
            check(await pg.is_visible("#gvleg"), "gvtype: Columns shows the legend")
            ft = await pg.evaluate("() => { const l = document.querySelector('#gvleg').getBoundingClientRect(); return [...document.querySelectorAll('.gv-colf')].every((f) => f.getBoundingClientRect().bottom <= l.top); }")
            check(ft, "gvtype: Columns pagers sit above the legend")
            await gv_do(pg, lambda: pg.click(".gv-modes [data-mode=a]"))
            await gv_do(pg, lambda: pg.click("#gvleg .gv-lega"))
            T = await tp()
            n0 = min(14, allc)
            check(T and len(T["rows"]) == n0 and T["foot"] == f"1–{n0} of {allc}" and T["next"] == (allc > 14) and not T["prev"], f"gvtype: All types opens a paged list {T and (len(T['rows']), T['foot'], T['next'])}")
            check(T["rect"]["left"] >= 0 and T["rect"]["right"] <= T["vw"] and T["rect"]["top"] >= 0 and T["rect"]["bottom"] <= L["rect"]["top"], f"gvtype: the panel opens above the legend inside the window {T['rect']}")
            check([x[2] for x in T["rows"]] == ns[:n0] and dict((x[0], x[1]) for x in T["rows"]).get(FN, False) is False, f"gvtype: panel rows follow the count order and show Function off {T['rows'][:4]}")
            vis_on = sum(1 for k in view if k != FN)
            check(T["sum"] == f"{vis_on} of {len(view)} in view shown · {allc - len(view)} not in view", f"gvtype: panel summary counts {T['sum']}")
            if allc > 14:
                await gv_do(pg, lambda: pg.click("#gvtp [data-tpg='1']"))
                T = await tp()
                check(T["foot"] == f"15–{min(28, allc)} of {allc}" and T["prev"], f"gvtype: Next pages the list {T['foot']}")
            await gv_do(pg, lambda: pg.click("#gvtp [data-ts=name]"))
            T = await tp()
            nmt = [x[0] for x in T["rows"]]
            check(nmt == [x["c"]["iri"] for x in r0["rows"]][:len(nmt)] if (r0 := await j(await G.c.get("/api/graph/classes", params={"sort": "name", "size": 14}))) else False, f"gvtype: A–Z sorts the panel by name {nmt[:4]}")
            await gv_do(pg, lambda: pg.fill("#gvtp [data-tfilter]", "func"))
            T = await tp()
            check([x[0] for x in T["rows"]] == [FN] and T["foot"] == "1–1 of 1", f"gvtype: the filter narrows the panel {T['rows']} {T['foot']}")
            await gv_do(pg, lambda: pg.click(f"#gvtp [data-tcls='{FN}']"))
            st = await gv_st(pg)
            T = await tp()
            check(fns(st) and FN not in st["cls"] and T and T["rows"][0][1], f"gvtype: a panel row turns the type back on and the panel stays open {T and T['rows']}")
            await gv_do(pg, lambda: pg.click("#gvtp [data-tall-off]"))
            st = await gv_st(pg)
            L = await leg()
            check(st["clsAll"] is False and st["drawn"] == [GV_F] and not any(c[1] for c in L["chips"]), f"gvtype: Hide all empties the neighbourhood {st['drawn'][:4]}")
            await gv_do(pg, lambda: pg.click(f"#gvtp [data-tcls='{FN}']"))
            st = await gv_st(pg)
            others = [u for u in st["drawn"] if u != GV_F and not u.startswith(GV_C)]
            check(fns(st) and not others, f"gvtype: after Hide all a single type comes back alone {others[:3]}")
            await pg.reload()
            await gv_wait(pg, 0)
            st = await gv_st(pg)
            check(st["clsAll"] is False and fns(st) and not [u for u in st["drawn"] if u != GV_F and not u.startswith(GV_C)], "gvtype: the filter survives a reload")
            await gv_do(pg, lambda: pg.click("#gvleg .gv-lega"))
            await gv_do(pg, lambda: pg.click("#gvtp [data-tall-on]"))
            st = await gv_st(pg)
            check(st["clsAll"] is True and st["cls"] == {} and sorted(st["drawn"]) == sorted(st0["drawn"]), f"gvtype: Show all restores every type {len(st['drawn'])} {len(st0['drawn'])}")
            await pg.screenshot(path=os.path.join(d, "canvas-panel-1440.png"))
            await gv_do(pg, lambda: pg.keyboard.press("Escape"))
            check(await pg.locator("#gvtp").count() == 0, "gvtype: Escape closes the panel")
            await pg.set_viewport_size({"width": 1024, "height": 768})
            await pg.wait_for_function("() => innerWidth === 1024")
            await gv_do(pg, lambda: pg.click(".gv-modes [data-mode=b]"))
            L = await leg()
            shown = sum(1 for c in L["chips"] if c[3])
            check(L["fits"] and shown + L["more"] == len(view) and L["more"] > 0, f"gvtype: a narrow legend folds the rest into +N {shown} + {L['more']} of {len(view)}")
            await gv_do(pg, lambda: pg.click("#gvleg .gv-legm"))
            T = await tp()
            check(T and T["rect"]["left"] >= 0 and T["rect"]["right"] <= T["vw"], f"gvtype: +N opens the panel inside the window {T and T['rect']}")
            await pg.screenshot(path=os.path.join(d, "rings-1024.png"))
            await gv_do(pg, lambda: pg.click("#gvtp [data-tclose]"))
            await pg.set_viewport_size({"width": 390, "height": 844})
            await pg.wait_for_function("() => innerWidth === 390")
            for m in ("a", "b", "c"):
                await gv_do(pg, lambda: pg.click(f".gv-modes [data-mode={m}]"))
                L = await leg()
                check(L and L["btn"] == f"Types {len(view)}/{len(view)}" and L["rect"]["left"] >= 0 and L["rect"]["right"] <= 390 and L["rect"]["bottom"] <= 844, f"gvtype: phone legend in mode {m} {L and (L['btn'], L['rect'])}")
                fit = await pg.evaluate(GV_FIT_JS)
                check(fit["sw"] <= fit["w"] and not fit["over"], f"gvtype: phone mode {m} has no overflow {fit}")
            await gv_do(pg, lambda: pg.click("#gvleg .gv-lega"))
            T = await tp()
            check(T and T["rect"]["left"] == 0 and abs(T["rect"]["right"] - 390) < 1 and len(T["rows"]) == min(10, allc), f"gvtype: phone panel is a full-width sheet {T and (T['rect'], len(T['rows']))}")
            await pg.screenshot(path=os.path.join(d, "phone-sheet.png"))
            await gv_do(pg, lambda: pg.click("#gvtp [data-tclose]"))
            check(await pg.locator("#gvtp").count() == 0, "gvtype: phone sheet closes")
            check(not errs, f"gvtype: no page errors {errs[:3]}")
        finally:
            await ctx.close()
            await browser.close()


async def run_gview(groups, db, port):
    G = GView(db, port)
    try:
        t = time.monotonic()
        await G.start()
        print(f"gview setup {time.monotonic() - t:.1f}s, server {G.base}, empty {G.ebase}", flush=True)
        for g in groups:
            t = time.monotonic()
            await {"gview": g_gview, "gvnav": g_gvnav, "gvtype": g_gvtype}[g](G)
            print(f"group {g} {time.monotonic() - t:.1f}s", flush=True)
    finally:
        await G.close()


GS_N = int(os.environ.get("PILOT_GVS_TICKETS") or 30000)
GS_T = GV_M + "ticket/"
GS_HUB = GV_FW + "Ticket"
GS_STATUS = GV_M + "status/"
GS_FA = GV_M + "feature-a"
GS_RC = GV_FW + "rootCause"


def gvs_data(d, n):
    os.makedirs(d, exist_ok=True)
    fw = lambda x: f"<{GV_FW}{x}>"
    m = lambda x: f"<{GV_M}{x}>"
    c = lambda x: f"<{GV_C}{x}>"
    lit = lambda x: '"' + str(x) + '"'
    T = RDF_T
    nf = 4000
    base = [f"{m('module-a')} {T} {fw('Module')} .", f"{m('module-a')} {GV_LBL} {lit('Module A')} ."]
    rd = "http://www.w3.org/2000/01/rdf-schema#"
    base += [f"<{GS_RC}> {T} <http://www.w3.org/2002/07/owl#DatatypeProperty> .", f"<{GS_RC}> {GV_LBL} {lit('root cause text')} .",
             f"<{GS_RC}> <{rd}domain> {fw('Ticket')} .", f"<{GS_RC}> <{rd}range> <http://www.w3.org/2001/XMLSchema#string> ."]
    for i in range(200):
        f = m(f"feature-{i:03d}") if i else f"<{GS_FA}>"
        base += [f"{f} {T} {fw('Feature')} .", f"{f} {GV_LBL} {lit(f'Feature {i:03d}')} .", f"{f} {fw('partOf')} {m('module-a')} ."]
        base += [f"{f} {fw('implementedBy')} {c(f'f{(i * 20 + k) % nf:04d}')} ." for k in range(20)]
    for k, s in enumerate(("New", "Triage", "Assigned", "In Progress", "Resolved", "Closed")):
        base += [f"<{GS_STATUS}s{k}> {T} {fw('Status')} .", f"<{GS_STATUS}s{k}> {GV_LBL} {lit(s)} ."]
    for k in range(300):
        base += [f"{m(f'person/p{k:03d}')} {T} {fw('Person')} .", f"{m(f'person/p{k:03d}')} {GV_LBL} {lit(f'Person {k:03d}')} ."]
    for k in range(50):
        base += [f"{m(f'comp/c{k:02d}')} {T} {fw('Component')} .", f"{m(f'comp/c{k:02d}')} {GV_LBL} {lit(f'Component {k:02d}')} ."]
    code = []
    for k in range(nf):
        fn = c(f"f{k:04d}")
        code += [f"{fn} {T} {fw('Function')} .", f"{fn} {GV_LBL} {lit(f'fn_{k:04d}')} ."]
        code += [f"{fn} {fw('calls')} {c(f'f{(k * 7 + j * 13 + 1) % nf:04d}')} ." for j in range(3)]

    def tickets(v):
        out = []
        for k in range(n + 400 * v):
            tk = f"<{GS_T}T-{k:05d}>"
            st = (k + (v if k % 10 < v * 2 else 0)) % 6
            out += [f"{tk} {T} {fw('Ticket')} .", f"{tk} {GV_LBL} {lit(f'T-{k:05d}')} .", f"{tk} {fw('title')} {lit(f'Ticket {k} power rail issue')} .",
                    f"{tk} {fw('status')} <{GS_STATUS}s{st}> .", f"{tk} {fw('owner')} {m(f'person/p{(k * 7 + v * (k % 5 == 0)) % 300:03d}')} .",
                    f"{tk} {fw('component')} {m(f'comp/c{k % 50:02d}')} .", f"{tk} {fw('affects')} {m(f'feature-{1 + k % 199:03d}')} .",
                    f"{tk} <{GS_RC}> {lit(f'Root cause {k}: VDDCR droop after S3 resume; firmware retried the voltage step three times before the watchdog reset the rail controller and logged fault {k % 97}.')} ."]
            if k % 10 == 0:
                out.append(f"{tk} {fw('affects')} <{GS_FA}> .")
            if k % 3 == 0 and k >= 10:
                out.append(f"{tk} {fw('parent')} <{GS_T}T-{k // 10:05d}> .")
        return out
    files = {"code": os.path.join(d, "code.nt")}
    with open(files["code"], "w") as f:
        f.write("\n".join(code) + "\n")
    for v in range(3):
        files[v] = os.path.join(d, f"moda-v{v}.nt")
        with open(files[v], "w") as f:
            f.write("\n".join(base + tickets(v)) + "\n")
    return files


GVS_GROUPS = ["gvscale", "gvvals", "gvterm"]
GVS_TYPE = "http://www.w3.org/1999/02/22-rdf-syntax-ns#type"
GVS_FIRST_S = float(os.environ.get("PILOT_GVS_FIRST_S") or 3.0)
GVS_STEP_S = float(os.environ.get("PILOT_GVS_STEP_S") or 2.0)
GVS_REQ_MS = float(os.environ.get("PILOT_GVS_REQ_MS") or 1500)


class GvScale:
    def __init__(self, db, port):
        self.db, self.port = db, free_port(port)
        self.base = f"http://127.0.0.1:{self.port}"
        self.dir = os.path.join(SHOTS, "gvs")
        self.env = dict(os.environ, ONTO_PG_URL=db, ONTO_CONFIG=os.path.join(ROOT, FIXTURE_CONFIG), QUADRA_SLOW_MS="500")
        self.proc = None
        self.reqs = []

    async def cli(self, *args):
        return await asyncio.to_thread(subprocess.run, cli_cmd("--schema", "pilot_gvs", *args), cwd=ROOT, env=self.env, capture_output=True, text=True)

    async def start(self):
        import inspect
        stamp = hashlib.sha256((inspect.getsource(gvs_data) + str(GS_N)).encode()).hexdigest()[:16]
        seeded = False
        if await asyncio.to_thread(meta_get, self.db, "pilot_gvs", "pilot_seed") != stamp:
            files = await asyncio.to_thread(gvs_data, self.dir, GS_N)
            r = await self.cli("init", "--reset")
            check(r.returncode == 0, f"gvscale: init {r.stderr[-300:]}")
            for f, g in [(files["code"], "source/moda-code")] + [(files[v], "feature/moda") for v in range(3)]:
                r = await self.cli("load", f, "--graph", g, "--replace")
                check(r.returncode == 0 and '"applied": true' in r.stdout, f"gvscale: load {os.path.basename(f)} {r.stdout[-200:]} {r.stderr[-300:]}")
            await asyncio.to_thread(meta_set, self.db, "pilot_gvs", "pilot_seed", stamp)
            seeded = True
        self.proc = subprocess.Popen(cli_cmd("--schema", "pilot_gvs", "serve", "--port", str(self.port)), cwd=ROOT, env=self.env,
                                     stdout=open(os.path.join(SHOTS, "server-gvs.log"), "w"), stderr=subprocess.STDOUT)
        if not await wait_http(self.base + "/api/login/fixtures", self.proc):
            raise RuntimeError("gvscale server did not start " + open(os.path.join(SHOTS, "server-gvs.log")).read()[-500:])
        return seeded

    async def close(self):
        if self.proc:
            self.proc.terminate()
            try:
                self.proc.wait(5)
            except subprocess.TimeoutExpired:
                self.proc.kill()


async def gvs_page(browser, G, ver=None, w=1440, h=900):
    ctx = await browser.new_context(viewport={"width": w, "height": h})
    ctx.set_default_timeout(30000)
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": G.base}])
    wb = json.dumps({"ver": ver}) if ver else "{}"
    await ctx.add_init_script(f"if (!sessionStorage.getItem('pilot-init')) {{ sessionStorage.setItem('pilot-init', '1'); localStorage.clear(); localStorage.setItem('quadra.wb', '{wb}'); }}")
    pg = await ctx.new_page()
    errs, live = [], {}
    pg.on("pageerror", lambda e: errs.append(str(e)))

    def on_req(r):
        if "/api/" in r.url:
            live[r] = time.monotonic()

    def on_done(r):
        if r in live:
            G.reqs.append((r.url.split("/api/")[1].split("?")[0], (time.monotonic() - live.pop(r)) * 1000))
    pg.on("request", on_req)
    pg.on("requestfinished", on_done)
    pg.on("requestfailed", on_done)
    return ctx, pg, errs


async def gvs_timed(pg, fn, fresh=False):
    s = -1 if fresh else await seq(pg)
    t = time.monotonic()
    await fn()
    await wait_ready(pg, "gv", s)
    await pg.wait_for_function(GV_IDLE, timeout=30000)
    return time.monotonic() - t


async def gvs_go(pg, G, path):
    return await gvs_timed(pg, lambda: pg.goto(G.base + path), True)


async def g_gvscale(G):
    from playwright.async_api import async_playwright
    T = lambda k: f"{GS_T}T-{k:05d}"
    hub, st1, person, tk = GS_HUB, GS_STATUS + "s1", GV_M + "person/p001", T(30)
    want = await j(await httpx.AsyncClient(base_url=G.base, headers={"Authorization": "Bearer dev-admin"}, timeout=60).post("/api/query", json={
        "query": f"SELECT (COUNT(DISTINCT ?x) AS ?n) WHERE {{ ?x {RDF_T} <{hub}> }}", "size": 1}))
    want_hub = int(want["rows"][0][0]["value"])
    times = {}
    async with async_playwright() as pw:
        browser = await pw.chromium.launch(headless=True)

        async def first():
            ctx, pg, errs = await gvs_page(browser, G)
            try:
                times["first load, no focus"] = await gvs_go(pg, G, "/graph")
                st = await gv_st(pg)
                check(st["focus"] and st["groups"], f"gvscale: first load picks a focus and draws its groups {st['focus']}")
                for name, u in (("open class hub", hub), ("open status hub", st1), ("open person", person), ("open ticket", tk)):
                    times[name] = await gvs_go(pg, G, "/graph?iri=" + urllib.parse.quote(u, safe=""))
                    st = await gv_st(pg)
                    if u == hub:
                        g = {x["key"]: x["n"] for x in st["groups"]}
                        check(g.get("in " + GVS_TYPE) == want_hub, f"gvscale: the class hub counts {want_hub:,} instances {g}")
                st = await gv_st(pg)
                nb = [u for u in st["drawn"] if u != st["focus"]]
                if nb:
                    await gv_do(pg, lambda: gv_click_node(pg, nb[0]))
                    times["focus change from panel"] = await gvs_timed(pg, lambda: pg.click("#gvpanel [data-act=focus]"))
                    st = await gv_st(pg)
                    check(st["focus"] == nb[0], f"gvscale: Focus in the panel moves the focus {st['focus']} {nb[0]}")
                check(not errs, f"gvscale: no page errors {errs[:3]}")
            finally:
                await ctx.close()

        async def rings():
            ctx, pg, errs = await gvs_page(browser, G)
            try:
                times["rings person"] = await gvs_go(pg, G, "/graph?" + urllib.parse.urlencode({"iri": person, "mode": "b"}))
                hops = await pg.eval_on_selector_all("[data-hn]", "els => els.map((e) => e.textContent)")
                check(hops[0] != "" and hops[1:] == ["", ""], f"gvscale: rings count 1 hop up front {hops}")
                times["rings open 2 hops"] = await gvs_timed(pg, lambda: pg.click("#gvhops [data-hop='2']"))
                times["rings open 3 hops"] = await gvs_timed(pg, lambda: pg.click("#gvhops [data-hop='3']"))
                hops = await pg.eval_on_selector_all("[data-hn]", "els => els.map((e) => e.textContent)")
                check(hops[2] not in ("", "…", "—"), f"gvscale: 3 hops counted once opened {hops}")
                times["rings class hub, 3 hops"] = await gvs_go(pg, G, "/graph?" + urllib.parse.urlencode({"iri": hub, "mode": "b"}))
                check(not errs, f"gvscale: rings no page errors {errs[:3]}")
            finally:
                await ctx.close()

        async def cols():
            ctx, pg, errs = await gvs_page(browser, G)
            try:
                times["columns class hub"] = await gvs_go(pg, G, "/graph?" + urllib.parse.urlencode({"iri": hub, "mode": "c"}))
                times["columns open 30k-member group"] = await gvs_timed(pg, lambda: pg.click(f".gv-cg[data-key='in {GVS_TYPE}']"))
                foot = await pg.inner_text(".gv-col.gv-lst .gv-colf .mono")
                check(foot.endswith(f"of {want_hub:,}"), f"gvscale: the member list pages all {want_hub:,} {foot!r}")
                times["columns next page"] = await gvs_timed(pg, lambda: pg.click(".gv-col.gv-lst [data-cpg][data-to='1']"))
                times["columns filter"] = await gvs_timed(pg, lambda: pg.fill(".gv-col.gv-lst [data-cfilter]", "t-0299"))
                foot = await pg.inner_text(".gv-col.gv-lst .gv-colf .mono")
                check(foot.endswith("of 10"), f"gvscale: the member filter narrows to 10 {foot!r}")
                check(not errs, f"gvscale: columns no page errors {errs[:3]}")
            finally:
                await ctx.close()

        async def asof():
            ctx, pg, errs = await gvs_page(browser, G, ver=2)
            try:
                times["as of v2, feature hub"] = await gvs_go(pg, G, "/graph?iri=" + urllib.parse.quote(GS_FA, safe=""))
                times["as of v2, status hub"] = await gvs_go(pg, G, "/graph?iri=" + urllib.parse.quote(st1, safe=""))
                st = await gv_st(pg)
                check(st["groups"], f"gvscale: as-of view draws groups {st['groups'][:2]}")
                check(not errs, f"gvscale: as-of no page errors {errs[:3]}")
            finally:
                await ctx.close()

        res = await asyncio.gather(first(), rings(), cols(), asof(), return_exceptions=True)
        for r in res:
            if isinstance(r, Exception):
                import traceback
                check(False, f"gvscale raised {type(r).__name__}: {str(r)[:300]} at {[f.lineno for f in traceback.extract_tb(r.__traceback__) if f.filename.endswith('pilot.py')][-3:]}")
        await browser.close()
    for k, v in times.items():
        print(f"  gvscale: {k} {v * 1000:.0f} ms", flush=True)
        check(v <= (GVS_FIRST_S if k.startswith("first") else GVS_STEP_S), f"gvscale: {k} under {GVS_FIRST_S if k.startswith('first') else GVS_STEP_S:.1f}s ({v:.2f}s)")
    by = {}
    for path, ms in G.reqs:
        by.setdefault(path, []).append(ms)
    for path, v in sorted(by.items()):
        v.sort()
        print(f"  gvscale: {path} x{len(v)} median {v[len(v) // 2]:.0f} ms, max {v[-1]:.0f} ms", flush=True)
    slow = [(p, round(ms)) for p, ms in G.reqs if ms > GVS_REQ_MS]
    check(not slow, f"gvscale: every API request under {GVS_REQ_MS:.0f} ms {slow[:5]}")


async def gvv_drag(pg, sel, dx):
    b = await pg.locator(sel).first.bounding_box()
    x, y = b["x"] + b["width"] / 2, b["y"] + min(b["height"] / 2, 200)
    await pg.mouse.move(x, y)
    await pg.mouse.down()
    await pg.mouse.move(x + dx / 2, y)
    await pg.mouse.move(x + dx, y)
    await pg.mouse.up()


async def gvv_w(pg, sel):
    return await pg.eval_on_selector(sel, "e => Math.round(e.getBoundingClientRect().width)")


async def g_gvvals(G):
    from playwright.async_api import async_playwright
    times = {}
    async with httpx.AsyncClient(base_url=G.base, headers={"Authorization": "Bearer dev-admin"}, timeout=60) as cl:
        want = int((await j(await cl.post("/api/query", json={"query": f"SELECT (COUNT(*) AS ?n) WHERE {{ ?s <{GS_RC}> ?o }}", "size": 1})))["rows"][0][0]["value"])
        t = time.monotonic()
        r = await j(await cl.get("/api/graph/uses", params={"iri": GS_RC, "size": 25}))
        times["api values first page"] = time.monotonic() - t
        check(r["n"] == want and not r["capped"] and len(r["rows"]) == 25, f"gvvals: values count every subject/value pair {r['n']} {want} {len(r['rows'])}")
        check(all(x["s"]["kind"] == "iri" and x["s"]["label"] and x["o"]["kind"] == "literal" and x["o"]["value"].startswith("Root cause ") for x in r["rows"]),
              f"gvvals: rows pair a labelled subject with its literal {r['rows'][:1]}")
        t = time.monotonic()
        d = await j(await cl.get("/api/graph/uses", params={"iri": GS_RC, "size": 25, "off": want - 5}))
        times["api values last page"] = time.monotonic() - t
        check(len(d["rows"]) == 5 and d["n"] == want, f"gvvals: the last page holds the remainder {len(d['rows'])}")
        f = await j(await cl.get("/api/graph/uses", params={"iri": GS_RC, "text": "Cause 299:"}))
        check(f["n"] == 1 and f["rows"][0]["o"]["value"].startswith("Root cause 299:"), f"gvvals: filter matches value text {f['n']}")
        f = await j(await cl.get("/api/graph/uses", params={"iri": GS_RC, "text": "t-00299"}))
        check(f["n"] == 1 and f["rows"][0]["s"]["label"] == "T-00299", f"gvvals: filter matches subject label {f['n']}")
        o = await j(await cl.get("/api/graph/uses", params={"iri": GS_RC, "version": 2}))
        check(o["n"] == GS_N, f"gvvals: as-of version counts that version's values {o['n']} {GS_N}")
        h = await cl.get("/api/graph/uses", params={"iri": GS_RC, "size": 5}, headers={"X-Quadra-Asof": "2099-01-01T00:00:00Z"})
        check(h.status_code == 200 and (await j(h))["n"] == want, f"gvvals: values honour X-Quadra-Asof {h.status_code} {h.text[:200]}")
        a = await j(await cl.get("/api/graph/node", params={"iri": GS_RC}))
        b = await j(await cl.get("/api/graph/node", params={"iri": GS_HUB}))
        check(a["uses"] is True and b["uses"] is False, f"gvvals: node marks predicates in use {a.get('uses')} {b.get('uses')}")
    q = lambda **k: "/graph?" + urllib.parse.urlencode(k)
    async with async_playwright() as pw:
        browser = await pw.chromium.launch(headless=True)

        async def cols():
            ctx, pg, errs = await gvs_page(browser, G)
            try:
                await gvs_go(pg, G, q(iri=GS_HUB, mode="c"))
                await gvs_timed(pg, lambda: pg.click(".gv-cg[data-key='in http://www.w3.org/2000/01/rdf-schema#domain']"))
                times["columns: property click shows values"] = await gvs_timed(pg, lambda: pg.click(f".gv-col.gv-lst [data-pick='{GS_RC}']"))
                un = await pg.inner_text("#gvpanel .gv-uses [data-un]")
                check(un == f"{want:,}", f"gvvals: one click on the property shows its value count {un!r}")
                rows = await pg.locator("#gvpanel .gv-uv").count()
                check(rows == 25, f"gvvals: the panel lists a page of values {rows}")
                wrap = await pg.eval_on_selector("#gvpanel .gv-uo", "e => [e.scrollWidth <= e.clientWidth + 1, e.getBoundingClientRect().height]")
                check(wrap[0] and wrap[1] > 20, f"gvvals: long values wrap in full {wrap}")
                await pg.screenshot(path=os.path.join(SHOTS, "gvvals-cols-1440.png"))
                times["values next page"] = await gvs_timed(pg, lambda: pg.click("#gvpanel [data-upg='1']"))
                ft = await pg.inner_text("#gvpanel [data-uf] .mono")
                check(ft == f"26–50 of {want:,}", f"gvvals: paging moves the range {ft!r}")
                times["values filter"] = await gvs_timed(pg, lambda: pg.fill("#gvpanel [data-ufilter]", "cause 299:"))
                un = await pg.inner_text("#gvpanel .gv-uses [data-un]")
                v = await pg.inner_text("#gvpanel .gv-uo")
                check(un == "1" and v.startswith("Root cause 299:"), f"gvvals: the filter narrows the values {un!r} {v[:30]!r}")
                cw0 = await gvv_w(pg, ".gv-col[data-ci='0']")
                pw0 = await gvv_w(pg, "#gvpanel")
                await gvv_drag(pg, ".gv-cbody > .gv-rzp", -200)
                pw1 = await gvv_w(pg, "#gvpanel")
                check(abs(pw1 - (pw0 + 200)) <= 2, f"gvvals: dragging the panel edge widens the panel {pw0} -> {pw1}")
                await gvv_drag(pg, ".gv-col[data-ci='0'] .gv-rzc", 150)
                cw1 = await gvv_w(pg, ".gv-col[data-ci='0']")
                check(abs(cw1 - (cw0 + 150)) <= 2, f"gvvals: dragging a column edge widens the column {cw0} -> {cw1}")
                await pg.focus(".gv-col[data-ci='0'] .gv-rzc")
                await pg.keyboard.press("ArrowRight")
                cw2 = await gvv_w(pg, ".gv-col[data-ci='0']")
                check(cw2 == cw1 + 24, f"gvvals: arrow keys resize a column {cw1} -> {cw2}")
                await gvs_go(pg, G, q(iri=GS_HUB, mode="c"))
                await gvs_timed(pg, lambda: pg.click(".gv-cg[data-key='in http://www.w3.org/2000/01/rdf-schema#domain']"))
                cw3, pw3 = await gvv_w(pg, ".gv-col[data-ci='0']"), await gvv_w(pg, "#gvpanel")
                check(cw3 == cw2 and pw3 == pw1, f"gvvals: widths persist across reloads {cw3}/{cw2} {pw3}/{pw1}")
                nm = await pg.eval_on_selector(f".gv-col.gv-lst [data-pick='{GS_RC}'] .nm", "e => [e.scrollWidth <= e.clientWidth + 1, getComputedStyle(e).textOverflow]")
                check(nm[0] and nm[1] != "ellipsis", f"gvvals: column names show in full {nm}")
                await gvv_drag(pg, ".gv-col[data-ci='0'] .gv-rzc", -1000)
                cw4 = await gvv_w(pg, ".gv-col[data-ci='0']")
                check(cw4 == 160, f"gvvals: columns stop at the minimum width {cw4}")
                await gvs_timed(pg, lambda: pg.click(f".gv-col.gv-lst [data-pick='{GS_RC}']"))
                s0 = await pg.get_attribute("#gvpanel .gv-us[data-upick]", "data-upick")
                await gvs_timed(pg, lambda: pg.click("#gvpanel .gv-us[data-upick]"))
                st = await gv_st(pg)
                check(st["focus"] == s0, f"gvvals: a value's subject opens in the graph {st['focus']} {s0}")
                check(not errs, f"gvvals: columns no page errors {errs[:3]}")
            finally:
                await ctx.close()

        async def modes():
            ctx, pg, errs = await gvs_page(browser, G)
            try:
                for m in ("a", "b"):
                    times[f"mode {m}: property focus shows values"] = await gvs_go(pg, G, q(iri=GS_RC, mode=m))
                    un = await pg.inner_text("#gvpanel .gv-uses [data-un]")
                    check(un == f"{want:,}", f"gvvals: mode {m} shows the focused property's values {un!r}")
                    await gvv_drag(pg, "[data-rz='p']", -100)
                    w = await gvv_w(pg, "#gvpanel")
                    check(w >= 420, f"gvvals: mode {m} panel resizes {w}")
                await pg.screenshot(path=os.path.join(SHOTS, "gvvals-rings-1440.png"))
                check(not errs, f"gvvals: modes no page errors {errs[:3]}")
            finally:
                await ctx.close()

        async def phone():
            ctx, pg, errs = await gvs_page(browser, G, w=390, h=844)
            try:
                for m in ("c", "a"):
                    await gvs_go(pg, G, q(iri=GS_RC, mode=m))
                    vis = await pg.locator(".gv-uses").first.is_visible()
                    rows = await pg.locator(".gv-uses .gv-uv").count()
                    sw = await pg.evaluate("document.documentElement.scrollWidth")
                    check(vis and rows == 25 and sw <= 390, f"gvvals: phone mode {m} shows values without overflow {vis} {rows} {sw}")
                    await pg.screenshot(path=os.path.join(SHOTS, f"gvvals-{m}-390.png"))
                check(not errs, f"gvvals: phone no page errors {errs[:3]}")
            finally:
                await ctx.close()

        res = await asyncio.gather(cols(), modes(), phone(), return_exceptions=True)
        for r in res:
            if isinstance(r, Exception):
                import traceback
                check(False, f"gvvals raised {type(r).__name__}: {str(r)[:300]} at {[f.lineno for f in traceback.extract_tb(r.__traceback__) if f.filename.endswith('pilot.py')][-3:]}")
        await browser.close()
    for k, v in times.items():
        print(f"  gvvals: {k} {v * 1000:.0f} ms", flush=True)
        check(v <= GVS_STEP_S, f"gvvals: {k} under {GVS_STEP_S:.1f}s ({v:.2f}s)")


async def g_gvterm(G):
    from playwright.async_api import async_playwright
    tk = f"{GS_T}T-00030"
    qs = lambda u: urllib.parse.parse_qs(urllib.parse.urlparse(u).query)
    tq = lambda u, **k: "/term?" + urllib.parse.urlencode(dict(iri=u, **k))

    async def to_graph(pg):
        s = await seq(pg)
        await pg.click("#tgraph")
        await wait_ready(pg, "gv", s)
        await pg.wait_for_function(GV_IDLE, timeout=30000)

    async def to_term(pg):
        s = await seq(pg)
        await pg.locator("[data-term]:visible").first.click(timeout=8000)
        await wait_ready(pg, "term", s)

    async with async_playwright() as pw:
        browser = await pw.chromium.launch(headless=True)

        async def kinds():
            ctx, pg, errs = await gvs_page(browser, G)
            try:
                for kind, u, m in (("class", GS_HUB, "c"), ("property", GS_RC, "a"), ("instance", tk, "b")):
                    await nav(pg, G.base, tq(u), "term")
                    await to_graph(pg)
                    st = await gv_st(pg)
                    q = qs(pg.url)
                    check(urllib.parse.urlparse(pg.url).path == "/graph" and q.get("iri") == [u] and st["focus"] == u, f"gvterm: {kind} term page Graph opens the graph at the term {pg.url} {st['focus']}")
                    await pg.reload()
                    await wait_ready(pg, "gv", -1)
                    await pg.wait_for_function(GV_IDLE, timeout=30000)
                    check((await gv_st(pg))["focus"] == u, f"gvterm: {kind} graph link survives reload")
                    await gvs_go(pg, G, "/graph?" + urllib.parse.urlencode({"iri": u, "mode": m, "sel": "1"}))
                    await to_term(pg)
                    check(urllib.parse.urlparse(pg.url).path == "/term" and qs(pg.url).get("iri") == [u] and await pg.locator(".th h1").count() == 1, f"gvterm: {kind} graph Open term opens its term page in mode {m} {pg.url}")
                await gvs_go(pg, G, "/graph?" + urllib.parse.urlencode({"focus": GS_RC}))
                check((await gv_st(pg))["focus"] == GS_RC, "gvterm: focus param opens the graph at the term")
                check(not errs, f"gvterm: kinds no page errors {errs[:3]}")
            finally:
                await ctx.close()

        async def version():
            ctx, pg, errs = await gvs_page(browser, G)
            try:
                await nav(pg, G.base, tq(GS_RC, v="2"), "term")
                await to_graph(pg)
                at = await pg.inner_text("#gvat")
                check(qs(pg.url).get("v") == ["2"] and at == "@ v2", f"gvterm: Graph keeps the term page version {pg.url} {at!r}")
                await to_term(pg)
                check(qs(pg.url).get("v") == ["2"] and qs(pg.url).get("iri") == [GS_RC], f"gvterm: Open term keeps the graph version {pg.url}")
                await nav(pg, G.base, tq(GS_RC), "term")
                await to_graph(pg)
                at = await pg.inner_text("#gvat")
                check("v" not in qs(pg.url) and at != "@ v2", f"gvterm: latest term page opens the latest graph {pg.url} {at!r}")
                await pg.set_viewport_size({"width": 390, "height": 844})
                await gvs_go(pg, G, "/graph?" + urllib.parse.urlencode({"iri": GS_HUB, "mode": "c"}))
                await to_term(pg)
                check(qs(pg.url).get("iri") == [GS_HUB], f"gvterm: phone Open term opens the term page {pg.url}")
                check(not errs, f"gvterm: version no page errors {errs[:3]}")
            finally:
                await ctx.close()

        res = await asyncio.gather(kinds(), version(), return_exceptions=True)
        for r in res:
            if isinstance(r, Exception):
                import traceback
                check(False, f"gvterm raised {type(r).__name__}: {str(r)[:300]} at {[f.lineno for f in traceback.extract_tb(r.__traceback__) if f.filename.endswith('pilot.py')][-3:]}")
        await browser.close()


async def run_gvscale(groups, db, port):
    G = GvScale(db, port)
    try:
        t = time.monotonic()
        seeded = await G.start()
        print(f"gvscale setup {time.monotonic() - t:.1f}s{' (seeded)' if seeded else ''}, server {G.base}", flush=True)
        for g in groups:
            t = time.monotonic()
            await {"gvscale": g_gvscale, "gvvals": g_gvvals, "gvterm": g_gvterm}[g](G)
            print(f"group {g} {time.monotonic() - t:.1f}s", flush=True)
        return seeded
    finally:
        await G.close()


TS_N = int(os.environ.get("PILOT_TS_TICKETS") or 30000)
TS_T = "https://example.org/fw/moda/tk/"
TS_J = "https://example.org/fw/moda/jira#"
TS_REQ_MS = float(os.environ.get("PILOT_TS_REQ_MS") or 500)
TS_PAGE_S = float(os.environ.get("PILOT_TS_PAGE_S") or 2.0)


def ts_data(d, n):
    os.makedirs(d, exist_ok=True)
    lit = lambda x: '"' + str(x).replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n") + '"'
    j = lambda x: f"<{TS_J}{x}>"
    T = RDF_T
    people = [f"<{TS_T}person/p{k:03d}>" for k in range(200)]
    base = [f"{p} {GV_LBL} {lit(f'Person {k:03d}')} ." for k, p in enumerate(people)]

    def tickets(v):
        out = list(base)
        for k in range(n):
            tk = f"<{TS_T}TK-{k:05d}>"
            rev = v if k % 3 == 0 else 0
            desc = (f"h2. Summary\nRail {k} hangs after resume (rev {rev}).\n\nh3. Steps\n# Suspend\n# Resume\n* see [log|https://example.org/log/{k}]\n"
                    "{code}\nwhile (!ready) {}\n{code}\n" + "\n".join(f"Note {i}: rail held high for {i * 10} ms" for i in range(8)))
            out += [f"{tk} {T} <https://example.org/lifecycle/JiraIssue> .", f"{tk} {GV_LBL} {lit(f'TK-{k:05d} rail issue {k}')} .",
                    f"{tk} <https://example.org/lifecycle/description> {lit(desc)} .", f"{tk} {j('status')} {lit(['Open', 'In Progress', 'Closed'][(k + rev) % 3])} .",
                    f"{tk} {j('assignee')} {people[k % 200]} ."]
            nc = 20 if k % 50 == 0 else 3 + k % 4
            for c in range(nc):
                cm = f"<{TS_T}TK-{k:05d}/c{c:02d}>"
                out += [f"{tk} {j('hasComment')} {cm} .", f"{cm} {T} {j('Comment')} .", f"{cm} {j('body')} {lit(f'Comment {c} on {k}: checked rail.\nSecond line')} .",
                        f"{cm} {j('author')} {people[(k + c) % 200]} .", f"{cm} {j('created')} {lit(f'2026-01-{1 + c % 28:02d}T{c % 24:02d}:00:00Z')} ."]
        return out
    files = {}
    for v in range(3):
        files[v] = os.path.join(d, f"tickets-v{v}.nt")
        with open(files[v], "w") as f:
            f.write("\n".join(tickets(v)) + "\n")
    return files


TS_SQL = """
insert into cs (title, action, author, base_version, status, subjects, graphs, edits, required, created, updated, applied_version)
select 'Jira sync ' || i, 'sparqlUpdate', 'dev-jira', 1, case when i %% 500 = 0 then 'proposed' else 'applied' end,
       array['https://example.org/fw/moda/tk/TK-' || lpad(((i * 7) %% %(n)s)::text, 5, '0'), 'https://example.org/fw/moda/tk/TK-' || lpad(((i * 13) %% %(n)s)::text, 5, '0')],
       '{feature/moda}', '[]', case when i %% 500 = 0 then '[{"group": "moda-fw-owners", "quorum": 1}]'::jsonb else '[]'::jsonb end,
       now() - make_interval(secs => i), now() - make_interval(secs => i), null
from generate_series(1, %(ncs)s) i;
insert into cs (title, action, author, base_version, status, subjects, graphs, edits, created, updated, applied_version)
select 'Jira import ' || i, 'importRdf', 'dev-jira', 1, 'applied', (select array_agg(lex) from term where kind = 1 and starts_with(lex, 'https://example.org/fw/moda/tk/')),
       '{feature/moda}', (select jsonb_agg(jsonb_build_array(1, 'g', 's' || k, 'p', 'o' || k)) from generate_series(1, 20000) k), now() - make_interval(days => i), now() - make_interval(days => i), 1
from generate_series(1, 6) i;
insert into cs (title, action, author, base_version, status, subjects, graphs, edits, adds, required, created, updated)
select 'Jira import pending', 'importRdf', 'dev-jira', 3, 'approved', (select array_agg(lex) from term where kind = 1 and starts_with(lex, 'https://example.org/fw/moda/tk/')),
       '{feature/moda}', (select jsonb_agg(jsonb_build_array(1, '<https://example.org/fw/graph/feature/moda>', '<https://example.org/fw/moda/tk/TK-' || lpad((k %% %(n)s)::text, 5, '0') || '>',
       '<https://example.org/lifecycle/description>', '"Rail ' || k || ' hangs after resume. ' || repeat(md5(k::text), 12) || '"')) from generate_series(1, 300000) k),
       300000, '[{"group": "moda-fw-owners", "quorum": 1}]', now(), now();
insert into comment (target, person, body, at)
select 'https://example.org/fw/moda/tk/TK-' || lpad((i %% %(n)s)::text, 5, '0'), 'dev-admin', 'Discussion ' || i, now() - make_interval(secs => i)
from generate_series(1, %(ncm)s) i;
analyze
"""


class TermScale:
    def __init__(self, db, port):
        self.db, self.port = db, free_port(port)
        self.base = f"http://127.0.0.1:{self.port}"
        self.dir = os.path.join(SHOTS, "ts")
        self.env = dict(os.environ, ONTO_PG_URL=db, ONTO_CONFIG=os.path.join(ROOT, FIXTURE_CONFIG), QUADRA_SLOW_MS="200")
        self.proc = None

    async def cli(self, *args):
        return await asyncio.to_thread(subprocess.run, cli_cmd("--schema", "pilot_ts", *args), cwd=ROOT, env=self.env, capture_output=True, text=True)

    async def start(self):
        import inspect
        import psycopg
        stamp = hashlib.sha256((inspect.getsource(ts_data) + TS_SQL + str(TS_N)).encode()).hexdigest()[:16]
        seeded = False

        def have():
            try:
                with psycopg.connect(self.db, autocommit=True) as c:
                    r = c.execute("select val from pilot_ts.meta where key = 'ts_stamp'").fetchone()
                    return r and r[0]
            except Exception:
                return None
        if await asyncio.to_thread(have) != stamp:
            files = await asyncio.to_thread(ts_data, self.dir, TS_N)
            r = await self.cli("init", "--reset")
            check(r.returncode == 0, f"terms scale: init {r.stderr[-300:]}")
            for v in range(3):
                r = await self.cli("load", files[v], "--graph", "feature/moda", "--replace")
                check(r.returncode == 0 and '"applied": true' in r.stdout, f"terms scale: load v{v} {r.stdout[-200:]} {r.stderr[-300:]}")

            def extra():
                with psycopg.connect(self.db, autocommit=True) as c:
                    c.execute("set search_path = pilot_ts, public")
                    for stmt in TS_SQL.split(";"):
                        if stmt.strip():
                            c.execute(stmt, {"n": TS_N, "ncs": 60000, "ncm": 60000})
                    c.execute("insert into meta values ('ts_stamp', %s) on conflict (key) do update set val = excluded.val", (stamp,))
            await asyncio.to_thread(extra)
            seeded = True
        self.proc = subprocess.Popen(cli_cmd("--schema", "pilot_ts", "serve", "--port", str(self.port)), cwd=ROOT, env=self.env,
                                     stdout=open(os.path.join(SHOTS, "server-ts.log"), "w"), stderr=subprocess.STDOUT)
        if not await wait_http(self.base + "/api/login/fixtures", self.proc, n=2400, log=os.path.join(SHOTS, "server-ts.log")):
            raise RuntimeError("terms scale server did not start " + open(os.path.join(SHOTS, "server-ts.log")).read()[-500:])
        return seeded

    async def close(self):
        if self.proc:
            self.proc.terminate()
            try:
                self.proc.wait(5)
            except subprocess.TimeoutExpired:
                self.proc.kill()


async def terms_scale(browser, db, port):
    from urllib.parse import quote
    S = TermScale(db, port)
    try:
        t0 = time.monotonic()
        seeded = await S.start()
        MODE["ts_seeded"] = seeded
        print(f"  terms scale: setup {time.monotonic() - t0:.1f}s{' (seeded)' if seeded else ''}, server {S.base}", flush=True)
        async with httpx.AsyncClient(base_url=S.base, headers={"Authorization": "Bearer dev-admin"}, timeout=60) as c:
            sess = await j(await c.get("/api/session"))
            k = sess.get("counts") or {}
            check(k.get("changesets") == 10000 and k.get("changesets_capped") is True and k.get("needs_me_capped") is False, f"terms scale: session counts are capped {k}")
        ctx = await browser.new_context(viewport={"width": 1440, "height": 900})
        ctx.set_default_timeout(30000)
        await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": S.base}])
        pg = await ctx.new_page()
        errs, live, reqs = [], {}, []
        pg.on("pageerror", lambda e: errs.append(str(e)))
        pg.on("request", lambda r: live.__setitem__(r, time.monotonic()) if "/api/" in r.url else None)

        def done(r):
            if r in live:
                reqs.append((r.url.split("/api/")[1].split("?")[0] + ("?" + r.url.split("tab=")[1].split("&")[0] if "tab=" in r.url else ""), (time.monotonic() - live.pop(r)) * 1000))
        pg.on("requestfinished", done)
        pg.on("requestfailed", done)
        T = TS_T + "TK-00050"
        t = time.monotonic()
        await pg.goto(S.base + "/term?tab=facts&iri=" + quote(T, safe=""))
        await wait_ready(pg, "term", -1)
        page_s = time.monotonic() - t
        print(f"  terms scale: term page {page_s * 1000:.0f} ms", flush=True)
        check(page_s <= TS_PAGE_S, f"terms scale: term page under {TS_PAGE_S:.1f}s ({page_s:.2f}s)")
        check(await pg.locator("table[data-list=facts] tbody tr").count() >= 2 and await pg.locator(".cs-card").count() == 1, "terms scale: facts and open change set card shown")
        check(await pg.locator(".tsec[data-sec=comments] .tcm").count() == 20 and await pg.locator(".tsec[data-sec=text] .titem").count() == 1, "terms scale: text and 20 comments shown")
        for tab in ("links", "history", "changesets", "comments", "facts"):
            s = await seq(pg)
            await pg.click(f".tabs [data-tab={tab}]")
            await wait_ready(pg, "term", s)
        for path, ms in sorted(reqs, key=lambda x: -x[1])[:6]:
            print(f"  terms scale: {path} {ms:.0f} ms", flush=True)
        slow = [(p, round(ms)) for p, ms in reqs if ms > TS_REQ_MS]
        check(reqs and not slow, f"terms scale: every term page request under {TS_REQ_MS:.0f} ms {slow[:6]}")
        log = open(os.path.join(SHOTS, "server-ts.log")).read()
        bad = [l[:160] for l in log.splitlines() if "slow sql" in l and "from cs" in l]
        check(not bad, f"terms scale: no slow change set reads {bad[:2]}")
        check(not errs, f"terms scale: no page errors {errs[:2]}")
        await ctx.close()
    finally:
        await S.close()


VEC = "https://example.org/vec/"
VOCAB = ["power", "rail", "suspend", "fan", "noise", "thermal", "boot", "hang", "display", "flicker", "audio", "crackle", "usb", "drop", "memory", "leak"]
TOPICS = [("power", "rail"), ("fan", "noise"), ("thermal", "boot"), ("display", "flicker"), ("audio", "crackle"), ("usb", "drop"), ("memory", "leak"), ("boot", "hang")]
EXT_MODEL = "pilot-circle-16"
QV = 'PREFIX quadra: <urn:quadra:>\n'


def word_vec(text):
    v = [0.0] * 16
    for w in re.findall(r"[a-z]+", text.lower()):
        if w in VOCAB:
            v[VOCAB.index(w)] += 1.0
    v[int(hashlib.md5(text.encode()).hexdigest(), 16) % 16] += 0.05
    n = sum(x * x for x in v) ** 0.5
    return [x / n for x in v]


def circle_vec(i, n=400):
    import math
    a = 2 * math.pi * i / n
    return [math.cos(a), math.sin(a)] + [0.0] * 14


def start_embedder(port):
    import http.server
    import threading

    class H(http.server.BaseHTTPRequestHandler):
        def do_POST(self):
            b = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            inp = b["input"] if isinstance(b["input"], list) else [b["input"]]
            out = json.dumps({"data": [{"index": i, "embedding": word_vec(t)} for i, t in enumerate(inp)], "model": b.get("model")}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(out)))
            self.end_headers()
            self.wfile.write(out)

        def log_message(self, *a):
            pass

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", port), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def vec_data(d):
    os.makedirs(d, exist_ok=True)
    lines = [f"@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .", f"@prefix t: <{VEC}ticket/> ."]
    for i in range(300):
        w1, w2 = TOPICS[i % 8]
        extra = VOCAB[(i * 7) % 16]
        lines.append(f't:T-{i} a t:Ticket ; rdfs:label "Ticket {i} {w1} {w2} {extra}" ; t:opened "2026-{1 + i % 12:02d}-01" .')
    files = {"tickets.ttl": "\n".join(lines) + "\n"}
    lines = [f"@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .", f"@prefix sc: <{VEC}sealed/> ."]
    for i in range(80):
        lines.append(f'sc:S-{i} a sc:Sealed ; rdfs:label "power rail suspend" .')
    files["sealed.ttl"] = "\n".join(lines) + "\n"
    lines = [f"@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .", f"@prefix ch: <{VEC}chunk/> ."]
    for i in range(400):
        lines.append(f'ch:C-{i} a ch:Chunk ; rdfs:label "Chunk {i}" .')
    files["chunks.ttl"] = "\n".join(lines) + "\n"
    rows = [{"node": f"{VEC}chunk/C-{i}", "hash": f"h{i}", "vector": circle_vec(i)} for i in range(400)]
    rows += [{"node": f"{VEC}loose/L-{i}", "hash": f"l{i}", "vector": circle_vec(i)} for i in range(5)]
    files["circle.jsonl"] = "".join(json.dumps(r) + "\n" for r in rows)
    for n, t in files.items():
        with open(os.path.join(d, n), "w") as f:
            f.write(t)


class Vec:
    def __init__(self, db, port):
        self.db = db
        self.port = free_port(port)
        self.eport = free_port(self.port + 1)
        self.base = f"http://127.0.0.1:{self.port}"
        self.dir = os.path.join(SHOTS, "vec")
        self.env = dict(os.environ, ONTO_PG_URL=db, ONTO_SCHEMA="pilot_vec", ONTO_CONFIG=os.path.join(ROOT, "pilot/fixture/vectors.yaml"),
                        PILOT_EMBED_URL=f"http://127.0.0.1:{self.eport}/v1")
        self.proc = self.emb = None

    async def cli(self, *args):
        return await asyncio.to_thread(subprocess.run, cli_cmd("--schema", "pilot_vec", *args), cwd=ROOT, env=self.env,
                                       capture_output=True, text=True)

    async def start(self):
        await asyncio.to_thread(vec_data, self.dir)
        self.emb = start_embedder(self.eport)
        r = await self.cli("init", "--reset")
        check(r.returncode == 0, f"vec: init scratch schema {r.stderr[-300:]}")
        self.proc = subprocess.Popen(cli_cmd("--schema", "pilot_vec", "serve", "--port", str(self.port)), cwd=ROOT, env=self.env,
                                     stdout=open(os.path.join(SHOTS, "server-vec.log"), "w"), stderr=subprocess.STDOUT)
        if not await wait_http(self.base + "/api/login/fixtures", self.proc):
            raise RuntimeError("vec server did not start " + open(os.path.join(SHOTS, "server-vec.log")).read()[-500:])
        self.A = Api(self.base)
        self.lead = self.A.as_("dev-vec-lead")
        self.reader = self.A.as_("dev-vec-reader")
        for g, f in (("tickets", "tickets.ttl"), ("sealed", "sealed.ttl"), ("chunks", "chunks.ttl")):
            with open(os.path.join(self.dir, f), "rb") as fh:
                r = await self.lead.post(f"/api/load?graph={g}", content=fh.read(), headers={"Content-Type": "text/turtle"})
            check(r.status_code == 201, f"vec: load {f} {r.status_code} {r.text[:200]}")
        r = await self.lead.post("/api/admin/embed")
        e = await j(r)
        check(r.status_code == 200 and e.get("terms", 0) >= 780 and not e.get("error"), f"vec: index embeddings {r.status_code} {str(e)[:200]}")

    async def close(self):
        if getattr(self, "A", None):
            await self.A.close()
        if self.proc:
            self.proc.terminate()
            try:
                self.proc.wait(5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        if self.emb:
            self.emb.shutdown()

    async def sel(self, c, q, stream=False):
        hq = {"Content-Type": "application/sparql-query", "Accept": "application/sparql-results+json" if stream else "application/json"}
        if stream:
            r = await c.post("/sparql", content=QV + q, headers=hq)
            return [{k: v["value"] for k, v in b.items()} for b in r.json()["results"]["bindings"]] if r.status_code == 200 else {"error": r.text[:300]}
        r = await c.post("/api/query", json={"query": QV + q, "size": 1000})
        b = await j(r)
        if r.status_code != 200:
            return {"error": str(b)[:300]}
        return [{v: (x or {}).get("value", (x or {}).get("iri")) if isinstance(x, dict) else x for v, x in zip(b["vars"], row)} for row in b["rows"]]

    async def explain(self, c, q):
        r = await c.post("/api/query/explain", json={"query": QV + q})
        return await j(r)

    def db1(self, sql, args=()):
        import psycopg
        with psycopg.connect(self.db, autocommit=True) as d:
            return d.execute(sql, args).fetchone()


def tail(x):
    return str(x).rsplit("/", 1)[-1]


async def g_hnsw(V):
    q = 'SELECT ?t ?s WHERE { ?t quadra:knn ("power rail suspend" 10) . BIND(quadra:similar(?t, "power rail suspend") AS ?s) } ORDER BY DESC(?s)'
    rows = await V.sel(V.reader, q, stream=True)
    ok = isinstance(rows, list)
    ids = [tail(r["t"]) for r in rows] if ok else []
    check(ok and len(ids) == 10 and all(i.startswith("T-") for i in ids) and all(int(i[2:]) % 8 == 0 for i in ids),
          f"hnsw: knn returns the 10 nearest power-rail tickets the reader may see past 80 nearer sealed nodes {ids} {rows if not ok else ''}")
    sc = [float(r["s"]) for r in rows] if ok else []
    check(sc == sorted(sc, reverse=True) and sc and 0.5 < sc[0] <= 1.0001, f"hnsw: similar() scores the candidates in order {sc[:4]}")
    ex = await V.explain(V.reader, q)
    plan = "\n".join(ex.get("plan", []))
    check("Index Scan using node_vec_hnsw_" in plan and "Order By" in plan, f"hnsw: the plan ranks through the HNSW index {plan[:600]} {str(ex)[:300]}")
    rows = await V.sel(V.lead, q, stream=True)
    lid = [tail(r["t"]) for r in rows] if isinstance(rows, list) else rows
    check(isinstance(lid, list) and len(lid) == 10 and all(i.startswith("S-") for i in lid), f"hnsw: the lead, who may read sealed nodes, gets them first {lid}")
    qx = 'SELECT ?t ?s WHERE { ?t quadra:knn ("power rail suspend" 10 "exact") . BIND(quadra:similar(?t, "power rail suspend") AS ?s) } ORDER BY DESC(?s)'
    ex = await V.explain(V.reader, qx)
    plan = "\n".join(ex.get("plan", []))
    check("node_vec_hnsw_" not in plan and "Sort" in plan, f"hnsw: \"exact\" sorts by true distance without the index {[x for x in plan.splitlines() if 'hnsw' in x or 'Sort' in x or 'One-Time' in x]}")
    rx = await V.sel(V.reader, qx)
    xs = [float(r["s"]) for r in rx] if isinstance(rx, list) else []
    xid = [tail(r["t"]) for r in rx] if isinstance(rx, list) else rx
    check(len(xs) == 10 and len(sc) == 10 and all(abs(a - b) <= 0.02 for a, b in zip(sorted(sc, reverse=True), xs)),
          f"hnsw: index search returns near-exact results on the small set {xid} {xs} {ids} {sc}")
    rows = await V.sel(V.reader, f'SELECT ?t WHERE {{ ?t quadra:knn (<{VEC}ticket/T-3> 3) }}')
    nid = [tail(r["t"]) for r in rows] if isinstance(rows, list) else rows
    check(isinstance(nid, list) and len(nid) == 3 and "T-3" in nid, f"hnsw: knn from a node finds the node and its neighbours {nid}")
    base = 'SELECT ?t ?d WHERE { ?t quadra:knn ("fan noise" 5) . ?t <https://example.org/vec/ticket/opened> ?d %s }'
    allr = await V.sel(V.reader, base % "")
    rows = await V.sel(V.reader, base % 'FILTER(?d >= "2026-06-01")')
    want = sorted(tail(r["t"]) for r in allr if r["d"] >= "2026-06-01") if isinstance(allr, list) else allr
    fid = sorted(tail(r["t"]) for r in rows) if isinstance(rows, list) else rows
    check(isinstance(allr, list) and len(allr) == 5 and all(int(tail(r["t"])[2:]) % 8 == 1 for r in allr) and fid == want,
          f"hnsw: knn candidates join later patterns and filters {fid} {want}")
    r = await V.reader.post("/api/query", json={"query": QV + 'SELECT ?t WHERE { ?t quadra:knn ("x" "bogus") }'})
    check(r.status_code == 400 and "vector search options" in r.text, f"hnsw: a bad option is a query error {r.status_code} {r.text[:200]}")


async def g_readonly(V):
    r = await V.lead.get("/api/admin/engines")
    w = await j(r)
    rd, st = w.get("reader") or {}, w.get("stream") or {}
    check(r.status_code == 200 and w.get("role") == "pilot_vec_reader" and rd.get("user") == "pilot_vec_reader" and rd.get("read_only") and rd.get("engine_read_only")
          and st.get("user") == "pilot_vec_reader" and st.get("read_only") and st.get("ro") and (w.get("writer") or {}).get("user") != "pilot_vec_reader",
          f"readonly: query engines and the stream pool run as the read-only role in read-only transactions {w}")
    r = await V.reader.get("/api/admin/engines")
    check(r.status_code == 403, f"readonly: engine identities are board-only {r.status_code}")
    before = V.db1("select (select count(*) from pilot_vec.term), (select count(*) from pilot_vec.node_vec), to_regclass('pilot_vec.text_vec') is null")
    agg = 'SELECT ?w (COUNT(?t) AS ?n) (CONCAT("topic-", ?w) AS ?k) WHERE { ?t a <https://example.org/vec/ticket/Ticket> ; <http://www.w3.org/2000/01/rdf-schema#label> ?l BIND(REPLACE(?l, "^Ticket [0-9]+ ([a-z]+).*$", "$1") AS ?w) } GROUP BY ?w ORDER BY ?w'
    a1 = await V.sel(V.reader, agg)
    a2 = await V.sel(V.reader, agg, stream=True)
    ok = isinstance(a1, list) and isinstance(a2, list)
    check(ok and len(a1) == 8 and sum(int(x["n"]) for x in a1) == 300 and [x["k"] for x in a1] == [x["k"] for x in a2] and a1[0]["k"].startswith("topic-"),
          f"readonly: computed values (COUNT, CONCAT, BIND) answer through the paged and streamed paths {str(a1)[:200]} {str(a2)[:200]}")
    r = await V.reader.post("/sparql", content='SELECT ?x WHERE { BIND("zz-not-yet-a-term" AS ?x) }', headers={"Content-Type": "application/sparql-query", "Accept": "text/csv"})
    check(r.status_code == 200 and "zz-not-yet-a-term" in r.text, f"readonly: a streamed constant that is not a stored term decodes on the stream connection {r.status_code} {r.text[:200]}")
    await V.sel(V.reader, 'SELECT ?t ?s WHERE { ?t quadra:knn ("usb drop memory" 5) BIND(quadra:similar(?t, "a brand new text") AS ?s) }')
    after = V.db1("select (select count(*) from pilot_vec.term), (select count(*) from pilot_vec.node_vec), to_regclass('pilot_vec.text_vec') is null")
    check(before == after and after[2], f"readonly: queries with computed values and text similarity write nothing {before} {after}")
    import psycopg
    errs = []
    for sql in ("insert into pilot_vec.cs (title) values ('x')", "delete from pilot_vec.node_vec", "create table pilot_vec.zz (a int)", "insert into pilot_vec.term (id, kind, lex, h) values (-5, 1, 'x', 'x')"):
        try:
            with psycopg.connect(V.db, options="-c role=pilot_vec_reader", autocommit=True) as d:
                d.execute(sql)
            errs.append("allowed")
        except psycopg.Error as e:
            errs.append(type(e).__name__)
    check(all(e == "InsufficientPrivilege" for e in errs), f"readonly: the reader role cannot write the dataset {errs}")
    r = await V.reader.post("/api/query", json={"query": "SELECT (COUNT(*) AS ?n) WHERE { ?s ?p ?o }"})
    check(r.status_code == 200, f"readonly: MCP and UI queries (/api/query) answer on the read-only engines {r.status_code} {r.text[:200]}")


async def g_extvec(V):
    import psycopg
    hold = psycopg.connect(V.db)
    hold.execute("set transaction isolation level repeatable read")
    hold.execute("select txid_current()")
    try:
        await g_extvec1(V)
    finally:
        hold.rollback()
        hold.close()


async def g_extvec1(V):
    L = V.A.as_("dev-vec-loader")
    with open(os.path.join(V.dir, "circle.jsonl"), "rb") as f:
        body = f.read()
    hd = {"Content-Type": "application/x-ndjson"}
    r = await L.post(f"/api/vectors?model={EXT_MODEL}", content=body, headers=hd)
    a = await j(r)
    check(r.status_code == 201 and a.get("received") == 405 and a.get("inserted") == 405 and a.get("rejected") == 0, f"extvec: 405 vectors load for any node {r.status_code} {str(a)[:300]}")
    r = await L.post(f"/api/vectors?model={EXT_MODEL}", content=body, headers=hd)
    b = await j(r)
    check(b.get("unchanged") == 405 and b.get("inserted") == 0 and b.get("updated") == 0, f"extvec: reloading the same hashes changes nothing {str(b)[:200]}")
    rows = [{"node": f"{VEC}chunk/C-{i}", "hash": f"h{i}-v2", "vector": circle_vec(i)} for i in range(10)]
    rows += [{"node": f"{VEC}chunk/C-x", "hash": "x", "vector": [1, 2]}, {"node": f"{VEC}chunk/C-y", "vector": circle_vec(1)}, {"node": "not an iri", "hash": "z", "vector": circle_vec(1)}]
    r = await L.post(f"/api/vectors?model={EXT_MODEL}", content="".join(json.dumps(x) + "\n" for x in rows) + "{broken\n", headers=hd)
    c = await j(r)
    check(r.status_code == 207 and c.get("updated") == 10 and c.get("rejected") == 4 and len(c.get("errors", [])) == 4, f"extvec: changed hashes update and bad rows are reported {r.status_code} {str(c)[:400]}")
    im = await j(await V.reader.get("/api/imports?kind=vectors"))
    it = {x.get("id"): x for x in im.get("items", [])}
    ia, ib, ic = it.get(a.get("import"), {}), it.get(b.get("import"), {}), it.get(c.get("import"), {})
    check(im.get("total") == 3 and ia.get("inserted") == 405 and ia.get("author") == "chunk-loader" and ib.get("unchanged") == 405 and ic.get("updated") == 10
          and ic.get("rejected") == 4 and ia.get("model") == EXT_MODEL, f"extvec: each vector load is one import entry with its counts {str(im)[:400]}")
    p1 = await j(await V.reader.get(f"/api/imports/rows?id={a.get('import')}&size=300"))
    p2 = await j(await V.reader.get(f"/api/imports/rows?id={a.get('import')}&size=300&after={p1.get('next')}"))
    p3 = await j(await V.reader.get(f"/api/imports/rows?id={c.get('import')}"))
    check(len(p1.get("items", [])) + len(p2.get("items", [])) == 395 and p2.get("next") is None and len(p3.get("items", [])) == 10
          and all(x.get("hash", "").endswith("-v2") for x in p3.get("items", [])), f"extvec: an import's rows list from node_vec, rows later rewritten belong to the newer import {len(p1.get('items', []))} {len(p2.get('items', []))} {len(p3.get('items', []))}")
    q = f'SELECT ?c ?s WHERE {{ ?c quadra:knn (<{VEC}chunk/C-100> 3 "model={EXT_MODEL}") BIND(quadra:similar(?c, <{VEC}chunk/C-100>, "model={EXT_MODEL}") AS ?s) }} ORDER BY DESC(?s)'
    got = await V.sel(V.reader, q)
    ids = [tail(x["c"]) for x in got] if isinstance(got, list) else got
    check(isinstance(ids, list) and ids[:1] == ["C-100"] and set(ids) == {"C-99", "C-100", "C-101"}, f"extvec: knn over loaded vectors finds the neighbours of a node {ids}")
    ex = await V.explain(V.reader, q)
    check(any("node_vec_hnsw_" in x for x in ex.get("plan", [])), f"extvec: the loaded model has its own HNSW index {ex.get('plan')} {ex.get('sql')}")
    got = await V.sel(V.lead, f'SELECT ?c WHERE {{ ?c quadra:knn (<{VEC}loose/L-2> 400 "model={EXT_MODEL}") }}')
    ids = [tail(x["c"]) for x in got] if isinstance(got, list) else got
    check(isinstance(ids, list) and len(ids) == 400 and not any(i.startswith("L-") for i in ids), f"extvec: vectors of nodes outside any readable graph never come back {len(ids) if isinstance(ids, list) else ids}")
    with open(os.path.join(V.dir, "own.jsonl"), "w") as f:
        f.write(json.dumps({"node": f"{VEC}ticket/T-5", "hash": "own", "vector": circle_vec(0)}) + "\n")
    r = await V.cli("vectors", "load", os.path.join(V.dir, "own.jsonl"), "--model", "pilot-words-16")
    o = json.loads(r.stdout.strip().splitlines()[-1]) if r.stdout.strip() else {}
    check(r.returncode == 0 and o.get("inserted", 0) + o.get("updated", 0) == 1, f"extvec: CLI vectors load {r.returncode} {r.stdout[-200:]} {r.stderr[-200:]}")
    await V.lead.post("/api/admin/embed")
    n_ext = V.db1("select count(*) from pilot_vec.node_vec where model = %s", (EXT_MODEL,))[0]
    own = V.db1("select v.h, v.src from pilot_vec.node_vec v join pilot_vec.term t on t.id = v.term where t.lex = %s and v.model = 'pilot-words-16'", (f"{VEC}ticket/T-5",))
    check(n_ext == 405 and own == ("own", 1), f"extvec: index embedding keeps loaded vectors of other models and of its own model {n_ext} {own}")
    m = await j(await V.reader.get("/api/vectors"))
    mm = {x["model"]: x for x in m.get("models", [])}
    check(mm.get(EXT_MODEL, {}).get("loaded") == 405 and m.get("default") == "pilot-words-16" and m.get("dim") == 16, f"extvec: models list counts {str(m)[:300]}")
    p1 = await j(await V.reader.get(f"/api/vectors?model={EXT_MODEL}&size=300"))
    p2 = await j(await V.reader.get(f"/api/vectors?model={EXT_MODEL}&size=300&after={urllib.parse.quote(p1.get('next') or '')}"))
    hs = {x["node"]: x["hash"] for x in p1.get("items", []) + p2.get("items", [])}
    check(len(hs) == 405 and hs.get(f"{VEC}chunk/C-3") == "h3-v2" and p2.get("next") is None, f"extvec: node hashes page so clients load only what changed {len(hs)}")
    r = await V.reader.post(f"/api/vectors?model={EXT_MODEL}", content=body, headers=hd)
    check(r.status_code == 403, f"extvec: only the board or the vectors permission loads {r.status_code}")
    r = await L.request("DELETE", f"/api/vectors?model={EXT_MODEL}", json={"nodes": [f"{VEC}loose/L-0"]})
    d = await j(r)
    check(d.get("deleted") == 1, f"extvec: delete by node {d}")
    r = await L.request("DELETE", f"/api/vectors?model={EXT_MODEL}", json={})
    d = await j(r)
    check(d.get("deleted") == 404, f"extvec: delete a model's loaded vectors {d}")

KBT = VEC + "kbt/"
KBC = VEC + "kbchunk/"
KBG = VEC + "kb/"
RDFS_L = "http://www.w3.org/2000/01/rdf-schema#label"
RDFS_C = "http://www.w3.org/2000/01/rdf-schema#comment"


async def g_cuts(V):
    L = V.lead
    T = "<http://www.w3.org/1999/02/22-rdf-syntax-ns#type>"
    rows = [f"<{KBT}OLD-1> {T} <{KBT}Ticket> <{KBG}OLD-1> .", f'<{KBT}OLD-1> <{KBT}opened> "2018-01-05" <{KBG}OLD-1> .',
            f'<{KBT}NEW-1> <{KBT}opened> "2018-02-01" <{KBG}OLD-1> .', f"<{KBT}OLD-1> <{KBT}relates> <{KBT}NEW-1> <{KBG}OLD-1> .",
            f'<{KBT}OLD-1> <{RDFS_L}> "Fan rattles at idle" <{KBG}OLD-1/s1> .', f'<{KBT}OLD-1> <{RDFS_C}> "first description of the rattle" <{KBG}OLD-1/s1> .',
            f'<{KBT}OLD-1> <{RDFS_L}> "Fan rattles at idle zebra fix" <{KBG}OLD-1/s2> .', f'<{KBT}OLD-1> <{RDFS_C}> "second description zebra" <{KBG}OLD-1/s2> .',
            f"<{KBT}NEW-1> {T} <{KBT}Ticket> <{KBG}NEW-1> .", f'<{KBT}NEW-1> <{RDFS_L}> "Voltage droop quokka" <{KBG}NEW-1> .',
            f'<{KBT}NEW-1> <{RDFS_C}> "secret quokka text from 2026" <{KBG}NEW-1> .']
    rows += [f'<{KBC}K-{i}> <{RDFS_L}> "Cut chunk {i}" <{KBG}{"OLD-1" if i % 20 == 0 else "NEW-1"}> .' for i in range(400)]
    nq = os.path.join(V.dir, "cuts.nq")
    with open(nq, "w") as f:
        f.write("\n".join(rows) + "\n")
    r = await V.cli("load", nq)
    check(r.returncode == 0, f"cuts: load dated ticket graphs {r.stdout[-200:]} {r.stderr[-300:]}")
    r = await L.post("/api/graphs/validity", json={"graphs": [
        {"graph": KBG + "OLD-1", "valid_from": "2018-01-01", "keys": ["OLD-1"]},
        {"graph": KBG + "OLD-1/s1", "valid_from": "2018-01-01", "valid_to": "2025-01-01", "keys": ["OLD-1"]},
        {"graph": KBG + "OLD-1/s2", "valid_from": "2025-01-01", "keys": ["OLD-1"]},
        {"graph": KBG + "NEW-1", "valid_from": "2026-03-01", "keys": ["NEW-1"]}]})
    check(r.status_code == 200, f"cuts: validity for the ticket graphs {r.status_code} {r.text[:200]}")
    R = V.reader
    C19 = V.A.as_("dev-vec-reader", **{"X-Quadra-Asof": "2019-06-01"})
    HN = V.A.as_("dev-vec-reader", **{"X-Quadra-Hide": "NEW-1"})

    async def s(c, q, **kw):
        r = await c.get("/api/search", params=dict(q=q, **kw))
        return await j(r)

    got = {}
    for _ in range(200):
        got = await s(R, "rattles")
        if any(x.get("label") == "Fan rattles at idle zebra fix" for x in got.get("items", [])):
            break
        await asyncio.sleep(0.02)
    it = {tail(x["iri"]): x for x in got.get("items", [])}
    check(it.get("OLD-1", {}).get("label") == "Fan rattles at idle zebra fix" and it["OLD-1"].get("definition") == "second description zebra",
          f"cuts: without as-of, search shows the current summary version {it.get('OLD-1')}")
    q0 = await s(R, "quokka")
    check(any(tail(x["iri"]) == "NEW-1" for x in q0.get("items", [])), f"cuts: without as-of, the 2026 ticket is searchable {str(q0)[:200]}")
    q1, z1, r1 = await s(C19, "quokka"), await s(C19, "zebra"), await s(C19, "rattles")
    it = {tail(x["iri"]): x for x in r1.get("items", [])}
    check(q1.get("total") == 0 and z1.get("total") == 0, f"cuts: at 2019 the 2026 ticket and later summary text do not match {str(q1)[:200]} {str(z1)[:200]}")
    check(it.get("OLD-1", {}).get("label") == "Fan rattles at idle" and it["OLD-1"].get("definition") == "first description of the rattle",
          f"cuts: at 2019 search shows the summary version valid then {it.get('OLD-1')}")
    fa = {x["value"]: x["n"] for x in (await s(R, "", type=KBT + "Ticket")).get("facets", {}).get("type", [])}
    fb = {x["value"]: x["n"] for x in (await s(C19, "", type=KBT + "Ticket")).get("facets", {}).get("type", [])}
    check(fa.get(KBT + "Ticket") == 2 and fb.get(KBT + "Ticket") == 1, f"cuts: type facet counts apply the cut {fa} {fb}")
    hq = await s(HN, "quokka")
    check(hq.get("total") == 0, f"cuts: a hidden ticket drops out of search {str(hq)[:200]}")
    st = [(await C19.get(u, params={"iri": KBT + "NEW-1"})).status_code for u in ("/api/terms", "/api/terms/preview")]
    fn = await j(await C19.get("/api/terms/facts", params={"iri": KBT + "NEW-1"}))
    fh = await j(await HN.get("/api/terms/facts", params={"iri": KBT + "NEW-1"}))
    f0 = await j(await R.get("/api/terms/facts", params={"iri": KBT + "NEW-1"}))
    check(st == [404, 404] and fn.get("items") == [] and fh.get("items") == [] and len(f0.get("items", [])) >= 3,
          f"cuts: a ticket created after the cut has no term page and no facts, even facts filed in an older graph {st} {str(fn)[:200]} {str(fh)[:200]} {len(f0.get('items', []))}")
    fo = await j(await C19.get("/api/terms/facts", params={"iri": KBT + "OLD-1"}))
    vals = [str((x.get("value") or {}).get("value", (x.get("value") or {}).get("iri", ""))) for x in fo.get("items", [])]
    check("first description of the rattle" in vals and not any("zebra" in v for v in vals), f"cuts: facts at 2019 hold only quads from graphs valid then {vals}")
    tp = await j(await C19.get("/api/terms", params={"iri": KBT + "OLD-1"}))
    links = [x.get("value", {}).get("label") for x in tp.get("facts", {}).get("items", []) if x.get("value", {}).get("iri") == KBT + "NEW-1"]
    check(tp.get("label") == "Fan rattles at idle" and links and all(lb is None for lb in links),
          f"cuts: the term page at 2019 shows the old summary and no label for the later ticket it links to {tp.get('label')} {links}")
    sm0 = await j(await R.get("/api/similar", params={"text": "Voltage droop quokka"}))
    sm1 = await j(await C19.get("/api/similar", params={"text": "Voltage droop quokka"}))
    check(any(tail(x["iri"]) == "NEW-1" for x in sm0) and not any(tail(x["iri"]) == "NEW-1" for x in sm1), f"cuts: /api/similar applies the cut {str(sm0)[:150]} {str(sm1)[:150]}")
    bad = [(await C19.get(u, params={"iri": KBT + "OLD-1"})).status_code for u in ("/api/terms/history", "/api/changesets", "/api/diff")]
    check(bad == [400, 400, 400], f"cuts: routes that cannot apply a cut refuse a request carrying one {bad}")
    ms = await mcp_tool(V.base, "dev-vec-reader", "onto_search", {"q": "quokka"}, "--asof", "2019-06-01")
    mf = await mcp_tool(V.base, "dev-vec-reader", "onto_facts", {"iri": KBT + "NEW-1"}, "--asof", "2019-06-01")
    check(ms.get("total") == 0 and mf.get("items") == [], f"cuts: MCP tools (onto_search, onto_facts) apply the client's as-of {str(ms)[:150]} {str(mf)[:150]}")
    RP = V.A.as_("dev-vec-replay", **{"X-Quadra-Asof": "2019-06-01"})
    RP0 = V.A.as_("dev-vec-replay")
    hq = {"Content-Type": "application/sparql-query", "Accept": "application/sparql-results+json"}
    sq = f"SELECT ?l WHERE {{ ?s <{RDFS_L}> ?l FILTER(STRSTARTS(STR(?s), \"{KBT}\")) }}"
    a = await RP.get("/api/search", params={"q": "quokka"})
    b = await RP0.post("/sparql", content=sq, headers=hq)
    c = await RP.post("/sparql", content=sq, headers=hq)
    ls = sorted(x["l"]["value"] for x in c.json()["results"]["bindings"]) if c.status_code == 200 else c.text[:200]
    check(a.status_code == 403 and b.status_code == 400 and ls == ["Fan rattles at idle"],
          f"cuts: a replay token allowed only /sparql gets 403 elsewhere, 400 without as-of, and filtered rows with it {a.status_code} {b.status_code} {ls}")
    LD = V.A.as_("dev-vec-loader")
    body = "".join(json.dumps({"node": f"{KBC}K-{i}", "hash": f"k{i}", "vector": circle_vec(i)}) + "\n" for i in range(400))
    r = await LD.post("/api/vectors?model=cut-16", content=body, headers={"Content-Type": "application/x-ndjson"})
    check(r.status_code == 201, f"cuts: load chunk vectors {r.status_code} {r.text[:200]}")
    kq = 'SELECT ?c WHERE {{ ?c quadra:knn (<{0}K-1> {1} "model=cut-16") }}'
    a15 = await V.sel(C19, kq.format(KBC, 15))
    a30 = await V.sel(C19, kq.format(KBC, 30))
    n15 = await V.sel(R, kq.format(KBC, 15))
    ia = [int(tail(x["c"])[2:]) for x in a15] if isinstance(a15, list) else a15
    ib = [int(tail(x["c"])[2:]) for x in a30] if isinstance(a30, list) else a30
    check(isinstance(ia, list) and len(ia) == 15 and all(i % 20 == 0 for i in ia) and isinstance(ib, list) and len(ib) == 20 and all(i % 20 == 0 for i in ib),
          f"cuts: knn at a sparse cut returns the full k from the 20 visible chunks {ia} {ib}")
    check(isinstance(n15, list) and len(n15) == 15 and any(int(tail(x["c"])[2:]) % 20 for x in n15), f"cuts: knn without as-of ranks all chunks {n15 if not isinstance(n15, list) else len(n15)}")
    ex = await j(await C19.post("/api/query/explain", json={"query": QV + kq.format(KBC, 15), "analyze": True}))
    pl = ex.get("plan", [])
    hn = [i for i, x in enumerate(pl) if "node_vec_hnsw_" in x]
    check(hn and all("never executed" in pl[i] for i in hn), f"cuts: at a sparse cut knn skips the HNSW scan and ranks the visible rows exactly {[pl[i] for i in hn]} {str(ex)[:200]}")
    m0 = await j(await R.get("/api/vectors", params={"model": "cut-16", "size": 500}))
    check(len(m0.get("items", [])) == 400 and not any(x.get("stale") for x in m0.get("items", [])), f"cuts: freshly loaded vectors are not stale {str(m0)[:200]}")
    with open(nq, "w") as f:
        f.write(f'<{KBC}K-0> <{RDFS_C}> "changed chunk text" <{KBG}OLD-1> .\n')
    await V.cli("load", nq)
    stl = []
    for _ in range(200):
        m1 = await j(await R.get("/api/vectors", params={"model": "cut-16", "size": 500}))
        stl = [tail(x["node"]) for x in m1.get("items", []) if x.get("stale")]
        if stl:
            break
        await asyncio.sleep(0.02)
    mm = {x["model"]: x for x in (await j(await R.get("/api/vectors"))).get("models", [])}
    check(stl == ["K-0"] and mm.get("cut-16", {}).get("stale") == 1, f"cuts: vectors whose node text changed since load are listed stale {stl} {mm.get('cut-16')}")
    await LD.request("DELETE", "/api/vectors?model=cut-16", json={})



CS = "https://example.org/kb/"
CSK, CSG, CSS, CSP = CS + "ticket/", CS + "g/", CS + "schema/", CS + "person/"
CS_N = int(os.environ.get("PILOT_CS_TICKETS") or 17000)
CS_REQ_MS = float(os.environ.get("PILOT_CS_REQ_MS") or 1000)
CS_T0 = dt.datetime(2016, 1, 1, tzinfo=dt.timezone.utc)
CS_SPAN = (dt.datetime(2026, 6, 30, tzinfo=dt.timezone.utc) - CS_T0).total_seconds()
CS_WORDS = ["rail", "droop", "resume", "hang", "fan", "clock", "gate", "reset", "thermal", "throttle", "voltage", "spike", "boot", "loop", "fuse",
            "sensor", "drift", "link", "train", "retry", "timeout", "deadlock", "power", "state", "wake", "sleep", "firmware", "mailbox", "doorbell", "fault",
            "watchdog", "stall", "lane", "margin", "jitter", "current", "limit", "ramp", "telemetry", "counter", "overflow", "parity", "ecc", "scrub", "flush"]


def cs_key(k):
    return f"RAIL-{k + 1}"


def cs_created(k):
    return CS_T0 + dt.timedelta(seconds=k * CS_SPAN / CS_N)


def cs_shape(k):
    nv = 1 + k % 3
    nc = 25 if k % 100 == 0 else k % 7
    later = k + CS_N // 3 if k % 50 == 0 and k + CS_N // 3 < CS_N else None
    return nv, nc, later


def cs_versions(k):
    c, nv = cs_created(k), cs_shape(k)[0]
    return [(c + dt.timedelta(days=40 * v), c + dt.timedelta(days=40 * (v + 1)) if v + 1 < nv else None) for v in range(nv)]


def cs_label(k, v):
    r = k * 7919 + v * 104729
    return f"{cs_key(k)} {CS_WORDS[r % 45]} {CS_WORDS[(r // 45) % 45]} {CS_WORDS[(r // 2025) % 45]} rev{v + 1}"


def cs_data(path):
    import random
    rnd = random.Random(7)
    lit = lambda x: '"' + str(x).replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n") + '"'
    iso = lambda t: t.strftime("%Y-%m-%dT%H:%M:%SZ")
    T, L = RDF_T, GV_LBL
    pg = f"<{CS}graph/people>"
    validity = []
    with open(path, "w") as f:
        for p in range(300):
            f.write(f"<{CSP}p{p:03d}> {L} {lit(f'Person {p:03d}')} {pg} .\n")
        for k in range(CS_N):
            key, tk, c = cs_key(k), f"<{CSK}{cs_key(k)}>", cs_created(k)
            nv, nc, later = cs_shape(k)
            g = f"{CSG}{key}"
            out = [f"{tk} {T} <{CSS}Ticket>", f"{tk} <{CSS}key> {lit(key)}", f"{tk} <{CSS}status> {lit(['Open', 'In Progress', 'Closed', 'Resolved'][k % 4])}",
                   f"{tk} <{CSS}priority> {lit(['P1', 'P2', 'P3'][k % 3])}", f"{tk} <{CSS}assignee> <{CSP}p{k % 300:03d}>", f"{tk} <{CSS}created> {lit(iso(c))}",
                   f"{tk} <{CSS}component> {lit('Module ' + 'ABCDEFGH'[k % 8])}"]
            if k > 10:
                out.append(f"{tk} <{CSS}relates> <{CSK}{cs_key(k - 1 - k % 10)}>")
            if later is not None:
                out += [f"{tk} <{CSS}relates> <{CSK}{cs_key(later)}>", f"<{CSK}{cs_key(later)}> <{CSS}mentioned> {lit(iso(c)[:10])}"]
            for q in out:
                f.write(f"{q} <{g}> .\n")
            validity.append({"graph": g, "valid_from": iso(c), "keys": [key]})
            for v, (vf, vt) in enumerate(cs_versions(k)):
                gv = f"{g}/s{v + 1}"
                logs = "\n".join(f"[{iso(vf)}] smu: msg 0x{rnd.getrandbits(32):08x} arg 0x{rnd.getrandbits(32):08x} resp 0x{rnd.getrandbits(16):04x}" for _ in range(30))
                desc = (f"h2. Summary\n{cs_label(k, v)}.\n\nh3. Steps\n# Suspend the board\n# Resume after {10 + k % 50} s\n# Read the rail state\n\n"
                        f"h3. Expected\nRail returns within {k % 9 + 1} ms.\n\nh3. Log\n{{noformat}}\n{logs}\n{{noformat}}\n")
                f.write(f"{tk} {L} {lit(cs_label(k, v))} <{gv}> .\n{tk} <{CSS}description> {lit(desc)} <{gv}> .\n")
                validity.append({"graph": gv, "valid_from": iso(vf), **({"valid_to": iso(vt)} if vt else {}), "keys": [key]})
            for i in range(nc):
                gc, cm, at = f"{g}/c{i + 1}", f"<{CSK}{key}/c{i + 1}>", c + dt.timedelta(days=5 * (i + 1))
                body = f"Comment {i + 1} on {key}: checked the {CS_WORDS[(k + i) % 45]} path again.\n" + " ".join(CS_WORDS[(k * 3 + i * 5 + j) % 45] for j in range(70))
                for q in (f"{tk} <{CSS}hasComment> {cm}", f"{cm} {T} <{CSS}Comment>", f"{cm} <{CSS}body> {lit(body)}", f"{cm} <{CSS}author> <{CSP}p{(k + i) % 300:03d}>",
                          f"{cm} <{CSS}created> {lit(iso(at))}"):
                    f.write(f"{q} <{gc}> .\n")
                validity.append({"graph": gc, "valid_from": iso(at), "keys": [key]})
    return validity


async def g_cutscale(db):
    import psycopg
    import statistics
    from urllib.parse import urlparse as up
    u = up(db)
    sdb = db.rsplit("/", 1)[0] + "/onto_cutscale"
    keep = os.environ.get("PILOT_CS_KEEP") == "1"
    d = os.path.join(SHOTS, "cutscale")
    os.makedirs(d, exist_ok=True)
    cfg = os.path.join(ROOT, "pilot/fixture/cutscale.yaml")
    env = dict(os.environ, ONTO_PG_URL=sdb, ONTO_CONFIG=cfg, QUADRA_SLOW_MS="500")
    cli = lambda *a: subprocess.run(cli_cmd("--schema", "kb", *a), cwd=ROOT, env=env, capture_output=True, text=True)
    stamp = f"{CS_N}:" + hashlib.sha256(__import__("inspect").getsource(cs_data).encode()).hexdigest()[:12]

    def have():
        try:
            with psycopg.connect(sdb, autocommit=True) as c:
                r = c.execute("select val from kb.meta where key = 'cs_stamp'").fetchone()
                return r and r[0]
        except Exception:
            return None
    if subprocess.run(["psql", sdb, "-Atc", "select 1"], capture_output=True).returncode != 0:
        subprocess.run(["createdb", "-h", u.hostname, "-p", str(u.port), "-U", u.username or "onto", "onto_cutscale"], check=True)
    seeded = await asyncio.to_thread(have) != stamp
    validity = None
    if seeded:
        t = time.monotonic()
        nq = os.path.join(d, "kb.nq")
        validity = await asyncio.to_thread(cs_data, nq)
        print(f"  cutscale: generated {CS_N} tickets, {len(validity)} dated graphs, {os.path.getsize(nq) / 1e6:.0f} MB in {time.monotonic() - t:.1f}s", flush=True)
        r = await asyncio.to_thread(cli, "init", "--reset")
        check(r.returncode == 0, f"cutscale: init {r.stderr[-300:]}")
        t = time.monotonic()
        r = await asyncio.to_thread(cli, "load", nq)
        check(r.returncode == 0, f"cutscale: load {r.stdout[-200:]} {r.stderr[-300:]}")
        print(f"  cutscale: load {time.monotonic() - t:.1f}s", flush=True)
    port = free_port(7790)
    log = os.path.join(SHOTS, "server-cutscale.log")
    t = time.monotonic()
    proc = subprocess.Popen(cli_cmd("--schema", "kb", "serve", "--port", str(port)), cwd=ROOT, env=env, stdout=open(log, "w"), stderr=subprocess.STDOUT)
    base = f"http://127.0.0.1:{port}"
    A = Api(base)
    try:
        if not await wait_http(base + "/api/login/fixtures", proc, n=24000, log=log):
            raise RuntimeError("cutscale server did not start " + open(log).read()[-500:])
        up_s = time.monotonic() - t
        LD, R, K = A.as_("dev-kb-lead"), A.as_("dev-kb-reader"), A.as_("dev-kb-agent")
        st = {}
        for _ in range(1200):
            st = await j(await R.get("/api/index/status", params={"while": "rebuilding", "timeout": "25"}))
            if st.get("state") in ("ready", "failed") or "state" not in st:
                break
        print(f"  cutscale: server listening {up_s:.1f}s, index {st.get('state')} {time.monotonic() - t:.1f}s after start ({st.get('terms')} terms)", flush=True)
        if seeded:
            t = time.monotonic()
            for i in range(0, len(validity), 5000):
                r = await LD.post("/api/graphs/validity", json={"graphs": validity[i:i + 5000]}, timeout=600)
                check(r.status_code == 200, f"cutscale: validity batch {i} {r.status_code} {r.text[:200]}")
            print(f"  cutscale: validity for {len(validity)} graphs {time.monotonic() - t:.1f}s", flush=True)
            for _ in range(1200):
                st = await j(await R.get("/api/index/status", params={"while": "rebuilding", "timeout": "25"}))
                if st.get("state") != "rebuilding":
                    break
            with psycopg.connect(sdb, autocommit=True) as c:
                c.execute("analyze")
                c.execute("insert into kb.meta values ('cs_stamp', %s) on conflict (key) do update set val = excluded.val", (stamp,))
        with psycopg.connect(sdb, autocommit=True) as c:
            size = c.execute("select pg_database_size(current_database())").fetchone()[0]
            nq_ = c.execute("select count(*) from kb.quad_head").fetchone()[0]
            ng = c.execute("select count(*) from kb.graph_meta").fetchone()[0]
            nix = c.execute("select count(*) from kb.ix").fetchone()[0]
        print(f"  cutscale: DB {size / 1e9:.2f} GB, {nq_} quads, {ng} graphs, {nix} index rows", flush=True)

        def last_before(cut, cond):
            return max(k for k in range(CS_N) if cs_created(k) <= cut and cond(k))
        c18 = dt.datetime(2018, 6, 1, tzinfo=dt.timezone.utc)
        vis18 = sum(1 for k in range(CS_N) if cs_created(k) <= c18)
        X = max(12, CS_N // 85)
        Y = last_before(c18, lambda k: cs_shape(k)[0] == 3 and cs_versions(k)[1][0] <= c18 < cs_versions(k)[1][1])
        O = next(k for k in range(CS_N) if cs_shape(k)[2] is not None and cs_created(cs_shape(k)[2]) > c18 and cs_created(k) <= c18)
        LT = cs_shape(O)[2]
        iri = lambda k: CSK + cs_key(k)
        hide200 = ",".join(cs_key(k) for k in range(0, 4000, 20))
        scen = [("no cut", R), ("cut 2018", A.as_("dev-kb-agent", **{"X-Quadra-Asof": "2018-06-01"})),
                ("cut 2022", A.as_("dev-kb-agent", **{"X-Quadra-Asof": "2022-01-01"})), ("cut 2025", A.as_("dev-kb-agent", **{"X-Quadra-Asof": "2025-06-01"})),
                ("hide 1", A.as_("dev-kb-reader", **{"X-Quadra-Hide": cs_key(X)})), ("hide 200", A.as_("dev-kb-reader", **{"X-Quadra-Hide": hide200})),
                ("cut 2022 + hide 200", A.as_("dev-kb-agent", **{"X-Quadra-Asof": "2022-01-01", "X-Quadra-Hide": hide200}))]
        probes = [("terms list", "/api/search", {"size": "50"}), ("terms list p20", "/api/search", {"size": "50", "page": "20"}),
                  ("search droop", "/api/search", {"q": "droop", "size": "50"}), ("search key", "/api/search", {"q": cs_key(X + 7), "size": "20"}),
                  ("type facet", "/api/search", {"type": CSS + "Ticket", "size": "50"}),
                  ("term page", "/api/terms", {"iri": iri(X + 1)}), ("facts", "/api/terms/facts", {"iri": iri(X + 1)}),
                  ("facts in", "/api/terms/facts", {"iri": iri(X + 1), "direction": "in"}), ("preview", "/api/terms/preview", {"iri": iri(X + 1)}),
                  ("comments", "/api/terms/thread", {"iri": iri(X)}),
                  ("facts count", "/api/terms/count", {"iri": iri(X + 1), "tab": "facts"})]
        res = {}
        for name, c in scen:
            for pn, path, params in probes:
                ms, r = [], None
                for _ in range(5):
                    t = time.monotonic()
                    r = await c.get(path, params=params, timeout=120)
                    ms.append((time.monotonic() - t) * 1000)
                res[(name, pn)] = (statistics.median(ms), max(ms), r.status_code)
                check(r.status_code == 200, f"cutscale: {name} {pn} {r.status_code} {r.text[:160]}")
        try:
            mcp = await cs_mcp(base, [("no cut", "dev-kb-reader", {}), ("cut 2018", "dev-kb-agent", {"ONTO_ASOF": "2018-06-01"}),
                                      ("cut 2022 + hide 200", "dev-kb-agent", {"ONTO_ASOF": "2022-01-01", "ONTO_HIDE": hide200})], iri(X + 1))
        except BaseExceptionGroup as e:
            mcp = {}
            def leaves(x):
                return [y for z in x.exceptions for y in leaves(z)] if isinstance(x, BaseExceptionGroup) else [x]
            check(False, f"cutscale: mcp session {[f'{type(x).__name__}: {str(x)[:300]}' for x in leaves(e)]}")
        for (name, pn), ms in mcp.items():
            res[(name, pn)] = ms
        print("  cutscale: median ms (max) per request", flush=True)
        pns = [p[0] for p in probes] + ["mcp onto_search", "mcp onto_get", "mcp onto_facts"]
        print("  cutscale: " + " | ".join(["probe".ljust(15)] + [n[0].ljust(14) for n in scen]), flush=True)
        for pn in pns:
            cells = [f"{res[(n, pn)][0]:7.0f} ({res[(n, pn)][1]:5.0f})" if (n, pn) in res else "-".ljust(14) for n, _ in scen]
            print("  cutscale: " + " | ".join([pn.ljust(15)] + cells), flush=True)
        slow = [(n, p, round(v[0])) for (n, p), v in res.items() if v[0] > CS_REQ_MS]
        check(not slow, f"cutscale: every median request under {CS_REQ_MS:.0f} ms {slow[:8]}")
        C18 = scen[1][1]
        tf = await j(await C18.get("/api/search", params={"type": CSS + "Ticket", "size": "1"}))
        t0 = await j(await R.get("/api/search", params={"type": CSS + "Ticket", "size": "1"}))
        cap0 = t0.get("cap") or 10000
        check(tf.get("total") == vis18 and not tf.get("total_capped") and t0.get("total") == min(CS_N, cap0) and t0.get("total_capped") == (CS_N > cap0),
              f"cutscale: ticket totals at 2018 {tf.get('total')} want {vis18}, no cut {t0.get('total')} capped {t0.get('total_capped')} want {min(CS_N, cap0)}")
        seen = []
        for q in ("droop", "rail", "rev3", ""):
            for pgn in (1, 2, 3):
                b = await j(await C18.get("/api/search", params={"q": q, "size": "100", "page": str(pgn)}))
                seen += [x for x in b.get("items", []) if x["iri"].startswith(CSK)]
        late = [x["iri"] for x in seen if "/c" not in x["iri"][len(CSK):] and cs_created(int(x["iri"][len(CSK) + 5:]) - 1) > c18]
        check(seen and not late, f"cutscale: search at 2018 lists only tickets created by then ({len(seen)} seen) {late[:4]}")
        yl = {x["iri"]: x.get("label") for x in (await j(await C18.get("/api/search", params={"q": cs_key(Y), "size": "20"}))).get("items", [])}
        tp = await j(await C18.get("/api/terms", params={"iri": iri(Y)}))
        check(yl.get(iri(Y)) == cs_label(Y, 1) and tp.get("label") == cs_label(Y, 1), f"cutscale: at 2018 {cs_key(Y)} shows the summary valid then {yl.get(iri(Y))} {tp.get('label')} want {cs_label(Y, 1)}")
        y0 = await j(await R.get("/api/terms", params={"iri": iri(Y)}))
        check(y0.get("label") == cs_label(Y, 2), f"cutscale: without a cut {cs_key(Y)} shows the current summary {y0.get('label')}")
        st_ = [(await C18.get(p, params={"iri": iri(LT)})).status_code for p in ("/api/terms", "/api/terms/preview")]
        fl = await j(await C18.get("/api/terms/facts", params={"iri": iri(LT)}))
        f0 = await j(await R.get("/api/terms/facts", params={"iri": iri(LT)}))
        to = await j(await C18.get("/api/terms", params={"iri": iri(O)}))
        links = [x.get("value", {}).get("label") for x in to.get("facts", {}).get("items", []) if x.get("value", {}).get("iri") == iri(LT)]
        check(st_ == [404, 404] and fl.get("items") == [] and f0.get("items"), f"cutscale: {cs_key(LT)} (created after the cut, mentioned in {cs_key(O)}'s graph) has no term page or facts at 2018 {st_} {str(fl)[:150]}")
        check(links and all(lb is None for lb in links), f"cutscale: {cs_key(O)} at 2018 links to {cs_key(LT)} without its label {links}")
        H = scen[4][1]
        hs = await j(await H.get("/api/search", params={"q": cs_key(X)}))
        hf = await j(await H.get("/api/terms/facts", params={"iri": iri(X)}))
        hc = await j(await H.get("/api/terms/thread", params={"iri": iri(X)}))
        check(not any(x["iri"] == iri(X) for x in hs.get("items", [])) and hf.get("items") == [] and hc.get("total") == 0 and (await H.get("/api/terms", params={"iri": iri(X)})).status_code == 404,
              f"cutscale: a hidden ticket has no search hit, facts, comments or term page {str(hs)[:120]} {str(hf)[:120]} {hc.get('total')}")
        cc = await j(await C18.get("/api/terms/thread", params={"iri": iri(Y)}))
        want = sum(1 for i in range(cs_shape(Y)[1]) if cs_created(Y) + dt.timedelta(days=5 * (i + 1)) <= c18)
        check(cc.get("total") == want, f"cutscale: comments at 2018 are those posted by then {cc.get('total')} want {want}")
        a = (await K.get("/api/search", params={"q": "droop"})).status_code
        b = (await scen[1][1].get("/api/changesets")).status_code
        check(a == 400 and b in (400, 403), f"cutscale: the KB agent token needs a cut and keeps to its routes {a} {b}")
    finally:
        await A.close()
        proc.terminate()
        try:
            proc.wait(10)
        except subprocess.TimeoutExpired:
            proc.kill()
        if not keep:
            subprocess.run(["dropdb", "-h", u.hostname, "-p", str(u.port), "-U", u.username or "onto", "--if-exists", "onto_cutscale"], capture_output=True)
            shutil.rmtree(d, ignore_errors=True)


async def cs_mcp(base, scen, term):
    import statistics
    from mcp import ClientSession, StdioServerParameters
    from mcp.client.stdio import stdio_client
    out = {}
    for name, token, extra in scen:
        params = StdioServerParameters(command=mcp_cmd()[0], args=mcp_cmd()[1], env=dict(os.environ, ONTO_URL=base, ONTO_TOKEN=token, **extra), cwd=ROOT)
        async with stdio_client(params) as (r, w):
            async with ClientSession(r, w) as s:
                await s.initialize()
                for tool, args in (("onto_search", {"q": "droop", "size": 20}), ("onto_get", {"iri": term}), ("onto_facts", {"iri": term})):
                    ms, res = [], None
                    for _ in range(5):
                        t = time.monotonic()
                        res = await s.call_tool(tool, args)
                        ms.append((time.monotonic() - t) * 1000)
                    out[(name, "mcp " + tool)] = (statistics.median(ms), max(ms), 0 if res.is_error else 200)
                    check(not res.is_error, f"cutscale: {name} mcp {tool} {res.content[0].text[:160] if res.content else ''}")
    return out


VEC_GROUPS = ["hnsw", "readonly", "extvec", "cuts"]


async def run_vec(groups, db, port):
    V = Vec(db, port)
    try:
        t = time.monotonic()
        await V.start()
        print(f"vec setup {time.monotonic() - t:.1f}s, server {V.base}", flush=True)
        for g, fn in (("hnsw", g_hnsw), ("readonly", g_readonly), ("extvec", g_extvec), ("cuts", g_cuts)):
            if g not in groups:
                continue
            t = time.monotonic()
            try:
                await fn(V)
            except Exception as e:
                import traceback
                check(False, f"group {g} raised {type(e).__name__}: {str(e)[:300]} at {[f.lineno for f in traceback.extract_tb(e.__traceback__) if f.filename.endswith('pilot.py')][-1:]}")
            print(f"group {g} {time.monotonic() - t:.1f}s", flush=True)
    finally:
        await V.close()


QG = "https://example.org/fw/graph/"
QL = "http://www.w3.org/2000/01/rdf-schema#label"
QREL = "https://example.org/fw/component/feeds"
QDATA = {
    "hw/power": f"""@prefix comp: <{COMP}> .
@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .
comp:Q-1 rdfs:label "Rail stays on after suspend" ; comp:feeds comp:Q-2 .
comp:Q-2 rdfs:label "Rail sequencing"@en ; comp:feeds <https://example.org/fw/reg/Q-9> .
comp:Q-3 rdfs:label "Fan curve ✓" ; comp:size "42"^^<http://www.w3.org/2001/XMLSchema#integer> ; comp:feeds [ rdfs:label "anon" ] .
""",
    "hw/regdb": """@prefix reg: <https://example.org/fw/reg/> .
@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .
reg:Q-9 rdfs:label "Restricted rail register" ; <https://example.org/fw/component/feeds> reg:Q-10 .
reg:Q-10 rdfs:label "Restricted clock register" .
""",
    "source/moda-code": """@prefix code: <https://example.org/fw/moda/code/> .
@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .
code:Q-5 rdfs:label "Rail driver after fix" .
""",
    "feature/moda": """@prefix moda: <https://example.org/fw/moda/> .
@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .
moda:Q-7 rdfs:label "Rail feature spec" .
""",
}


class Query:
    def __init__(self, db, port, schema="pilot_query", name="query", config=None):
        self.db, self.schema, self.name = db, schema, name
        self.port = free_port(port)
        self.base = f"http://127.0.0.1:{self.port}"
        self.dir = os.path.join(SHOTS, name)
        os.makedirs(self.dir, exist_ok=True)
        self.config = config(self.dir) if config else os.path.join(ROOT, FIXTURE_CONFIG)
        self.env = dict(os.environ, ONTO_PG_URL=db, ONTO_SCHEMA=schema, ONTO_CONFIG=self.config)
        self.proc = None

    async def cli(self, *args):
        return await asyncio.to_thread(subprocess.run, cli_cmd("--schema", self.schema, *args), cwd=ROOT, env=self.env,
                                       capture_output=True, text=True)

    async def start(self, data=QDATA, seed=None):
        r = await self.cli("init", "--reset")
        check(r.returncode == 0, f"{self.name}: init scratch schema {r.stderr[-300:]}")
        if seed:
            await seed(self)
        for k, ttl in data.items():
            f = os.path.join(self.dir, k.replace("/", "-") + ".ttl")
            with open(f, "w") as fh:
                fh.write(ttl)
            r = await self.cli("load", f, "--graph", k)
            check(r.returncode == 0 and '"applied": true' in r.stdout, f"query: load {k} {r.stdout[-200:]} {r.stderr[-200:]}")
        log = os.path.join(SHOTS, f"server-{self.name}.log")
        self.proc = subprocess.Popen(cli_cmd("--schema", self.schema, "serve", "--port", str(self.port)), cwd=ROOT, env=self.env,
                                     stdout=open(log, "w"), stderr=subprocess.STDOUT)
        if not await wait_http(self.base + "/api/login/fixtures", self.proc):
            raise RuntimeError(f"{self.name} server did not start " + open(log).read()[-500:])
        self.A = Api(self.base)

    async def close(self):
        if getattr(self, "A", None):
            await self.A.close()
        if self.proc:
            self.proc.terminate()
            try:
                self.proc.wait(5)
            except subprocess.TimeoutExpired:
                self.proc.kill()

    async def sel(self, q, token="dev-admin", params=None, headers=None, stream=True):
        h = {"Content-Type": "application/sparql-query", "Accept": "application/sparql-results+json" if stream else "application/json"}
        h.update(headers or {})
        r = await self.A.as_(token).post("/sparql", content=q, params=params or {}, headers=h)
        if r.status_code != 200:
            return r.status_code, r.text[:300]
        b = r.json()
        if "boolean" in b:
            return 200, b["boolean"]
        if "results" in b:
            return 200, sorted(tuple(x.get(v, {}).get("value") for v in b["head"]["vars"]) for x in b["results"]["bindings"])
        return 200, sorted(tuple(x[1:-1] if x and x.startswith("<") else x for x in row) for row in b.get("rows", b.get("triples", [])))

    async def labels(self, token="dev-admin", params=None, headers=None, where=""):
        st, rows = await self.sel(f"SELECT ?s WHERE {{ ?s <{QL}> ?l {where} }}", token, params, headers)
        return sorted(r[0].rsplit("/", 1)[-1] for r in rows) if st == 200 else (st, rows)

    async def sql(self, q, asof=None):
        r = await asyncio.to_thread(subprocess.run, cli_cmd("--schema", self.schema, "sql", "--person", "admin", *(["--asof", asof] if asof else []), q),
                                    cwd=ROOT, env=self.env, capture_output=True, text=True)
        return r.stdout if r.returncode == 0 else f"error {r.stderr[-300:]}"


async def g_qvalid(Q):
    a = Q.A.as_("dev-admin")
    r = await Q.A.as_("dev-contributor").post("/api/graphs/validity", json={"graphs": [{"graph": "hw/power", "valid_to": "2026-01-01"}]})
    check(r.status_code == 403, f"qvalid: only the board sets graph validity {r.status_code}")
    r = await a.post("/api/graphs/validity", json={"graphs": [{"graph": "hw/power", "valid_from": "2026-06-01", "valid_to": "2026-01-01"}]})
    check(r.status_code == 400 and "before" in r.text, f"qvalid: valid_from after valid_to is refused {r.status_code} {r.text[:120]}")
    r = await a.post("/api/graphs/validity", json={"graphs": [
        {"graph": "hw/power", "valid_from": "2026-01-01", "valid_to": "2026-06-01T00:00:00Z", "keys": ["CASE-1", "CASE-2"]},
        {"graph": QG + "source/moda-code", "valid_from": "2026-05-01T00:00:00+00:00"},
        {"graph": "feature/moda", "keys": ["CASE-3"]}]})
    check(r.status_code == 200 and r.json().get("updated") == 3, f"qvalid: the board sets validity for three graphs {r.status_code} {r.text[:200]}")
    r = await a.get("/api/graphs/validity", params=[("graph", "hw/power"), ("graph", "source/moda-code")])
    it = {x["graph"]: x for x in (await j(r)).get("items", [])}
    check(it.get("hw/power", {}).get("valid_from", "").startswith("2026-01-01") and it["hw/power"].get("valid_to", "").startswith("2026-06-01")
          and it["hw/power"].get("keys") == ["CASE-1", "CASE-2"] and it.get("source/moda-code", {}).get("valid_to") is None,
          f"qvalid: validity reads back per graph {it}")
    allq = await Q.labels()
    check(len(allq) == 8 and all(x in " ".join(allq) for x in ("Q-1", "Q-5", "Q-7", "Q-9")), f"qvalid: no asof sees every graph {allq}")
    march = await Q.labels(params={"asof": "2026-03-01"})
    check("Q-1" in march and "Q-5" not in march and "Q-7" in march, f"qvalid: asof 2026-03-01 sees the power graph, not the later code graph {march}")
    july = await Q.labels(params={"asof": "2026-07-01T12:00:00Z"})
    check("Q-1" not in july and "Q-5" in july and "Q-9" in july, f"qvalid: asof 2026-07-01 drops the expired power graph and sees the code graph {july}")
    edge = await Q.labels(params={"asof": "2026-06-01T00:00:00Z"})
    check("Q-1" not in edge, f"qvalid: valid_to is exclusive {edge}")
    hid = await Q.labels(params={"hide": "CASE-2,CASE-3"})
    check("Q-1" not in hid and "Q-7" not in hid and "Q-5" in hid, f"qvalid: hide drops graphs carrying a hidden key {hid}")
    pg = QG + "hw/power"
    st, b = await Q.sel(f"ASK {{ GRAPH <{pg}> {{ ?s ?p ?o }} }}", params={"asof": "2026-07-01"})
    st2, b2 = await Q.sel(f"SELECT ?s FROM NAMED <{pg}> WHERE {{ GRAPH ?g {{ ?s ?p ?o }} }}", params={"asof": "2026-07-01"})
    st3, b3 = await Q.sel(f"SELECT ?s FROM <{pg}> WHERE {{ ?s ?p ?o }}", params={"hide": "CASE-1"})
    check(b is False and b2 == [] and b3 == [], f"qvalid: GRAPH, FROM NAMED and FROM cannot reach a hidden graph {b} {b2} {b3}")
    hd = await Q.labels(params={"asof": "2026-07-01"}, headers={"X-Quadra-Asof": "2026-03-01"})
    check("Q-1" in hd and "Q-5" not in hd, f"qvalid: the X-Quadra-Asof header wins over the asof parameter {hd}")
    hh = await Q.labels(params={"hide": "CASE-3"}, headers={"X-Quadra-Hide": "CASE-1"})
    check("Q-1" not in hh and "Q-7" not in hh, f"qvalid: hidden keys from header and parameter add up {hh}")
    st, b = await Q.sel(f"SELECT ?s WHERE {{ ?s <{QL}> ?l }}", params={"asof": "March"})
    check(st == 400 and "asof" in str(b), f"qvalid: a bad asof is refused {st} {str(b)[:120]}")
    st, b = await Q.sel(f"SELECT ?s WHERE {{ ?s <{QL}> ?l }}", params={"asof": "2026-07-01"}, stream=False)
    check(st == 200 and not any(r[0].endswith("/Q-1") for r in b) and any(r[0].endswith("/Q-5") for r in b), f"qvalid: the capped answer applies asof too {b}")
    res = await mcp_tool(Q.base, "dev-moda-fw-agent", "onto_sparql", {"query": f"SELECT ?s WHERE {{ ?s <{QL}> ?l }}", "size": 100}, "--asof", "2026-07-01", "--hide", "CASE-3")
    got = sorted(x[0].get("iri", x[0].get("value", "")).rsplit("/", 1)[-1] for x in res.get("rows", []) if x and isinstance(x[0], dict))
    check(res.get("total") is not None and "Q-5" in got and "Q-7" not in got and "Q-1" not in got,
          f"qvalid: an MCP client started with --asof/--hide applies them to every query {got} {str(res)[:200]}")
    r = await a.post("/api/query", json={"query": f"SELECT ?s WHERE {{ ?s <{QL}> ?l }}", "size": 100})
    check(len((await j(r)).get("rows", [])) == 8, "qvalid: queries without asof are unaffected")
    await a.post("/api/graphs/validity", json={"graphs": [{"graph": k} for k in ("hw/power", "source/moda-code", "feature/moda")]})
    check(len(await Q.labels(params={"asof": "2020-01-01"})) == 8, "qvalid: clearing validity makes graphs visible at any time")


async def g_qacl(Q):
    import psycopg
    with psycopg.connect(Q.db, autocommit=True) as db:
        n = db.execute("select count(*) from pilot_query.graph_meta").fetchone()[0]
        mk = dict(db.execute("select key, marking from pilot_query.graph_meta").fetchall())
    check(n >= 9 and mk.get("hw/regdb") == "restricted" and mk.get("feature/moda") == "spec-docs", f"qacl: graph_meta mirrors the configured graphs and markings {n} {mk}")
    sql = await Q.sql(f"SELECT ?s WHERE {{ ?s <{QL}> ?l . OPTIONAL {{ GRAPH ?g {{ ?s ?p ?o }} }} }}")
    check("sp_acl as not materialized (select gr.id from graph gr where" in sql and "in (select id from sp_acl)" in sql and not re.search(r"\.g in \(\d", sql),
          f"qacl: the allowed graphs are one graph-table relation the planner probes per pattern, not an id list {sql[:300]}")
    con = await Q.labels("dev-contributor")
    check("Q-1" in con and "Q-9" not in con and "Q-10" not in con and "Q-7" not in con, f"qacl: a contributor sees unmarked graphs only {con}")
    ag = await Q.labels("dev-moda-fw-agent")
    check("Q-7" in ag and "Q-9" not in ag, f"qacl: an agent reads the spec-docs graphs of its modules {ag}")
    rg = QG + "hw/regdb"
    _, b1 = await Q.sel(f"ASK {{ GRAPH <{rg}> {{ ?s ?p ?o }} }}", "dev-contributor")
    _, b2 = await Q.sel(f"SELECT ?s FROM NAMED <{rg}> WHERE {{ GRAPH ?g {{ ?s ?p ?o }} }}", "dev-contributor")
    _, b3 = await Q.sel(f"SELECT ?s FROM <{rg}> WHERE {{ ?s ?p ?o }}", "dev-contributor")
    _, b4 = await Q.sel(f"SELECT ?g WHERE {{ GRAPH ?g {{ }} }}", "dev-contributor")
    check(b1 is False and b2 == [] and b3 == [] and not any("regdb" in (r[0] or "") for r in b4) and any("power" in (r[0] or "") for r in b4),
          f"qacl: GRAPH, FROM NAMED, FROM and graph listing stay inside the access list {b1} {b2} {b3} {b4}")
    _, p1 = await Q.sel(f"SELECT ?x WHERE {{ <{COMP}Q-1> <{QREL}>+ ?x }}", "dev-contributor")
    _, p2 = await Q.sel(f"SELECT ?x WHERE {{ <{COMP}Q-1> <{QREL}>+ ?x }}")
    check([r[0].rsplit("/", 1)[-1] for r in p1] == ["Q-2", "Q-9"] and len(p2) == 3, f"qacl: property paths cross into restricted graphs only for readers {p1} {p2}")
    dq = "DESCRIBE <https://example.org/fw/reg/Q-9>"
    hq = {"Content-Type": "application/sparql-query", "Accept": "application/n-triples"}
    d1 = [x for x in (await Q.A.as_("dev-contributor").post("/sparql", content=dq, headers=hq)).text.splitlines() if x.strip()]
    d2 = [x for x in (await Q.A.as_("dev-admin").post("/sparql", content=dq, headers=hq)).text.splitlines() if x.strip()]
    check(d1 == [] and len(d2) == 2, f"qacl: DESCRIBE follows the access list {d1} {d2}")
    _, c1 = await Q.sel(f"SELECT (COUNT(*) AS ?n) WHERE {{ ?s <{QL}> ?l }}", "dev-contributor")
    _, c2 = await Q.sel(f"SELECT (COUNT(*) AS ?n) WHERE {{ ?s <{QL}> ?l }}", "dev-steward2")
    check(c1 == [("5",)] and c2 == [("8",)], f"qacl: counts follow each reader's markings {c1} {c2}")


async def g_qfilter(Q):
    import psycopg
    with psycopg.connect(Q.db, autocommit=True) as db:
        vol = db.execute("select provolatile, proparallel from pg_proc where proname = 'sp_vs' limit 1").fetchone()
    check(vol == ("s", "s"), f"qfilter: sp_vs is stable and parallel safe {vol}")
    q = f"SELECT ?s WHERE {{ ?s <{QL}> ?l FILTER(STRSTARTS(STR(?l), \"Rail\")) }}"
    sql = await Q.sql(q)
    check("starts_with(sp_t.lex, 'Rail')" in sql and "sp_v(" not in sql and "sp_f_strstarts" not in sql,
          f"qfilter: STRSTARTS(STR(?x)) reads the term row once, no per-row function {sql[-300:]}")
    sql = await Q.sql(f"SELECT ?s WHERE {{ ?s <{QL}> ?l FILTER(LCASE(?l) != \"x\") }}")
    check("sp_vs(" in sql and "sp_v(" not in sql, f"qfilter: other filters decode stored terms with the stable sp_vs {sql[-200:]}")
    sql = await Q.sql(f"SELECT ?s WHERE {{ ?s <{QL}> ?l BIND(CONCAT(?l, \"-zz\") AS ?y) FILTER(STRENDS(?y, \"-zz\")) }}")
    check("sp_v(" in sql and "sp_f_strends" in sql, f"qfilter: computed values keep the volatile decode {sql[-200:]}")

    async def both(fn, arg, lit, extra=""):
        fast = await Q.labels(where=f"{extra} FILTER({fn}({arg}, \"{lit}\"))")
        bound = arg.replace("?l", "?l2")
        slow = await Q.labels(where=f"{extra} BIND(IF(true, ?l, ?l) AS ?l2) FILTER({fn}({bound}, \"{lit}\"))")
        return fast, slow

    cases = {("STRSTARTS", "STR(?l)", "Rail"): ["Q-1", "Q-2", "Q-5", "Q-7"], ("STRSTARTS", "?l", "Rail"): ["Q-1", "Q-2", "Q-5", "Q-7"],
             ("CONTAINS", "?l", "register"): ["Q-10", "Q-9"], ("STRENDS", "?l", "✓"): ["Q-3"], ("CONTAINS", "STR(?l)", ""): None,
             ("STRENDS", "STR(?l)", "spec"): ["Q-7"]}
    for (fn, arg, lit), want in cases.items():
        fast, slow = await both(fn, arg, lit)
        check(fast == slow and (want is None or fast == want), f"qfilter: {fn}({arg}, \"{lit}\") matches the generic path {fast} {slow} want {want}")
    fast = await Q.labels(where=f"FILTER(STRSTARTS(?l, \"Rail\"@en))")
    check(fast == ["Q-2"], f"qfilter: a language-tagged argument takes the generic path {fast}")
    _, n1 = await Q.sel(f"SELECT ?o WHERE {{ <{COMP}Q-3> ?p ?o FILTER(!CONTAINS(STR(?o), \"zz\")) }}")
    _, n2 = await Q.sel(f"SELECT ?o WHERE {{ <{COMP}Q-3> ?p ?o FILTER(CONTAINS(?o, \"4\")) }}")
    check(len(n1) == 2 and n2 == [], f"qfilter: blank nodes and typed literals stay errors under NOT and without STR {n1} {n2}")
    _, n3 = await Q.sel(f"SELECT ?s WHERE {{ ?s <{QL}> ?l OPTIONAL {{ ?s <{COMP}size> ?z }} FILTER(!BOUND(?z) || !STRSTARTS(STR(?z), \"4\")) }}")
    check(len(n3) == 7, f"qfilter: unbound variables in fast filters behave like the generic path {len(n3)}")


async def run_query(groups, db, port):
    Q = Query(db, port)
    try:
        t = time.monotonic()
        await Q.start()
        print(f"query setup {time.monotonic() - t:.1f}s, server {Q.base}", flush=True)
        for g, fn in (("qvalid", g_qvalid), ("qacl", g_qacl), ("qfilter", g_qfilter)):
            if g not in groups:
                continue
            t = time.monotonic()
            try:
                await fn(Q)
            except Exception as e:
                import traceback
                check(False, f"group {g} raised {type(e).__name__}: {str(e)[:300]} at {[f.lineno for f in traceback.extract_tb(e.__traceback__) if f.filename.endswith('pilot.py')][-1:]}")
            print(f"group {g} {time.monotonic() - t:.1f}s", flush=True)
    finally:
        await Q.close()


QP_G, QP_NS = 20000, 3
QP_KB = "https://example.org/kb/"
QP_T0 = dt.datetime(2024, 1, 1, tzinfo=dt.timezone.utc)
QP_CUT = (QP_T0 + dt.timedelta(minutes=5 * int(QP_G * 0.84))).isoformat()


def qp_seed_sync(db, schema):
    import psycopg
    rdf, rdfs = "http://www.w3.org/1999/02/22-rdf-syntax-ns#", "http://www.w3.org/2000/01/rdf-schema#"
    with psycopg.connect(db, autocommit=True) as c:
        lib = c.execute(f"select val from {schema}.meta where key = 'lib'").fetchone()[0]
        c.execute(f"set search_path = {schema}, {lib}")
        fixed = [rdf + "type", rdfs + "label", QP_KB + "Ticket", QP_KB + "status"] + [f"{QP_KB}status/S{i}" for i in range(8)]
        for i in fixed:
            c.execute("select sp_intern(row(1, %s, '', '')::rt)", (i,))
        fid = dict(c.execute("select lex, id from term where kind = 1 and lex = any(%s)", (fixed,)).fetchall())
        xs = c.execute("select sp_intern(row(1, 'http://www.w3.org/2001/XMLSchema#string', '', '')::rt)").fetchone()[0]
        a = {"b": c.execute("select coalesce(max(id), 0) + 1 from term").fetchone()[0], "ng": QP_G + 1, "ns": QP_NS, "xs": xs}
        a["sb"] = a["b"] + a["ng"]
        a["lb"] = a["sb"] + a["ng"] * QP_NS
        c.execute("""insert into term (id, kind, lex, dt, lang, h) select %(b)s + i - 1, 1, 'urn:x:g/T-' || i, null, '', sp_hash(1, 'urn:x:g/T-' || i, '', '')
                     from generate_series(1, %(ng)s) i""", a)
        c.execute("""insert into term (id, kind, lex, dt, lang, h)
                     select %(sb)s + (g - 1) * %(ns)s + j, 1, s, null, '', sp_hash(1, s, '', '')
                     from generate_series(1, %(ng)s) g, generate_series(0, %(ns)s - 1) j, lateral (select '""" + QP_KB + """T-' || g || '/i' || j as s) x""", a)
        c.execute("""insert into term (id, kind, lex, dt, lang, h)
                     select %(lb)s + (g - 1) * %(ns)s + j, 3, l, %(xs)s, '', sp_hash(3, l, 'http://www.w3.org/2001/XMLSchema#string', '')
                     from generate_series(1, %(ng)s) g, generate_series(0, %(ns)s - 1) j, lateral (select 'Ticket ' || g || ' item ' || j as l) x""", a)
        c.execute("select setval('term_seq', (select max(id) from term))")
        a["v"] = c.execute("select coalesce(max(id), 0) + 1 from version").fetchone()[0]
        c.execute("insert into version (id, changeset, adds) values (%(v)s, 0, %(ng)s::bigint * %(ns)s * 3)", a)
        c.execute("insert into graph (id, added_in) select %(b)s + i - 1, %(v)s from generate_series(1, %(ng)s) i", a)
        c.execute("""insert into graph_meta (gid, iri, key, marking, valid_from, valid_to, keys)
                     select %(b)s + i - 1, 'urn:x:g/T-' || i, 'kb/T-' || i, '', %(t0)s::timestamptz + i * interval '5 minutes',
                            case when i %% 7 = 0 then %(t0)s::timestamptz + (i + 500) * interval '5 minutes' end,
                            case when i = 2 then '{QP-HIDE}'::text[] else '{}' end
                     from generate_series(1, %(ng)s - 1) i""", dict(a, t0=QP_T0.isoformat()))
        a["q0"] = c.execute("select coalesce(max(id), 0) from quad_head").fetchone()[0]
        a["st"] = fid[QP_KB + "status/S0"]
        for k, (p, o) in enumerate([(fid[rdf + "type"], str(fid[QP_KB + "Ticket"])), (fid[rdfs + "label"], "%(lb)s + (g - 1) * %(ns)s + j"),
                                    (fid[QP_KB + "status"], "%(st)s + (g + j) %% 8")]):
            c.execute(f"""insert into quad_head (id, g, s, p, o, added_in)
                          select %(q0)s + ((g - 1) * %(ns)s + j) * 3 + {k + 1}, %(b)s + g - 1, %(sb)s + (g - 1) * %(ns)s + j, {p}, {o}, %(v)s
                          from generate_series(1, %(ng)s) g, generate_series(0, %(ns)s - 1) j""", a)
        c.execute("select setval('quad_seq', (select max(id) from quad_head))")
        c.execute("select setval('version_seq', %(v)s)", a)
        c.execute("delete from pred_stats")
        c.execute("insert into pred_stats (p, part_group, n, ns, no) select p, 0, count(*), count(distinct s), count(distinct o) from quad_head group by p")
        for tb in ("term", "graph", "graph_meta", "quad_head", "quad_hist", "pred_stats", "version"):
            c.execute(f"analyze {tb}")
        return c.execute("select count(*) from graph_meta where starts_with(iri, 'urn:x:g/')").fetchone()[0], lib


def qp_plan_nodes(n):
    yield n
    for k in n.get("Plans", []):
        yield from qp_plan_nodes(k)


async def g_qperf(Q):
    import psycopg
    n = Q.seeded
    check(n == QP_G, f"qperf: {QP_G:,} prefix graphs carry a validity row, one does not {n}")
    mid, last = QP_G // 2, QP_G + 1
    S = f"{QP_KB}T-{mid}/i0"
    L = "http://www.w3.org/2000/01/rdf-schema#label"
    qs = {"lookup": f"SELECT ?p ?o WHERE {{ <{S}> ?p ?o }}",
          "bind": f"SELECT ?p ?o WHERE {{ BIND(<{S}> AS ?s) ?s ?p ?o }}",
          "bind2": f"SELECT ?l ?st WHERE {{ BIND(<{S}> AS ?s) ?s <{L}> ?l . ?s <{QP_KB}status> ?st }}",
          "bindlit": f"SELECT ?s WHERE {{ BIND(\"Ticket {mid} item 0\" AS ?l) ?s <{L}> ?l }}",
          "graph": f"SELECT ?g WHERE {{ GRAPH ?g {{ <{S}> ?p ?o }} }}"}
    with psycopg.connect(Q.db, autocommit=True) as db:
        db.execute(f"set search_path = {Q.schema}, {Q.lib}")
        for k, q in qs.items():
            sql = (await Q.sql(q, asof=QP_CUT)).strip().splitlines()[-1:] or [""]
            sql = sql[0]
            if not sql.startswith(("select", "with")):
                check(False, f"qperf: {k} translates {sql[:300]}")
                continue
            plan = db.execute("explain (format json) " + sql).fetchone()[0][0]["Plan"]
            seq = sorted({x.get("Relation Name") for x in qp_plan_nodes(plan) if x["Node Type"] in ("Seq Scan", "CTE Scan")} - {None})
            check(not seq, f"qperf: {k} at an asof cut reads graphs, validity rows and quads by index, no full scan {seq}")
            best = min(db.execute("explain (analyze, format json) " + sql).fetchone()[0][0]["Execution Time"] for _ in range(3))
            check(best < 50, f"qperf: {k} runs in {best:.1f} ms against {QP_G:,} graphs (under 50 ms)")
        bplan = json.dumps(db.execute("explain (format json) " + (await Q.sql(qs["bind"])).strip().splitlines()[-1]).fetchone()[0])
        check("sp_intern" not in bplan and re.search(r'"Index Cond": "\(s = \'?\d+', bplan), f"qperf: a BIND constant becomes the subject key of the triple pattern {bplan[:400]}")
    a = {"asof": QP_CUT}
    st, rows = await Q.sel(qs["lookup"], params=a)
    st2, rows2 = await Q.sel(qs["bind"], params=a)
    check(st == 200 and len(rows) == 3 and rows == rows2, f"qperf: a BIND-bound subject answers like the constant {st} {rows} {st2} {rows2}")
    _, r3 = await Q.sel(qs["bind2"], params=a)
    _, r4 = await Q.sel(qs["bindlit"], params=a)
    check(r3 == [(f"Ticket {mid} item 0", f"{QP_KB}status/S{mid % 8}")] and r4 == [(S,)], f"qperf: BIND constants join two patterns and bind a literal object {r3} {r4}")
    _, early = await Q.sel(qs["lookup"], params={"asof": QP_T0.isoformat()})
    check(early == [], f"qperf: a graph is invisible before its valid_from {early}")
    gone = f"{QP_KB}T-7/i0"
    _, g1 = await Q.sel(f"SELECT ?o WHERE {{ <{gone}> <{L}> ?o }}", params=a)
    _, g2 = await Q.sel(f"SELECT ?o WHERE {{ <{gone}> <{L}> ?o }}")
    check(g1 == [] and len(g2) == 1, f"qperf: a graph past its valid_to drops out at the cut and shows without one {g1} {g2}")
    _, h1 = await Q.sel(f"SELECT ?o WHERE {{ BIND(<{QP_KB}T-2/i0> AS ?s) ?s <{L}> ?o }}", params={"hide": "QP-HIDE"})
    _, h2 = await Q.sel(f"SELECT ?o WHERE {{ BIND(<{QP_KB}T-2/i0> AS ?s) ?s <{L}> ?o }}")
    check(h1 == [] and len(h2) == 1, f"qperf: hide keys drop a graph for BIND-bound queries {h1} {h2}")
    _, nm = await Q.sel(f"SELECT ?o WHERE {{ <{QP_KB}T-{last}/i0> <{L}> ?o }}", params=a)
    _, nmg = await Q.sel(f"SELECT ?g WHERE {{ GRAPH ?g {{ <{QP_KB}T-{last}/i0> <{L}> ?o }} }}", params=a)
    check(nm == [(f"Ticket {last} item 0",)] and nmg == [(f"urn:x:g/T-{last}",)], f"qperf: a prefix graph without a validity row stays visible at any cut {nm} {nmg}")
    _, cnt = await Q.sel(f"SELECT (COUNT(*) AS ?n) WHERE {{ ?s <{L}> ?l }}", params=a)
    want = sum(1 for i in range(1, QP_G + 1) if QP_T0 + dt.timedelta(minutes=5 * i) <= dt.datetime.fromisoformat(QP_CUT)
               and not (i % 7 == 0 and QP_T0 + dt.timedelta(minutes=5 * (i + 500)) <= dt.datetime.fromisoformat(QP_CUT))) * QP_NS + QP_NS
    check(cnt == [(str(want),)], f"qperf: a full count at the cut covers exactly the graphs valid then {cnt} {want}")
    cq = f'CONSTRUCT {{ <{S}> <{QP_KB}due> "2025-01-31"^^<http://www.w3.org/2001/XMLSchema#date> }} WHERE {{ }}'
    for acc in ("*/*", "text/turtle"):
        r = await Q.A.as_("dev-admin").post("/sparql", content=cq, headers={"Content-Type": "application/sparql-query", "Accept": acc})
        used = sorted(set(re.findall(r"(?<![\w<\"])([A-Za-z][\w\-.]*):(?!//)", re.sub(r"<[^>]*>|@prefix[^\n]*|\"(?:[^\"\\\\]|\\\\.)*\"(?!\^)", "", r.text))))
        declared = re.findall(r"@prefix ([\w\-.]*):", r.text)
        short = acc == "*/*"
        check(r.status_code == 200 and (not short or "xsd:date" in r.text and "@prefix xsd: <http://www.w3.org/2001/XMLSchema#>" in r.text) and set(used) <= set(declared),
              f"qperf: Turtle ({acc}) declares xsd and every prefix it uses {used} {declared} {r.text[:300]}")


async def run_qperf(groups, db, port):
    Q = Query(db, port, schema="pilot_qperf", name="qperf", config=srv_config)

    async def seed(Q):
        Q.seeded, Q.lib = await asyncio.to_thread(qp_seed_sync, db, Q.schema)
    try:
        t = time.monotonic()
        await Q.start(data={}, seed=seed)
        print(f"qperf setup {time.monotonic() - t:.1f}s, server {Q.base}", flush=True)
        t = time.monotonic()
        try:
            await g_qperf(Q)
        except Exception as e:
            import traceback
            check(False, f"group qperf raised {type(e).__name__}: {str(e)[:300]} at {[f.lineno for f in traceback.extract_tb(e.__traceback__) if f.filename.endswith('pilot.py')][-1:]}")
        print(f"group qperf {time.monotonic() - t:.1f}s", flush=True)
    finally:
        await Q.close()


KB_G = "urn:x:g/"
KB_N = 2000
def srv_config(d):
    with open(os.path.join(ROOT, FIXTURE_CONFIG)) as f:
        t = f.read()
    t = t.replace("modules:\n", 'modules:\n  kb:\n    label: KB tickets\n    steward: ontology-board\n    default_status: released\n    graph_prefix: "urn:x:g/*"\n', 1)
    p = os.path.join(d, "config.yaml")
    with open(p, "w") as f:
        f.write(t)
    return p


def lonto_files(d, ext_classes):
    src = os.path.join(ROOT, "examples", "two-teams", "ontologies")
    for name, ver in (("ce", "v1.1.0"), ("upper", "v1.0.0")):
        od = os.path.join(d, name)
        os.makedirs(od, exist_ok=True)
        for n in os.listdir(os.path.join(src, name, ver)):
            with open(os.path.join(src, name, ver, n)) as f:
                t = f.read()
            if n == "ontology.yaml":
                t = re.sub(r"imports:\n(  - .*\n?)+", lambda _: "imports:\n  - {local: '..\\upper'}\n", t)
            with open(os.path.join(od, n), "w") as f:
                f.write(t)
    with open(os.path.join(d, "ext.ttl"), "w") as f:
        f.write("@prefix ext: <https://example.org/onto/ext#> .\n@prefix owl: <http://www.w3.org/2002/07/owl#> .\n@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .\n"
                + "".join(f'ext:{c} a owl:Class ; rdfs:label "{c}" .\n' for c in ext_classes))
    with open(os.path.join(ROOT, "examples", "two-teams", "ce.yaml")) as f:
        t = f.read()
    t = re.sub(r"ontology:\n(  .*\n)+", lambda _: f"ontology:\n  local: ./ce\n  imports:\n    - {{local: '{os.path.join(d, 'ext.ttl')}', name: ext, prefix: ext, namespace: \"https://example.org/onto/ext#\"}}\n", t)
    t = re.sub(r"catalog:\n(  .*\n)+", "", t)
    t = re.sub(r"embeddings:\n(  .*\n)+", "", t)
    p = os.path.join(d, "config.yaml")
    with open(p, "w") as f:
        f.write(t)
    return p


class Srv:
    def __init__(self, db, port):
        self.db = db
        self.dir = os.path.join(SHOTS, "srv")
        os.makedirs(self.dir, exist_ok=True)
        self.port = free_port(port)
        self.lport = free_port(self.port + 1)
        self.base = f"http://127.0.0.1:{self.port}"
        self.lbase = f"http://127.0.0.1:{self.lport}"
        self.cfg = srv_config(self.dir)
        self.ldir = os.path.join(self.dir, "lonto")
        self.lcfg = lonto_files(self.ldir, ["Widget"])
        self.env = dict(os.environ, ONTO_PG_URL=db)
        self.env.pop("ONTO_ENGINES", None)
        self.procs = {}
        self.apis = []

    async def cli(self, schema, cfg, *args):
        return await asyncio.to_thread(subprocess.run, cli_cmd("--schema", schema, "--config", cfg, *args), cwd=ROOT, env=self.env,
                                       capture_output=True, text=True)

    async def serve(self, name, schema, cfg, port):
        self.stop(name)
        log = os.path.join(SHOTS, f"server-{name}.log")
        p = subprocess.Popen(cli_cmd("--schema", schema, "--config", cfg, "serve", "--port", str(port)), cwd=ROOT, env=self.env,
                             stdout=open(log, "w"), stderr=subprocess.STDOUT)
        self.procs[name] = p
        if not await wait_http(f"http://127.0.0.1:{port}/api/login/fixtures", p):
            raise RuntimeError(f"{name} server did not start " + open(log).read()[-600:])
        a = Api(f"http://127.0.0.1:{port}")
        self.apis.append(a)
        return a

    def stop(self, name):
        p = self.procs.pop(name, None)
        if p:
            p.terminate()
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()

    async def start(self, groups):
        r = await self.cli("pilot_srv", self.cfg, "init", "--reset")
        check(r.returncode == 0, f"srv: init scratch schema {r.stderr[-300:]}")
        self.A = await self.serve("srv", "pilot_srv", self.cfg, self.port)
        self.c = self.A.as_("dev-admin")

    async def close(self):
        for a in self.apis:
            await a.close()
        for n in list(self.procs):
            self.stop(n)

    async def count(self, c, q):
        r = await c.post("/sparql", content=q, headers={"Content-Type": "application/sparql-query", "Accept": "application/sparql-results+json"})
        b = r.json()["results"]["bindings"] if r.status_code == 200 else []
        return int(b[0]["n"]["value"]) if b else None


async def g_gprefix(S):
    c = S.c
    nq = os.path.join(S.dir, "kb.nq")
    with open(nq, "w") as f:
        for i in range(KB_N):
            f.write(f'<urn:x:t/T-{i}> <urn:x:p/title> "Ticket {i}" <{KB_G}T-{i}> .\n<urn:x:t/T-{i}> <urn:x:p/rank> "{i}" <{KB_G}T-{i}> .\n')
        f.write(f'<urn:x:t/T-z> <urn:x:p/title> "Dated" <{KB_G}2026/T-z:1> .\n<urn:x:t/T-z> <urn:x:p/rank> "0" <{KB_G}2026/T-z:1> .\n')
    r = await S.cli("pilot_srv", S.cfg, "load", nq)
    res = json.loads(r.stdout.strip().splitlines()[-1]) if r.stdout.strip() else {}
    check(res.get("applied") and res.get("adds") == 2 * KB_N + 2 and res.get("graphs") == KB_N + 1,
          f"gprefix: N-Quads into {KB_N + 1} new graphs under {KB_G}* load as one version {str(res)[:300]} {r.stderr[-300:]}")
    gs = (await j(await c.get("/api/graphs?kind=kb"))).get("items") or []
    check(len(gs) == 1 and gs[0].get("key") == "kb/*" and gs[0].get("graphs") == KB_N + 1 and gs[0].get("triples") == 2 * KB_N + 2 and gs[0].get("prefix") == KB_G,
          f"gprefix: /api/graphs lists the prefix once with its graph and triple counts {str(gs)[:300]}")
    n = await S.count(c, "SELECT (COUNT(DISTINCT ?g) AS ?n) WHERE { GRAPH ?g { ?s <urn:x:p/title> ?o } }")
    check(n == KB_N + 1, f"gprefix: a running server reads graphs another process registered {n}")
    n = await S.count(c, f"SELECT (COUNT(*) AS ?n) WHERE {{ GRAPH <{KB_G}2026/T-z:1> {{ ?s ?p ?o }} }}")
    check(n == 2, f"gprefix: graph names after the prefix may hold slashes and colons {n}")
    with open(nq, "w") as f:
        f.write('<urn:x:t/T-y> <urn:x:p/title> "Outside" <urn:y:g/T-y> .\n')
    r = await S.cli("pilot_srv", S.cfg, "load", nq)
    bad = json.loads(r.stdout.strip().splitlines()[-1]) if r.stdout.strip() else {}
    check("outside its target graphs" in (bad.get("error") or "") and "urn:y:g/T-y" in bad.get("error", ""), f"gprefix: graphs outside every declared prefix are refused {bad}")
    up = f'INSERT DATA {{ GRAPH <{KB_G}new-1> {{ <urn:x:t/N-1> <urn:x:p/title> "New" }} }}'
    v = await j(await c.post("/api/validate", json={"action": "sparqlUpdate", "params": {"update": up}}))
    rules = next((x for x in v.get("checks", []) if x.get("name") == "Rules"), {})
    check(rules and not any(d.get("rule") == "known-graph" for d in rules.get("details", [])),
          f"gprefix: change sets may write a new graph under the prefix {str(v)[:300]}")
    rl = await j(await c.get("/api/rules?tab=graphs"))
    keys = [g["key"] for g in rl.get("graphs", [])]
    check("kb/*" in keys and not any(k.startswith("kb/T-") for k in keys), f"gprefix: the rules view lists the prefix, not each graph {len(keys)} {[k for k in keys if k.startswith('kb')][:5]}")
    import psycopg
    with psycopg.connect(S.db, autocommit=True) as db:
        nm = db.execute("select count(*) from pilot_srv.graph_meta where starts_with(iri, %s)", (KB_G,)).fetchone()[0]
    check(nm == 0, f"gprefix: graph_meta holds no row per prefix graph {nm}")
    gq = "SELECT (COUNT(DISTINCT ?g) AS ?n) WHERE { GRAPH ?g { ?s <urn:x:p/title> ?o } }"
    ex = await j(await c.post("/api/query/explain", json={"query": gq}))
    sql = ex.get("sql") or ""
    check(f"starts_with(t.lex, '{KB_G}')" in sql and f"{KB_G}T-" not in sql and len(sql) < 4000,
          f"gprefix: the graph access table takes the module prefix, not a list of its graphs {len(sql)} {sql[:300]}")
    r = await c.post("/api/graphs/validity", json={"graphs": [{"graph": "kb/T-1", "valid_to": "2026-01-01"}, {"graph": f"{KB_G}T-2", "keys": ["K-1"]}]})
    check(r.status_code == 200 and r.json().get("updated") == 2, f"gprefix: the board sets validity on graphs under a prefix by key or IRI {r.status_code} {r.text[:200]}")
    it = {x["graph"]: x for x in (await j(await c.get("/api/graphs/validity", params=[("graph", "kb/T-1"), ("graph", f"{KB_G}T-3")]))).get("items", [])}
    check((it.get("kb/T-1") or {}).get("valid_to", "").startswith("2026-01-01") and (it.get("kb/T-3") or {}).get("valid_to", 1) is None,
          f"gprefix: validity reads back for prefix graphs with and without a row {it}")

    async def kcount(**params):
        r = await c.post("/sparql", content=gq, params=params, headers={"Content-Type": "application/sparql-query", "Accept": "application/sparql-results+json"})
        b = r.json()["results"]["bindings"] if r.status_code == 200 else []
        return int(b[0]["n"]["value"]) if b else None

    n1, n2, n3 = await kcount(), await kcount(asof="2026-06-01"), await kcount(hide="K-1")
    check(n1 == KB_N + 1 and n2 == KB_N and n3 == KB_N, f"gprefix: asof and hide apply to graphs under a prefix {n1} {n2} {n3}")
    with psycopg.connect(S.db, autocommit=True) as db:
        nm = db.execute("select count(*) from pilot_srv.graph_meta where starts_with(iri, %s)", (KB_G,)).fetchone()[0]
    check(nm == 2, f"gprefix: graph_meta keeps rows only for prefix graphs with validity {nm}")
    S.A = await S.serve("srv", "pilot_srv", S.cfg, S.port)
    S.c = S.A.as_("dev-admin")
    n = await S.count(S.c, "SELECT (COUNT(DISTINCT ?g) AS ?n) WHERE { GRAPH ?g { ?s <urn:x:p/title> ?o } }")
    check(n == KB_N + 1, f"gprefix: registered graphs survive a restart {n}")


async def g_localonto(S):
    lc = S.lcfg
    r = await S.cli("pilot_lonto", lc, "init", "--reset")
    check(r.returncode == 0, f"localonto: init with an ontology from local files {r.stderr[-400:]}")
    A = await S.serve("lonto", "pilot_lonto", lc, S.lport)
    c = A.as_("dev-ce-lead")
    o = await j(await c.get("/api/ontology"))
    pins = {p["name"]: p for p in o.get("pins", [])}
    check(set(pins) == {"ce", "upper", "ext"} and all(p["ref"] == "local" and p["commit"].startswith("sha256:") for p in pins.values()),
          f"localonto: the folder, its local import and a single local file pin by content hash {[(k, p['ref'], p['commit'][:14]) for k, p in pins.items()]}")
    first = pins.get("ext", {}).get("commit")
    tk = "https://example.org/data/ce/ticket/"

    async def onto_ok(cl, cls):
        up = f'INSERT DATA {{ GRAPH <https://example.org/data/ce/graph/tickets> {{ <{tk}W-{cls}> a <https://example.org/onto/ext#{cls}> ; <http://www.w3.org/2000/01/rdf-schema#label> "w" }} }}'
        v = await j(await cl.post("/api/validate", json={"action": "sparqlUpdate", "params": {"update": up}}))
        return next((x for x in v.get("checks", []) if x.get("name") == "Ontology"), {}).get("state")

    check(await onto_ok(c, "Widget") == "success" and await onto_ok(c, "Gadget") == "failure", "localonto: terms from the local file are defined, others are not")
    ttl = os.path.join(S.dir, "w.ttl")
    with open(ttl, "w") as f:
        f.write(f'<{tk}W-1> a <https://example.org/onto/ext#Widget> ; <http://www.w3.org/2000/01/rdf-schema#label> "w" .\n')
    r = await S.cli("pilot_lonto", lc, "load", ttl, "--graph", "tickets")
    check(r.returncode == 0, f"localonto: load data that uses ext:Widget {r.stdout[-200:]} {r.stderr[-200:]}")
    S.stop("lonto")
    lonto_files(S.ldir, ["Widget", "Gadget"])
    A = await S.serve("lonto", "pilot_lonto", lc, S.lport)
    c = A.as_("dev-ce-lead")
    o = await j(await c.get("/api/ontology"))
    second = {p["name"]: p["commit"] for p in o.get("pins", [])}.get("ext")
    check(second and second != first and not o.get("blocked") and await onto_ok(c, "Gadget") == "success",
          f"localonto: a regenerated file pins on restart without a commit {first} {second} {str(o.get('blocked'))[:200]}")
    S.stop("lonto")
    lonto_files(S.ldir, ["Gadget"])
    A = await S.serve("lonto", "pilot_lonto", lc, S.lport)
    c = A.as_("dev-ce-lead")
    o = await j(await c.get("/api/ontology"))
    third = {p["name"]: p["commit"] for p in o.get("pins", [])}.get("ext")
    und = [u.get("term", "").rsplit("#", 1)[-1] for u in (o.get("blocked") or {}).get("undefined", [])]
    check(third == second and set(und) == {"Widget"} and await onto_ok(c, "Widget") == "success",
          f"localonto: a file that drops a used class is held back and the stored pin stays active {third == second} {und}")
    S.stop("lonto")
    r = await S.cli("pilot_lonto", lc, "ontology", "apply", "--accept-breaking")
    out = json.loads(r.stdout) if r.stdout.strip().startswith("{") else {}
    check(r.returncode == 0 and out.get("applied") is True, f"localonto: apply --accept-breaking moves to the new file {r.stdout[-200:]} {r.stderr[-200:]}")


async def g_win(S):
    want = max(4, min(32, os.cpu_count() or 4))
    e = await j(await S.c.get("/api/admin/engines"))
    check(e.get("workers") == max(16, want) and e.get("reader", {}).get("read_only") is True,
          f"win: worker threads default to the CPU count, 4 to 32, at least 16, each with a read-only connection {e.get('workers')} want {max(16, want)}")
    if not shutil.which("zig"):
        check(False, "win: zig available to cross-compile the Windows engine")
        return
    wb = os.path.join(ROOT, "build", "win")
    os.makedirs(os.path.join(wb, "lib"), exist_ok=True)
    names = set()
    for d in ("vendor/sparql-c", "quadra", "vendor/quadra-shacl"):
        for dp, _, fn in os.walk(os.path.join(ROOT, d)):
            for x in fn:
                if x.endswith(".c"):
                    with open(os.path.join(dp, x), errors="replace") as f:
                        names |= set(re.findall(r"\b(PQ[A-Za-z]+|lo_[a-z_]+)\s*\(", f.read()))
    with open(os.path.join(wb, "pq.def"), "w") as f:
        f.write("LIBRARY libpq.dll\nEXPORTS\n" + "".join(n + "\n" for n in sorted(names)))
    r = await asyncio.to_thread(subprocess.run, ["zig", "dlltool", "-d", os.path.join(wb, "pq.def"), "-l", os.path.join(wb, "lib", "libpq.a"), "-m", "i386:x86-64"],
                                capture_output=True, text=True)
    check(r.returncode == 0, f"win: import library for libpq {r.stderr[-300:]}")
    exes = [os.path.join(wb, "bin", "quadra.exe")]
    for exe in exes:
        if os.path.exists(exe):
            os.remove(exe)
    r = await asyncio.to_thread(subprocess.run, ["nice", "-n", "15", "make", "-s", "win"], cwd=ROOT, capture_output=True, text=True)
    for exe in exes:
        head = open(exe, "rb").read(2) if os.path.exists(exe) else b""
        check(r.returncode == 0 and head == b"MZ", f"win: make win cross-compiles and links {os.path.basename(exe)} {r.returncode} {(r.stderr or r.stdout)[-600:]}")
    qexe = exes[-1]
    img = open(qexe, "rb").read().lower() if os.path.exists(qexe) else b""
    check(b"api-ms-win-crt-stdio" in img and b"msvcrt.dll" not in img, f"win: quadra.exe links the UCRT runtime, not msvcrt ({os.path.basename(qexe)}, {len(img)} bytes)")
    gcc = shutil.which("x86_64-w64-mingw32-gcc")
    if not gcc:
        check(False, "win: x86_64-w64-mingw32-gcc available to cross-compile with gcc warnings")
        return
    gb = os.path.join(ROOT, "build", "win-gcc")
    gexe = os.path.join(gb, "bin", "quadra.exe")
    h = hashlib.sha256(gcc.encode())
    for d in ("quadra", "vendor/quadra-shacl", "vendor/sparql-c", "engine"):
        for dp, _, fn in sorted(os.walk(os.path.join(ROOT, d))):
            for x in sorted(fn):
                if x.endswith((".c", ".h")):
                    h.update(x.encode() + open(os.path.join(dp, x), "rb").read())
    h.update(open(os.path.join(ROOT, "Makefile"), "rb").read())
    stamp, key = os.path.join(gb, "clean.stamp"), h.hexdigest()
    fresh = not (os.path.exists(stamp) and open(stamp).read() == key and os.path.exists(gexe))
    if fresh:
        shutil.rmtree(os.path.join(gb, "obj", "quadra"), ignore_errors=True)
        if os.path.exists(os.path.join(gb, "obj", "qshacl.o")):
            os.remove(os.path.join(gb, "obj", "qshacl.o"))
        if os.path.exists(gexe):
            os.remove(gexe)
        if os.path.exists(stamp):
            os.remove(stamp)
    r = await asyncio.to_thread(subprocess.run, ["nice", "-n", "15", "make", "-s", "-j8", "win", f"WIN_CC={gcc}", f"WIN_CXX={gcc[:-3]}g++", f"WIN_AR={gcc[:-3]}ar", f"WIN_RANLIB={gcc[:-3]}ranlib", f"WB={gb}", f"WIN_PQ={os.path.join(wb, 'lib')}"],
                                cwd=ROOT, capture_output=True, text=True)
    out = r.stdout + r.stderr
    warn = sorted(set(re.findall(r"-W(?:error=)?([a-z-]+)\]", out)))
    head = open(gexe, "rb").read(2) if os.path.exists(gexe) else b""
    if r.returncode == 0 and head == b"MZ" and not warn:
        open(stamp, "w").write(key)
    check(r.returncode == 0 and head == b"MZ" and not warn, f"win: mingw gcc builds quadra.exe with -Wall -Wextra -Werror (clobbered, format, use-after-free) {r.returncode} {warn} {out[-600:]}")
    objs = glob.glob(os.path.join(gb, "obj", "quadra", "*.o")) + [os.path.join(gb, "obj", n) for n in ("qshacl.o", "assets.o")]
    nm = subprocess.run([gcc[:-3] + "nm", "-u"] + objs, capture_output=True, text=True).stdout if head else ""
    check(head and "printf" in nm and not re.search(r"__mingw_\w*printf", nm), "win: quadra's own objects format through the UCRT printf, not mingw's")


SRV_GROUPS = ["gprefix", "localonto", "win"]


async def run_srv(groups, db, port):
    S = Srv(db, port)
    try:
        t = time.monotonic()
        await S.start(groups)
        print(f"srv setup {time.monotonic() - t:.1f}s, server {S.base}", flush=True)
        fns = {"gprefix": g_gprefix, "win": g_win}
        for g in [g for g in ("win", "gprefix") if g in groups]:
            t = time.monotonic()
            try:
                await fns[g](S)
            except Exception as e:
                import traceback
                check(False, f"group {g} raised {type(e).__name__}: {str(e)[:300]} at {[f.lineno for f in traceback.extract_tb(e.__traceback__) if f.filename.endswith('pilot.py')][-1:]}")
            print(f"group {g} {time.monotonic() - t:.1f}s", flush=True)
        if "localonto" in groups:
            t = time.monotonic()
            try:
                await g_localonto(S)
            except Exception as e:
                import traceback
                check(False, f"group localonto raised {type(e).__name__}: {str(e)[:300]} at {[f.lineno for f in traceback.extract_tb(e.__traceback__) if f.filename.endswith('pilot.py')][-1:]}")
            print(f"group localonto {time.monotonic() - t:.1f}s", flush=True)
    finally:
        await S.close()


AUTH_GROUPS = ["auth", "fresh", "users"]
AUTH_YAML = """instance: {id: authp, name: Auth pilot}
auth: {mode: users, session_idle_minutes: 30, session_max_hours: 24, lock_failures: 5, lock_minutes: 15}
dev: {clock: true}
board: leads
owner_groups:
  leads: {label: Leads}
  eng: {label: Engineers}
roles:
  steward: {kind: human, can: [propose, approve, comment, release]}
  contributor: {kind: human, can: [propose, comment]}
  service: {kind: service, can: [propose, attach, checks]}
  agent: {kind: agent, can: [propose, comment_own]}
people:
  - {id: peer, name: Peer, role: service, token: dev-auth-peer, groups: []}
mcp:
  contributor: {tools: ["*"], deny: [onto_config, onto_release, onto_approve], sparql_update: false}
  steward: {tools: ["*"], deny: [onto_config], sparql_update: true}
"""
FRESH_YAML = "instance: {id: fresh, name: Fresh}\n"
PW = "correct horse battery"


class AuthSrv:
    def __init__(self, db, port):
        self.db = db
        self.dir = os.path.join(SHOTS, "auth")
        os.makedirs(self.dir, exist_ok=True)
        self.cfg = os.path.join(self.dir, "auth.yaml")
        self.fresh = os.path.join(self.dir, "fresh.yaml")
        for p, t in ((self.cfg, AUTH_YAML), (self.fresh, FRESH_YAML)):
            with open(p, "w") as f:
                f.write(t)
        self.env = dict(os.environ, ONTO_PG_URL=db)
        for k in ("QUADRA_AUTH", "QUADRA_ADMIN_USER", "QUADRA_ADMIN_PASSWORD", "ONTO_ENGINES"):
            self.env.pop(k, None)
        self.port = port
        self.procs = {}

    def next_port(self):
        self.port = free_port(self.port + 1)
        return self.port

    async def cli(self, schema, cfg, *args, env=None, stdin=None):
        return await asyncio.to_thread(subprocess.run, cli_cmd("--schema", schema, "--config", cfg, *args), cwd=ROOT, env=env or self.env,
                                       capture_output=True, text=True, input=stdin)

    async def serve(self, name, schema, cfg, env=None, reset=True):
        if reset:
            r = await self.cli(schema, cfg, "init", "--reset", env=env)
            check(r.returncode == 0, f"{name}: init scratch schema {r.stderr[-300:]}")
        port = self.next_port()
        log = os.path.join(SHOTS, f"server-{name}.log")
        p = subprocess.Popen(cli_cmd("--schema", schema, "--config", cfg, "serve", "--port", str(port)), cwd=ROOT, env=env or self.env,
                             stdout=open(log, "w"), stderr=subprocess.STDOUT)
        self.procs[name] = (p, log)
        if not await wait_http(f"http://127.0.0.1:{port}/api/auth", p):
            raise RuntimeError(f"{name} server did not start " + open(log).read()[-600:])
        return f"http://127.0.0.1:{port}"

    def stop(self, name):
        p, _ = self.procs.get(name, (None, None))
        if p and p.poll() is None:
            p.terminate()
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()

    def log(self, name):
        return open(self.procs[name][1]).read()

    def close(self):
        for p, _ in self.procs.values():
            p.terminate()
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()

    def db1(self, sql, args=()):
        import psycopg
        with psycopg.connect(self.db, autocommit=True) as d:
            return d.execute(sql, args).fetchone()


def has(d, want):
    return isinstance(d, dict) and all(d.get(k) == v for k, v in want.items())


SID = re.compile(r"[0-9a-f]{32}")


def cli_json(r):
    try:
        return json.loads(r.stdout.strip().splitlines()[-1])
    except Exception:
        return {"_out": r.stdout[-300:], "_err": r.stderr[-300:]}


async def g_auth(S):
    base = await S.serve("auth", "pilot_auth", S.cfg)
    sch = "pilot_auth"
    pub = httpx.AsyncClient(base_url=base, timeout=60)
    adm = httpx.AsyncClient(base_url=base, timeout=60)
    clients = [pub, adm]

    def client():
        c = httpx.AsyncClient(base_url=base, timeout=60)
        clients.append(c)
        return c

    async def login(c, u, pw):
        r = await c.post("/api/login", json={"username": u, "password": pw})
        b = await j(r)
        if r.status_code == 200:
            c.headers["X-CSRF-Token"] = b["csrf"]
        return r, b

    try:
        info = (await pub.get("/api/auth")).json()
        check(has(info, {"mode": "users", "source": "config", "switchable": False, "password": True, "fixture_logins": False, "setup": True,
                         "policy": {"min_password": 12, "lock_failures": 5, "lock_minutes": 15, "session_idle_minutes": 30, "session_max_hours": 24}})
              and "users" not in info and "listen" not in info, f"auth: users mode from config, setup open, policy from config {info}")
        r = await pub.get("/api/session")
        check(r.status_code == 401, f"auth: session needs sign-in {r.status_code}")
        check((await pub.get("/api/login/fixtures")).status_code == 404, "auth: fixture logins off without the dev flag")
        r = await pub.post("/api/login", json={"id": "peer"})
        check(r.status_code == 404, f"auth: fixture login refused without the dev flag {r.status_code}")
        r = await pub.get("/api/session", headers={"Authorization": "Bearer dev-auth-peer"})
        check(r.status_code == 401, f"auth: config-file token refused without the dev flag {r.status_code}")
        r = await pub.post("/api/setup", json={"username": "root", "password": "short"})
        check(r.status_code == 400 and "at least 12" in r.text, f"auth: setup rejects a short password {r.status_code} {r.text[:200]}")
        r = await adm.post("/api/setup", json={"username": "Root", "password": PW, "name": "Root Admin"})
        b = await j(r)
        ck = r.headers.get("set-cookie", "")
        check(r.status_code == 201 and b["person"]["id"] == "root" and b["person"]["admin"] and "leads" in b["person"]["groups"],
              f"auth: first-run setup creates the admin and signs in {r.status_code} {str(b)[:300]}")
        check("quadra_session=" in ck and "HttpOnly" in ck and "samesite=strict" in ck.lower() and "Secure" not in ck,
              f"auth: session cookie HttpOnly SameSite=Strict, no Secure over http: {ck[:200]}")
        adm.headers["X-CSRF-Token"] = b.get("csrf", "")
        r = await pub.post("/api/setup", json={"username": "evil", "password": PW})
        check(r.status_code == 409, f"auth: second setup refused {r.status_code}")
        check(not (await pub.get("/api/auth")).json()["setup"], "auth: setup closed once an admin exists")
        ai = (await adm.get("/api/auth")).json()
        check(has(ai, {"users": 1, "admins": 1, "sessions": 1}) and has(ai.get("listen"), {"host": "127.0.0.1", "port": int(base.rsplit(":", 1)[1]), "https": False}),
              f"auth: admins see account counts and the listen address {ai}")
        r = await adm.post("/api/auth/mode", json={"mode": "none"})
        check(r.status_code == 409 and (await j(r)).get("source") == "config", f"auth: mode pinned by the config file {r.status_code} {r.text[:160]}")
        check((await adm.get("/api/session")).json().get("source") == "config", "auth: session reports the mode source")
        me = (await adm.get("/api/me")).json()
        check(me["via"] == "session" and me["person"]["admin"] and me["csrf"] == adm.headers["X-CSRF-Token"] and me.get("session_expires"),
              f"auth: me reports session, csrf, expiry {str(me)[:300]}")
        r = await adm.post("/api/tokens", json={"name": "pilot clock", "roles": ["admin"]})
        clk = httpx.AsyncClient(base_url=base, timeout=60, headers={"Authorization": "Bearer " + (await j(r)).get("token", "")})
        clients.append(clk)
        check(r.status_code == 201 and (await clk.get("/api/me")).json()["person"]["admin"], f"auth: admin token carries the admin role {r.status_code}")
        nocsrf = httpx.AsyncClient(base_url=base, timeout=60, cookies=adm.cookies)
        clients.append(nocsrf)
        r = await nocsrf.post("/api/users", json={"id": "x1", "roles": []})
        check(r.status_code == 403 and "CSRF" in r.text, f"auth: cookie POST without CSRF header refused {r.status_code} {r.text[:120]}")
        r = await nocsrf.post("/api/users", json={"id": "x1", "roles": []}, headers={"X-CSRF-Token": "0" * 64})
        check(r.status_code == 403, f"auth: cookie POST with a wrong CSRF token refused {r.status_code}")
        check((await nocsrf.get("/api/me")).status_code == 200, "auth: cookie GET needs no CSRF header")
        roles = (await adm.get("/api/roles")).json()
        check([x["id"] for x in roles["roles"]] == ["steward", "contributor", "service", "agent", "admin"] and [g["id"] for g in roles["groups"]] == ["leads", "eng"],
              f"auth: role list from config plus admin {str(roles)[:300]}")
        for body, want, what in (({"id": "Bad Id", "roles": []}, 400, "bad id"), ({"id": "u1", "roles": ["nope"]}, 400, "unknown role"),
                                 ({"id": "u1", "kind": "service", "roles": ["admin"]}, 400, "admin on a service account"),
                                 ({"id": "u1", "roles": ["service"]}, 400, "service role on a human"), ({"id": "u1", "groups": ["nope"]}, 400, "unknown group"),
                                 ({"id": "peer", "roles": []}, 409, "configured identity id"), ({"id": "u1", "roles": ["admin"]}, 400, "admin without password"),
                                 ({"id": "u1", "kind": "service", "roles": ["service"], "password": PW}, 400, "password on a service account"),
                                 ({"id": "root", "password": PW}, 409, "existing id")):
            r = await adm.post("/api/users", json=body)
            check(r.status_code == want, f"auth: create rejects {what}: {r.status_code} {r.text[:160]}")
        r = await adm.post("/api/users", json={"id": "eng", "name": "Eng One", "roles": ["contributor"], "groups": ["eng"], "password": PW})
        check(r.status_code == 201 and (await j(r))["roles"] == ["contributor"] and (await j(r))["has_password"], f"auth: admin creates a user {r.status_code} {r.text[:200]}")
        r = await adm.post("/api/users", json={"id": "multi", "roles": ["contributor", "steward"], "groups": ["leads"], "password": PW})
        check(r.status_code == 201, f"auth: user with two roles {r.status_code} {r.text[:200]}")
        r = await adm.post("/api/users", json={"id": "bot", "kind": "service", "roles": ["service"]})
        check(r.status_code == 201 and not (await j(r))["has_password"], f"auth: service account without password {r.status_code} {r.text[:200]}")
        row = S.db1(f"select password from {sch}.auth_user where id = 'eng'")
        check(row and row[0].startswith("$argon2id$v=19$m=19456,t=2,p=1$") and PW not in row[0], f"auth: password stored as argon2id {str(row)[:80]}")
        lst = (await adm.get("/api/users?q=e&state=active")).json()
        check(lst["total"] == 1 and [u["id"] for u in lst["items"]] == ["eng"], f"auth: user search filters {str(lst)[:200]}")
        check((await adm.get("/api/users?kind=service")).json()["total"] == 1, "auth: user list filters by kind")
        al = (await adm.get("/api/users?size=2")).json()
        check(has(al, {"total": 4, "page": 1, "size": 2, "offset": 0}) and [u["id"] for u in al["items"]] == ["bot", "eng"]
              and al["counts"] == {"all": 4, "active": 4, "locked": 0, "disabled": 0} and al["roles"] == {"admin": 1, "contributor": 3, "service": 1, "steward": 2},
              f"auth: user list pages with counts per state and role {str(al)[:400]}")
        o2 = (await adm.get("/api/users?size=2&offset=2")).json()
        check(has(o2, {"page": 2, "offset": 2}) and [u["id"] for u in o2["items"]] == ["multi", "root"], f"auth: offset paging {str(o2)[:200]}")
        check((await adm.get("/api/users?size=500")).json()["size"] == 200, "auth: page size caps at 200")
        check((await adm.get("/api/users?state=gone")).status_code == 400, "auth: unknown state rejected")
        e1 = client()
        e1.headers.update({"User-Agent": b"pilot-e1 \xc3\xa9"})
        r, b = await login(e1, "eng", PW)
        check(r.status_code == 200 and b["person"]["roles"] == ["contributor"] and b["person"]["can"] == ["propose", "comment"],
              f"auth: user signs in with username and password {r.status_code} {str(b)[:200]}")
        s2, s3 = client(), client()
        s2.headers["User-Agent"] = "pilot-s2"
        await login(s2, "eng", PW)
        ms = (await e1.get("/api/me/sessions")).json()
        cur = [x for x in ms.get("items", []) if x["current"]]
        oth = [x for x in ms.get("items", []) if not x["current"]]
        hashes = {r[0] for r in [S.db1(f"select string_agg(hash, ',') from {sch}.auth_session where user_id = 'eng'")]}
        check(ms.get("total") == 2 and len(cur) == 1 and cur[0]["user_agent"] == "pilot-e1 ??" and oth and oth[0]["user_agent"] == "pilot-s2"
              and all(SID.fullmatch(x["id"]) and x["id"] not in str(hashes) for x in ms["items"]) and ms.get("size") == 50,
              f"auth: own sessions list with public ids, user agent, current {str(ms)[:400]}")
        r = await e1.delete(f"/api/sessions/{oth[0]['id'] if oth else 'x'}")
        check(r.status_code == 200 and (await s2.get("/api/me")).status_code == 401 and (await e1.get("/api/me")).status_code == 200,
              f"auth: revoking one session ends only that one {r.status_code}")
        check((await e1.delete("/api/sessions/" + "0" * 32)).status_code == 404 and (await e1.delete("/api/sessions/nothex")).status_code == 404,
              "auth: unknown session ids 404")
        await login(s3, "eng", PW)
        us = (await adm.get("/api/users/eng/sessions")).json()
        check(us.get("total") == 2 and not any(x["current"] for x in us["items"]), f"auth: admin lists a user's sessions {str(us)[:200]}")
        lu = (await adm.get("/api/users?q=eng")).json()
        check([(u["id"], u["sessions"], u["locked"]) for u in lu["items"]] == [("eng", 2, False)], f"auth: user list carries session counts {str(lu)[:300]}")
        r = await e1.delete("/api/me/sessions")
        check(r.status_code == 200 and (await j(r)).get("ended") == 1 and (await s3.get("/api/me")).status_code == 401 and (await e1.get("/api/me")).status_code == 200,
              f"auth: ending other sessions keeps this one {r.text[:120]}")
        r = await e1.patch("/api/auth/policy", json={"lock_failures": 6})
        check(r.status_code == 403, f"auth: policy needs the admin role {r.status_code}")
        for body, field in (({"lock_failures": 2}, "lock_failures"), ({"min_password": 129}, "min_password"), ({"session_idle_minutes": True}, "session_idle_minutes"),
                            ({"session_max_hours": 2161}, "session_max_hours"), ({"lock_minutes": "5"}, "lock_minutes"), ({"nope": 1}, "nope"), ({}, "min_password")):
            r = await adm.patch("/api/auth/policy", json=body)
            check(r.status_code == 400 and field in (await j(r)).get("error", ""), f"auth: policy rejects {body}: {r.status_code} {r.text[:160]}")
        r = await adm.patch("/api/auth/policy", json={"lock_failures": 6, "lock_minutes": 15})
        check(r.status_code == 200 and (await j(r))["policy"]["lock_failures"] == 6 and (await pub.get("/api/auth")).json()["policy"]["lock_failures"] == 6,
              f"auth: admin changes the policy {r.text[:200]}")
        aud = (await adm.get("/api/audit?action=auth.policy&result=ok")).json()
        check(aud["total"] == 1 and aud["items"][0].get("detail") == "lock_failures: 5 -> 6", f"auth: policy change audited with detail {str(aud)[:300]}")
        r = await adm.patch("/api/auth/policy", json={"lock_failures": 5})
        check(r.status_code == 200 and (await j(r))["policy"]["lock_failures"] == 5, "auth: policy change back")
        srow = S.db1(f"select hash from {sch}.auth_session where user_id = 'eng'")
        tokv = e1.cookies.get("quadra_session")
        check(srow and tokv and srow[0] != tokv and srow[0] == hashlib.sha256(tokv.encode()).hexdigest(), "auth: session token stored hashed")
        check((await e1.get("/api/users")).status_code == 403, "auth: user list needs the admin role")
        check((await e1.get("/api/users/root")).status_code == 403 and (await e1.get("/api/users/eng")).status_code == 200, "auth: users read only themselves")
        m = (await (client()).post("/api/login", json={"username": "multi", "password": PW})).json()
        check(set(m["person"]["can"]) == {"propose", "comment", "approve", "release"} and m["person"]["role"] == "contributor", f"auth: roles merge {str(m)[:200]}")
        mc = client()
        await login(mc, "multi", PW)
        ms = (await mc.get("/api/session")).json()
        check(ms["mcp"].get("tools") == ["*"] and ms["mcp"].get("sparql_update") is True and ms["mcp"].get("deny") == ["onto_config"],
              f"auth: MCP tools merge across roles {ms['mcp']}")
        eid = [x["id"] for x in (await e1.get("/api/me/sessions")).json()["items"]]
        check((await mc.delete(f"/api/sessions/{eid[0]}")).status_code == 404 and (await e1.get("/api/me")).status_code == 200,
              "auth: users cannot end other users' sessions")
        check((await mc.get("/api/users/eng/sessions")).status_code == 403, "auth: other users' session list needs admin")
        r = await adm.delete("/api/users/multi/sessions")
        check(r.status_code == 200 and (await j(r)).get("ended") == 2 and (await mc.get("/api/me")).status_code == 401, f"auth: admin ends a user's sessions {r.text[:120]}")
        au = (await adm.get("/api/audit?action=user.sessions&result=ok")).json()
        check(au["total"] == 1 and au["items"][0]["target"] == "multi" and au["items"][0].get("detail") == "sessions ended: 2", f"auth: session ending audited {str(au)[:200]}")
        bad = client()
        left = []
        for i in range(5):
            r, b = await login(bad, "eng", "wrong password!!")
            left.append(b.get("attempts_left"))
        check(r.status_code == 401 and "wrong username or password" in r.text and left == [4, 3, 2, 1, 0], f"auth: wrong password counts down attempts {r.status_code} {left}")
        r, b = await login(bad, "eng", PW)
        ua = b.get("unlocks_at") or ""
        t0 = (await clk.get("/api/session")).json()["now"]
        mins = (dt.datetime.fromisoformat(ua.replace(" ", "T")) - dt.datetime.fromisoformat(t0)).total_seconds() / 60 if ua else -1
        check(r.status_code == 429 and 14 < mins <= 15, f"auth: account locks after 5 failures, right password too, unlocks_at in 15 min {r.status_code} {ua} {t0}")
        r, b = await login(bad, "nobody", "whatever password")
        check(r.status_code == 401 and b.get("attempts_left") == 4, f"auth: unknown user same answer as wrong password {r.status_code} {b}")
        lk = (await adm.get("/api/users?state=locked")).json()
        check([u["id"] for u in lk["items"]] == ["eng"] and lk["items"][0]["locked"] and lk["counts"]["locked"] == 1 and lk["total"] == 1,
              f"auth: locked filter and count {str(lk)[:300]}")
        for i in range(5):
            r, _ = await login(bad, "multi", "wrong password!!")
        r, _ = await login(bad, "multi", PW)
        check(r.status_code == 429, f"auth: second account locked {r.status_code}")
        check((await e1.post("/api/users/multi/unlock")).status_code == 403, "auth: unlock needs admin")
        r = await adm.post("/api/users/multi/unlock")
        check(r.status_code == 200 and (await j(r))["locked"] is False and (await login(client(), "multi", PW))[0].status_code == 200,
              f"auth: admin unlock lets the user sign in {r.status_code} {r.text[:120]}")
        check((await adm.get("/api/audit?action=user.unlock&result=ok")).json()["total"] == 1, "auth: unlock audited")
        au = (await adm.get("/api/audit?action=auth.login&result=rejected")).json()
        check(au["total"] >= 6 and any(i["target"] == "eng" and "too many" in i["error"] for i in au["items"]), f"auth: failed logins audited {au['total']}")
        await clk.post("/api/admin/clock", json={"advance_ms": 16 * 60000})
        r, _ = await login(bad, "eng", PW)
        check(r.status_code == 200, f"auth: lock lifts after the lock window {r.status_code}")
        e2 = client()
        await login(e2, "eng", PW)
        r = await e1.post("/api/me/password", json={"current": "nope", "password": "new password 123"})
        check(r.status_code == 403, f"auth: password change checks the current one {r.status_code}")
        r = await e1.post("/api/me/password", json={"current": PW, "password": "new password 123"})
        check(r.status_code == 200, f"auth: password change {r.status_code} {r.text[:200]}")
        check((await e1.get("/api/me")).status_code == 200 and (await e2.get("/api/me")).status_code == 401 and (await bad.get("/api/me")).status_code == 401,
              "auth: password change keeps this session, signs out the others")
        r, _ = await login(client(), "eng", "new password 123")
        check(r.status_code == 200, "auth: new password works")
        r = await e1.post("/api/tokens", json={"name": "my agent"})
        t = await j(r)
        check(r.status_code == 201 and t["token"].startswith("qt_") and t["roles"] == ["contributor"] and t["user"] == "eng", f"auth: user issues a token {str(t)[:200]}")
        tr = S.db1(f"select hash from {sch}.auth_token where id = %s", (t.get("id"),))
        check(tr and tr[0] == hashlib.sha256(t["token"].encode()).hexdigest(), "auth: API token stored hashed")
        bt = httpx.AsyncClient(base_url=base, timeout=60, headers={"Authorization": "Bearer " + t["token"]})
        clients.append(bt)
        bm = (await bt.get("/api/me")).json()
        check(bm.get("via") == "token" and bm["person"]["id"] == "eng" and bm.get("csrf") is None, f"auth: bearer token signs in {str(bm)[:200]}")
        r = await bt.post("/api/tokens", json={"name": "n2"})
        check(r.status_code == 201, f"auth: bearer requests need no CSRF header {r.status_code}")
        r = await e1.post("/api/tokens", json={"name": "esc", "roles": ["steward"]})
        check(r.status_code == 403, f"auth: token cannot carry roles the user lacks {r.status_code}")
        r = await e1.post("/api/tokens", json={"name": "x", "user": "bot"})
        check(r.status_code == 403, f"auth: tokens for others need admin {r.status_code}")
        r = await adm.post("/api/tokens", json={"name": "ci", "user": "bot", "expires_days": 1})
        bot = await j(r)
        check(r.status_code == 201 and bot["roles"] == ["service"] and bot["expires"], f"auth: admin issues a service-account token {str(bot)[:200]}")
        bc = httpx.AsyncClient(base_url=base, timeout=60, headers={"Authorization": "Bearer " + bot.get("token", "")})
        clients.append(bc)
        bs = (await bc.get("/api/session")).json()
        check(bs.get("person", {}).get("kind") == "service", f"auth: service token acts as the service account {str(bs)[:200]}")
        alive = 0
        for _ in range(73):
            await clk.post("/api/admin/clock", json={"advance_ms": 20 * 60000})
            alive += (await e1.get("/api/me")).status_code == 200
        check(alive == 71, f"auth: active session lives to the absolute expiry ({alive} of 73 steps)")
        check((await bc.get("/api/me")).status_code == 401, "auth: expired token refused")
        r = await bt.delete(f"/api/tokens/{t['id']}")
        check(r.status_code == 200 and (await j(r))["revoked"], f"auth: token revoke {r.status_code}")
        check((await bt.get("/api/me")).status_code == 401, "auth: revoked token refused")
        check((await e1.get("/api/me")).status_code == 401, "auth: session ends after the absolute expiry")
        await login(adm, "root", PW)
        tl = (await adm.get("/api/tokens?user=eng")).json()
        check(tl["total"] == 2, f"auth: admin lists a user's tokens {tl.get('total')}")
        e1 = client()
        await login(e1, "eng", "new password 123")
        await clk.post("/api/admin/clock", json={"advance_ms": 31 * 60000})
        check((await e1.get("/api/me")).status_code == 401, "auth: session ends after the idle timeout")
        await login(adm, "root", PW)
        e1 = client()
        await login(e1, "eng", "new password 123")
        r = await adm.patch("/api/users/eng", json={"roles": ["contributor", "steward"], "groups": ["eng", "leads"], "title": "Lead"})
        u = await j(r)
        check(r.status_code == 200 and u["roles"] == ["contributor", "steward"] and u["title"] == "Lead", f"auth: admin edits roles {str(u)[:200]}")
        check("approve" in (await e1.get("/api/me")).json()["person"]["can"], "auth: role change applies to live sessions")
        aud = (await adm.get("/api/audit?action=user.update")).json()
        check(aud["total"] == 1 and "roles: contributor -> contributor,steward" in aud["items"][0].get("detail", "") and aud["items"][0]["target"] == "eng",
              f"auth: role change audited with detail {str(aud)[:300]}")
        r = await adm.post("/api/users/eng/password", json={"password": "admin reset pw 1"})
        check(r.status_code == 200 and (await e1.get("/api/me")).status_code == 401, "auth: admin password reset signs the user out")
        e1 = client()
        r, _ = await login(e1, "eng", "admin reset pw 1")
        r = await adm.patch("/api/users/eng", json={"disabled": True})
        check(r.status_code == 200 and (await e1.get("/api/me")).status_code == 401, "auth: disabling a user ends their sessions")
        r, _ = await login(client(), "eng", "admin reset pw 1")
        check(r.status_code == 401, "auth: disabled user cannot sign in")
        r = await adm.patch("/api/users/root", json={"roles": []})
        check(r.status_code == 409, f"auth: last admin keeps the admin role {r.status_code}")
        r = await adm.patch("/api/users/root", json={"disabled": True})
        check(r.status_code == 409, f"auth: last admin cannot be disabled {r.status_code}")
        r = await adm.patch("/api/users/eng", json={"disabled": "yes"})
        check(r.status_code == 400, f"auth: disabled must be boolean {r.status_code}")
        ca = await S.cli(sch, S.cfg, "user", "add", "ops", "--role", "steward", "--group", "leads", "--password-stdin", stdin=PW + "\n")
        check(ca.returncode == 0 and cli_json(ca).get("roles") == ["steward"], f"auth: CLI adds a user {ca.stderr[-200:]} {ca.stdout[-200:]}")
        r, _ = await login(client(), "ops", PW)
        check(r.status_code == 200, f"auth: CLI-created user signs in {r.status_code}")
        ct = await S.cli(sch, S.cfg, "user", "token", "bot", "--name", "cli token")
        tk = cli_json(ct).get("token", "")
        check(ct.returncode == 0 and tk.startswith("qt_") and (await pub.get("/api/me", headers={"Authorization": "Bearer " + tk})).status_code == 200,
              f"auth: CLI issues a working token {ct.stderr[-200:]}")
        cn = await S.cli(sch, S.cfg, "user", "add", "nopw", "--password-stdin", stdin="")
        check(cn.returncode != 0 and "password" in cn.stderr, f"auth: CLI refuses a human user without password {cn.stderr[-200:]}")
        r = await adm.post("/api/logout")
        check(r.status_code == 200 and (await adm.get("/api/me")).status_code == 401, "auth: logout revokes the session")
        r = await pub.post("/api/login", json={"username": "ops", "password": PW}, headers={"X-Forwarded-Proto": "https"})
        check("Secure" in r.headers.get("set-cookie", ""), "auth: Secure cookie behind https")
        import psycopg
        try:
            with psycopg.connect(S.db, autocommit=True) as d:
                d.execute(f"set role {sch}_reader")
                d.execute(f"select * from {sch}.auth_user limit 1")
            ok = False
        except psycopg.errors.InsufficientPrivilege:
            ok = True
        check(ok, "auth: query reader role cannot read auth tables")
    finally:
        for c in clients:
            await c.aclose()
        S.stop("auth")


async def g_fresh(S, browser):
    envu = dict(S.env, QUADRA_AUTH="users")
    nb = await S.serve("fresh-none", "pilot_fresh_none", S.fresh)
    bad = await asyncio.to_thread(subprocess.run, cli_cmd("--schema", "pilot_fresh_none", "--config", S.fresh, "serve", "--port", str(S.next_port())), cwd=ROOT,
                                  env=dict(S.env, QUADRA_AUTH="bogus"), capture_output=True, text=True, timeout=60)
    check(bad.returncode != 0 and "use none or users" in bad.stderr, f"fresh: bad auth mode stops the server {bad.returncode} {bad.stderr[-200:]}")
    async with httpx.AsyncClient(base_url=nb, timeout=60) as c:
        info = (await c.get("/api/auth")).json()
        check(has(info, {"mode": "none", "source": "default", "switchable": True, "password": False, "setup": False, "users": 0, "admins": 0})
              and info["policy"]["min_password"] == 12, f"fresh: no config means auth mode none {info}")
        check("WARNING auth mode none" in S.log("fresh-none"), "fresh: none mode logs a startup warning")
        s = (await c.get("/api/session")).json()
        check(s["person"]["admin"] and s["auth"] == "none" and "propose" in s["person"]["can"], f"fresh: none mode acts as admin {str(s)[:200]}")
        r = await c.get("/api/me", headers={"Authorization": "Bearer qt_garbage"})
        check(r.status_code == 200 and (await j(r))["via"] == "none", "fresh: tokens ignored in none mode")
        r = await c.post("/api/auth/mode", json={"mode": "bogus"})
        check(r.status_code == 400, f"fresh: unknown mode rejected {r.status_code}")
        r = await c.post("/api/auth/mode", json={"mode": "users"})
        check(r.status_code == 400 and "admin" in r.text, f"fresh: users mode with no admin needs one {r.status_code} {r.text[:160]}")
        r = await c.post("/api/auth/mode", json={"mode": "users", "admin": {"username": "boss", "password": "short"}})
        i2 = (await c.get("/api/auth")).json()
        check(r.status_code == 400 and i2["mode"] == "none" and i2["users"] == 0, f"fresh: a rejected first admin leaves the mode and users untouched {r.status_code} {i2}")
        async with httpx.AsyncClient(base_url=nb, timeout=60) as c2:
            rs = await asyncio.gather(*(c2.post("/api/auth/mode", json={"mode": "users", "admin": {"username": f"boss{i}", "password": PW, "name": "Boss"}})
                                        for i in range(3)))
            won = [x for x in rs if x.status_code == 200]
            check(len(won) == 1 and sorted(x.status_code for x in rs) == [200, 409, 409],
                  f"fresh: concurrent switches create exactly one first admin {[x.status_code for x in rs]}")
            b = await j(won[0]) if won else {}
            ck = won[0].headers.get("set-cookie", "") if won else ""
            check(b.get("mode") == "users" and b.get("source") == "db" and b.get("person", {}).get("admin") and b.get("csrf") and "quadra_session=" in ck,
                  f"fresh: switching to users signs the first admin in {str(b)[:300]}")
            boss = b.get("person", {}).get("id", "")
            c3 = httpx.AsyncClient(base_url=nb, timeout=60, cookies=won[0].cookies if won else None, headers={"X-CSRF-Token": b.get("csrf", "")})
            check((await c3.get("/api/auth")).json().get("admins") == 1, "fresh: one first admin after concurrent switches")
            try:
                me = (await c3.get("/api/me")).json()
                check(me.get("via") == "session" and me["person"]["id"] == boss, f"fresh: first admin session works {str(me)[:200]}")
                i3 = (await c.get("/api/auth")).json()
                check(has(i3, {"mode": "users", "source": "db", "switchable": True}) and "users" not in i3 and (await c.get("/api/session")).status_code == 401,
                      f"fresh: users mode applies at once {i3}")
                r = await c3.post("/api/auth/mode", json={"mode": "users", "admin": {"username": "again", "password": PW}})
                check(r.status_code == 409, f"fresh: a second first admin refused {r.status_code}")
                r = await c3.post("/api/auth/mode", json={"mode": "none"})
                b = await j(r)
                check(r.status_code == 200 and b.get("sessions_ended") == 1 and "quadra_session=" in r.headers.get("set-cookie", ""),
                      f"fresh: switching to none ends all sessions and clears the cookie {r.status_code} {str(b)[:200]}")
                au = (await c.get("/api/audit?action=auth.mode&result=ok")).json()
                check(au["total"] == 2 and {a.get("detail") for a in au["items"]} == {f"mode: none -> users; first admin: {boss}", "mode: users -> none; sessions ended: 1"},
                      f"fresh: mode switches audited {[a.get('detail') for a in au['items']]}")
            finally:
                await c3.aclose()
        r = await c.post("/api/users", json={"id": "later", "roles": ["admin"], "password": PW})
        check(r.status_code == 201, f"fresh: none mode can prepare accounts {r.status_code} {r.text[:200]}")
        r = await c.post("/api/login", json={"username": "later", "password": PW})
        check(r.status_code == 400, f"fresh: login is off in none mode {r.status_code}")
    ctx = await browser.new_context(viewport={"width": 1280, "height": 800})
    try:
        pn = await ctx.new_page()
        await pn.goto(nb + "/audit")
        await wait_ready(pn, "audit", -1)
        check(await pn.locator(".login").count() == 0 and await pn.locator("#view").count() == 1, "fresh: none mode opens the app with no sign-in")
        await pn.screenshot(path=os.path.join(SHOTS, "fresh-none.png"))
    finally:
        await ctx.close()
    async with httpx.AsyncClient(base_url=nb, timeout=60) as c:
        r = await c.post("/api/auth/mode", json={"mode": "users"})
        check(r.status_code == 200 and (await j(r)).get("mode") == "users", f"fresh: switching to users with an admin present needs no new admin {r.text[:200]}")
    S.stop("fresh-none")
    nb = await S.serve("fresh-none", "pilot_fresh_none", S.fresh, reset=False)
    async with httpx.AsyncClient(base_url=nb, timeout=60) as c:
        info = (await c.get("/api/auth")).json()
        check(has(info, {"mode": "users", "source": "db"}), f"fresh: the switched mode survives a restart {info}")
        r = await c.post("/api/login", json={"username": "later", "password": PW})
        check(r.status_code == 200, f"fresh: prepared account signs in after the switch {r.status_code}")
    S.stop("fresh-none")
    ub = await S.serve("fresh-users", "pilot_fresh_users", S.fresh, env=envu)
    async with httpx.AsyncClient(base_url=ub, timeout=60) as c:
        info = (await c.get("/api/auth")).json()
        check(has(info, {"mode": "users", "source": "env", "switchable": False, "password": True, "fixture_logins": False, "setup": True}),
              f"fresh: users mode with no accounts opens setup {info}")
    ctx = await browser.new_context(viewport={"width": 1280, "height": 800})
    try:
        pu = await ctx.new_page()
        ctx2 = await browser.new_context(viewport={"width": 390, "height": 800})
        pe = await ctx2.new_page()
        await pu.goto(ub + "/audit")
        await wait_ready(pu, "login", -1)
        check(await pu.locator("[data-login=setup]").count() == 1 and await pu.locator(".login .who").count() == 0, "fresh: users mode first run shows admin setup")
        await pu.screenshot(path=os.path.join(SHOTS, "fresh-setup.png"))
        await pu.fill("#lu", "first")
        await pu.fill("#ln", "First Admin")
        await pu.fill("#lp", PW)
        await pu.fill("#lp2", PW + "x")
        await pu.click(".login-form button[type=submit]")
        check("do not match" in await pu.inner_text("[data-autherr]"), "fresh: setup checks the repeated password")
        await pu.fill("#lp2", PW)
        await pu.click(".login-form button[type=submit]")
        await wait_ready(pu, "audit", -1)
        check(await pu.locator("#view").count() == 1, "fresh: setup signs the admin in")
        await pu.reload()
        await wait_ready(pu, "audit", -1)
        check(await pu.locator(".login").count() == 0, "fresh: session survives reload")
        r = await pu.evaluate("fetch('/api/users', {method: 'POST', headers: {'Content-Type': 'application/json', 'X-CSRF-Token': ''}, body: JSON.stringify({id: 'zz', roles: []})}).then(r => r.status)")
        check(r == 403, f"fresh: browser POST without CSRF refused {r}")
        await pu.evaluate("fetch('/api/logout', {method: 'POST'})")
        await pu.reload()
        await wait_ready(pu, "login", -1)
        check(await pu.locator("[data-login=password] #lu").count() == 1 and await pu.locator("[data-login=password] #lp").count() == 1, "fresh: sign-in page has a password form")
        await pu.fill("#lu", "first")
        await pu.fill("#lp", "wrong password!!")
        s0 = await seq(pu)
        await pu.click(".login-form button[type=submit]")
        await wait_ready(pu, "login", s0)
        check("wrong username or password" in (await pu.inner_text("[data-autherr]")).lower(), "fresh: bad sign-in shows the server error")
        await pu.fill("#lp", PW)
        await pu.click(".login-form button[type=submit]")
        await wait_ready(pu, "audit", -1)
        check(await pu.locator("#view").count() == 1, "fresh: password sign-in opens the app")
        await pu.screenshot(path=os.path.join(SHOTS, "fresh-signed-in.png"))
        await pe.route("**/api/auth", lambda r: r.abort("connectionrefused"))
        await pe.goto(ub + "/audit")
        await wait_ready(pe, "login", -1)
        check("Server unreachable" in await pe.inner_text("[data-autherr]") and await pe.locator("[data-retry]").count() == 1,
              "fresh: sign-in page shows a failed auth request with Retry")
        await pe.unroute("**/api/auth")
        s0 = await seq(pe)
        await pe.click("[data-retry]")
        await wait_ready(pe, "login", s0)
        check(await pe.locator("[data-login=password] #lu").count() == 1, "fresh: Retry loads the sign-in form at phone width")
        await pe.screenshot(path=os.path.join(SHOTS, "fresh-login-narrow.png"))
        await ctx2.close()
    finally:
        await ctx.close()
    async with httpx.AsyncClient(base_url=ub, timeout=60) as c:
        r = await c.post("/api/login", json={"username": "first", "password": PW})
        c.headers["X-CSRF-Token"] = (await j(r)).get("csrf", "")
        r = await c.post("/api/auth/mode", json={"mode": "none"})
        check(r.status_code == 409 and (await j(r)).get("source") == "env" and (await c.get("/api/me")).status_code == 200,
              f"fresh: QUADRA_AUTH pins the mode {r.status_code} {r.text[:160]}")


USERS_YAML = """instance: {id: firmware, name: Firmware}
dev: {clock: true}
board: leads
owner_groups:
  leads: {label: Leads}
  eng: {label: Engineers}
roles:
  steward: {kind: human, can: [propose, approve, comment, release]}
  editor: {kind: human, can: [propose, comment]}
  reviewer: {kind: human, can: [comment]}
  viewer: {kind: human, can: []}
  service: {kind: service, can: [propose, attach, checks]}
"""
USERS_SIZES = [(1440, 900), (1024, 768), (390, 844)]


async def u_ctx(browser, w, h, theme):
    ctx = await browser.new_context(viewport={"width": w, "height": h})
    await ctx.add_init_script(f"try {{ localStorage.setItem('quadra.theme', '{theme}') }} catch (e) {{}}")
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    return ctx, pg, errs


async def u_go(pg, base, path, view):
    await pg.goto(base + path)
    await wait_ready(pg, view, -1)


async def u_signin(pg, base, user, pw, path, view):
    await u_go(pg, base, path, "login")
    await pg.fill("#lu", user)
    await pg.fill("#lp", pw)
    await click_wait(pg, ".login-form button[type=submit]", view)


def u_shot_user(theme, w):
    return f"shot-{theme}-{w}"


async def u_shots(browser, base, theme, w, h, out):
    ctx, pg, errs = await u_ctx(browser, w, h, theme)
    tag = f"{theme}-{w}"
    try:
        await u_go(pg, base, "/settings/users", "login")
        await pg.fill("#lu", u_shot_user(theme, w))
        await pg.fill("#lp", "not the password")
        await click_wait(pg, ".login-form button[type=submit]", "login")
        check("Wrong username or password" in await pg.inner_text("[data-autherr]"), f"users {tag}: bad password error shown")
        await pg.screenshot(path=os.path.join(out, f"signin-wrong-{tag}.png"))
        await pg.fill("#lp", PW)
        await click_wait(pg, ".login-form button[type=submit]", "users")
        check(await pg.locator("tr[data-uid]").count() > 0, f"users {tag}: list rows after sign-in")
        await pg.screenshot(path=os.path.join(out, f"users-{tag}.png"))
        await u_go(pg, base, "/settings/users?sel=sortiz", "users")
        check(await pg.locator(".au-drawer[role=dialog]").count() == 1, f"users {tag}: drawer opens from ?sel")
        await pg.screenshot(path=os.path.join(out, f"drawer-{tag}.png"))
        await u_go(pg, base, "/settings/access", "access")
        await pg.screenshot(path=os.path.join(out, f"access-{tag}.png"), full_page=True)
        await u_go(pg, base, "/account", "account")
        await pg.screenshot(path=os.path.join(out, f"account-{tag}.png"))
        await u_go(pg, base, "/", "wb")
        check(await pg.locator(".qr-rail [data-acct]").count() == 1, f"users {tag}: the rail has the account button")
        await pg.screenshot(path=os.path.join(out, f"workbench-{tag}.png"))
        sw = await pg.evaluate("document.documentElement.scrollWidth <= window.innerWidth + 1")
        check(sw, f"users {tag}: no horizontal overflow")
        check(not errs, f"users {tag}: no page errors {errs[:2]}")
    finally:
        await ctx.close()


async def g_users(S, browser):
    cfg = os.path.join(S.dir, "users.yaml")
    with open(cfg, "w") as f:
        f.write(USERS_YAML)
    out = os.path.join(SHOTS, "users")
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    base = await S.serve("users", "pilot_users", cfg)
    async with httpx.AsyncClient(base_url=base, timeout=60) as c:
        info = (await c.get("/api/auth")).json()
        check(info["mode"] == "none" and info.get("switchable") is True and info.get("users") == 0, f"users: fresh install is no sign-in, switchable, no users {info}")
    shot_none = []
    for theme in ("dark", "light"):
        for w, h in USERS_SIZES:
            shot_none.append((theme, w, h))

    async def none_shots(theme, w, h):
        ctx, pg, errs = await u_ctx(browser, w, h, theme)
        tag = f"{theme}-{w}"
        try:
            await u_go(pg, base, "/", "wb")
            check(await pg.locator("[data-nosign]").count() == 1 and await pg.locator("[data-acct]").count() == 0, f"users {tag}: no sign-in header has the pill, no account menu")
            await pg.screenshot(path=os.path.join(out, f"none-workbench-{tag}.png"))
            await u_go(pg, base, "/settings/access", "access")
            check(await pg.locator("input[name=aumode][value=none]").is_checked(), f"users {tag}: Access shows no sign-in selected")
            r = await pg.evaluate(NAV_JS)
            if w <= 760:
                check(r["tabs"] and r["tab"] == ["more"] and r["sect"] == ["access"] and r["over"] <= 1, f"users {tag}: tab bar marks More, section Access {r}")
            else:
                sects = await pg.eval_on_selector_all(".qr-sect a[data-sect]", "els => els.map((e) => e.dataset.sect)")
                check(r["on"] == ["admin"] and r["sect"] == ["access"] and sects == ["rules", "access", "users", "roles"], f"users {tag}: rail Admin lists Access, Users, Roles {r} {sects}")
                s = await seq(pg)
                await pg.click(".qr-sect a[data-sect=users]")
                await wait_ready(pg, "users", s)
                r = await pg.evaluate(NAV_JS)
                um = (await pg.inner_text(".qr-sect a[data-sect=users] .qr-n")).strip()
                check(r["sect"] == ["users"] and "/settings/users" in pg.url and um == "0", f"users {tag}: Admin section opens Users with its count {r['sect']} {um!r}")
                await pg.screenshot(path=os.path.join(out, f"none-users-{tag}.png"))
            await pg.screenshot(path=os.path.join(out, f"none-access-{tag}.png"), full_page=True)
            check(not errs, f"users {tag}: no page errors in no sign-in mode {errs[:2]}")
        finally:
            await ctx.close()
    await asyncio.gather(*(none_shots(t, w, h) for t, w, h in shot_none))

    ctx, pg, errs = await u_ctx(browser, 1440, 900, "dark")
    try:
        await u_go(pg, base, "/settings/access", "access")
        check(await pg.locator("[data-first]").is_hidden(), "users: first-admin form hidden while no sign-in is selected")
        s0 = await seq(pg)
        await pg.check("input[name=aumode][value=users]")
        await wait_ready(pg, "access", s0)
        check(await pg.locator("[data-first]").is_visible(), "users: choosing accounts on an empty DB shows the first-admin form")
        check((await pg.inner_text("[data-apply]")).strip() == "Create admin and apply", "users: Apply reads Create admin and apply")
        await pg.fill("#fa-name", "Riley Kim")
        await pg.fill("#fa-user", "rkim")
        await pg.fill("#fa-pw", PW)
        await pg.fill("#fa-pw2", PW + "x")
        await click_wait(pg, "[data-apply]", "access")
        check("do not match" in await pg.inner_text("[data-p=access] [data-err]"), "users: first admin checks the repeated password")
        await pg.fill("#fa-pw2", "short")
        await pg.fill("#fa-pw", "short")
        await click_wait(pg, "[data-apply]", "access")
        check("at least" in (await pg.inner_text("[data-p=access] [data-err]")).lower(), "users: server password rule shown on first admin")
        await pg.screenshot(path=os.path.join(out, "access-first-admin-error-dark-1440.png"), full_page=True)
        await pg.fill("#fa-pw", PW)
        await pg.fill("#fa-pw2", PW)
        await click_wait(pg, "[data-apply]", "access")
        info = await pg.evaluate("fetch('/api/auth').then(r => r.json())")
        check(info["mode"] == "users" and info.get("admins") == 1, f"users: accounts on with one admin {info}")
        check(await pg.locator(".qr-rail [data-acct]").count() == 1 and await pg.locator("[data-nosign]").count() == 0, "users: the rail switches to the account menu")
        await pg.click(".qr-rail [data-acct]")
        await pg.wait_for_selector(".au-menu [data-signout]")
        await pg.screenshot(path=os.path.join(out, "account-menu-dark-1440.png"))
        await click_wait(pg, ".au-menu [data-signout]", "login")
        check(await pg.locator("[data-login=password]").count() == 1, "users: sign out lands on the sign-in page")
        await pg.fill("#lu", "rkim")
        await pg.fill("#lp", "not the password")
        await click_wait(pg, ".login-form button[type=submit]", "login")
        t = await pg.inner_text("[data-autherr]")
        check("Wrong username or password" in t and "attempts left" in t, f"users: bad password shows the error with attempts left {t!r}")
        check(await pg.locator("#lp.bad").count() == 1, "users: bad password marks the password field")
        await pg.fill("#lp", PW)
        await click_wait(pg, ".login-form button[type=submit]", "wb")
        await u_go(pg, base, "/settings/users", "users")
        check((await pg.inner_text("#aumatch")).startswith("1 "), "users: list starts with the first admin")
        await click_wait(pg, "[data-new]", "users")
        check(await pg.locator(".au-drawer [data-newform]").count() == 1, "users: New user opens the create drawer")
        await pg.fill("#nu-id", "sortiz")
        await pg.fill("#nu-name", "Sam Ortiz")
        await pg.fill("#nu-pw", PW)
        await pg.fill("#nu-pw2", PW)
        await pg.check("[data-nroles] [data-role=editor]")
        await click_wait(pg, "[data-create]", "users")
        check(await pg.locator(".au-drawer-wrap .au-drawer").count() == 1 and (await pg.inner_text("[data-uname]")) == "Sam Ortiz", "users: create opens the new user's drawer")
        check(await pg.locator("tr[data-uid=sortiz]").count() == 1, "users: new user in the list")
        await pg.uncheck(".au-drawer [data-role=editor]")
        await pg.check(".au-drawer [data-role=steward]")
        check(await pg.locator("[data-saveroles]").is_enabled(), "users: role change enables Save roles")
        await click_wait(pg, "[data-saveroles]", "users")
        u = await pg.evaluate("fetch('/api/users/sortiz').then(r => r.json())")
        check(u["roles"] == ["steward"], f"users: role change saved {u.get('roles')}")
        check("steward" in await pg.inner_text("tr[data-uid=sortiz]"), "users: list row shows the new role")
        await u_go(pg, base, "/settings/users?sel=rkim", "users")
        await pg.uncheck(".au-drawer [data-role=admin]")
        await click_wait(pg, "[data-saveroles]", "drawer")
        check("no admin" in await pg.inner_text(".au-drawer [data-derr]"), "users: removing the last admin is refused with the server error")
        check(not errs, f"users: no page errors {errs[:2]}")
    finally:
        await ctx.close()
    async with httpx.AsyncClient(base_url=base, timeout=60) as c:
        r = await c.post("/api/login", json={"username": "rkim", "password": PW})
        c.headers["X-CSRF-Token"] = r.json()["csrf"]
        for i in range(60):
            await c.post("/api/users", json={"id": f"user{i:03d}", "name": f"User {i:03d}", "roles": ["viewer" if i % 3 else "reviewer"]})
        for t in ("dark", "light"):
            for w, _ in USERS_SIZES:
                r = await c.post("/api/users", json={"id": u_shot_user(t, w), "name": "Riley Kim", "roles": ["admin", "steward"], "password": PW})
                check(r.status_code == 201, f"users: shot admin created {r.status_code} {r.text[:200]}")
        for _ in range(5):
            await httpx.AsyncClient(base_url=base).post("/api/login", json={"username": "sortiz", "password": "wrong wrong wrong"})
    await asyncio.gather(*(u_shots(browser, base, t, w, h, out) for t in ("dark", "light") for w, h in USERS_SIZES))


async def run_auth(groups, db, port):
    S = AuthSrv(db, port)
    try:
        jobs = []
        if "auth" in groups:
            jobs.append(("auth", g_auth(S)))
        browser = pw = None
        if "fresh" in groups or "users" in groups:
            from playwright.async_api import async_playwright
            pw = await async_playwright().start()
            browser = await pw.chromium.launch(headless=True)
        if "fresh" in groups:
            jobs.append(("fresh", g_fresh(S, browser)))
        if "users" in groups:
            jobs.append(("users", g_users(S, browser)))
        for g, job in jobs:
            t = time.monotonic()
            try:
                await job
            except Exception as r:
                import traceback
                check(False, f"group {g} raised {type(r).__name__}: {str(r)[:300]} at {[f.lineno for f in traceback.extract_tb(r.__traceback__) if f.filename.endswith('pilot.py')][-1:]}")
            print(f"group {g} {time.monotonic() - t:.1f}s", flush=True)
        if browser:
            await browser.close()
            await pw.stop()
    finally:
        S.close()


EMPTY_GROUPS = ["empty"]
EMPTY_NONE = "urn:quadra:pilot:none"
EMPTY_SIZES = [(1440, 900), (1024, 768), (390, 844)]
EMPTY_VIEWS = [("workbench", "/"), ("search", "/search"), ("search-q", "/search?q=rail"), ("term", "/term?iri=" + urllib.parse.quote(EMPTY_NONE)),
               ("approvals", "/approvals"), ("changesets", "/changesets"), ("promotions", "/promotions"), ("query", "/query"),
               ("query-run", "/query?" + urllib.parse.urlencode({"text": "SELECT ?s ?p ?o WHERE { ?s ?p ?o } LIMIT 10", "run": "1"})), ("versions", "/versions"),
               ("diff", "/versions?from=0&to=0"), ("rules", "/rules"), ("rule-new", "/rules?sel=new&edit=1"), ("workspaces", "/workspaces"),
               ("deprecations", "/deprecations"), ("audit", "/audit")]
EMPTY_EXPECTED_404 = ("/api/terms?iri=", "/api/terms/preview?iri=")


class Empty:
    def __init__(self, db, port):
        self.db = db
        self.port = free_port(port)
        self.base = f"http://127.0.0.1:{self.port}"
        self.dir = os.path.join(SHOTS, "empty")
        self.env = {k: v for k, v in os.environ.items() if k != "ONTO_CONFIG" and not k.startswith("DGS_")}
        self.env.update(ONTO_PG_URL=db, ONTO_SCHEMA="pilot_empty")
        self.env.pop("QUADRA_EMBED_MODEL", None)
        self.env.pop("QUADRA_AUTH", None)
        self.proc = None

    async def cli(self, *args):
        return await asyncio.to_thread(subprocess.run, cli_cmd(*args), cwd=self.dir, env=self.env, capture_output=True, text=True)

    async def start(self):
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        r = await self.cli("init", "--reset")
        check(r.returncode == 0, f"empty: init with no config and no --example {r.stderr[-300:]}")
        self.proc = subprocess.Popen(cli_cmd("serve", "--port", str(self.port)), cwd=self.dir, env=self.env,
                                     stdout=open(os.path.join(SHOTS, "server-empty.log"), "w"), stderr=subprocess.STDOUT)
        if not await wait_http(self.base + "/api/session", self.proc):
            raise RuntimeError("empty server did not start " + open(os.path.join(SHOTS, "server-empty.log")).read()[-500:])
        self.A = Api(self.base)
        self.c = httpx.AsyncClient(base_url=self.base, timeout=30)

    async def close(self):
        if getattr(self, "c", None):
            await self.c.aclose()
        if getattr(self, "A", None):
            await self.A.close()
        if self.proc:
            self.proc.terminate()
            try:
                self.proc.wait(5)
            except subprocess.TimeoutExpired:
                self.proc.kill()


async def g_empty_api(E):
    c = E.c
    s = await j(await c.get("/api/session"))
    check(s.get("person", {}).get("id") == "admin" and s.get("head") == 0, f"empty: session opens without sign-in at version 0 {str(s)[:200]}")
    check(all(v in (0, False) for k, v in s.get("counts", {}).items() if k != "rules"), f"empty: session counts are zero {s.get('counts')}")
    check(not s.get("instance", {}).get("namespaces") and not s.get("instance", {}).get("modules") and s.get("instance", {}).get("dev", {}).get("logins") == 0,
          f"empty: no example namespaces, modules or fixture logins {str(s.get('instance'))[:200]}")
    r = await c.post("/sparql", content="SELECT (COUNT(*) AS ?n) WHERE { { ?s ?p ?o } UNION { GRAPH ?g { ?s ?p ?o } } }",
                     headers={"Content-Type": "application/sparql-query", "Accept": "application/sparql-results+json"})
    check(r.status_code == 200 and r.json()["results"]["bindings"][0]["n"]["value"] == "0", f"empty: the store holds no triples {r.status_code} {r.text[:200]}")
    gets = ["/api/versions?releases=1&size=20", "/api/versions?size=8", "/api/graphs", "/api/embeddings", "/api/search?q=rail", "/api/search?q=",
            "/api/changesets", "/api/changesets?state=open", "/api/changesets/counts", "/api/changesets?action=promote", "/api/queries", "/api/queries?scope=team",
            "/api/rules", "/api/workspaces?page=1", "/api/deprecations?page=1", "/api/audit", "/api/events", "/api/diff?from=0&to=0&size=200",
            "/api/diff/count?from=0&to=0", "/api/ontology", "/api/catalog", "/api/config", f"/api/terms/count?iri={urllib.parse.quote(EMPTY_NONE)}&tab=facts",
            f"/api/comments?limit=100&target={urllib.parse.quote(EMPTY_NONE)}", f"/api/terms/facts?iri={urllib.parse.quote(EMPTY_NONE)}&dir=out"]
    res = await asyncio.gather(*[c.get(u) for u in gets])
    bad = [(u, r.status_code, r.text[:120]) for u, r in zip(gets, res) if r.status_code != 200]
    check(not bad, f"empty: every list endpoint answers 200 on an empty store {bad[:4]}")
    lists = {u: r.json() for u, r in zip(gets, res) if r.status_code == 200}
    v = lists.get("/api/versions?releases=1&size=20", {})
    check(v.get("items") == [] and v.get("releases") == 0, f"empty: no releases {str(v)[:160]}")
    cs = lists.get("/api/changesets", {})
    check(cs.get("items") == [] and cs.get("total") == 0, f"empty: no change sets {str(cs)[:160]}")
    check(lists.get("/api/graphs", {}).get("items") == [], f"empty: no graphs {str(lists.get('/api/graphs'))[:160]}")
    e = lists.get("/api/embeddings", {})
    check(e.get("models") == [], f"empty: no embedding models {str(e)[:160]}")
    for q in ('PREFIX quadra: <urn:quadra:>\nSELECT ?node ?score WHERE { ?node quadra:similar ("rail" ?score) } ORDER BY DESC(?score) LIMIT 20',
              "SELECT ?s ?p ?o WHERE { ?s ?p ?o } LIMIT 10"):
        r = await c.post("/api/query", json={"query": q, "page": 1, "size": 20})
        b = r.json() if r.headers.get("content-type", "").startswith("application/json") else {}
        check(r.status_code == 200 and b.get("rows") == [] and b.get("total") == 0, f"empty: {q.split()[-6]} query returns zero rows {r.status_code} {r.text[:200]}")


EMPTY_JS = r"""() => {
  const over = document.scrollingElement.scrollWidth - innerWidth;
  const clipped = [...document.querySelectorAll('button, a, input, select, .chip, .big, .wb-pill, .wb-ms')].filter((e) => e.checkVisibility() && e.getBoundingClientRect().right > innerWidth + 1 && !(e.closest('.qr-sect') && getComputedStyle(e.closest('.qr-sect')).overflowX === 'auto')).map((e) => (e.id || e.className || e.tagName) + ':' + Math.round(e.getBoundingClientRect().right));
  const text = document.body.innerText;
  const bad = ['undefined', 'NaN', '[object Object]', 'null'].filter((w) => new RegExp('(^|\\W)' + w.replace(/[\[\]]/g, '\\$&') + '(\\W|$)').test(text));
  return { over, clipped: clipped.slice(0, 6), bad, ready: document.documentElement.dataset.ready || '' };
}"""


async def g_empty_ui(browser, E, theme, w, h):
    ctx = await browser.new_context(viewport={"width": w, "height": h})
    ctx.set_default_timeout(8000)
    await ctx.add_init_script(f"if (!sessionStorage.getItem('pilot-init')) {{ sessionStorage.setItem('pilot-init', '1'); localStorage.clear(); localStorage.setItem('quadra.theme', '{theme}'); }}")
    pg = await ctx.new_page()
    errs, http = [], []
    pg.on("pageerror", lambda e: errs.append(str(e)[:200]))
    pg.on("console", lambda m: errs.append(m.text[:200]) if m.type == "error" and "404" not in m.text else None)
    async def body(r):
        try:
            http.append((r.status, r.url, (await r.text())[:160]))
        except Exception as e:
            http.append((r.status, r.url, str(e)[:80]))
    pg.on("response", lambda r: asyncio.ensure_future(body(r)) if r.status >= 400 and not any(x in r.url for x in EMPTY_EXPECTED_404) else None)
    tag = f"{theme} {w}"
    try:
        for name, path in EMPTY_VIEWS:
            n0, h0 = len(errs), len(http)
            s = await seq(pg)
            await pg.goto(E.base + path)
            try:
                await pg.wait_for_function("([a]) => { const r = document.documentElement.dataset.ready || ''; return r && +r.split(':')[1] > a; }", arg=[-1 if s else 0])
            except Exception as e:
                check(False, f"empty {tag} {name}: view signals ready {str(e)[:80]}")
                continue
            if name == "workbench":
                await pg.wait_for_function("() => document.querySelector('#wbout') && (document.querySelector('#wbcattotal').textContent !== '…' || document.querySelector('#wbcat .wb-err'))")
                ce = await pg.evaluate("() => (document.querySelector('#wbcat .wb-err') || {}).textContent || ''")
                check(not ce, f"empty {tag} wb: catalog loads {ce[:160]!r}")
            r = await pg.evaluate(EMPTY_JS)
            nm = r["ready"].split(":")[0]
            check(nm == "notfound" if name == "term" else nm not in ("error", "unreachable", "login", "notfound"), f"empty {tag} {name}: renders its view, not {nm}")
            check(r["over"] <= 0 and not r["clipped"], f"empty {tag} {name}: fits the viewport (overflow {r['over']}, clipped {r['clipped']})")
            check(not r["bad"], f"empty {tag} {name}: no undefined/NaN/null text {r['bad']}")
            await pg.screenshot(path=os.path.join(E.dir, f"{name}-{w}-{theme}.png"))
            if name == "workbench":
                cnt = (await pg.inner_text("#wbcnt")).strip()
                stats = (await pg.inner_text("#wbstats")).strip()
                total = (await pg.inner_text("#wbcattotal")).strip()
                check(stats == "0 triples · 0 graphs" and total == "0", f"empty {tag} wb: header and catalog count zero {stats!r} {total!r}")
                check(cnt in ("0 rows", ""), f"empty {tag} wb: default query shows 0 rows {cnt!r}")
                for v in ("json", "graph", "table"):
                    q0 = await pseq(pg, "query")
                    await pg.click(f"#wbview [data-v={v}]")
                    await wait_p(pg, "query", q0)
                    if v != "table":
                        await pg.screenshot(path=os.path.join(E.dir, f"workbench-{v}-{w}-{theme}.png"))
                    r = await pg.evaluate(EMPTY_JS)
                    check(r["over"] <= 0 and not r["bad"], f"empty {tag} wb {v}: renders with no rows {r}")
                if w < 1240:
                    await pg.click("#wbswitch [data-to=vector]")
                v0 = await pseq(pg, "vector")
                await pg.fill("#wbvq", "rail")
                await pg.press("#wbvq", "Enter")
                await wait_p(pg, "vector", v0)
                vt = (await pg.inner_text("#wbmatches")).strip()
                check(vt == "0 matches" and await pg.locator("#wbmatches .wb-err").count() == 0, f"empty {tag} wb: vector search with no embeddings returns 0 matches {vt[:120]!r}")
                await pg.screenshot(path=os.path.join(E.dir, f"workbench-vector-{w}-{theme}.png"))
                v0 = await pseq(pg, "vector")
                await pg.click(".wb-vtabs [data-vt=indexes]")
                await wait_p(pg, "vector", v0)
                check(await pg.locator("#wbvindexes .wb-err").count() == 0, f"empty {tag} wb: Indexes tab renders")
                await pg.click(".wb-vtabs [data-vt=search]")
                await pg.fill("#wbvq", "")
                await pg.press("#wbvq", "Enter")
                if w < 1240:
                    await pg.click("#wbswitch [data-to=catalog]")
                    if await pg.locator("#wbswitch [data-to=query]").is_visible():
                        await pg.click("#wbswitch [data-to=query]")
            check(len(errs) == n0, f"empty {tag} {name}: no console or page errors {errs[n0:n0 + 3]}")
            check(len(http) == h0, f"empty {tag} {name}: every request answers 2xx {http[h0:h0 + 3]}")
    finally:
        await ctx.close()


async def run_empty(groups, db, port):
    E = Empty(db, port)
    try:
        t = time.monotonic()
        await E.start()
        print(f"empty setup {time.monotonic() - t:.1f}s, server {E.base}", flush=True)
        await g_empty_api(E)
        from playwright.async_api import async_playwright
        async with async_playwright() as pw:
            browser = await pw.chromium.launch(headless=True)
            sem = asyncio.Semaphore(3)

            async def one(th, w, h):
                async with sem:
                    await g_empty_ui(browser, E, th, w, h)
            res = await asyncio.gather(*[one(th, w, h) for th in ("dark", "light") for (w, h) in EMPTY_SIZES], return_exceptions=True)
            for r in res:
                if isinstance(r, Exception):
                    import traceback
                    check(False, f"empty raised {type(r).__name__}: {str(r)[:300]} at {[f.lineno for f in traceback.extract_tb(r.__traceback__) if f.filename.endswith('pilot.py')][-1:]}")
            await browser.close()
        print(f"group empty {time.monotonic() - t:.1f}s", flush=True)
    finally:
        await E.close()


IX_GROUPS = ["ixboot"]
IXQ = "Core array clock gating"


class IxSrv:
    def __init__(self, db, port):
        self.db, self.port, self.procs = db, port, {}
        self.env = dict(os.environ, ONTO_PG_URL=db, ONTO_SCHEMA="pilot_ixboot", ONTO_CONFIG=os.path.join(ROOT, FIXTURE_CONFIG))
        self.env.pop("QUADRA_IX_HOLD", None)

    def sql(self, q, args=()):
        import psycopg
        with psycopg.connect(self.db, autocommit=True) as d:
            cur = d.execute(q, args)
            return cur.fetchone() if cur.description else None

    async def serve(self, name, hold, schema="pilot_ixboot", env=None):
        self.port = free_port(self.port + 1)
        env = env or self.env
        env = dict(env, QUADRA_IX_HOLD="1") if hold else env
        log = os.path.join(SHOTS, f"server-ix-{name}.log")
        p = subprocess.Popen(cli_cmd("--schema", schema, "serve", "--port", str(self.port)), cwd=ROOT, env=env, stdout=open(log, "w"), stderr=subprocess.STDOUT)
        self.procs[name] = (p, log)
        base = f"http://127.0.0.1:{self.port}"
        t = time.monotonic()
        if not await wait_http(base + "/api/login/fixtures", p):
            raise RuntimeError(f"ixboot {name} server did not start " + open(log).read()[-600:])
        return base, time.monotonic() - t

    def stop(self, name):
        p, _ = self.procs.pop(name, (None, None))
        if p and p.poll() is None:
            p.terminate()
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()

    def log(self, name):
        return open(os.path.join(SHOTS, f"server-ix-{name}.log")).read()

    def close(self):
        for n in list(self.procs):
            self.stop(n)


async def ix_wait(c, wh, timeout=20):
    r = await c.get("/api/index/status", params={"while": wh, "timeout": timeout}, timeout=timeout + 10)
    return await j(r)


async def ix_badge(browser, base, theme, w, h):
    tag = f"ixboot {w} {theme}"
    ctx = await browser.new_context(viewport={"width": w, "height": h})
    ctx.set_default_timeout(8000)
    await ctx.add_init_script(f"try {{ localStorage.setItem('quadra.theme', '{theme}') }} catch (_) {{}}")
    await ctx.add_cookies([{"name": "onto_token", "value": "dev-admin", "url": base}])
    pg = await ctx.new_page()
    errs = []
    pg.on("pageerror", lambda e: errs.append(str(e)))
    await nav(pg, base, "/search", "search")
    b = pg.locator("#ixbadge")
    shown = await b.count() == 1 and (await b.inner_text()).strip() == "Index rebuilding"
    box = await b.bounding_box() if shown else None
    check(shown and box and box["x"] >= 0 and box["x"] + box["width"] <= w and box["height"] <= 24, f"{tag}: Terms header shows the Index rebuilding badge in view {box}")
    head = await pg.locator(".rhead").bounding_box()
    lst = await pg.locator("#results").bounding_box()
    await pg.screenshot(path=os.path.join(SHOTS, f"ixboot-{w}-{theme}.png"))
    return ctx, pg, errs, head, lst


async def ix_badge_after(pg, errs, head, lst, tag, want):
    await pg.wait_for_selector("#ixbadge", state="detached", timeout=20000)
    await pg.wait_for_function("() => (document.documentElement.dataset.ready || '').startsWith('search:')")
    h2 = await pg.locator(".rhead").bounding_box()
    l2 = await pg.locator("#results").bounding_box()
    check(abs(h2["height"] - head["height"]) < 0.5 and abs(l2["y"] - lst["y"]) < 0.5, f"{tag}: badge clears with no layout shift ({head['height']}->{h2['height']}, list {lst['y']}->{l2['y']})")
    tot = int((await pg.inner_text("#total")).replace(",", "").rstrip("+"))
    check(tot == want, f"{tag}: Terms list refreshes after the rebuild ({tot} terms, want {want})")
    check(not errs, f"{tag}: no page errors {errs[:2]}")


async def g_ixboot(X):
    from playwright.async_api import async_playwright
    n0 = X.sql("select count(*) from pilot_ixboot.ix")[0]
    X.sql("update pilot_ixboot.ix_state set config = 'pilot-stale' where id = 1")
    base, up = await X.serve("a", hold=True)
    A = Api(base)
    try:
        c = A.as_("dev-admin")
        st = await ix_wait(c, "starting")
        check(st.get("state") == "rebuilding" and st.get("reason") == "config", f"ixboot: server answers while the stale index rebuilds ({up:.2f}s to listen) {st}")
        st = await ix_wait(c, "rebuilding:")
        check(st.get("held") is True, f"ixboot: rebuild reaches the hold point {st}")
        t = time.monotonic()
        r = await j(await c.get("/api/search", params={"q": IXQ}, timeout=5))
        dt = time.monotonic() - t
        check(dt < 2 and r.get("index") == "rebuilding" and any(i["label"].startswith(IXQ) for i in r.get("items", [])),
              f"ixboot: search reads the previous index during the rebuild ({dt:.2f}s, {r.get('total')} hits, index={r.get('index')})")
        uniq = hashlib.sha256(str(time.time_ns()).encode()).hexdigest()[:10]
        lab = f"Ixboot fresh term {uniq}"
        t = time.monotonic()
        ld = await c.post("/api/load?graph=hw/power", content=f'<urn:pilot:ixboot:{uniq}> <http://www.w3.org/2000/01/rdf-schema#label> "{lab}" .\n'.encode(),
                          headers={"Content-Type": "application/n-triples"}, timeout=10)
        dt = time.monotonic() - t
        check(ld.status_code < 300 and dt < 3, f"ixboot: a write during the rebuild returns without waiting on it ({ld.status_code}, {dt:.2f}s) {ld.text[-300:]}")
        async with async_playwright() as pw:
            browser = await pw.chromium.launch(headless=True)
            views = await asyncio.gather(*[ix_badge(browser, base, th, w, h) for th, w, h in (("dark", 1440, 700), ("light", 1440, 700), ("light", 390, 800), ("dark", 390, 800))])
            await c.post("/api/admin/ix", json={"release": True})
            st = await ix_wait(c, "rebuilding")
            check(st.get("state") == "ready" and st.get("finished"), f"ixboot: rebuild finishes {st}")
            await asyncio.gather(*[ix_badge_after(pg, errs, head, lst, f"ixboot {w} {th}", n0 + 1)
                                   for (th, w, _), (_, pg, errs, head, lst) in zip((("dark", 1440, 0), ("light", 1440, 0), ("light", 390, 0), ("dark", 390, 0)), views)])
            for v in views:
                await v[0].close()
            await browser.close()
        r = await j(await c.get("/api/search", params={"q": lab}))
        check(any(i["label"] == lab for i in r.get("items", [])) and "index" not in r, f"ixboot: the write made during the rebuild is indexed after it ({r.get('total')})")
        n1, cfgv = X.sql("select (select count(*) from pilot_ixboot.ix), (select config from pilot_ixboot.ix_state where id = 1)")
        check(n1 == n0 + 1 and cfgv != "pilot-stale", f"ixboot: index holds every term after the rebuild ({n0} -> {n1})")
        check(X.log("a").count("ix rebuild config") == 1, "ixboot: one full rebuild logged on start")
        X.stop("a")
        base_b, _ = await X.serve("b", hold=False)
        ab = Api(base_b)
        st = await ix_wait(ab.as_("dev-admin"), "starting")
        await ab.close()
        check(st.get("state") == "ready" and "ix rebuild" not in X.log("b"), f"ixboot: restart with a current index skips the rebuild {st}")
        X.stop("b")
        X.sql("delete from pilot_ixboot.ix_state")
        X.sql("delete from pilot_ixboot.ix")
        base_c, _ = await X.serve("c", hold=True)
        cc = Api(base_c)
        c3 = cc.as_("dev-admin")
        await ix_wait(c3, "starting")
        st = await ix_wait(c3, "rebuilding:")
        t = time.monotonic()
        r = await j(await c3.get("/api/search", params={"q": IXQ}, timeout=5))
        dt = time.monotonic() - t
        check(st.get("reason") == "new" and dt < 2 and r.get("total") == 0 and r.get("index") == "rebuilding",
              f"ixboot: with no index, search answers at once and reports the rebuild ({dt:.2f}s, {r.get('total')}, {st})")
        base_d, _ = await X.serve("d", hold=False)
        cd = Api(base_d)
        c4 = cd.as_("dev-admin")
        st4 = await ix_wait(c4, "starting", timeout=10)
        check(st4.get("state") == "rebuilding", f"ixboot: a second server on the same DB waits on the first one's rebuild {st4}")
        await c3.post("/api/admin/ix", json={"release": True})
        st = await ix_wait(c3, "rebuilding")
        st4 = await ix_wait(c4, "rebuilding")
        check(st.get("state") == "ready" and st4.get("state") == "ready", f"ixboot: both servers report ready ({st.get('state')}, {st4.get('state')})")
        logs = X.log("c") + X.log("d")
        check(logs.count("ix rebuild new") == 1 and "ix rebuild config" not in X.log("d"), f"ixboot: two servers starting together rebuild once ({logs.count('ix rebuild')})")
        r = await j(await c4.get("/api/search", params={"q": IXQ}))
        n2 = X.sql("select count(*) from pilot_ixboot.ix")[0]
        check(n2 == n1 and any(i["label"].startswith(IXQ) for i in r.get("items", [])), f"ixboot: Terms results match after a rebuild from nothing ({n2} vs {n1})")
        await cc.close()
        await cd.close()
    finally:
        await A.close()


async def g_ixrestart(X):
    repos = os.path.join(SHOTS, "ix-ontologies")
    env = dict(X.env, ONTO_SCHEMA="pilot_ixfw", ONTO_CONFIG=os.path.join(ROOT, "examples/two-teams/firmware.yaml"), DGS_ONTOLOGY_REPOS=repos,
               DGS_ONTOLOGY_CACHE=os.path.join(SHOTS, "ix-ontology-cache"), DGS_CATALOG_URL=f"http://127.0.0.1:{free_port(X.port + 50)}", DGS_CATALOG_TOKEN="pilot-catalog")
    if not os.path.isdir(os.path.join(repos, "firmware")):
        r = await asyncio.to_thread(subprocess.run, cli_cmd("example-repos", "--out", repos), cwd=ROOT, env=env, capture_output=True, text=True)
        check(r.returncode == 0, f"ixrestart: example-repos {r.stderr[-300:]}")
    await ensure_seed(env, X.db, "pilot_ixfw")
    for name in ("e", "f"):
        base, up = await X.serve(name, False, "pilot_ixfw", env)
        a = Api(base)
        st = await ix_wait(a.as_("dev-fw-lead"), "starting")
        await a.close()
        X.stop(name)
        if name == "f":
            check(st.get("state") == "ready" and "ix rebuild" not in X.log("f") and "insert into ix" not in X.log("f"),
                  f"ixrestart: restart of an ontology-pinned server with unchanged data does no index work ({up:.2f}s to listen) {st} {[l for l in X.log('f').splitlines() if 'ix' in l][:3]}")


async def run_ix(db, port):
    X = IxSrv(db, port)
    try:
        t = time.monotonic()
        await ensure_seed(X.env, db, "pilot_ixboot")
        await g_ixboot(X)
        await g_ixrestart(X)
        print(f"group ixboot {time.monotonic() - t:.1f}s", flush=True)
    finally:
        X.close()


def hard_stop(secs):
    import threading

    def fire():
        print(f"FAIL over budget: hard stop after {secs:.0f}s", flush=True)
        kids = subprocess.run(["pgrep", "-P", str(os.getpid())], capture_output=True, text=True).stdout.split()
        for k in kids:
            try:
                os.kill(int(k), 9)
            except OSError:
                pass
        os._exit(1)
    t = threading.Timer(secs, fire)
    t.daemon = True
    t.start()


async def main():
    ap = argparse.ArgumentParser(prog="pilot", description="End-to-end pilot: API, approval rules, web UI (desktop and narrow) and MCP.")
    ap.add_argument("--groups", default=",".join(["embed", "tls", "vecmem"] + GROUPS + BULK_GROUPS + VEC_GROUPS + QUERY_GROUPS + QPERF_GROUPS + SRV_GROUPS + AUTH_GROUPS + GV_GROUPS + GVS_GROUPS + TEAM_GROUPS + EMPTY_GROUPS + IX_GROUPS), help="comma-separated groups: " + ", ".join(["embed", "tls", "vecmem"] + GROUPS + BULK_GROUPS + VEC_GROUPS + QUERY_GROUPS + QPERF_GROUPS + SRV_GROUPS + AUTH_GROUPS + GV_GROUPS + GVS_GROUPS + TEAM_GROUPS + EMPTY_GROUPS + IX_GROUPS) + "; cutscale (opt-in) builds a scratch onto_cutscale DB of AMD-size dated ticket graphs, times Terms, term page, Facts and MCP with and without cuts, then drops it (PILOT_CS_KEEP=1 keeps it)")
    ap.add_argument("--budget", type=float, default=60.0, help="fail when the run takes longer than this many seconds")
    ap.add_argument("--port", type=int, default=7381, help="first port to try for the pilot server")
    ap.add_argument("--db", default=os.environ.get("ONTO_PG_URL", "postgresql://onto@127.0.0.1:5498/onto"))
    ap.add_argument("--san", action="store_true", help="run the ASan+UBSan build of quadra; any sanitizer report fails the run")
    a = ap.parse_args()
    MODE["san"] = a.san
    sys.stdout.reconfigure(line_buffering=True)
    hard_stop(a.budget + 60 + 240 + (150 if a.san else 0) + 20)
    os.environ["QUADRA_AUTH"] = "users"
    groups = [g for g in a.groups.split(",") if g]
    embed_task = None
    if "embed" in groups:
        async def run_embed():
            t = time.monotonic()
            try:
                await g_embed()
            except Exception as e:
                check(False, f"group embed raised {type(e).__name__}: {str(e)[:300]}")
            print(f"group embed {time.monotonic() - t:.1f}s", flush=True)
        groups.remove("embed")
        if not groups:
            t = time.monotonic()
            await run_embed()
            dt = time.monotonic() - t
            print(f"{PASSES[0]} passed, {len(FAILS)} failed, {dt:.1f}s (budget {a.budget:.0f}s)")
            return 1 if FAILS or dt > a.budget else 0
        embed_task = asyncio.create_task(run_embed())
    t0 = time.monotonic()
    os.makedirs(SHOTS, exist_ok=True)
    subprocess.run(["make", "-s"], cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
    if "cutscale" in groups:
        t = time.monotonic()
        try:
            await g_cutscale(a.db)
        except Exception as e:
            import traceback
            check(False, f"group cutscale raised {type(e).__name__}: {str(e)[:300]} at {[f.lineno for f in traceback.extract_tb(e.__traceback__) if f.filename.endswith('pilot.py')][-1:]}")
        print(f"group cutscale {time.monotonic() - t:.1f}s", flush=True)
        groups.remove("cutscale")
        if not groups:
            dt_ = time.monotonic() - t0
            print(f"{PASSES[0]} passed, {len(FAILS)} failed, {dt_:.1f}s (budget {a.budget:.0f}s)")
            return 1 if FAILS or dt_ > a.budget else 0
    os.environ.setdefault("PGGSSENCMODE", "disable")
    os.environ.setdefault("ONTO_ENGINES", "2")
    os.environ.setdefault("QUADRA_EMBED_MODEL", os.path.join(ROOT, "build", "models", "nomic-embed-text.gguf"))
    if MODE["san"]:
        subprocess.run(["make", "-s", "SAN=1", "quadra"], cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
        sdir = os.path.join(SHOTS, "san")
        shutil.rmtree(sdir, ignore_errors=True)
        os.makedirs(sdir)
        os.environ["ASAN_OPTIONS"] = f"halt_on_error=1:abort_on_error=0:detect_leaks=0:quarantine_size_mb=1:thread_local_quarantine_size_kb=64:log_path={sdir}/asan"
        os.environ["UBSAN_OPTIONS"] = f"halt_on_error=1:print_stacktrace=1:log_path={sdir}/ubsan"
    vecmem_task = None
    if "vecmem" in groups:
        groups.remove("vecmem")

        async def run_vecmem():
            t = time.monotonic()
            try:
                await g_vecmem(a.db)
            except Exception as e:
                check(False, f"group vecmem raised {type(e).__name__}: {str(e)[:300]}")
            print(f"group vecmem {time.monotonic() - t:.1f}s", flush=True)
        if not groups:
            await run_vecmem()
            dt = time.monotonic() - t0
            print(f"{PASSES[0]} passed, {len(FAILS)} failed, {dt:.1f}s (budget {a.budget:.0f}s)")
            return 1 if FAILS or dt > a.budget else 0
        vecmem_task = asyncio.create_task(run_vecmem())
    tls_task = None
    if "tls" in groups:
        groups.remove("tls")

        async def run_tls():
            t = time.monotonic()
            try:
                await g_tls()
            except Exception as e:
                check(False, f"group tls raised {type(e).__name__}: {str(e)[:300]}")
            print(f"group tls {time.monotonic() - t:.1f}s", flush=True)
        if not groups:
            await run_tls()
            dt = time.monotonic() - t0
            print(f"{PASSES[0]} passed, {len(FAILS)} failed, {dt:.1f}s (budget {a.budget:.0f}s)")
            return 1 if FAILS or dt > a.budget else 0
        tls_task = asyncio.create_task(run_tls())
    env = dict(os.environ, ONTO_PG_URL=a.db, ONTO_SCHEMA="pilot", ONTO_CONFIG=os.path.join(ROOT, FIXTURE_CONFIG))
    if subprocess.run(["pg_isready", "-d", a.db], capture_output=True).returncode != 0:
        subprocess.run(cli_cmd("db", "start", "--pg-port", str(urlparse(a.db).port or 5498)), cwd=ROOT, env=env, check=True)
    tgroups = [g for g in groups if g in TEAM_GROUPS]
    seeded = await ensure_seed(env, a.db) if any(g not in EMPTY_GROUPS + IX_GROUPS for g in groups) else False
    async def run_main():
        port = a.port
        while not port_free(port):
            port += 1
        base = f"http://127.0.0.1:{port}"
        srv = subprocess.Popen(cli_cmd("--schema", "pilot", "serve", "--port", str(port)), cwd=ROOT, env=env,
                               stdout=open(os.path.join(SHOTS, "server.log"), "w"), stderr=subprocess.STDOUT)
        A = Api(base)
        try:
            async with httpx.AsyncClient() as c:
                for _ in range(400):
                    try:
                        if (await c.get(base + "/api/login/fixtures")).status_code == 200:
                            break
                    except httpx.HTTPError:
                        pass
                    await asyncio.sleep(0.025)
            tb = A.as_("dev-admin")
            await tb.post("/api/admin/clock", json={"set": T0})
            mk = await tb.post("/api/admin/reset", json={"mark": "seed"})
            if mk.status_code == 404:
                await tb.post("/api/admin/mark", json={"name": "seed"})
            t_setup = time.monotonic() - t0
            print(f"setup {t_setup:.1f}s{' (seeded)' if seeded else ''}, server {base}", flush=True)
            for g in ("api", "rules", "reindex", "notfound"):
                if g in groups:
                    t = time.monotonic()
                    await (g_api(A, base) if g == "api" else g_rules(A, base) if g == "rules" else g_notfound(A, base) if g == "notfound" else g_reindex(A, a.db))
                    print(f"group {g} {time.monotonic() - t:.1f}s", flush=True)
                    await tb.post("/api/admin/reset", json={"mark": "seed"})
                    await tb.post("/api/admin/clock", json={"set": T0})
            if "codelinks" in groups:
                t = time.monotonic()
                await g_codelinks(base)
                print(f"group codelinks {time.monotonic() - t:.1f}s", flush=True)
            if "approve" in groups:
                t = time.monotonic()
                await g_approve(A, base)
                print(f"group approve {time.monotonic() - t:.1f}s", flush=True)
                await tb.post("/api/admin/reset", json={"mark": "seed"})
                await tb.post("/api/admin/clock", json={"set": T0})
            par = [g for g in groups if g in ("ui", "nav", "narrow", "mcp", "busy", "detail", "offline", "fmt", "qback", "sclear", "inst", "selects", "termload", "rowclick", "vdiff", "terms")]
            if "terms" in par:
                ld = await tb.post("/api/load?graph=hw/power", content=TERMS_NONE.encode(), headers={"Content-Type": "application/n-triples"})
                check(ld.status_code < 300, f"terms: load unprefixed terms {ld.status_code} {ld.text[:200]}")
            if par:
                from playwright.async_api import async_playwright
                t = time.monotonic()
                async with async_playwright() as p:
                    browser = await p.chromium.launch(headless=True)
                    jobs = []
                    if "ui" in par:
                        jobs.append(g_ui(browser, base, A))
                    if "nav" in par:
                        jobs.append(g_nav(browser, base, A))
                    if "narrow" in par:
                        jobs.append(g_narrow(browser, base, A))
                    if "mcp" in par:
                        jobs.append(g_mcp(base))
                    if "busy" in par:
                        jobs.append(g_busy(browser, base, A, a.db))
                    if "detail" in par:
                        jobs.append(g_detail(browser, base, A))
                    if "offline" in par:
                        jobs.append(g_offline(browser, base))
                    if "fmt" in par:
                        jobs.append(g_fmt(browser, base, A))
                    if "qback" in par:
                        jobs.append(g_qback(browser, base))
                    if "sclear" in par:
                        jobs.append(g_sclear(browser, base))
                    if "inst" in par:
                        jobs.append(g_inst(browser, base))
                    if "selects" in par:
                        jobs.append(g_selects(browser, base))
                    if "termload" in par:
                        jobs.append(g_termload(browser, base, A))
                    if "rowclick" in par:
                        jobs.append(g_rowclick(browser, base))
                    if "vdiff" in par:
                        jobs.append(g_vdiff(browser, base, A, a.db))
                    if "terms" in par:
                        jobs.append(g_terms(browser, base, A, a.db))
                    res = await asyncio.gather(*jobs, return_exceptions=True)
                    for g, r in zip(par, res):
                        if isinstance(r, Exception):
                            check(False, f"group {g} raised {type(r).__name__}: {str(r)[:300]} {[repr(x)[:300] for x in getattr(r, 'exceptions', [])]} at line {r.__traceback__ and __import__('traceback').extract_tb(r.__traceback__)[-1].lineno if False else [f.lineno for f in __import__('traceback').extract_tb(r.__traceback__) if f.filename.endswith('pilot.py')][-1:]}")
                    await browser.close()
                print(f"groups {','.join(par)} {time.monotonic() - t:.1f}s", flush=True)
                await tb.post("/api/admin/reset", json={"mark": "seed"})
        finally:
            await A.close()
            srv.terminate()
            try:
                srv.wait(5)
            except subprocess.TimeoutExpired:
                srv.kill()
    async def guard(name, coro):
        try:
            return await coro
        except Exception as e:
            check(False, f"{name} raised {type(e).__name__}: {str(e)[:400]}")
    runners = []
    if any(g in GROUPS for g in groups):
        runners.append(guard("main", run_main()))
    bgroups = [g for g in groups if g in BULK_GROUPS]
    if bgroups:
        runners.append(guard("bulk", run_bulk(bgroups, a.db, a.port + 200)))
    vgroups = [g for g in groups if g in VEC_GROUPS]
    if vgroups:
        runners.append(guard("vec", run_vec(vgroups, a.db, a.port + 300)))
    qgroups = [g for g in groups if g in QUERY_GROUPS]
    if qgroups:
        runners.append(guard("query", run_query(qgroups, a.db, a.port + 400)))
    if "qperf" in groups:
        runners.append(guard("qperf", run_qperf(["qperf"], a.db, a.port + 1100)))
    agroups = [g for g in groups if g in AUTH_GROUPS]
    if agroups:
        runners.append(guard("auth", run_auth(agroups, a.db, a.port + 700)))
    ggroups = [g for g in groups if g in GV_GROUPS]
    if ggroups:
        runners.append(guard("gview", run_gview(ggroups, a.db, a.port + 800)))
    vsgroups = [g for g in groups if g in GVS_GROUPS]
    if vsgroups:
        runners.append(guard("gvscale", run_gvscale(vsgroups, a.db, a.port + 900)))
    sgroups = [g for g in groups if g in SRV_GROUPS]
    if sgroups:
        runners.append(guard("srv", run_srv(sgroups, a.db, a.port + 500)))
    if "empty" in groups:
        runners.append(guard("empty", run_empty(groups, a.db, a.port + 600)))
    if "ixboot" in groups:
        runners.append(guard("ixboot", run_ix(a.db, a.port + 1000)))
    if tgroups:
        runners.append(guard("teams", run_teams(tgroups, a.db, a.port + 100)))
    res = await asyncio.gather(*runners)
    if tgroups:
        seeded = res[-1] or seeded
    if embed_task:
        await embed_task
    if tls_task:
        await tls_task
    if vecmem_task:
        await vecmem_task
    if MODE["san"]:
        sdir = os.path.join(SHOTS, "san")
        reports = sorted(os.listdir(sdir)) if os.path.isdir(sdir) else []
        check(not reports, f"san: no sanitizer reports ({', '.join(reports)[:300]})")
        for n in reports[:3]:
            print(open(os.path.join(sdir, n)).read()[-2000:])
    dt = time.monotonic() - t0
    budget = a.budget + (60 if seeded else 0) + (240 if MODE.get("ts_seeded") else 0) + (150 if MODE["san"] else 0) + (20 if embed_task else 0)
    print(f"{PASSES[0]} passed, {len(FAILS)} failed, {dt:.1f}s (budget {budget:.0f}s)")
    if dt > budget:
        print("FAIL over budget")
        return 1
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
