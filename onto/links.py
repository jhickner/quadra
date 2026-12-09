import os
import re
import urllib.parse

from . import terms
from .store import qsrc

SHA = re.compile(r"(?:sha256:)?([0-9a-f]{64})")


class Links:
    def __init__(self, cfg, store, artifact_dir):
        self.cfg, self.store, self.adir = cfg, store, artifact_dir
        sl = cfg.raw.get("source_links") or {}
        ex = cfg.prefixes.expand

        def path(s):
            return [(ex(p[1:]), True) if p.startswith("^") else (ex(p), False) for p in str(s or "").split("/") if p]

        self.rules = []
        for cls, r in (sl.get("classes") or {}).items():
            r = r or {}
            pg = r.get("page")
            dl = r.get("download") or {}
            rule = {"class": ex(cls), "label": str(r.get("label") or ""), "via": path(r.get("via")), "artifact": ex(str(r.get("artifact") or "")),
                    "page": pg if isinstance(pg, int) else (ex(str(pg)) if pg else None),
                    "download": {"artifact": ex(str(dl.get("artifact") or "")), "name": ex(str(dl.get("name") or "")) if dl.get("name") else None,
                                 "label": str(dl.get("label") or "")} if dl.get("artifact") else None}
            if rule["artifact"]:
                self.rules.append(rule)

    async def _tids(self, iris):
        out = {}
        for i in iris:
            t = await self.store.tid(i)
            if t is not None:
                out[i] = t
        return out

    async def _step(self, src, pred, inverse, gids, version):
        p = await self.store.tid(pred)
        nodes = sorted({n for ns in src.values() for n in ns})
        if p is None or not nodes:
            return {}
        a, b = ("o", "s") if inverse else ("s", "o")
        rows = await self.store.q(f"select q.{a} as f, q.{b} as t from {qsrc(version)} q join term o on o.id = q.o where q.p = %s and q.{a} = any(%s) and q.g = any(%s) and o.kind = 1",
                                  (p, nodes, gids))
        nxt = {}
        for r in rows:
            nxt.setdefault(r["f"], set()).add(r["t"])
        return {k: {t for n in ns for t in nxt.get(n, ())} for k, ns in src.items()}

    async def _lits(self, nodes, pred, gids, version):
        p = await self.store.tid(pred) if pred else None
        if p is None or not nodes:
            return {}
        rows = await self.store.q(f"select q.s, o.lex from {qsrc(version)} q join term o on o.id = q.o where q.p = %s and q.s = any(%s) and q.g = any(%s) and o.kind <> 1",
                                  (p, sorted(nodes), gids))
        out = {}
        for r in rows:
            out.setdefault(r["s"], []).append(r["lex"])
        return out

    def _stored(self, vals):
        for v in sorted(vals or []):
            m = SHA.fullmatch(v.strip())
            if m and os.path.isfile(os.path.join(self.adir, m.group(1))):
                return m.group(1)
        return None

    async def resolve(self, iris, person, version=None):
        iris = [i for i in dict.fromkeys(iris) if i]
        if not iris or not self.rules:
            return {}
        tids = await self._tids(iris)
        ty = await self.store.tid(terms.RDF_TYPE)
        ctids = {}
        for r in self.rules:
            c = await self.store.tid(r["class"])
            if c is not None:
                ctids[r["class"]] = c
        if not tids or ty is None or not ctids:
            return {}
        gids = await self.store.readable_gids(person)
        rows = await self.store.q(f"select q.s, q.o from {qsrc(version)} q where q.s = any(%s) and q.g = any(%s) and q.p = %s and q.o = any(%s)",
                                  (list(tids.values()), gids, ty, list(ctids.values())))
        types = {}
        for r in rows:
            types.setdefault(r["s"], set()).add(r["o"])
        out = {}
        for r in self.rules:
            subj = {i: t for i, t in tids.items() if i not in out and ctids.get(r["class"]) in types.get(t, ())}
            if not subj:
                continue
            reach = {t: {t} for t in subj.values()}
            for pred, inv in r["via"]:
                reach = await self._step(reach, pred, inv, gids, version)
            targets = {n for ns in reach.values() for n in ns}
            arts = await self._lits(targets, r["artifact"], gids, version)
            pages = await self._lits(set(subj.values()), r["page"], gids, version) if isinstance(r["page"], str) else {}
            dl = r["download"]
            dls = await self._lits(set(subj.values()), dl["artifact"], gids, version) if dl else {}
            names = await self._lits(set(subj.values()), dl["name"], gids, version) if dl and dl["name"] else {}
            for i, t in subj.items():
                sha = None
                for n in sorted(reach.get(t, ())):
                    sha = self._stored(arts.get(n))
                    if sha:
                        break
                if not sha:
                    continue
                link = {"url": "/api/artifacts/" + sha, "label": r["label"]}
                page = r["page"] if isinstance(r["page"], int) else next((int(v) for v in sorted(pages.get(t, [])) if v.strip().isdigit()), None)
                if page:
                    link["url"] += f"#page={page}"
                    link["page"] = page
                d = self._stored(dls.get(t)) if dl else None
                if d:
                    name = os.path.basename(sorted(names.get(t, [""]))[0].strip()) or d
                    link["download"] = {"url": f"/api/artifacts/{d}?name={urllib.parse.quote(name)}", "name": name, "label": dl["label"]}
                out[i] = link
        return out

    async def attach(self, items, person, version=None):
        if not self.rules:
            return items
        views = []
        for f in items:
            for v in [f.get("value")] + list(f.get("source") or []):
                if v and v.get("kind") == "iri":
                    views.append(v)
        got = await self.resolve([v["iri"] for v in views], person, version)
        for v in views:
            if v["iri"] in got:
                v["link"] = got[v["iri"]]
        return items
