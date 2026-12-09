import hashlib
import json
import os
import re
import subprocess

import rdflib
import yaml

from . import terms

RDF, RDFS, OWL, SH = terms.RDF, terms.RDFS, terms.OWL, terms.SH
CLASS_TYPES = {OWL + "Class", RDFS + "Class"}
PROP_TYPES = {RDF + "Property", OWL + "ObjectProperty", OWL + "DatatypeProperty", OWL + "AnnotationProperty"}
SCHEMA_TYPES = CLASS_TYPES | PROP_TYPES | {OWL + "Ontology", OWL + "Restriction", SH + "NodeShape", SH + "PropertyShape"}
SCHEMA_PREDS = {RDFS + "subClassOf", RDFS + "subPropertyOf", RDFS + "domain", RDFS + "range", OWL + "equivalentClass", OWL + "equivalentProperty",
                OWL + "inverseOf", OWL + "onProperty", OWL + "imports", OWL + "disjointWith"}
ALLOW_PREDS = {RDF + "type", RDFS + "label", RDFS + "comment", RDFS + "seeAlso", OWL + "sameAs", OWL + "deprecated", terms.STATUS}
ALLOW_NS = (terms.SKOS, terms.DCT, terms.PROV, terms.OBO)
MANIFEST = "ontology.yaml"


class OntologyError(Exception):
    pass


def expand(s):
    return re.sub(r"\$\{(\w+)(?::-([^}]*))?\}", lambda m: os.environ.get(m.group(1)) or (m.group(2) or ""), str(s))


def is_url(r):
    return "://" in r or r.startswith("git@")


def git(args, cwd=None):
    r = subprocess.run(["git"] + args, cwd=cwd, capture_output=True)
    if r.returncode:
        raise OntologyError(f"git {' '.join(args)}: {r.stderr.decode(errors='replace').strip()}")
    return r.stdout


class Repos:
    def __init__(self, cache):
        self.cache = cache

    def local(self, repo):
        if not is_url(repo):
            if not os.path.isdir(repo):
                raise OntologyError(f"ontology repo {repo} not found")
            return repo
        d = os.path.join(self.cache, hashlib.sha1(repo.encode()).hexdigest()[:16])
        if not os.path.isdir(d):
            os.makedirs(self.cache, exist_ok=True)
            git(["clone", "--bare", "--quiet", repo, d])
        return d

    def commit(self, repo, ref):
        d = self.local(repo)
        try:
            return git(["rev-parse", "--verify", "--quiet", f"{ref}^{{commit}}"], d).decode().strip()
        except OntologyError:
            if is_url(repo):
                git(["fetch", "--quiet", "--tags", "--force", "origin", "+refs/heads/*:refs/heads/*"], d)
                try:
                    return git(["rev-parse", "--verify", "--quiet", f"{ref}^{{commit}}"], d).decode().strip()
                except OntologyError:
                    pass
            raise OntologyError(f"{repo} has no tag or commit {ref}")

    def show(self, repo, commit, path):
        return git(["show", f"{commit}:{path}"], self.local(repo))


def join_repo(base, rel):
    rel = expand(rel)
    if is_url(rel) or os.path.isabs(rel):
        return rel
    if is_url(base):
        import posixpath
        head, _, path = base.partition("://") if "://" in base else ("", "", base)
        host, _, p = path.partition("/")
        joined = host + posixpath.normpath("/" + p.rstrip("/") + "/" + rel)
        return f"{head}://{joined}" if head else joined
    return os.path.normpath(os.path.join(os.path.abspath(base), rel))


class Pinned:
    def __init__(self, parts):
        self.parts = parts
        g = rdflib.Graph()
        for p in parts:
            g += p["graph"]
        self.graph = g
        typed = {}
        for s, _, o in g.triples((None, rdflib.RDF.type, None)):
            if isinstance(s, rdflib.URIRef):
                typed.setdefault(str(s), set()).add(str(o))
        self.classes = {s for s, ts in typed.items() if ts & CLASS_TYPES}
        self.props = {s for s, ts in typed.items() if ts & PROP_TYPES}
        self.defined = {str(s) for s in g.subjects() if isinstance(s, rdflib.URIRef)}
        self.namespaces = [p["namespace"] for p in parts if p.get("namespace")]
        self.link_preds = set()
        for p in parts:
            if p.get("upper"):
                self.link_preds |= {s for s in self.props if s.startswith(p["namespace"])}

    def key(self):
        return {p["name"]: p["commit"] for p in self.parts}

    def view(self):
        return [{k: p.get(k) for k in ("name", "label", "namespace", "prefix", "repo", "ref", "commit", "files", "upper")} | {"triples": len(p["graph"])}
                for p in self.parts]

    def in_ns(self, iri):
        return any(iri.startswith(n) for n in self.namespaces)

    def shape_rows(self):
        g = self.graph
        out = []
        n3 = lambda t: t.n3() if t is not None else None
        for shape in set(g.subjects(rdflib.URIRef(SH + "targetClass"), None)):
            tcs = list(g.objects(shape, rdflib.URIRef(SH + "targetClass")))
            slabel = g.value(shape, rdflib.RDFS.label)
            for ps in g.objects(shape, rdflib.URIRef(SH + "property")):
                path = g.value(ps, rdflib.URIRef(SH + "path"))
                if not isinstance(path, rdflib.URIRef):
                    continue
                v = lambda k: g.value(ps, rdflib.URIRef(SH + k))
                for tc in tcs:
                    out.append({"shape": n3(shape) if isinstance(shape, rdflib.URIRef) else "_:" + str(shape), "tc": n3(tc), "path": n3(path),
                                "min": n3(v("minCount")), "max": n3(v("maxCount")), "dt": n3(v("datatype")), "cls": n3(v("class")),
                                "pat": n3(v("pattern")), "ps": n3(ps) if isinstance(ps, rdflib.URIRef) else None, "slabel": n3(slabel), "msg": n3(v("message"))})
        return [{k: x for k, x in r.items() if x is not None} for r in out]

    def check_edits(self, edits, extra_allow=()):
        out = []
        seen = set()
        allow_ns = ALLOW_NS + tuple(extra_allow)

        def bad(rule, msg):
            if (rule, msg) not in seen:
                seen.add((rule, msg))
                out.append({"rule": rule, "message": msg})

        for e in edits:
            if e[0] != "+":
                continue
            s, p, o = e[2], e[3], e[4]
            pi = p[1:-1]
            oi = o[1:-1] if o.startswith("<") else None
            if pi in SCHEMA_PREDS or pi.startswith(SH) or (pi.startswith(OWL) and pi not in ALLOW_PREDS):
                bad("schema-term", f"<{pi}> defines schema; schema lives in the ontology repo")
                continue
            if pi == RDF + "type" and oi in SCHEMA_TYPES:
                bad("schema-term", f"<{oi}> defines schema; schema lives in the ontology repo")
                continue
            if pi not in ALLOW_PREDS and pi not in self.props and not pi.startswith(allow_ns):
                bad("undefined-term", f"property <{pi}> is not defined in the pinned ontology")
            if pi == RDF + "type" and oi and oi not in self.classes and not oi.startswith(allow_ns):
                bad("undefined-term", f"class <{oi}> is not defined in the pinned ontology")
            for t in (s, o):
                ti = t[1:-1] if t.startswith("<") else None
                if ti and self.in_ns(ti) and ti not in self.defined:
                    bad("undefined-term", f"<{ti}> is not defined in the pinned ontology")
        return out


def read_manifest(repos, repo, commit, sub):
    path = (sub.strip("/") + "/" if sub else "") + MANIFEST
    try:
        m = yaml.safe_load(repos.show(repo, commit, path)) or {}
    except OntologyError:
        raise OntologyError(f"{repo}@{commit[:12]} has no {path}")
    return m


def parse_file(g, data, f, where):
    try:
        g.parse(data=data.decode() if isinstance(data, bytes) else data, format="nt" if f.endswith(".nt") else "turtle")
    except Exception as e:
        raise OntologyError(f"{where}: {f}: {e}")


def resolve(cfg_ontology, base, cache, ref=None):
    repos = Repos(cache)
    parts, pinned = [], {}

    def claim(name, commit, ref_, via):
        if name in pinned:
            if pinned[name] != commit:
                raise OntologyError(f"{via} pins {name}@{ref_}, another ontology pins {name} at {pinned[name][:12]}")
            return False
        pinned[name] = commit
        return True

    def imports(m, repo, sub, via):
        for imp in m.get("imports") or []:
            if imp.get("local"):
                if is_url(repo):
                    raise OntologyError(f"{via} imports local {imp['local']}, which needs a local ontology repo")
                visit_local(local_path(os.path.join(repo, sub or ""), imp["local"]), imp, bool(imp.get("upper", True)), via)
            else:
                visit(join_repo(repo, imp["repo"]), str(imp.get("tag") or imp.get("ref")), imp.get("path"), bool(imp.get("upper", True)), via)

    def visit(repo, ref_, sub, upper, via):
        commit = repos.commit(repo, ref_)
        m = read_manifest(repos, repo, commit, sub)
        name = m.get("name") or os.path.basename(repo.rstrip("/")).removesuffix(".git")
        if not claim(name, commit, ref_, via):
            return
        g = rdflib.Graph()
        files = m.get("files") or []
        if not files:
            raise OntologyError(f"{name}@{ref_}: {MANIFEST} lists no files")
        for f in files:
            fp = (sub.strip("/") + "/" if sub else "") + f
            try:
                data = repos.show(repo, commit, fp)
            except OntologyError:
                raise OntologyError(f"{name}@{ref_}: {fp} not found")
            parse_file(g, data, fp, f"{name}@{ref_}")
        parts.append({"name": name, "label": m.get("label", name), "namespace": m.get("namespace", ""), "prefix": m.get("prefix", name),
                      "repo": repo, "ref": ref_, "commit": commit, "files": files, "upper": upper, "graph": g})
        imports(m, repo, sub, name)

    def visit_local(path, spec, upper, via):
        if os.path.isdir(path):
            mp = os.path.join(path, MANIFEST)
            if not os.path.exists(mp):
                raise OntologyError(f"{path} has no {MANIFEST}")
            with open(mp, "rb") as fh:
                raw = fh.read()
            m = yaml.safe_load(raw) or {}
            files = m.get("files") or []
            if not files:
                raise OntologyError(f"{path}: {MANIFEST} lists no files")
            root, name = path, m.get("name") or os.path.basename(os.path.normpath(path))
        elif os.path.isfile(path):
            raw, files, root = b"", [os.path.basename(path)], os.path.dirname(path)
            name = os.path.splitext(os.path.basename(path))[0]
            m = {}
        else:
            raise OntologyError(f"local ontology {path} not found")
        m = {**m, **{k: spec[k] for k in ("name", "label", "namespace", "prefix") if spec.get(k)}}
        name = m.get("name") or name
        h = hashlib.sha256(raw)
        g = rdflib.Graph()
        for f in files:
            fp = os.path.join(root, f)
            try:
                with open(fp, "rb") as fh:
                    data = fh.read()
            except OSError:
                raise OntologyError(f"{name}: {fp} not found")
            h.update(f.encode() + b"\0" + data)
            parse_file(g, data, f, name)
        commit = "sha256:" + h.hexdigest()
        if not claim(name, commit, "local", via):
            return
        parts.append({"name": name, "label": m.get("label", name), "namespace": m.get("namespace", ""), "prefix": m.get("prefix", name),
                      "repo": path, "ref": "local", "commit": commit, "files": files, "upper": upper, "graph": g})
        imports(m, path if os.path.isdir(path) else root, None, name)

    if cfg_ontology.get("local"):
        visit_local(local_path(base, cfg_ontology["local"]), cfg_ontology, False, "config")
    else:
        root = expand(cfg_ontology["repo"])
        if not is_url(root) and not os.path.isabs(root):
            root = os.path.normpath(os.path.join(base, root))
        visit(root, str(ref or cfg_ontology.get("tag") or cfg_ontology.get("ref")), cfg_ontology.get("path"), False, "config")
    for imp in cfg_ontology.get("imports") or []:
        if imp.get("local"):
            visit_local(local_path(base, imp["local"]), imp, bool(imp.get("upper", True)), "config")
        else:
            r = expand(imp["repo"])
            r = r if is_url(r) or os.path.isabs(r) else os.path.normpath(os.path.join(base, r))
            visit(r, str(imp.get("tag") or imp.get("ref")), imp.get("path"), bool(imp.get("upper", True)), "config")
    return Pinned(parts)


def local_path(base, p):
    p = os.path.expanduser(expand(p)).replace("\\", "/")
    return p if os.path.isabs(p) else os.path.normpath(os.path.join(os.path.abspath(base), p))


SCHEMA_SQL = """
create table if not exists ontology_pin (
  name text primary key,
  label text not null,
  namespace text not null default '',
  prefix text not null default '',
  repo text not null,
  ref text not null,
  commit text not null,
  upper boolean not null default false,
  graph text not null,
  version bigint,
  at timestamptz not null
);
create table if not exists ontology_check (
  id bigserial primary key,
  at timestamptz not null,
  target jsonb not null,
  report jsonb not null,
  applied boolean not null default false
);
create table if not exists data_graph (
  key text primary key,
  kind text not null,
  created_by text not null,
  at timestamptz not null
);
"""


class Ontologies:
    def __init__(self, app):
        self.a = app
        self.cfg = app.cfg
        self.active = None
        self.desired = None
        self.blocked = None
        base = os.path.dirname(os.path.abspath(self.cfg.path)) if self.cfg.path else os.getcwd()
        self.base = base
        self.cache = os.path.abspath(expand(os.environ.get("DGS_ONTOLOGY_CACHE", "var/ontology-cache")))

    @property
    def on(self):
        return bool(self.cfg.ontology)

    def resolve(self, ref=None):
        return resolve(self.cfg.ontology, self.base, self.cache, ref)

    def graph_key(self, name):
        return "ontology/" + name

    def register_graphs(self, pinned):
        self.cfg.add_prefixes([(p["prefix"], p["namespace"]) for p in pinned.parts])
        self.cfg.ontology_namespaces = [p["namespace"] for p in pinned.parts if p.get("namespace")]
        for p in pinned.parts:
            self.cfg.add_graph(self.graph_key(p["name"]), {"read_only": True, "ontology": True, "label": p["label"], "module": "ontology"})

    async def start(self, force=False, sync=True):
        st = self.a.store
        await st.x(SCHEMA_SQL)
        for r in await st.q("select key from data_graph"):
            if self.cfg.dynamic_key(r["key"]):
                self.cfg.add_graph(r["key"])
        if not self.on:
            return
        self.desired = self.resolve()
        rows = await st.q("select * from ontology_pin order by name")
        for r in rows:
            self.cfg.add_graph(self.graph_key(r["name"]), {"read_only": True, "ontology": True, "label": r["label"], "module": "ontology"})
        have = {r["name"]: r["commit"] for r in rows}
        if have == self.desired.key():
            self.active = self.desired
            self.register_graphs(self.active)
            await st.index()
            return
        if not sync:
            if rows:
                self.active = await self.stored(rows)
                self.register_graphs(self.active)
                await st.index()
            return
        report = await self.recheck(self.desired) if rows else {"ok": True, "undefined": [], "shacl": []}
        if report["ok"] or force:
            await self.apply(self.desired, report)
            return
        await st.x("insert into ontology_check (at, target, report) values (%s, %s, %s)",
                   (self.a.clock.now(), json.dumps(self.desired.view()), json.dumps(report)))
        self.blocked = report
        self.active = await self.stored(rows)
        self.register_graphs(self.active)
        await st.index()

    async def stored(self, rows):
        if all(r["ref"] != "local" for r in rows) and not self.cfg.ontology.get("imports"):
            root = next((r for r in rows if not r["upper"]), rows[0])
            return resolve({"repo": root["repo"], "path": self.cfg.ontology.get("path")}, self.base, self.cache, root["commit"])
        parts = []
        for r in sorted(rows, key=lambda r: (r["upper"], r["name"])):
            g = rdflib.Graph()
            qs = await self.a.sparql_rows(f"SELECT ?s ?p ?o WHERE {{ GRAPH <{r['graph']}> {{ ?s ?p ?o }} }}")
            if qs:
                g.parse(data="\n".join(f"{q['s']} {q['p']} {q['o']} ." for q in qs), format="nt")
            parts.append({k: r[k] for k in ("name", "label", "namespace", "prefix", "repo", "ref", "commit", "upper")} | {"files": [], "graph": g})
        return Pinned(parts)

    async def apply(self, pinned, report):
        ch = self.a.changes
        st = self.a.store
        self.register_graphs(pinned)
        old = {r["name"]: r for r in await st.q("select * from ontology_pin")}
        parts = []
        for p in pinned.parts:
            g = self.cfg.graphs[self.graph_key(p["name"])]["iri"]
            art = ch.put_artifact(p["graph"].serialize(format="nt", encoding="utf-8"))
            parts.append(f"DROP SILENT GRAPH <{g}> ;\nLOAD <{terms.furl(ch.artifact_path(art))}> INTO GRAPH <{g}>")
        for n in set(old) - {p["name"] for p in pinned.parts}:
            parts.append(f"DROP SILENT GRAPH <{old[n]['graph']}>")
        sysp = {"id": "data-graph-server", "_system": True, "groups": [self.cfg.board]}
        async with ch.lock:
            res = await ch.stage(" ;\n".join(parts), sysp, mode="apply", action="ontology")
        root = pinned.parts[0]
        title = f"Pin ontology {root['name']}@{root['ref']}" + "".join(f", {p['name']}@{p['ref']}" for p in pinned.parts[1:])
        now = self.a.clock.now()
        v = res.get("version")
        if v and res.get("applied", True) and (res.get("adds") or res.get("retires")):
            await st.x("""insert into vmeta (version, cs, title, author, action, kind, graphs, adds, retires, at)
                          values (%s, null, %s, 'data-graph-server', 'ontology', 'ontology', %s, %s, %s, %s) on conflict (version) do nothing""",
                       (v, title, [self.graph_key(p["name"]) for p in pinned.parts], res["adds"], res["retires"], now))
        else:
            v = await st.head()
        await st.x("delete from ontology_pin")
        for p in pinned.parts:
            await st.x("""insert into ontology_pin (name, label, namespace, prefix, repo, ref, commit, upper, graph, version, at)
                          values (%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s)""",
                       (p["name"], p["label"], p["namespace"], p["prefix"], p["repo"], p["ref"], p["commit"], p["upper"],
                        self.cfg.graphs[self.graph_key(p["name"])]["iri"], v, now))
        await st.x("insert into ontology_check (at, target, report, applied) values (%s, %s, %s, true)", (now, json.dumps(pinned.view()), json.dumps(report)))
        st._ids.clear()
        await st.index()
        self.active = pinned
        self.blocked = None
        self.a.head_changed()
        return v

    def data_filter(self, var="?g"):
        og = [g["iri"] for g in self.cfg.graphs.values() if g.get("ontology")]
        return f"FILTER({var} NOT IN ({', '.join('<' + i + '>' for i in og)}))" if og else ""

    async def recheck(self, pinned, limit=200):
        rows = self.a.sparql_rows
        flt = self.data_filter()
        undefined = []
        for r in await rows(f"SELECT ?p (COUNT(*) AS ?n) WHERE {{ GRAPH ?g {{ ?s ?p ?o }} {flt} }} GROUP BY ?p"):
            fake = [["+", "", "<urn:x>", r["p"], '""']]
            for v in pinned.check_edits(fake):
                undefined.append({"term": r["p"][1:-1], "kind": "property", "uses": int(terms.parse(r["n"])["value"]), "rule": v["rule"], "message": v["message"]})
        for r in await rows(f"SELECT ?t (COUNT(*) AS ?n) WHERE {{ GRAPH ?g {{ ?s a ?t }} {flt} }} GROUP BY ?t"):
            if not r["t"].startswith("<"):
                continue
            for v in pinned.check_edits([["+", "", "<urn:x>", "<" + RDF + "type>", r["t"]]]):
                undefined.append({"term": r["t"][1:-1], "kind": "class", "uses": int(terms.parse(r["n"])["value"]), "rule": v["rule"], "message": v["message"]})
        if pinned.namespaces:
            ns = " || ".join(f'STRSTARTS(STR(?o), "{n}")' for n in pinned.namespaces)
            for r in await rows(f"SELECT ?o (COUNT(*) AS ?n) WHERE {{ GRAPH ?g {{ ?s ?p ?o }} FILTER(isIRI(?o) && ({ns})) {flt} }} GROUP BY ?o"):
                oi = r["o"][1:-1]
                if oi not in pinned.defined:
                    undefined.append({"term": oi, "kind": "value", "uses": int(terms.parse(r["n"])["value"]), "rule": "undefined-term",
                                      "message": f"<{oi}> is not defined in the pinned ontology"})
        shacl = []
        ch = self.a.changes
        for q, (r, kind, val) in ch.shape_queries(pinned.shape_rows(), None, limit):
            try:
                res = await self.a.sparql_rows(q)
            except Exception as e:
                shacl.append({"shape": r["shape"], "kind": kind, "error": str(e)})
                continue
            for row in res:
                shacl.append(ch.violation(r, kind, val, [row.get("this"), row.get("c") or row.get("v")], []))
        undefined.sort(key=lambda x: (-x["uses"], x["term"]))
        return {"ok": not undefined and not shacl, "undefined": undefined[:limit], "shacl": shacl[:limit],
                "undefined_total": len(undefined), "shacl_total": len(shacl), "target": {p["name"]: p["ref"] for p in pinned.parts}}

    async def view(self):
        rows = await self.a.store.q("select * from ontology_pin order by upper, name")
        last = await self.a.store.q1("select * from ontology_check order by id desc limit 1")
        return {"enabled": self.on, "config": {k: (self.cfg.ontology or {}).get(k) for k in ("repo", "tag", "local", "imports")} if self.on else None,
                "pins": [{k: (v.isoformat() if hasattr(v, "isoformat") else v) for k, v in dict(r).items()} for r in rows],
                "terms": {"classes": len(self.active.classes), "properties": len(self.active.props), "defined": len(self.active.defined)} if self.active else None,
                "blocked": self.blocked,
                "last_check": {"at": last["at"].isoformat(), "applied": last["applied"], "report": last["report"], "target": last["target"]} if last else None}
