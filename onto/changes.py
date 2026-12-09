import asyncio
import hashlib
import json
import os
import re

import httpx

from . import shacl
from . import terms
from .engine import EngineError
from .store import action_label
from . import rules as rules_mod

BREAKING_PREDS = {terms.RDF_TYPE, terms.RDFS + "domain", terms.RDFS + "range", terms.RDFS + "subClassOf", terms.RDFS + "subPropertyOf"}
GENERIC = {
    "sparqlUpdate": {"params": {"update": "text"}, "class": None},
    "setValue": {"params": {"term": "iri", "property": "iri", "value": "literal"}, "class": "additive"},
    "addValue": {"params": {"term": "iri", "property": "iri", "value": "literal"}, "class": "additive"},
    "removeValue": {"params": {"term": "iri", "property": "iri", "value": "literal"}, "class": "breaking"},
    "createTerm": {"params": {"iri": "iri", "type": "iri", "label": "string", "definition": "string"}, "class": "additive"},
    "deprecate": {"params": {"term": "iri", "replacedBy": "iri", "consider": "iri", "reason": "string"}, "class": "breaking"},
    "setStatus": {"params": {"term": "iri", "status": "string"}, "class": "additive"},
    "attachSource": {"params": {"term": "iri", "source": "iri"}, "class": "additive"},
    "map": {"params": {"term": "iri", "external": "iri", "relation": "string"}, "class": "additive"},
    "promote": {"params": {"term": "iri", "target": "iri"}, "class": "breaking"},
    "importRdf": {"params": {"artifact": "string", "graph": "string", "filename": "string"}, "class": "additive"},
    "revert": {"params": {"changeset": "integer"}, "class": "breaking"},
    "edits": {"params": {"edits": "edits"}, "class": None},
}


def ref(i):
    return f"CS-{i}"


class Rejected(Exception):
    def __init__(self, msg, status=400, extra=None):
        super().__init__(msg)
        self.status = status
        self.extra = extra or {}


class Changes:
    def __init__(self, app):
        self.a = app
        self.cfg = app.cfg
        self.store = app.store
        self.engine = app.engine
        self.lock = asyncio.Lock()
        self.adir = os.path.abspath(os.path.expanduser(self.cfg.artifacts.get("path", "var/artifacts")))
        os.makedirs(self.adir, exist_ok=True)

    def now(self):
        return self.a.clock.now()

    def graph_map(self):
        pairs = []
        for n in self.cfg.ns_sorted:
            g = self.cfg.graph_iri_for(n["iri"])
            if g:
                pairs.append(f"{n['iri']}={g}")
        return " ".join(pairs)

    def put_artifact(self, data):
        h = hashlib.sha256(data).hexdigest()
        p = os.path.join(self.adir, h)
        if not os.path.exists(p):
            with open(p, "wb") as f:
                f.write(data)
        return h

    def artifact_path(self, h):
        if not re.fullmatch(r"[0-9a-f]{64}", h or ""):
            raise Rejected("bad artifact hash")
        p = os.path.join(self.adir, h)
        if not os.path.exists(p):
            raise Rejected("artifact not found", 404)
        return p

    def route_import(self, path, default_graph=None, derived="exclude"):
        stage = "urn:onto:staging:" + hashlib.sha1(path.encode()).hexdigest()[:12]
        parts = [f"LOAD <{terms.furl(path)}> INTO GRAPH <{stage}>"]
        dg = self.derived_rules()
        dcond = " || ".join(d["cond"] for d in dg) or "false"
        if derived == "only":
            for d in dg:
                parts.append(f"INSERT {{ GRAPH <{d['graph']}> {{ ?s ?p ?o }} }} WHERE {{ GRAPH <{stage}> {{ ?s ?p ?o }} FILTER({d['cond']}) }}")
        else:
            seen = []
            targets = {}
            for n in self.cfg.ns_sorted:
                g = self.cfg.graph_iri_for(n["iri"])
                if not g:
                    continue
                if any(gr.get("derived") for gr in [self.cfg.graphs[self.cfg.graph_key_for(n["iri"])]]):
                    seen.append(n["iri"])
                    continue
                longer = [x for x in seen]
                cond = f'STRSTARTS(STR(?s), "{n["iri"]}")' + "".join(f' && !STRSTARTS(STR(?s), "{x}")' for x in longer)
                targets.setdefault(g, []).append(f"({cond})")
                seen.append(n["iri"])
            for g, conds in targets.items():
                parts.append(f"INSERT {{ GRAPH <{g}> {{ ?s ?p ?o }} }} WHERE {{ GRAPH <{stage}> {{ ?s ?p ?o }} FILTER(({' || '.join(conds)}) && !({dcond})) }}")
            if default_graph:
                known = " || ".join(f'STRSTARTS(STR(?s), "{n["iri"]}")' for n in self.cfg.ns_sorted) or "false"
                parts.append(f"INSERT {{ GRAPH <{default_graph}> {{ ?s ?p ?o }} }} WHERE {{ GRAPH <{stage}> {{ ?s ?p ?o }} FILTER(!({known}) && !({dcond})) }}")
        parts.append(f"DROP SILENT GRAPH <{stage}>")
        return " ;\n".join(parts)

    def derived_rules(self):
        out = []
        for k, d in (self.cfg.raw.get("derived_graphs") or {}).items():
            g = self.cfg.graphs.get(k)
            if not g or not d:
                continue
            g["derived"] = True
            conds = []
            for ns in d.get("subject_namespaces", []):
                conds.append(f'STRSTARTS(STR(?s), "{ns}")')
            preds = d.get("predicates", [])
            ons = d.get("object_namespaces", [])
            if preds:
                pc = "?p IN (" + ", ".join(f"<{p}>" for p in preds) + ")"
                if ons:
                    pc += " && (" + " || ".join(f'STRSTARTS(STR(?o), "{o}")' for o in ons) + ")"
                conds.append(f"({pc})")
            out.append({"graph": g["iri"], "key": k, "cond": "(" + " || ".join(conds or ["false"]) + ")"})
        return out

    async def ensure_graph(self, key, person=None):
        if key in self.cfg.graphs:
            return self.cfg.graphs[key]
        if not self.cfg.dynamic_key(key):
            raise Rejected(f"unknown graph {key}")
        g = self.cfg.add_graph(key)
        await self.store.x("insert into data_graph (key, kind, created_by, at) values (%s, %s, %s, %s) on conflict do nothing",
                           (key, key.split("/", 1)[0], (person or {}).get("id", "data-graph-server"), self.now()))
        return g

    async def graph_param(self, v, person):
        if not v:
            return None
        v = v[1:-1] if v.startswith("<") else v
        if v in self.cfg.graphs:
            return self.cfg.graphs[v]["iri"]
        if v in self.cfg.graph_by_iri:
            return v
        k = self.cfg.dynamic_key_for_iri(v) or (v if self.cfg.dynamic_key(v) else None)
        if not k:
            raise Rejected(f"unknown graph {v}")
        return (await self.ensure_graph(k, person))["iri"]

    def route_triple(self, s, p, o):
        si = s[1:-1] if s.startswith("<") else ""
        oi = o[1:-1] if o.startswith("<") else ""
        pi = p[1:-1]
        for k, d in (self.cfg.raw.get("derived_graphs") or {}).items():
            if k not in self.cfg.graphs or not d:
                continue
            if si and any(si.startswith(ns) for ns in d.get("subject_namespaces", [])):
                return self.cfg.graphs[k]["iri"]
            ons = d.get("object_namespaces", [])
            if pi in d.get("predicates", []) and (not ons or (oi and any(oi.startswith(x) for x in ons))):
                return self.cfg.graphs[k]["iri"]
        for n in self.cfg.ns_sorted:
            if not si.startswith(n["iri"]):
                continue
            k = self.cfg.graph_key_for(n["iri"])
            if k and self.cfg.is_multi(k):
                raise Rejected(f"{s} lives in {self.cfg.kind_label(k)} graphs; name the graph, e.g. {k}/<name>", 400)
            if k and not self.cfg.graphs[k].get("derived"):
                return self.cfg.graphs[k]["iri"]
        raise Rejected(f"no graph for {s}; its namespace is not configured", 400)

    async def fill_graphs(self, ed):
        out, dels = [], []
        for e in ed:
            e = list(e)
            if len(e) != 5 or e[0] not in ("+", "-"):
                raise Rejected("each edit is [op, graph, s, p, o] with op + or -")
            if e[1]:
                e[1] = terms.nt_iri(await self.graph_param(e[1], None))
                out.append(e)
            elif e[0] == "+":
                out.append(["+", terms.nt_iri(self.route_triple(e[2], e[3], e[4])), e[2], e[3], e[4]])
            else:
                if any(t.startswith("_:") for t in e[2:]):
                    raise Rejected("deletes with blank nodes need a graph")
                dels.append(e)
        if dels:
            rows = " ".join(f"({i} {e[2]} {e[3]} {e[4]})" for i, e in enumerate(dels))
            found = await self.a.sparql_rows(f"SELECT DISTINCT ?i ?g WHERE {{ VALUES (?i ?s ?p ?o) {{ {rows} }} GRAPH ?g {{ ?s ?p ?o }} }}")
            for r in found:
                i = int(re.match(r'"?(\d+)', str(r["i"])).group(1))
                g = str(r["g"])
                e = dels[i]
                out.append(["-", g if g.startswith("<") else terms.nt_iri(g), e[2], e[3], e[4]])
        return out

    def spec(self, action):
        if action in self.cfg.actions:
            a = self.cfg.actions[action]
            return {"params": a.get("params", {}), "class": a.get("class", "additive"), "template": a.get("template", "")}
        if action in GENERIC:
            return GENERIC[action]
        raise Rejected(f"unknown action {action}")

    def term_graph(self, iri):
        k = self.cfg.graph_key_for(iri)
        if k and self.cfg.is_multi(k):
            raise Rejected(f"{iri} lives in {self.cfg.kind_label(k)} graphs; name the graph, e.g. {k}/<name>")
        g = self.cfg.graph_iri_for(iri)
        if not g:
            raise Rejected(f"no graph for {iri}; its namespace is not configured")
        return g

    async def build(self, action, params, person):
        spec = self.spec(action)
        P = {}
        for k, kind in spec["params"].items():
            v = params.get(k)
            if v in (None, "") and k not in ("replacedBy", "consider", "reason", "definition", "graph", "filename", "source"):
                if action not in ("deprecate",) or k == "term":
                    if kind != "edits" and action != "importRdf":
                        raise Rejected(f"missing parameter {k}")
            if v in (None, ""):
                continue
            if kind in ("iri", "literal", "integer", "boolean"):
                try:
                    P[k] = terms.coerce(v, kind)
                except ValueError as e:
                    raise Rejected(str(e))
            elif kind == "string":
                P[k] = terms.nt_lit(v)
            else:
                P[k] = v
        D = terms.nt_iri
        title = ""
        cls = spec["class"]
        if action in self.cfg.actions:
            first = next((P[k] for k, kind in spec["params"].items() if kind == "iri" and k in P), None)
            if first:
                P.setdefault("graph", D(self.term_graph(first[1:-1])))
            text = spec["template"]
            for k in sorted(P, key=len, reverse=True):
                text = text.replace("$" + k, P[k])
            if re.search(r"\$[A-Za-z_]", text):
                raise Rejected("template parameter not filled: " + re.search(r"\$[A-Za-z_]\w*", text).group(0))
            title = await self.title_for(action, params)
            return text, title, cls
        if action == "sparqlUpdate":
            return params.get("update", ""), params.get("title") or "SPARQL update", None
        if action == "edits":
            ed = await self.fill_graphs(params.get("edits") or [])
            ins = [e for e in ed if e[0] == "+"]
            dele = [e for e in ed if e[0] == "-"]
            text = data_update(dele, ins)
            return text, params.get("title") or "Edits", None
        if action == "importRdf":
            path = self.artifact_path(params.get("artifact"))
            dg = params.get("graph")
            dk = self.cfg.dynamic_key(dg) or self.cfg.dynamic_key_for_iri(dg or "")
            if dk:
                gi = await self.graph_param(dg, person)
                text = f"LOAD <{terms.furl(path)}> INTO GRAPH <{gi}>"
                return text, params.get("title") or ("Import " + (params.get("filename") or params["artifact"][:12]) + " into " + self.cfg.graph_by_iri[gi]["key"]), "additive"
            if dg and dg in self.cfg.graphs:
                dg = self.cfg.graphs[dg]["iri"]
            text = self.route_import(path, dg, params.get("derived", "exclude"))
            return text, params.get("title") or ("Import " + (params.get("filename") or params["artifact"][:12])), "additive"
        if action == "revert":
            c = await self.get_row(int(params["changeset"]))
            if not c or c["status"] != "applied":
                raise Rejected("only applied change sets can be reverted")
            ed = c["edits"]
            text = data_update([["-"] + e[1:] for e in ed if e[0] == "+"], [["+"] + e[1:] for e in ed if e[0] == "-"])
            return text, f"Revert {ref(c['id'])} · {c['title']}", "breaking"
        t = P.get("term") or P.get("iri")
        tg = D(await self.graph_param(params["graph"], person)) if params.get("graph") else (D(self.term_graph(t[1:-1])) if t else None)
        if action == "setValue":
            text = (f"DELETE {{ GRAPH {tg} {{ {t} {P['property']} ?old }} }} INSERT {{ GRAPH {tg} {{ {t} {P['property']} {P['value']} }} }} "
                    f"WHERE {{ OPTIONAL {{ GRAPH {tg} {{ {t} {P['property']} ?old }} }} }}")
        elif action == "addValue":
            text = f"INSERT DATA {{ GRAPH {tg} {{ {t} {P['property']} {P['value']} }} }}"
        elif action == "removeValue":
            text = f"DELETE {{ GRAPH ?g {{ {t} {P['property']} {P['value']} }} }} WHERE {{ GRAPH ?g {{ {t} {P['property']} {P['value']} }} }}"
        elif action == "createTerm":
            g = self.cfg.graph_by_iri.get(tg[1:-1]) or self.cfg.graph_info(self.cfg.graph_key_for(t[1:-1]))
            st = self.cfg.default_status(g)
            body = f"{t} a {P['type']} ; <{terms.RDFS}label> {P['label']} ; <{terms.STATUS}> {terms.nt_lit(st)}"
            if "definition" in P:
                body += f" ; <{terms.SKOS}definition> {P['definition']}"
            text = f"INSERT DATA {{ GRAPH {tg} {{ {body} }} }}"
        elif action == "deprecate":
            extra = ""
            if "replacedBy" in P:
                extra += f" ; <{terms.REPLACED_BY}> {P['replacedBy']}"
            if "consider" in P:
                extra += f" ; <{terms.CONSIDER}> {P['consider']}"
            if "reason" in P:
                extra += f" ; <{terms.SKOS}historyNote> {P['reason']}"
            text = (f"DELETE {{ GRAPH ?g {{ {t} <{terms.STATUS}> ?s }} }} WHERE {{ GRAPH ?g {{ {t} <{terms.STATUS}> ?s }} }} ;\n"
                    f"INSERT DATA {{ GRAPH {tg} {{ {t} <{terms.DEPRECATED}> true ; <{terms.STATUS}> \"deprecated\"{extra} }} }}")
        elif action == "setStatus":
            st = params["status"]
            if st not in self.cfg.statuses:
                raise Rejected(f"unknown status {st}")
            text = (f"DELETE {{ GRAPH ?g {{ {t} <{terms.STATUS}> ?s }} }} WHERE {{ GRAPH ?g {{ {t} <{terms.STATUS}> ?s }} }} ;\n"
                    f"INSERT DATA {{ GRAPH {tg} {{ {t} <{terms.STATUS}> {terms.nt_lit(st)} }} }}")
        elif action == "attachSource":
            text = f"INSERT DATA {{ GRAPH {tg} {{ {t} <{terms.DERIVED}> {P['source']} }} }}"
        elif action == "map":
            rel = {"exact": "exactMatch", "close": "closeMatch", "broad": "broadMatch", "narrow": "narrowMatch"}.get(params.get("relation", "exact"), "exactMatch")
            text = f"INSERT DATA {{ GRAPH {tg} {{ {t} <{terms.SKOS}{rel}> {P['external']} }} }}"
        elif action == "promote":
            n = P["target"]
            ng = D(self.term_graph(n[1:-1]))
            text = (f"INSERT {{ GRAPH {ng} {{ {n} ?p ?o }} }} WHERE {{ GRAPH ?g {{ {t} ?p ?o }} FILTER(?p NOT IN (<{terms.STATUS}>, <{terms.DEPRECATED}>, <{terms.REPLACED_BY}>)) }} ;\n"
                    f"DELETE {{ GRAPH ?g {{ {t} <{terms.STATUS}> ?s }} }} WHERE {{ GRAPH ?g {{ {t} <{terms.STATUS}> ?s }} }} ;\n"
                    f"INSERT DATA {{ GRAPH {ng} {{ {n} <{terms.STATUS}> \"provisional\" ; <{terms.DERIVED}> {t} }} "
                    f"GRAPH {tg} {{ {t} <{terms.DEPRECATED}> true ; <{terms.STATUS}> \"deprecated\" ; <{terms.REPLACED_BY}> {n} }} }}")
        else:
            raise Rejected(f"unknown action {action}")
        return text, await self.title_for(action, params), cls

    async def title_for(self, action, params):
        def nm(x):
            if not x:
                return ""
            x = x[1:-1] if x.startswith("<") else x
            return terms.local_name(x)
        lab = action_label(action, self.cfg.actions)
        t = params.get("term") or params.get("iri") or params.get("requirement")
        if action in ("setValue", "fw.setRequirementValue"):
            return f"{lab} {nm(t)}.{nm(params.get('property'))} → {terms.parse(terms.coerce(params.get('value'), 'literal')).get('value', params.get('value'))}"
        if action == "promote":
            return f"Promote {nm(t)} → {nm(params.get('target'))}"
        if action == "deprecate":
            r = params.get("replacedBy")
            return f"Deprecate {nm(t)}" + (f" → {nm(r)}" if r else "")
        if action == "createTerm":
            return f"Add term {params.get('label') or nm(t)}"
        if action in ("attachSource", "fw.attachSource"):
            return f"Add citation {nm(t)} · {nm(params.get('source'))}"
        return f"{lab} {nm(t)}".strip()

    async def stage(self, text, person, checks=(), mode="stage", expect=None, action=None, params=None, sqlcheck=None):
        allow = list(self.cfg.load_allowlist)
        allow.append(terms.furl(self.adir) + "/")
        try:
            return await self.engine.call("update", list((text,) + tuple(checks) + ((sqlcheck,) if sqlcheck else ())), schema=self.a.schema, mode=mode,
                                          expect=expect, sqlcheck="1" if sqlcheck else None,
                                          allow_load=" ".join(allow), graph_map=self.graph_map(), union_default="1", base=self.cfg.instance.get("base_iri", ""),
                                          action=action, params=json.dumps(params, separators=(",", ":")) if params else None)
        except EngineError as e:
            raise Rejected(e.body.get("error", "update failed"), 400, {k: v for k, v in e.body.items() if k in ("line", "col")})

    def analyse(self, res, text, spec_class):
        ed = [e for e in res["edits"]]
        graphs, subjects = set(), set()
        for op, g, s, p, o in ed:
            gi = self.cfg.graph_by_iri.get(g[1:-1]) if g else None
            graphs.add(gi["key"] if gi else (g[1:-1] if g else "default"))
            if s.startswith("<"):
                subjects.add(s[1:-1])
            if o.startswith("<"):
                subjects.add(o[1:-1])
        cls = spec_class
        if re.search(r"\b(CLEAR|DROP)\b", text or "", re.I) and res["retires"]:
            cls = "clear_or_drop"
        elif cls is None:
            cls = "additive"
            for op, g, s, p, o in ed:
                if op == "-" and p[1:-1] in BREAKING_PREDS:
                    cls = "breaking"
                if op == "+" and p[1:-1] == terms.DEPRECATED:
                    cls = "breaking"
        return sorted(graphs), sorted(subjects), cls

    async def shape_rows(self):
        return self.a.ontologies.active.shape_rows() if self.a.ontologies.active else await self.a.sparql_rows("""
            PREFIX sh: <http://www.w3.org/ns/shacl#>
            PREFIX rdfs: <http://www.w3.org/2000/01/rdf-schema#>
            SELECT ?shape ?tc ?path ?min ?max ?dt ?cls ?pat ?ps ?slabel ?msg WHERE {
              GRAPH ?g { ?shape sh:targetClass ?tc ; sh:property ?ps . ?ps sh:path ?path .
                OPTIONAL { ?ps sh:minCount ?min } OPTIONAL { ?ps sh:maxCount ?max } OPTIONAL { ?ps sh:datatype ?dt }
                OPTIONAL { ?ps sh:class ?cls } OPTIONAL { ?ps sh:pattern ?pat }
                OPTIONAL { ?shape rdfs:label ?slabel } OPTIONAL { ?ps sh:message ?msg } } }""")

    def shape_violations(self, names, out, edits):
        if "error" in out:
            return [{"shape": None, "kind": "shacl", "error": out["error"]}]
        return [self.violation(names[int(row[0])][0], names[int(row[0])][1], names[int(row[0])][2], row[1:], edits) for row in out["rows"]]

    def shape_queries(self, rows, subjects, limit=None):
        vv = "VALUES ?this {{ {} }} ".format(" ".join(f"<{s}>" for s in subjects if terms.is_iri(s))) if subjects is not None else ""
        lim = f" LIMIT {limit}" if limit else ""
        qs, names = [], []
        for r in rows:
            tc, path = r["tc"], r["path"]
            head = f"SELECT DISTINCT ?this ?v WHERE {{ {vv}GRAPH ?g0 {{ ?this a {tc} }} "
            if r.get("min"):
                n = int(terms.parse(r["min"])["value"])
                qs.append(f"SELECT ?this WHERE {{ {{ SELECT ?this (COUNT(DISTINCT ?v) AS ?c) WHERE {{ {vv}GRAPH ?g0 {{ ?this a {tc} }} "
                          f"OPTIONAL {{ GRAPH ?g {{ ?this {path} ?v }} }} }} GROUP BY ?this }} FILTER(?c < {n}) }}{lim}".replace("SELECT ?this WHERE", "SELECT ?this ?c WHERE", 1))
                names.append((r, "minCount", n))
            if r.get("max"):
                n = int(terms.parse(r["max"])["value"])
                qs.append(f"SELECT ?this WHERE {{ {{ SELECT ?this (COUNT(DISTINCT ?v) AS ?c) WHERE {{ {vv}GRAPH ?g0 {{ ?this a {tc} }} "
                          f"GRAPH ?g {{ ?this {path} ?v }} }} GROUP BY ?this }} FILTER(?c > {n}) }}{lim}".replace("SELECT ?this WHERE", "SELECT ?this ?c WHERE", 1))
                names.append((r, "maxCount", n))
            if r.get("dt"):
                qs.append(head + f"GRAPH ?g {{ ?this {path} ?v }} FILTER(!isLITERAL(?v) || DATATYPE(?v) != {r['dt']}) }}{lim}")
                names.append((r, "datatype", r["dt"]))
            if r.get("cls"):
                qs.append(head + f"GRAPH ?g {{ ?this {path} ?v }} FILTER NOT EXISTS {{ GRAPH ?g2 {{ ?v a {r['cls']} }} }} }}{lim}")
                names.append((r, "class", r["cls"]))
            if r.get("pat"):
                pat = terms.parse(r["pat"])["value"].replace("\\", "\\\\").replace('"', '\\"')
                qs.append(head + f"GRAPH ?g {{ ?this {path} ?v }} FILTER(!REGEX(STR(?v), \"{pat}\")) }}{lim}")
                names.append((r, "pattern", pat))
        return list(zip(qs, names))

    def violation(self, r, kind, val, row, edits):
        P = self.cfg.prefixes
        sh = lambda t: P.short(t) if t else None
        lit = lambda t: terms.parse(t)["value"] if t else None
        focus, path = row[0], r["path"]
        extra = row[1] if len(row) > 1 else None
        constraint = f'sh:{kind} "{val}"' if kind == "pattern" else f"sh:{kind} {sh(val) if kind in ('datatype', 'class') else val}"
        if r.get("msg"):
            msg = lit(r["msg"])
        elif kind in ("minCount", "maxCount"):
            c = int(lit(extra)) if extra else 0
            msg = f"{c} value{'s' if c != 1 else ''} for {sh(path)}, {'minimum' if kind == 'minCount' else 'maximum'} {val}"
        elif kind == "datatype":
            t = terms.parse(extra) if extra else {}
            msg = f"Value {extra} is {'not a literal' if t.get('type') != 'literal' else 'of datatype ' + sh('<' + (t.get('datatype') or terms.XSD + 'string') + '>')}, expected {sh(val)}"
        elif kind == "class":
            msg = f"Value {sh(extra)} is not a {sh(val)}"
        else:
            msg = f"Value {extra} does not match pattern \"{val}\""
        lines = [i for i, e in enumerate(edits) if e[0] == "+" and e[2] == focus and e[3] == path and (extra is None or kind in ("minCount", "maxCount") or e[4] == extra)]
        if not lines:
            lines = [i for i, e in enumerate(edits) if e[2] == focus and e[3] == "<" + terms.RDF + "type>" and e[4] == r["tc"]]
        if not lines:
            lines = [i for i, e in enumerate(edits) if e[2] == focus][:1]
        return {"focus": sh(focus), "focus_iri": focus[1:-1] if focus.startswith("<") else focus, "shape": sh(r["shape"]),
                "shape_label": lit(r.get("slabel")) or sh(r["shape"]), "property_shape": sh(r.get("ps")), "path": sh(path),
                "path_iri": path[1:-1], "kind": kind, "constraint": constraint, "message": msg, "value": extra if kind not in ("minCount", "maxCount") else None,
                "lines": lines[:20]}

    async def evaluate(self, text, person, spec_class, base=None):
        res = await self.stage(text, person)
        graphs, subjects, cls = self.analyse(res, text, spec_class)
        checks = []
        focus = [s for s in subjects if self.cfg.graph_key_for(s)]
        violations, n = [], 0
        rows = await self.shape_rows() if focus else []
        sql, names = shacl.sql_checks(rows, shacl.focus_iris(focus)) if rows else (None, [])
        if sql:
            n = len(names)
            res2 = await self.stage(text, person, sqlcheck=sql)
            violations = self.shape_violations(names, res2["checks"][-1], res["edits"])
        fis = list({v["focus_iri"] for v in violations if v.get("focus_iri")})
        if fis:
            known = {r["iri"] for r in await self.store.q("select iri from ix where iri = any(%s)", (fis,))}
            for f in fis:
                if f not in known and await self.store.tid(f) is not None:
                    known.add(f)
            for v in violations:
                if v.get("focus_iri"):
                    v["focus_new"] = v["focus_iri"] not in known
        failed = len({(v.get("shape"), v.get("kind"), v.get("path")) for v in violations})
        checks.append({"name": "SHACL", "state": "failure" if violations else "success",
                       "summary": f"SHACL {n - failed}/{n}" if n else "SHACL 0/0", "details": violations[:50],
                       "label": f"{len(violations)} shape violation" + ("s" if len(violations) != 1 else "") if violations else f"SHACL {n}/{n}"})
        rules = await self.rules(res, person)
        checks.append({"name": "Rules", "state": "failure" if rules else "success",
                       "summary": "Rules pass" if not rules else f"{len(rules)} rule failure" + ("s" if len(rules) > 1 else ""), "details": rules[:50]})
        onto = self.a.ontologies.active
        if onto:
            ov = onto.check_edits(res["edits"], (self.cfg.ontology or {}).get("allow") or ())
            checks.append({"name": "Ontology", "state": "failure" if ov else "success",
                           "summary": "Terms defined in the pinned ontology" if not ov else f"{len(ov)} term" + ("s" if len(ov) > 1 else "") + " outside the pinned ontology",
                           "details": ov[:50]})
        if self.a.catalog.on:
            lv = await self.a.catalog.check_links(res["edits"], onto)
            checks.append({"name": "Links", "state": "failure" if lv else "success",
                           "summary": "Links resolve in the catalog" if not lv else f"{len(lv)} link" + ("s" if len(lv) > 1 else "") + " not found", "details": lv[:50]})
        return res, graphs, subjects, cls, checks

    def refuse(self, checks, action):
        hard = [c for c in checks if c["name"] in ("Ontology", "Links") and c["state"] == "failure"]
        og = [d for c in checks if c["name"] == "Rules" for d in c["details"] if d.get("rule") == "ontology-graph"]
        if og:
            hard.append({"name": "Rules", "state": "failure", "summary": "Ontology graphs are read-only", "details": og})
        if action == "importRdf" and self.a.ontologies.active:
            hard += [c for c in checks if c["name"] == "SHACL" and c["state"] == "failure"]
        if hard:
            raise Rejected("; ".join(c["summary"] for c in hard) + ": " + "; ".join(d.get("message", "") for c in hard for d in c["details"][:5]),
                           400, {"checks": hard})

    async def rules(self, res, person):
        out = []
        board = self.cfg.board in person.get("groups", []) or person.get("_system")
        new_subj = {}
        for op, g, s, p, o in res["edits"]:
            if not g:
                out.append({"rule": "named-graph", "message": f"{self.cfg.prefixes.short(s)} is written to the default graph"})
                continue
            gi = self.cfg.graph_by_iri.get(g[1:-1])
            if not gi and self.cfg.dynamic_key_for_iri(g[1:-1]):
                gi = await self.ensure_graph(self.cfg.dynamic_key_for_iri(g[1:-1]), person)
            if not gi:
                out.append({"rule": "known-graph", "message": f"graph {g} is not configured"})
                continue
            if gi.get("ontology"):
                out.append({"rule": "ontology-graph", "message": f"{gi['key']} holds the pinned ontology and is read-only"})
                continue
            if gi["read_only"] and not board:
                out.append({"rule": "read-only", "message": f"{gi['key']} is read-only"})
            if s.startswith("<") and not gi.get("derived"):
                sk = self.cfg.graph_key_for(s[1:-1])
                if sk and sk != gi["key"] and not (self.cfg.is_multi(sk) and gi.get("module") == sk):
                    out.append({"rule": "namespace", "message": f"{self.cfg.prefixes.short(s)} belongs in {sk}, not {gi['key']}"})
            if op == "+" and s.startswith("<") and not gi.get("derived"):
                new_subj.setdefault(s[1:-1], set()).add(p[1:-1])
        if new_subj:
            ix = await self.store.q("select iri from ix where iri = any(%s)", (list(new_subj),))
            known = {r["iri"] for r in ix}
            for s, ps in new_subj.items():
                if s not in known and not (ps & set(self.cfg.label_preds)) and terms.RDF_TYPE in ps:
                    out.append({"rule": "label", "message": f"new term {self.cfg.prefixes.short('<' + s + '>')} has no label"})
        objs = [o[1:-1] for op, g, s, p, o in res["edits"] if op == "+" and o.startswith("<") and p[1:-1] != terms.REPLACED_BY]
        if objs:
            dep = await self.store.q("select iri from ix where status = 'deprecated' and iri = any(%s)", (objs,))
            for r in dep:
                out.append({"rule": "deprecated-reference", "message": f"references deprecated {self.cfg.prefixes.short('<' + r['iri'] + '>')}"})
        seen, uniq = set(), []
        for r in out:
            k = (r["rule"], r["message"])
            if k not in seen:
                seen.add(k)
                uniq.append(r)
        return uniq

    async def rule_rows(self):
        return await self.store.q("select * from approval_rule where active order by id")

    async def requirements(self, graphs, cls, author, edits, origin=None):
        req, auto, ext, gating, used = rules_mod.decide(self.cfg, await self.rule_rows(), graphs, cls, author, edits)
        ext = sorted(set(ext) | set(rules_mod.origin_checks(self.cfg, graphs, origin)))
        return req, auto, ext, gating, used

    async def get_row(self, i):
        return await self.store.q1("select * from cs where id = %s", (i,))

    async def propose(self, action, params, person, title=None, note="", origin=None, workspace=None, meta=None):
        if not self.cfg.can(person, "propose"):
            raise Rejected("this role cannot propose changes", 403)
        if action == "sparqlUpdate" and self.cfg.kind_of(person) == "agent" and not self.cfg.mcp_for(person).get("sparql_update"):
            raise Rejected("SPARQL Update is not enabled for this agent role", 403)
        if action == "setRule":
            return await self.propose_rule(params, person, title, note, origin)
        spec = self.spec(action)
        text, auto_title, cls0 = await self.build(action, params, person)
        base = await self.store.head()
        res, graphs, subjects, cls, checks = await self.evaluate(text, person, cls0)
        if not res["edits"]:
            raise Rejected("the change has no effect", 400, {"edits": 0})
        self.refuse(checks, action)
        if self.cfg.kind_of(person) == "agent":
            mods = set(person.get("modules") or [])
            bad = [g for g in graphs if (self.cfg.graphs.get(g) or {}).get("module") not in mods]
            if mods and bad:
                raise Rejected("outside this agent's modules: " + ", ".join(bad), 403)
        now = self.now()
        meta = meta or {}
        req, rule, ext, gating, used = await self.requirements(graphs, cls, person, res["edits"], origin)
        row = await self.store.q1("""
            insert into cs (title, note, action, params, update_text, class, author, author_kind, model, prompt_hash, origin, workspace,
                            base_version, staged_head, status, edits, adds, retires, edit_hash, graphs, subjects, checks, checks_ok,
                            required, client_edits, standing_rule, ext_required, rules, gating, created, updated)
            values (%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, 'proposed', %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s)
            returning id""",
            (title or auto_title, note or "", action, json.dumps(params), text, cls, person["id"], self.cfg.kind_of(person), meta.get("model"),
             meta.get("prompt_hash"), json.dumps(origin) if origin else None, workspace, base, base, json.dumps(res["edits"]),
             res["adds"], res["retires"], res["hash"], graphs, subjects, json.dumps(checks), gate_ok(checks, gating),
             json.dumps(req), action == "edits", rule, ext, used, gating, now, now))
        cid = row["id"]
        await self.event("cs.proposed", cid)
        if rule:
            await self.store.x("insert into cs_approval (cs, person, groups, decision, hash, note, at) values (%s, %s, %s, 'approve', %s, %s, %s)",
                               (cid, "rule:" + rule, [r["group"] for r in req], res["hash"], f"rule {rule}", now))
        await self.progress(cid)
        return await self.view(cid, person)

    async def propose_rule(self, params, person, title, note, origin):
        rid = params.get("id")
        old = None
        if rid:
            old = await self.store.q1("select * from approval_rule where id = %s", (int(str(rid).replace("R-", "")),))
            if not old:
                raise Rejected("rule not found", 404)
        f = dict(old) if old else {"name": "", "pattern": "", "change_class": "all", "writer_kinds": [], "writers": [], "review_required": True,
                                   "approver_group": None, "quorum": 1, "checks": list(rules_mod.INTERNAL_CHECKS), "predicates": [],
                                   "object_namespaces": [], "retire_share": None, "active": True, "agent_approvers": []}
        for k in ("name", "pattern", "change_class", "writer_kinds", "writers", "review_required", "approver_group", "quorum", "checks", "predicates",
                  "object_namespaces", "retire_share", "active", "agent_approvers"):
            if k in params:
                v = params[k]
                if k in ("writer_kinds", "writers", "checks", "predicates", "object_namespaces", "agent_approvers") and isinstance(v, str):
                    v = [x.strip() for x in v.split(",") if x.strip()]
                f[k] = v
        if not f["name"] or not f["pattern"]:
            raise Rejected("a rule needs a name and a graph pattern")
        if f["change_class"] not in ("all", "additive", "breaking", "clear_or_drop"):
            raise Rejected("change class must be all, additive, breaking or clear_or_drop")
        if f["review_required"] and not f["approver_group"]:
            raise Rejected("a rule that requires review needs an approver group")
        if f["approver_group"] and f["approver_group"] not in self.cfg.groups:
            raise Rejected(f"unknown group {f['approver_group']}")
        f["quorum"] = max(1, int(f["quorum"] or 1))
        f["agent_approvers"] = list(f.get("agent_approvers") or [])
        agents = {pid for pid, pp in self.cfg.people.items() if self.cfg.kind_of(pp) == "agent"} | {k for k, rc in self.cfg.roles.items() if rc.get("kind") == "agent"} | {"*"}
        bad = [a for a in f["agent_approvers"] if a not in agents]
        if bad:
            raise Rejected("agent approvers must be agents or agent roles: " + ", ".join(bad))
        if not f["review_required"]:
            f["approver_group"] = None
            f["agent_approvers"] = []
        spec = {k: (v.isoformat() if hasattr(v, "isoformat") else v) for k, v in f.items() if k not in ("id", "created", "updated", "cs", "origin", "created_by")}
        matched = [g for g in self.cfg.listed_graphs() if rules_mod.pattern_match(f["pattern"], g)]
        now = self.now()
        base = await self.store.head()
        req = [{"group": self.cfg.board, "label": self.cfg.group_label(self.cfg.board), "quorum": 1, "rules": []}]
        verb = "Edit" if old else "New"
        desc = "no review" if not f["review_required"] else "review by " + self.cfg.group_label(f["approver_group"])
        prev = rules_mod.view(self.cfg, old) if old else None
        row = await self.store.q1("""insert into cs (title, note, action, params, class, author, author_kind, origin, base_version, staged_head, status,
                                     graphs, required, gating, created, updated) values (%s, %s, 'setRule', %s, 'rule', %s, %s, %s, %s, %s, 'proposed',
                                     %s, %s, '{}', %s, %s) returning id""",
                                  (title or f"{verb} rule {f['name']} · {desc}", note or "", json.dumps({"id": old["id"] if old else None, "rule": spec, "previous": prev}),
                                   person["id"], self.cfg.kind_of(person), json.dumps(origin) if origin else None, base, base, matched, json.dumps(req), now, now))
        await self.event("cs.proposed", row["id"])
        return await self.view(row["id"], person)

    async def amend(self, cid, person, params=None, title=None, note=None):
        c = await self.get_row(cid)
        if not c:
            raise Rejected("not found", 404)
        if c["author"] != person["id"] and not person.get("_system"):
            raise Rejected("only the author can amend", 403)
        if c["status"] not in ("proposed", "approved"):
            raise Rejected(f"cannot amend a {c['status']} change set")
        params = params if params is not None else c["params"]
        text, auto_title, cls0 = await self.build(c["action"], params, person)
        res, graphs, subjects, cls, checks = await self.evaluate(text, person, cls0)
        self.refuse(checks, c["action"])
        base = await self.store.head()
        req, rule, ext, gating, used = await self.requirements(graphs, cls, person, res["edits"], c["origin"])
        await self.store.x("update cs_approval set valid = false where cs = %s", (cid,))
        await self.store.x("delete from cs_check where cs = %s", (cid,))
        await self.store.x("""update cs set params = %s, update_text = %s, title = %s, note = %s, class = %s, base_version = %s, staged_head = %s,
                              status = 'proposed', edits = %s, adds = %s, retires = %s, edit_hash = %s, graphs = %s, subjects = %s, checks = %s,
                              checks_ok = %s, required = %s, standing_rule = %s, ext_required = %s, rules = %s, gating = %s, review_note = '', updated = %s where id = %s""",
                           (json.dumps(params), text, title or (c["title"] if params == c["params"] else auto_title), note if note is not None else c["note"],
                            cls, base, base, json.dumps(res["edits"]), res["adds"], res["retires"], res["hash"], graphs, subjects, json.dumps(checks),
                            gate_ok(checks, gating), json.dumps(req), rule, ext, used, gating, self.now(), cid))
        if rule:
            await self.store.x("insert into cs_approval (cs, person, groups, decision, hash, note, at) values (%s, %s, '{}', 'approve', %s, %s, %s)",
                               (cid, "rule:" + rule, res["hash"], f"rule {rule}", self.now()))
        await self.event("cs.amended", cid)
        await self.progress(cid)
        return await self.view(cid, person)

    async def withdraw(self, cid, person):
        c = await self.get_row(cid)
        if not c:
            raise Rejected("not found", 404)
        if c["author"] != person["id"]:
            raise Rejected("only the author can withdraw", 403)
        if c["status"] not in ("proposed", "approved"):
            raise Rejected(f"cannot withdraw a {c['status']} change set")
        await self.store.x("update cs set status = 'withdrawn', updated = %s where id = %s", (self.now(), cid))
        await self.event("cs.withdrawn", cid)
        return await self.view(cid, person)

    async def decide(self, cid, person, decision, note=""):
        c = await self.get_row(cid)
        if not c:
            raise Rejected("not found", 404)
        kind = self.cfg.kind_of(person)
        if kind != "agent" and not self.cfg.can(person, "approve"):
            raise Rejected("this role cannot approve or reject", 403)
        if c["author"] == person["id"] and not self.cfg.can(person, "approve_own"):
            raise Rejected("the author cannot approve or reject their own change set", 403)
        if c["status"] not in ("proposed", "approved"):
            raise Rejected(f"change set is {c['status']}")
        via = None
        if kind == "agent":
            rows = {rules_mod.rref(r["id"]): r for r in await self.rule_rows()}
            mine, via = [], []
            for r in c["required"]:
                for rr in r.get("rules") or []:
                    if rr in rows and rules_mod.agent_may_decide(rows[rr], person):
                        mine.append(r["group"])
                        via.append(rr)
                        break
            if not mine:
                named = [f"{rr} {rows[rr]['name']}" for r in c["required"] for rr in (r.get("rules") or []) if rr in rows]
                if c["action"] == "setRule":
                    named = [f"rule changes need {self.cfg.group_label(self.cfg.board)}"]
                raise Rejected(f"{person['id']} may not {decision} {ref(cid)}: " + ("; ".join(named) if named else "no approval rule covers it")
                               + " does not list it as an agent approver", 403,
                               {"rules": [rr for r in c["required"] for rr in (r.get("rules") or [])]})
            via = ",".join(dict.fromkeys(via))
        else:
            groups = set(person.get("groups", []))
            mine = [r["group"] for r in c["required"] if r["group"] in groups]
            if not mine:
                raise Rejected("you are not an approver for this change set", 403)
        if decision == "approve" and await self.store.q1("select 1 as x from cs_approval where cs = %s and person = %s and valid and decision = 'approve' and hash = %s", (cid, person["id"], c["edit_hash"])):
            raise Rejected(f"you already approved {ref(cid)}", 409)
        now = self.now()
        await self.store.x("insert into cs_approval (cs, person, groups, decision, hash, note, at, kind, rule) values (%s, %s, %s, %s, %s, %s, %s, %s, %s)",
                           (cid, person["id"], mine, decision, c["edit_hash"], note or "", now, kind, via))
        if note:
            await self.comment(f"cs:{cid}", person, note, decided=True)
        if decision == "reject":
            await self.store.x("update cs set status = 'rejected', updated = %s where id = %s", (now, cid))
            await self.event("cs.rejected", cid)
        else:
            await self.event("cs.approval", cid)
            await self.progress(cid)
        v = await self.view(cid, person)
        v["decided_via"] = via
        return v

    async def return_to_review(self, cid, person, note=""):
        c = await self.get_row(cid)
        if not c:
            raise Rejected("not found", 404)
        owns_check = await self.store.q1("select 1 as x from cs_check where cs = %s and by = %s", (cid, person["id"]))
        if not owns_check and not (set(person.get("groups", [])) & {r["group"] for r in c["required"]}):
            raise Rejected("only a check owner or an approver can return a change set", 403)
        if c["status"] not in ("proposed", "approved"):
            raise Rejected(f"change set is {c['status']}")
        await self.store.x("update cs_approval set valid = false where cs = %s", (cid,))
        await self.store.x("update cs set status = 'proposed', review_note = %s, updated = %s where id = %s", (note or "Returned to review", self.now(), cid))
        if note:
            await self.comment(f"cs:{cid}", person, note, decided=True)
        await self.event("cs.returned", cid)
        return await self.view(cid, person)

    async def post_check(self, cid, person, name, state, summary="", details_url=""):
        if not (self.cfg.can(person, "checks") or self.cfg.kind_of(person) == "service"):
            raise Rejected("this role cannot post checks", 403)
        if state not in ("pending", "running", "success", "failure", "neutral"):
            raise Rejected("state must be pending, running, success, failure or neutral")
        c = await self.get_row(cid)
        if not c:
            raise Rejected("not found", 404)
        await self.store.x("""insert into cs_check (cs, name, state, summary, details_url, by, at) values (%s, %s, %s, %s, %s, %s, %s)
                              on conflict (cs, name) do update set state = excluded.state, summary = excluded.summary,
                              details_url = excluded.details_url, by = excluded.by, at = excluded.at""",
                           (cid, name, state, summary or "", details_url or "", person["id"], self.now()))
        await self.event("cs.check", cid, {"name": name, "state": state})
        await self.progress(cid)
        return await self.view(cid, person)

    async def approval_state(self, c):
        aps = await self.store.q("select * from cs_approval where cs = %s and valid order by at", (c["id"],))
        good = [a for a in aps if a["decision"] == "approve" and a["hash"] == c["edit_hash"]]
        reqs = []
        done = True
        rule = any(a["person"].startswith("rule:") for a in good) or not c["required"]
        for r in c["required"]:
            by = [a for a in good if r["group"] in (a["groups"] or [])]
            n = len({a["person"] for a in by})
            ok = n >= r["quorum"] or rule
            done = done and ok
            reqs.append(dict(r, have=n, ok=ok, by=[a["person"] for a in by], by_agent=[a["person"] for a in by if a.get("kind") == "agent"]))
        return reqs, done, aps

    async def ext_checks(self, c):
        rows = await self.store.q("select * from cs_check where cs = %s order by name", (c["id"],))
        have = {r["name"]: r for r in rows}
        out = []
        for name in c["ext_required"] or []:
            r = have.pop(name, None)
            out.append({"name": name, "required": True, "state": r["state"] if r else "pending", "summary": r["summary"] if r else "",
                        "details_url": r["details_url"] if r else "", "by": r["by"] if r else ""})
        for name, r in have.items():
            out.append({"name": name, "required": False, "state": r["state"], "summary": r["summary"], "details_url": r["details_url"], "by": r["by"]})
        return out

    async def progress(self, cid):
        c = await self.get_row(cid)
        if not c or c["status"] not in ("proposed", "approved"):
            return
        reqs, done, _ = await self.approval_state(c)
        if not done:
            if c["status"] == "approved":
                await self.store.x("update cs set status = 'proposed', updated = %s where id = %s", (self.now(), cid))
            return
        if c["status"] == "proposed":
            await self.store.x("update cs set status = 'approved', updated = %s where id = %s", (self.now(), cid))
            await self.event("cs.approved", cid)
        ext = await self.ext_checks(c)
        if not c["checks_ok"] or any(x["required"] and x["state"] != "success" for x in ext):
            return
        if c["workspace"]:
            await self.try_workspace(c["workspace"])
            return
        if c["action"] == "setRule":
            await self.apply_rule(c)
            return
        await self.apply(cid)

    async def apply_rule(self, c):
        p = c["params"]
        f = p["rule"]
        now = self.now()
        cols = ("name", "pattern", "change_class", "writer_kinds", "writers", "review_required", "approver_group", "quorum", "checks", "predicates",
                "object_namespaces", "retire_share", "active", "agent_approvers")
        vals = [f.get(k) if k != "agent_approvers" else list(f.get(k) or []) for k in cols]
        if p.get("id"):
            await self.store.x(f"update approval_rule set {', '.join(k + ' = %s' for k in cols)}, updated = %s, cs = %s where id = %s",
                               vals + [now, c["id"], p["id"]])
            rid = p["id"]
        else:
            r = await self.store.q1(f"""insert into approval_rule ({', '.join(cols)}, origin, created, created_by, updated, cs)
                                       values ({', '.join(['%s'] * len(cols))}, 'changeset', %s, %s, %s, %s) returning id""",
                                    vals + [now, c["author"], now, c["id"]])
            rid = r["id"]
        await self.store.x("update cs set status = 'applied', updated = %s, params = params || %s where id = %s",
                           (now, json.dumps({"id": rid}), c["id"]))
        await self.event("cs.applied", c["id"], {"rule": rules_mod.rref(rid)})

    async def apply(self, cid):
        async with self.lock:
            c = await self.get_row(cid)
            if c["status"] != "approved":
                return
            head = await self.store.head()
            sysp = {"id": "onto-api", "_system": True, "groups": [self.cfg.board]}
            expect = c["edit_hash"]
            if head != c["base_version"]:
                text = c["update_text"]
                if c["client_edits"] and c["origin"]:
                    h = (self.cfg.origins.get((c["origin"] or {}).get("app")) or {}).get("action_handler")
                    if h:
                        try:
                            async with httpx.AsyncClient(timeout=10) as cl:
                                rr = await cl.post(h, json={"changeset": ref(cid), "origin": c["origin"], "params": c["params"], "head": head})
                                rr.raise_for_status()
                                text = data_update([e for e in rr.json()["edits"] if e[0] == "-"], [e for e in rr.json()["edits"] if e[0] == "+"])
                        except Exception as e:
                            await self.back_to_review(c, f"Action handler failed on latest: {e}", None)
                            return
                    else:
                        res = await self.stage(text, sysp)
                        if res["hash"] != expect:
                            await self.back_to_review(c, "Latest moved; client edits no longer match", res)
                            return
                res = await self.stage(text, sysp)
                if res["hash"] != expect:
                    await self.back_to_review(c, "Edits differ on latest", res)
                    return
            res = await self.stage(c["update_text"], sysp, mode="apply", expect=expect, action=c["action"], params={"cs": ref(cid)})
            if res["_rc"] == 3 or not res.get("applied"):
                await self.back_to_review(c, "Edits differ on latest", res)
                return
            await self.after_apply([c], res)

    SYNTAX = {"ttl": "ttl", "turtle": "ttl", "nt": "nt", "ntriples": "nt", "nq": "nq", "nquads": "nq", "trig": "trig"}

    POST_SQL = """with k as (select coalesce(m.value, pm.key, t.lex) as key, m.value is null and pm.key is not null as fresh
                   from (select distinct g from ld_q where g <> 0) x join term t on t.id = x.g left join jsonb_each_text($6::jsonb) m on m.key = t.lex
                   left join lateral (select p.value || '/' || substr(t.lex, length(p.key) + 1) as key from jsonb_each_text($13::jsonb) p
                                      where starts_with(t.lex, p.key) order by length(p.key) desc limit 1) pm on m.value is null),
                  g as (select coalesce(array_agg(distinct key), '{}') as keys from k),
                  d as (insert into data_graph (key, kind, created_by, at) select key, split_part(key, '/', 1), $9::text, $12::timestamptz from k
                        where fresh on conflict do nothing),
                  c as (insert into cs (title, action, params, author, author_kind, base_version, status, adds, retires, edit_hash, graphs, checks,
                                        applied_version, gating, created, updated)
                        select $7::text, 'bulkLoad', $8::jsonb || jsonb_build_object('statements', $5::bigint, 'hash', $4::text), $9::text, $10::text,
                               $1::bigint - 1, 'applied', $2::int, $3::int, $4::text, g.keys, $11::jsonb, $1::bigint, '{shacl}', $12::timestamptz,
                               $12::timestamptz from g returning id, graphs)
                  insert into vmeta (version, cs, title, author, action, kind, graphs, adds, retires, config, at)
                  select $1::bigint, c.id, $7::text, $9::text, 'bulkLoad', 'load', c.graphs, $2::int, $3::int, (select max(id) from app_config), $12::timestamptz
                  from c"""

    async def bulk_load(self, paths, person, graph=None, replace=False, syntax=None, title=None, params=None):
        if not (self.cfg.board in person.get("groups", []) or person.get("_system")):
            raise Rejected("bulk loads need the ontology board", 403)
        syn = self.SYNTAX.get((syntax or "").lower().lstrip(".")) if syntax else None
        if syntax and not syn:
            raise Rejected(f"unknown syntax {syntax}; use ttl, nt, nq or trig")
        gi = await self.graph_param(graph, person) if graph else None
        if gi and (self.cfg.graph_by_iri[gi].get("read_only") or self.cfg.graph_by_iri[gi].get("ontology")):
            raise Rejected(f"graph {graph} is read-only", 403)
        writable = {g["iri"]: g["key"] for g in self.cfg.graphs.values()
                    if g.get("iri") and not g.get("read_only") and not g.get("ontology") and not self.cfg.prefix_graph(g["key"])}
        prefixes = {p: m for p, m in self.cfg.graph_prefixes if not (self.cfg.modules.get(m) or {}).get("read_only")}
        rows = await self.shape_rows()
        sql, names = shacl.sql_checks(rows, "select id from ld_focus") if rows else (None, [])
        n = len(names)
        title = title or ("Bulk load" + (f" into {self.cfg.graph_by_iri[gi]['key']}" if gi else ""))
        checks = [{"name": "SHACL", "state": "success", "summary": f"SHACL {n}/{n}", "details": [], "label": f"SHACL {n}/{n}"}]
        pv = dict(params or {}, graph=gi, replace=bool(replace), files=len(paths))
        if not pv.get("source"):
            pv["source"] = pv.get("filename") or ", ".join(os.path.basename(str(p)) for p in paths)[:500]
        post = [json.dumps(writable), title, json.dumps(pv), person["id"], self.cfg.kind_of(person) or "human", json.dumps(checks), self.now().isoformat(), json.dumps(prefixes)]
        parts = list(paths) + ([sql] if sql else []) + [self.POST_SQL] + post
        async with self.lock:
            try:
                res = await self.engine.call("load", parts, schema=self.a.schema, files=len(paths), graph=gi, graphs=" ".join(writable),
                                             graph_prefixes=" ".join(prefixes),
                                             syntax=syn, replace="1" if replace else None, check="1" if sql else None, post=len(post),
                                             params=json.dumps(pv, separators=(",", ":")))
            except EngineError as e:
                raise Rejected(e.body.get("error", "load failed"), 400)
            if not res["applied"]:
                v = self.shape_violations(names, res["check"], [])
                failed = len({(x.get("shape"), x.get("kind"), x.get("path")) for x in v})
                raise Rejected(f"{len(v)} shape violation" + ("s" if len(v) != 1 else "") + " · load rolled back", 422,
                               {"checks": [{"name": "SHACL", "state": "failure", "summary": f"SHACL {n - failed}/{n}", "details": v[:50]}],
                                "statements": res["statements"], "ms": res["ms"]})
            v = res["version"]
            row = await self.store.q1("select m.cs, c.graphs from vmeta m join cs c on c.id = m.cs where m.version = %s", (v,))
            cid = row["cs"]
            for k in row["graphs"] or []:
                if k not in self.cfg.graphs and self.cfg.dynamic_key(k):
                    self.cfg.add_graph(k)
            res["graphs"] = len(row["graphs"] or [])
            t = asyncio.get_running_loop().time()
            self.store._ids.clear()
            await self.store.index()
            res["ms"]["index"] = round((asyncio.get_running_loop().time() - t) * 1000)
        await self.event("cs.applied", cid, {"version": v})
        await self.event("head.moved", cid, {"version": v})
        self.a.head_changed()
        self.a.publish()
        res.update(changeset=ref(cid), id=cid, checks=checks)
        res.pop("check", None)
        return res

    async def after_apply(self, rows, res, title=None, kind="change"):
        v = res["version"]
        now = self.now()
        main = rows[0]
        graphs = sorted({g for r in rows for g in r["graphs"]})
        await self.store.x("""insert into vmeta (version, cs, title, author, action, kind, graphs, adds, retires, config, at)
                              values (%s, %s, %s, %s, %s, %s, %s, %s, %s, (select max(id) from app_config), %s)
                              on conflict (version) do nothing""",
                           (v, main["id"], title or main["title"], main["author"], main["action"] if len(rows) == 1 else "workspace", kind,
                            graphs, res["adds"], res["retires"], now))
        for r in rows:
            await self.store.x("update cs set status = 'applied', applied_version = %s, updated = %s where id = %s", (v, now, r["id"]))
            await self.event("cs.applied", r["id"], {"version": v})
            if r["action"] == "promote":
                p = r["params"]
                await self.store.x("""insert into alias (old_term, new_term, kind, since_version)
                                      select a.id, b.id, 'replaced', %s from term a, term b where a.h = sp_hash(1, %s, '', '') and b.h = sp_hash(1, %s, '', '')""",
                                   (v, p["term"].strip("<>"), p["target"].strip("<>")))
        self.store._ids.clear()
        await self.store.index()
        await self.event("head.moved", main["id"], {"version": v})
        self.a.head_changed()
        self.a.publish()

    async def back_to_review(self, c, note, res):
        upd = {}
        if res:
            upd = {"edits": json.dumps(res["edits"]), "adds": res["adds"], "retires": res["retires"], "hash": res["hash"]}
            await self.store.x("""update cs set status = 'proposed', review_note = %s, edits = %s, adds = %s, retires = %s, edit_hash = %s,
                                  staged_head = (select max(id) from version), updated = %s where id = %s""",
                               (note, upd["edits"], upd["adds"], upd["retires"], upd["hash"], self.now(), c["id"]))
        else:
            await self.store.x("update cs set status = 'proposed', review_note = %s, updated = %s where id = %s", (note, self.now(), c["id"]))
        await self.store.x("update cs_approval set valid = false where cs = %s", (c["id"],))
        await self.event("cs.returned", c["id"], {"note": note})

    async def workspace_new(self, name, person):
        r = await self.store.q1("insert into workspace (name, author, created) values (%s, %s, %s) returning id", (name, person["id"], self.now()))
        return r["id"]

    async def attach(self, cid, person, action, params, title=None, note=""):
        if not self.cfg.can(person, "attach"):
            raise Rejected("this role cannot attach derived change sets", 403)
        c = await self.get_row(cid)
        if not c:
            raise Rejected("not found", 404)
        if c["status"] not in ("proposed", "approved"):
            raise Rejected(f"change set is {c['status']}")
        ws = c["workspace"]
        if not ws:
            ws = await self.workspace_new(c["title"], {"id": c["author"]})
            await self.store.x("update cs set workspace = %s where id = %s", (ws, cid))
        out = await self.propose(action, params, person, title=title, note=note, origin=c["origin"], workspace=ws)
        await self.progress(cid)
        return out

    async def try_workspace(self, ws):
        rows = await self.store.q("select * from cs where workspace = %s and status not in ('withdrawn', 'rejected') order by id", (ws,))
        if not rows:
            return
        for r in rows:
            if r["status"] != "approved":
                return
            ext = await self.ext_checks(r)
            if not r["checks_ok"] or any(x["required"] and x["state"] != "success" for x in ext):
                return
        async with self.lock:
            sysp = {"id": "onto-api", "_system": True, "groups": [self.cfg.board]}
            head = await self.store.head()
            for r in rows:
                if r["base_version"] != head:
                    res = await self.stage(r["update_text"], sysp)
                    if res["hash"] != r["edit_hash"]:
                        await self.back_to_review(r, "Edits differ on latest", res)
                        return
            text = " ;\n".join(r["update_text"] for r in rows)
            res = await self.stage(text, sysp, mode="apply", action="workspace", params={"workspace": ws})
            name = (await self.store.q1("select name from workspace where id = %s", (ws,)))["name"]
            await self.store.x("update workspace set status = 'applied', applied_version = %s where id = %s", (res["version"], ws))
            await self.after_apply(rows, res, title=name)

    async def migrate(self, items, person, record=True):
        if self.cfg.board not in person.get("groups", []):
            raise Rejected("board only", 403)
        out = []
        sysp = dict(person, _system=True)
        for it in items:
            arts = it.get("artifacts") or ([it["artifact"]] if it.get("artifact") else [])
            if arts and self.cfg.dynamic_key(it.get("graph")):
                gi = await self.graph_param(it["graph"], person)
                text = " ;\n".join(f"LOAD <{terms.furl(self.artifact_path(a))}> INTO GRAPH <{gi}>" for a in arts)
                action = "importRdf"
            elif arts:
                modes = ["exclude", "only"] if it.get("derived") == "include" else [it.get("derived", "exclude")]
                text = " ;\n".join(self.route_import(self.artifact_path(a), it.get("graph"), m) for a in arts for m in modes)
                action = "importRdf"
            else:
                text = it["update"]
                action = "sparqlUpdate"
            if self.a.ontologies.active:
                _, _, _, _, checks = await self.evaluate(text, sysp, "additive")
                bad = [c for c in checks if c["state"] == "failure"]
                if bad:
                    raise Rejected(f"{it.get('message') or 'import'}: " + "; ".join(c["summary"] + ": " + "; ".join(d.get("message", "") for d in c["details"][:5]) for c in bad),
                                   400, {"checks": bad})
            async with self.lock:
                res = await self.stage(text, sysp, mode="apply", action="migration")
            graphs, subjects, cls = self.analyse(res, text, "additive")
            if res.get("version"):
                await self.store.x("""insert into import_version (version) select %(v)s::bigint where not exists
                                      (select 1 from quad_hist h where h.added_in = %(v)s::bigint and h.retired_in = %(v)s::bigint) on conflict do nothing""", {"v": res["version"]})
                await self.store.x("delete from edit e using import_version i where i.version = %s and e.version = i.version", (res["version"],))
            now = it.get("at") or self.now()
            author = it.get("author") or person["id"]
            if not record:
                await self.store.x("""insert into vmeta (version, cs, title, author, action, kind, graphs, adds, retires, at)
                                      values (%s, null, %s, %s, %s, 'migration', %s, %s, %s, %s)""",
                                   (res["version"], it.get("message") or "Import", author, action, graphs, res["adds"], res["retires"], now))
                out.append({"version": res["version"], "adds": res["adds"]})
                continue
            row = await self.store.q1("""insert into cs (title, note, action, params, update_text, class, author, author_kind, base_version, staged_head,
                                         status, edits, adds, retires, edit_hash, graphs, subjects, created, updated, applied_version)
                                         values (%s, %s, %s, %s, %s, %s, %s, 'human', %s, %s, 'approved', '[]', %s, %s, %s, %s, '{}', %s, %s, %s) returning *""",
                                      (it.get("message") or "Import", "", action, json.dumps({k: v for k, v in it.items() if k in ("artifact", "graph", "filename")}),
                                       text, cls, author, res["version"] - 1, res["version"] - 1, res["adds"], res["retires"], res["hash"], graphs, now, now,
                                       res["version"]))
            row = dict(row)
            await self.store.x("""insert into vmeta (version, cs, title, author, action, kind, graphs, adds, retires, at)
                                  values (%s, %s, %s, %s, %s, 'migration', %s, %s, %s, %s)""",
                               (res["version"], row["id"], row["title"], author, action, graphs, res["adds"], res["retires"], now))
            await self.store.x("update cs set status = 'applied' where id = %s", (row["id"],))
            await self.event("head.moved", row["id"], {"version": res["version"]})
            out.append({"version": res["version"], "adds": res["adds"], "changeset": ref(row["id"])})
        self.store._ids.clear()
        await self.store.index()
        self.a.head_changed()
        self.a.publish()
        return out

    async def comment(self, target, person, body, decided=False):
        if not decided and self.cfg.kind_of(person) == "agent" and target.startswith("cs:"):
            c = await self.get_row(int(target[3:]))
            if not c or c["author"] != person["id"]:
                raise Rejected("agents comment only on their own change sets", 403)
        r = await self.store.q1("insert into comment (target, person, body, at) values (%s, %s, %s, %s) returning id", (target, person["id"], body, self.now()))
        if target.startswith("cs:"):
            await self.event("cs.comment", int(target[3:]))
        return r["id"]

    async def event(self, kind, cid=None, data=None):
        origin = None
        if cid:
            c = await self.store.q1("select origin from cs where id = %s", (cid,))
            origin = (c["origin"] or {}).get("app") if c and c["origin"] else None
        head = await self.store.head()
        await self.store.x("insert into event (at, kind, cs, version, origin_app, data) values (%s, %s, %s, %s, %s, %s)",
                           (self.now(), kind, cid, head, origin, json.dumps(data or {})))
        self.a.notify()

    async def card(self, cid):
        c = await self.store.q1("select id, title, status, author, required, edit_hash from cs where id = %s", (cid,))
        if not c:
            return None
        reqs, done, _ = await self.approval_state(c)
        return {"id": c["id"], "ref": ref(c["id"]), "title": c["title"], "status": c["status"], "author": c["author"],
                "author_name": (self.cfg.people.get(c["author"]) or {}).get("name", c["author"]), "required": reqs, "approved": done}

    async def view(self, cid, person, full=True):
        c = await self.get_row(cid)
        if not c:
            return None
        reqs, done, aps = await self.approval_state(c)
        ext = await self.ext_checks(c)
        head = await self.store.head()
        P = self.cfg.prefixes
        ed = c["edits"]
        out = {
            "id": c["id"], "ref": ref(c["id"]), "title": c["title"], "note": c["note"], "action": c["action"],
            "action_label": action_label(c["action"], self.cfg.actions), "params": c["params"], "class": c["class"],
            "author": c["author"], "author_name": (self.cfg.people.get(c["author"]) or {}).get("name", c["author"]),
            "author_kind": c["author_kind"], "model": c["model"], "prompt_hash": c["prompt_hash"], "origin": origin_view(self.cfg, c["origin"]),
            "workspace": c["workspace"], "base": c["base_version"], "head": head, "status": c["status"], "review_note": c["review_note"],
            "adds": c["adds"], "retires": c["retires"], "hash": c["edit_hash"], "graphs": c["graphs"],
            "prefixes": sorted({self.cfg.prefixes.prefix_of(e[2][1:-1]) or "" for e in c["edits"][:5000] if e[2].startswith("<")} - {""})[:4],
            "checks": c["checks"], "checks_ok": c["checks_ok"], "external_checks": ext, "required": reqs, "approved": done,
            "standing_rule": c["standing_rule"], "applied_version": c["applied_version"],
            "created": c["created"].isoformat(), "updated": c["updated"].isoformat(),
            "waiting_on_checks": c["status"] == "approved" and (not c["checks_ok"] or any(x["required"] and x["state"] != "success" for x in ext)),
        }
        rv = []
        if c["rules"]:
            rr = await self.store.q("select * from approval_rule where id = any(%s)", ([int(x[2:]) for x in c["rules"]],))
            order = {x: i for i, x in enumerate([c["standing_rule"]] + list(c["rules"]))}
            rv = sorted((rules_mod.view(self.cfg, r) for r in rr), key=lambda v: order.get(v["ref"], 99))
        out["rule_views"] = rv
        out["rule_approver"] = self.cfg.board
        ad = [a for a in aps if a.get("kind") == "agent" and a["hash"] == c["edit_hash"]]
        out["agent_decision"] = ad[-1]["decision"] if ad else None
        me_agent = person and self.cfg.kind_of(person) == "agent"
        if me_agent:
            rmap = {rules_mod.rref(r["id"]): r for r in await self.rule_rows()} if c["rules"] else {}
            out["can_decide"] = c["author"] != person["id"] and c["action"] != "setRule" and any(
                rr in rmap and rules_mod.agent_may_decide(rmap[rr], person) for r in c["required"] for rr in (r.get("rules") or []))
        else:
            out["can_decide"] = bool(person) and (c["author"] != person["id"] or self.cfg.can(person, "approve_own")) and self.cfg.can(person, "approve") and any(
                r["group"] in (person.get("groups") or []) for r in c["required"])
        out["i_approved"] = bool(person) and any(a["person"] == person["id"] and a["decision"] == "approve" and a["hash"] == c["edit_hash"] for a in aps)
        out["checks_failing"] = (not c["checks_ok"]) or any(x["state"] == "failure" for x in ext)
        out["same_on_latest"] = True if c["status"] == "applied" else (None if head == c["base_version"] else (c["staged_head"] == head))
        rel = await self.store.q1("select name from release where version >= %s order by version limit 1", (c["applied_version"],)) if c["applied_version"] else None
        out["release"] = rel["name"] if rel else None
        if full:
            out["update"] = c["update_text"]
            out["edits"] = [{"op": e[0], "g": e[1][1:-1] if e[1] else "", "s": P.short(e[2]), "p": P.short(e[3]), "o": P.short(e[4]),
                             "nt": e[1:]} for e in ed[:2000]]
            out["edits_total"] = len(ed)
            out["approvals"] = [{"person": a["person"], "name": (self.cfg.people.get(a["person"]) or {}).get("name", a["person"]),
                                 "decision": a["decision"], "kind": "rule" if a["person"].startswith("rule:") else a.get("kind", "human"), "rule": a.get("rule"), "valid": a["valid"] and a["hash"] == c["edit_hash"], "note": a["note"],
                                 "groups": a["groups"], "at": a["at"].isoformat()} for a in aps]
            cm = await self.store.q("select * from comment where target = %s order by at", (f"cs:{cid}",))
            out["comments"] = [{"person": x["person"], "name": (self.cfg.people.get(x["person"]) or {}).get("name", x["person"]),
                                "kind": self.cfg.kind_of(self.cfg.people.get(x["person"]) or {}), "body": x["body"], "at": x["at"].isoformat()} for x in cm]
            if c["workspace"]:
                ws = await self.store.q("select id, title, status from cs where workspace = %s order by id", (c["workspace"],))
                out["workspace_members"] = [{"ref": ref(w["id"]), "id": w["id"], "title": w["title"], "status": w["status"]} for w in ws]
        return out

    IMPORTS = """select 'quads' as kind, m.version as id, m.cs, m.title, m.author, m.at, m.graphs, m.adds::bigint as adds, m.retires::bigint as retires,
                        null::text as model, coalesce(c.params->>'source', '') as source, null::bigint as received, null::bigint as inserted,
                        null::bigint as updated, null::bigint as unchanged, null::bigint as rejected
                 from vmeta m join import_version i on i.version = m.version left join cs c on c.id = m.cs
                 union all select 'vectors', v.id, null, null, v.author, v.at, '{}'::text[], null, null, v.model, v.source, v.received, v.inserted, v.updated,
                        v.unchanged, v.rejected from vec_import v"""

    async def imports(self, kind, page):
        st = self.store
        n = (await st.q1(f"select count(*) as n from ({self.IMPORTS}) z where %s = '' or z.kind = %s", (kind, kind)))["n"]
        rows = await st.q(f"select * from ({self.IMPORTS}) z where %s = '' or z.kind = %s order by z.at desc, z.id desc limit 50 offset %s",
                          (kind, kind, (page - 1) * 50))
        items = []
        for r in rows:
            o = {"kind": r["kind"], "id": r["id"], "author": r["author"], "at": r["at"], "source": r["source"]}
            if r["kind"] == "quads":
                o.update(version=r["id"], changeset=f"CS-{r['cs']}" if r["cs"] else None, title=r["title"], graphs=r["graphs"], adds=r["adds"],
                         retires=r["retires"], rows=f"/api/diff?from={r['id'] - 1}&to={r['id']}")
            else:
                o.update({k: r[k] for k in ("model", "received", "inserted", "updated", "unchanged", "rejected")}, rows=f"/api/imports/rows?id={r['id']}")
            items.append(o)
        return {"total": n, "page": page, "items": items}

    async def import_rows(self, id, after, size):
        st = self.store
        imp = await st.q1("select id, model from vec_import where id = %s", (id,))
        if not imp:
            raise Rejected(f"no vector import {id}", 404)
        rows = await st.q("""select v.term, t.lex as node, v.h as hash from node_vec v join term t on t.id = v.term
                             where v.imp = %s and (%s::bigint is null or v.term > %s::bigint) order by v.term limit %s""", (id, after, after, size))
        return {"id": id, "model": imp["model"], "items": [{"node": r["node"], "hash": r["hash"]} for r in rows],
                "next": str(rows[-1]["term"]) if len(rows) == size else None}


def gate_ok(checks, gating):
    names = {"shacl": "SHACL", "rules": "Rules"}
    want = {names.get(g, g) for g in gating}
    return all(c["state"] == "success" for c in checks if c["name"] in want)


def origin_view(cfg, o):
    if not o:
        return None
    oc = cfg.origins.get(o.get("app")) or {}
    url = o.get("url") or (oc.get("url", "").replace("{client_ref}", str(o.get("client_ref", ""))) if oc.get("url") else "")
    return {"app": o.get("app"), "label": oc.get("label", o.get("app")), "client_ref": o.get("client_ref"), "url": url}


def data_update(dele, ins):
    def block(es):
        by = {}
        for e in es:
            by.setdefault(e[1] or "", []).append(f"{e[2]} {e[3]} {e[4]} .")
        out = []
        for g, ts in by.items():
            out.append((f"GRAPH {g} {{ " if g else "") + " ".join(ts) + (" }" if g else ""))
        return " ".join(out)
    parts = []
    if dele:
        parts.append("DELETE DATA { " + block(dele) + " }")
    if ins:
        parts.append("INSERT DATA { " + block(ins) + " }")
    return " ;\n".join(parts)
