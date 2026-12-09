import asyncio
import datetime as dt
import json
import time

import httpx

from . import terms
from .ontology import ALLOW_NS, expand


class Catalog:
    def __init__(self, cfg, app=None):
        c = cfg.catalog or {}
        self.cfg = cfg
        self.app = app
        self.url = expand(c.get("url", "")).rstrip("/")
        self.token = expand(c.get("token", ""))
        self.peer_token = expand(c.get("peer_token", ""))
        self.public_url = expand(cfg.instance.get("url", "")).rstrip("/")
        self.check = c.get("check_links", True)
        self._cache = (0, None)
        self.last_error = None
        self.registered = None

    @property
    def on(self):
        return bool(self.url)

    def headers(self, tok):
        return {"Authorization": f"Bearer {tok}"} if tok else {}

    async def entries(self, fresh=False):
        t, data = self._cache
        if data is not None and not fresh and time.monotonic() - t < 5:
            return data
        async with httpx.AsyncClient(timeout=5) as c:
            r = await c.get(self.url + "/catalog", headers=self.headers(self.peer_token))
            r.raise_for_status()
            data = r.json()["servers"]
        self._cache = (time.monotonic(), data)
        return data

    def own_namespaces(self):
        return [n["iri"] for n in self.cfg.namespaces]

    async def payload(self):
        a = self.app
        cfg = self.cfg
        onto = a.ontologies.active
        graphs = []
        for g in sorted(cfg.listed_graphs().values(), key=lambda g: g["key"]):
            if g.get("ontology"):
                continue
            kind = g.get("module") or g["key"]
            e = {"key": g["key"], "iri": g["iri"], "kind": kind, "label": g.get("label") or (cfg.kind_label(kind) + (" " + g["key"].split("/", 1)[1] if "/" in g["key"] and not g.get("prefix") else ""))}
            graphs.append(e | ({"prefix": g["prefix"]} if g.get("prefix") else {}))
        return {"server": cfg.server_id, "label": cfg.name, "team": cfg.instance.get("team", cfg.name), "endpoint": self.public_url + "/sparql" if self.public_url else "",
                "url": self.public_url, "namespaces": self.own_namespaces(), "graphs": graphs, "head": await a.store.head(),
                "ontology": [{k: p[k] for k in ("name", "namespace", "repo", "ref", "commit", "upper")} for p in onto.parts] if onto else []}

    async def register(self):
        if not self.on:
            return False
        try:
            body = await self.payload()
            async with httpx.AsyncClient(timeout=5) as c:
                r = await c.put(f"{self.url}/catalog/{self.cfg.server_id}", json=body, headers=self.headers(self.token))
                r.raise_for_status()
            self.registered = body
            self.last_error = None
            self._cache = (0, None)
            return True
        except Exception as e:
            self.last_error = f"{type(e).__name__}: {e}"
            return False

    async def register_loop(self):
        delay = 0.2
        while not await self.register():
            await asyncio.sleep(delay)
            delay = min(delay * 2, 30)

    def owner(self, entries, iri):
        best, bl = None, -1
        for e in entries:
            if e["server"] == self.cfg.server_id:
                continue
            for n in e.get("namespaces", []):
                if iri.startswith(n) and len(n) > bl:
                    best, bl = e, len(n)
        return best

    async def existing(self, endpoint, iris):
        found = set()
        iris = sorted(iris)
        async with httpx.AsyncClient(timeout=10) as c:
            for i in range(0, len(iris), 200):
                vals = " ".join(f"<{x}>" for x in iris[i:i + 200])
                q = f"SELECT DISTINCT ?s WHERE {{ VALUES ?s {{ {vals} }} {{ ?s ?p ?o }} }}"
                r = await c.post(endpoint, data={"query": q}, headers=dict(self.headers(self.peer_token), Accept="application/sparql-results+json"))
                r.raise_for_status()
                for b in r.json()["results"]["bindings"]:
                    found.add(b["s"]["value"])
        return found

    async def check_links(self, edits, onto):
        if not self.on or not self.check:
            return []
        own = self.own_namespaces()
        link_preds = onto.link_preds if onto else set()
        want = {}
        for e in edits:
            if e[0] != "+":
                continue
            p = e[3][1:-1]
            for pos, t in ((2, e[2]), (4, e[4])):
                if not t.startswith("<"):
                    continue
                i = t[1:-1]
                if any(i.startswith(n) for n in own) or (onto and onto.in_ns(i)) or i.startswith(ALLOW_NS) or i.startswith(terms.STANDARD_PREFIXES):
                    continue
                want.setdefault(i, p in link_preds and pos == 4)
        if not want:
            return []
        out = []
        try:
            entries = await self.entries()
        except Exception as ex:
            if any(want.values()):
                return [{"rule": "catalog", "message": f"catalog {self.url} is unreachable: {type(ex).__name__}"}]
            return []
        by = {}
        for i, must in want.items():
            e = self.owner(entries, i)
            if e:
                by.setdefault(e["server"], (e, set()))[1].add(i)
            elif must:
                out.append({"rule": "unknown-namespace", "message": f"<{i}> is in no namespace listed in the catalog"})
        for srv, (e, iris) in by.items():
            try:
                have = await self.existing(e["endpoint"], iris)
            except Exception as ex:
                out.append({"rule": "catalog", "message": f"{e.get('label', srv)} ({e['endpoint']}) did not answer: {type(ex).__name__}"})
                continue
            for i in sorted(iris - have):
                out.append({"rule": "dangling-link", "message": f"<{i}> does not exist in {e.get('label', srv)}"})
        return out

    async def endpoints(self):
        try:
            return {e["endpoint"]: e for e in await self.entries() if e.get("endpoint")}
        except Exception:
            return {}


SQL = """
create table if not exists catalog_entry (
  server text primary key,
  data jsonb not null,
  at timestamptz not null
);
"""


def make_catalog_app(db, schema, tokens):
    from psycopg.rows import dict_row
    from psycopg_pool import AsyncConnectionPool
    from starlette.applications import Starlette
    from starlette.responses import JSONResponse
    from starlette.routing import Route

    st = {}

    async def startup():
        import psycopg
        async with await psycopg.AsyncConnection.connect(db, autocommit=True) as c:
            await c.execute(f"create schema if not exists {schema}")

        async def configure(c):
            await c.execute(f"set search_path = {schema}")
            await c.commit()
        st["pool"] = AsyncConnectionPool(db, min_size=1, max_size=4, kwargs={"row_factory": dict_row, "autocommit": True}, configure=configure, open=False)
        await st["pool"].open()
        async with st["pool"].connection() as c:
            await c.execute(SQL)

    async def shutdown():
        await st["pool"].close()

    def tok(req):
        h = req.headers.get("authorization", "")
        return h[7:].strip() if h.lower().startswith("bearer ") else ""

    async def rows():
        async with st["pool"].connection() as c:
            cur = await c.execute("select server, data, at from catalog_entry order by server")
            return await cur.fetchall()

    async def listing(req):
        out = []
        for r in await rows():
            d = dict(r["data"])
            d["registered"] = r["at"].isoformat()
            out.append(d)
        return JSONResponse({"servers": out})

    async def resolve(req):
        iri = req.query_params.get("iri", "")
        best, bl = None, -1
        for r in await rows():
            for n in r["data"].get("namespaces", []):
                if iri.startswith(n) and len(n) > bl:
                    best, bl = r["data"], len(n)
        if not best:
            return JSONResponse({"error": "not found"}, 404)
        return JSONResponse({"server": best["server"], "label": best.get("label"), "endpoint": best.get("endpoint")})

    async def put(req):
        if tokens and tok(req) not in tokens:
            return JSONResponse({"error": "sign in required"}, 401)
        try:
            d = await req.json()
        except Exception:
            return JSONResponse({"error": "JSON body required"}, 400)
        sid = req.path_params["server"]
        if d.get("server") != sid:
            return JSONResponse({"error": "server id in body and path differ"}, 400)
        async with st["pool"].connection() as c:
            await c.execute("""insert into catalog_entry (server, data, at) values (%s, %s, %s)
                               on conflict (server) do update set data = excluded.data, at = excluded.at""",
                            (sid, json.dumps(d), dt.datetime.now(dt.timezone.utc)))
        return JSONResponse({"server": sid, "graphs": len(d.get("graphs", []))})

    async def delete(req):
        if tokens and tok(req) not in tokens:
            return JSONResponse({"error": "sign in required"}, 401)
        async with st["pool"].connection() as c:
            await c.execute("delete from catalog_entry where server = %s", (req.path_params["server"],))
        return JSONResponse({"deleted": req.path_params["server"]})

    async def missing(req):
        return JSONResponse({"error": "not found"}, 404)

    import contextlib

    @contextlib.asynccontextmanager
    async def lifespan(_):
        await startup()
        yield
        await shutdown()

    return Starlette(routes=[Route("/catalog", listing), Route("/catalog/resolve", resolve), Route("/catalog/{server}", put, methods=["PUT"]),
                             Route("/catalog/{server}", delete, methods=["DELETE"]), Route("/{path:path}", missing)],
                     lifespan=lifespan)
