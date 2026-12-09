import hashlib
import os
import re

import yaml

from . import terms


class Config:
    def __init__(self, text, path=None):
        text = re.sub(r"\$\{(\w+)(?::-([^}]*))?\}", lambda m: os.environ.get(m.group(1)) or (m.group(2) or ""), text)
        self.text = text
        self.path = path
        self.hash = hashlib.sha256(text.encode()).hexdigest()
        c = yaml.safe_load(text) or {}
        self.raw = c
        self.instance = c.get("instance", {})
        self.name = self.instance.get("name", "Ontology")
        self.dev = c.get("dev", {}) or {}
        self.board = c.get("board", "board")
        self.statuses = c.get("statuses") or {k: k.title() for k in ("draft", "candidate", "provisional", "released", "deprecated")}
        self.modules = c.get("modules", {}) or {}
        self.kinds = {}
        for k, gc in (c.get("graphs") or {}).items():
            gc = dict(gc or {})
            self.kinds[k] = gc
            self.modules[k] = {"label": gc.get("label", k), "steward": gc.get("steward", self.board), "marking": gc.get("marking", ""),
                               "read_only": bool(gc.get("read_only")), "default_status": gc.get("default_status", "released"),
                               "agent_approvers": gc.get("agent_approvers") or [], "multiple": bool(gc.get("multiple")),
                               "graph_prefix": gc.get("graph_prefix")}
        self.ontology = c.get("ontology") or None
        self.catalog = c.get("catalog") or {}
        self.server_id = self.instance.get("id") or re.sub(r"[^a-z0-9]+", "-", self.name.lower()).strip("-")
        self.teams = c.get("team_namespaces", {}) or {}
        self.namespaces = c.get("namespaces", []) or []
        self.groups = c.get("owner_groups", {}) or {}
        self.markings = c.get("markings", {}) or {}
        self.roles = c.get("roles", {}) or {}
        self.people = {p["id"]: p for p in c.get("people", []) or []}
        self.tokens = {p["token"]: p for p in self.people.values() if p.get("token")}
        self.open_person = None
        if not self.tokens:
            self.open_person = {"id": "admin", "name": "Admin", "role": "admin", "groups": [self.board]}
            self.roles.setdefault("admin", {"kind": "human", "can": ["propose", "approve", "comment", "release", "attach", "checks"]})
            self.people.setdefault("admin", self.open_person)
        self.approval_rules = c.get("approval_rules", []) or []
        self.standing_rules = c.get("standing_rules", {}) or {}
        self.required_checks = c.get("required_checks", []) or []
        self.transitive = c.get("transitive_predicates", []) or []
        lab = c.get("labels", {}) or {}
        self.label_preds = lab.get("label") or [terms.RDFS + "label", terms.SKOS + "prefLabel"]
        self.def_preds = lab.get("definition") or [terms.SKOS + "definition", terms.RDFS + "comment"]
        self.actions = c.get("typed_actions", {}) or {}
        self.load_allowlist = c.get("load_allowlist", []) or []
        self.consumers = c.get("consumer_kinds", {}) or {}
        self.origins = c.get("origins", {}) or {}
        self.mcp = c.get("mcp", {}) or {}
        self.limits = c.get("limits", {}) or {}
        self.artifacts = c.get("artifacts", {}) or {}
        pairs = [(k, v) for k, v in terms.STANDARD.items()]
        pairs += [(n["prefix"], n["iri"]) for n in self.namespaces]
        self.prefixes = terms.Prefixes(pairs)
        self.ns_sorted = sorted(self.namespaces, key=lambda n: -len(n["iri"]))
        self.graph_prefixes = []
        for m, mc in self.modules.items():
            if mc and mc.get("graph_prefix"):
                mc["multiple"] = True
                mc["graph_prefix"] = str(mc["graph_prefix"]).rstrip("*")
                self.graph_prefixes.append((mc["graph_prefix"], m))
        self.graph_prefixes.sort(key=lambda x: -len(x[0]))
        self.prefix_of = {m: p for p, m in self.graph_prefixes}
        self.graphs = {}
        direct = {n.get("module") for n in self.namespaces if n.get("module") and not n.get("graph") and not n.get("team")}
        for m, mc in self.modules.items():
            mc = mc or {}
            if mc.get("multiple"):
                continue
            if not mc.get("graphs") or m in direct:
                self.graphs[m] = {"key": m, "module": m, "steward": mc.get("steward", self.board), "marking": mc.get("marking", ""),
                                  "read_only": bool(mc.get("read_only")), "team": None}
            for g, gc in (mc.get("graphs") or {}).items():
                gc = gc or {}
                k = f"{m}/{g}"
                self.graphs[k] = {"key": k, "module": m, "steward": gc.get("steward", mc.get("steward", self.board)),
                                  "marking": gc.get("marking", mc.get("marking", "")), "read_only": bool(mc.get("read_only")), "team": None}
        for k in (c.get("derived_graphs") or {}):
            if k in self.graphs:
                self.graphs[k]["derived"] = True
        self.policies = c.get("graph_policies", []) or []
        self.default_rule_name = c.get("default_rule_name", "Default")
        for t, tc in self.teams.items():
            k = f"team/{t}"
            self.graphs[k] = {"key": k, "module": None, "steward": tc.get("owner"), "marking": tc.get("marking", ""),
                              "read_only": False, "team": t}
        self.graph_pattern = self.instance.get("graph_pattern", "urn:onto:graph:{key}")
        for g in self.graphs.values():
            g["iri"] = self.graph_iri(g["key"])
        self.graph_by_iri = {g["iri"]: g for g in self.graphs.values()}
        for n in self.namespaces:
            k = self.graph_key_for(n["iri"])
            if k and k not in self.graphs and not self.is_multi(k):
                raise ValueError(f"namespace {n['prefix']} names graph {k}, which is not configured")

    def in_ontology(self, iri):
        return any(iri.startswith(n) for n in getattr(self, "ontology_namespaces", ()))

    def add_prefixes(self, pairs):
        have = dict(self.prefixes.pairs)
        new = [(n, i) for n, i in pairs if n and i and n not in have]
        if new:
            self.prefixes = terms.Prefixes(list(self.prefixes.pairs) + new)

    def graph_iri(self, key):
        kind, _, name = key.partition("/")
        if name and kind in self.prefix_of:
            return self.prefix_of[kind] + name
        return self.graph_pattern.replace("{key}", key)

    def listed_graphs(self):
        out = {k: g for k, g in self.graphs.items() if not self.prefix_graph(k)}
        for pre, m in self.graph_prefixes:
            mc = self.modules.get(m) or {}
            out[m + "/*"] = {"key": m + "/*", "module": m, "steward": mc.get("steward", self.board), "marking": mc.get("marking", ""),
                             "read_only": bool(mc.get("read_only")), "team": None, "iri": pre + "*", "prefix": pre}
        return out

    def prefix_graph(self, key):
        return isinstance(key, str) and key.partition("/")[0] in self.prefix_of and "/" in key

    def is_multi(self, kind):
        return bool((self.modules.get(kind) or {}).get("multiple"))

    def dynamic_key(self, key):
        if not isinstance(key, str) or "/" not in key:
            return None
        kind, name = key.split("/", 1)
        pat = r"[^\s<>\"{}|\\^`]+" if kind in self.prefix_of else r"[A-Za-z0-9][A-Za-z0-9._-]*"
        if not self.is_multi(kind) or not re.fullmatch(pat, name):
            return None
        return kind, name

    def dynamic_key_for_iri(self, iri):
        for pre, m in self.graph_prefixes:
            if iri.startswith(pre) and len(iri) > len(pre):
                k = f"{m}/{iri[len(pre):]}"
                return k if self.dynamic_key(k) else None
        pre, _, post = self.graph_pattern.partition("{key}")
        if not iri.startswith(pre) or not iri.endswith(post):
            return None
        key = iri[len(pre):len(iri) - len(post) if post else None]
        return key if self.dynamic_key(key) else None

    def add_graph(self, key, extra=None):
        if key in self.graphs:
            return self.graphs[key]
        kind = key.split("/", 1)[0]
        mc = self.modules.get(kind) or {}
        g = {"key": key, "module": kind, "steward": mc.get("steward", self.board), "marking": mc.get("marking", ""),
             "read_only": bool(mc.get("read_only")), "team": None, "iri": self.graph_iri(key)}
        g.update(extra or {})
        self.graphs[key] = g
        self.graph_by_iri[g["iri"]] = g
        return g

    def graph_info(self, key):
        if key in self.graphs:
            return self.graphs[key]
        if self.is_multi(key):
            mc = self.modules[key]
            return {"key": key, "module": key, "steward": mc.get("steward", self.board), "marking": mc.get("marking", ""), "team": None}
        return None

    def kind_label(self, kind):
        return (self.modules.get(kind) or {}).get("label", kind)

    def ns_for(self, iri):
        for n in self.ns_sorted:
            if iri.startswith(n["iri"]):
                return n
        return None

    def graph_key_for(self, iri):
        n = self.ns_for(iri)
        if not n:
            return None
        if n.get("team"):
            return f"team/{n['team']}"
        if not n.get("module") and n.get("graph"):
            return n["graph"]
        m = n.get("module")
        if not m:
            return None
        return f"{m}/{n['graph']}" if n.get("graph") else m

    def graph_iri_for(self, iri):
        k = self.graph_key_for(iri)
        return self.graphs[k]["iri"] if k and k in self.graphs else None

    def group_label(self, g):
        return (self.groups.get(g) or {}).get("label", g)

    def status_label(self, s):
        return self.statuses.get(s, s.title() if s else "")

    def default_status(self, graph):
        if not graph:
            return "draft"
        if graph.get("team"):
            return (self.teams.get(graph["team"]) or {}).get("default_status", "draft")
        return (self.modules.get(graph["module"]) or {}).get("default_status", "provisional")

    def role_of(self, person):
        return self.roles.get(person.get("role"), {"kind": "human", "can": []})

    def kind_of(self, person):
        return self.role_of(person).get("kind", "human")

    def can(self, person, what):
        if what in self.role_of(person).get("can", []):
            return True
        return self.board in person.get("groups", []) and what in ("approve", "release", "board")

    def readable_markings(self, person):
        gs = set(person.get("groups", []))
        out = {""}
        for m, mc in self.markings.items():
            if gs & set(mc.get("readers", [])) or self.kind_of(person) == "service":
                out.add(m)
        if self.kind_of(person) == "agent":
            for m, mc in self.markings.items():
                if set(person.get("modules", [])) & {g["module"] for g in self.graphs.values() if g["marking"] == m}:
                    out.add(m)
        return out

    def limits_for(self, person):
        k = self.kind_of(person)
        d = {"timeout_ms": 10000, "max_patterns": 30, "page_rows": 10000, "max_cost": 0}
        d.update(self.limits.get(k, {}) or {})
        return d

    def mcp_for(self, person):
        return self.mcp.get(person.get("role")) or self.mcp.get(self.kind_of(person)) or {"tools": [], "sparql_update": False}

    def public(self):
        return {
            "name": self.name,
            "subtitle": self.instance.get("subtitle", ""),
            "statuses": self.statuses,
            "modules": {k: {"label": (v or {}).get("label", k)} for k, v in self.modules.items()},
            "server": self.server_id,
            "groups": {k: self.group_label(k) for k in self.groups},
            "markings": {k: v.get("label", k) for k, v in self.markings.items()},
            "prefixes": {n: i for n, i in self.prefixes.pairs},
            "namespaces": [{"prefix": n["prefix"], "iri": n["iri"]} for n in self.namespaces],
            "actions": {k: {"label": v.get("label", k), "params": v.get("params", {}), "class": v.get("class", "additive")} for k, v in self.actions.items()},
            "origins": {k: {"label": v.get("label", k)} for k, v in self.origins.items()},
            "dev": {"fixture_logins": bool(self.dev.get("fixture_logins")),
                    "logins": sum(1 for p in self.people.values() if p.get("token") and self.kind_of(p) == "human") if self.dev.get("fixture_logins") else 0},
        }


def load(path):
    if not path:
        return Config("", None)
    with open(os.path.expanduser(path)) as f:
        return Config(f.read(), path)
