import re
import asyncio
import base64
import contextvars
import csv
import datetime as dt
import hashlib
import io
import json
import mimetypes
import os
import sys
import time
from xml.sax.saxutils import escape as xesc

from psycopg.rows import dict_row, tuple_row
from psycopg_pool import AsyncConnectionPool
from starlette.applications import Starlette
from starlette.middleware.gzip import GZipMiddleware
from starlette.requests import Request
from starlette.responses import FileResponse, JSONResponse, Response, StreamingResponse
from starlette.routing import Match, Mount, Route
from starlette.staticfiles import StaticFiles

from . import links as linksmod
from . import gview as gviewmod
from . import federate
from .catalog import Catalog
from . import auth as authmod
from .ontology import OntologyError, Ontologies
from . import store as storemod
from . import terms
from .changes import Changes, Rejected, data_update, ref
from . import rules as rules_mod
from . import engine as enginemod
from .engine import engines_size, writers_size, Engine, EngineError
from . import vectors as vectors_mod
from .vectors import FN as vectors_fn, Vectors

HERE = os.path.dirname(os.path.abspath(__file__))
WEB = os.path.join(os.path.dirname(HERE), "web")


class Clock:
    def __init__(self, fixed=None):
        self.fixed = fixed

    def now(self):
        if self.fixed:
            return self.fixed
        return dt.datetime.now(dt.timezone.utc)

    def advance(self, ms):
        if not self.fixed:
            self.fixed = dt.datetime.now(dt.timezone.utc)
        self.fixed = self.fixed + dt.timedelta(milliseconds=ms)

    def set(self, iso):
        self.fixed = dt.datetime.fromisoformat(iso.replace("Z", "+00:00")) if iso else None


class App:
    def __init__(self, cfg, db, schema, engine_path, clock=None, force_pin=False, register=True, pin_sync=True, ix_bg=False):
        self.cfg, self.db, self.schema = cfg, db, schema
        self.ix_bg = ix_bg
        self.force_pin = force_pin
        self.pin_sync = pin_sync
        self.register = register
        self.tasks = []
        self.engine = Engine(engine_path, db, size=writers_size())
        self.engine_path = engine_path
        self.reader = None
        self.rpool = None
        self.reader_role = None
        self.read_db = None
        self.graphs_v = 0
        self.clock = clock or Clock()
        self.listen = {"host": "127.0.0.1", "port": None}
        self.pool = None
        self.cond = asyncio.Condition()
        self.head_cond = asyncio.Condition()
        self.cache = {}
        self.lib = None

    async def start(self):
        await self.engine.start()
        closures = " ".join(self.cfg.transitive)
        r = await self.engine.call("init", schema=self.schema, closures=closures)
        self.lib = r["lib"]
        lib = self.lib

        async def configure(c):
            await c.execute(f"set search_path = {self.schema}, {lib}, public")
            await c.commit()

        self.pool = AsyncConnectionPool(self.db, min_size=2, max_size=8, kwargs={"row_factory": dict_row, "autocommit": True, "cursor_factory": storemod.TimedCursor},
                                        configure=configure, open=False)
        await self.pool.open()
        self.store = storemod.Store(self.cfg, self.pool, self.schema)
        self.store.ix_bg = self.ix_bg
        self.store.ix_now = lambda: self.clock.now().isoformat()
        self.store.ix_changed = self.notify
        self.store.ix_done = self.head_changed
        if self.ix_bg and os.environ.get("QUADRA_IX_HOLD") == "1":
            self.store.ix_hold.clear()
        with open(os.path.join(HERE, "schema.sql"), "rb") as f:
            sch = f.read()
        sh = hashlib.sha256(sch).hexdigest()
        try:
            same = await self.store.q1("select 1 as ok from meta where key = 'app_schema' and val = %s", (sh,))
        except Exception:
            same = None
        if not same:
            await self.store.x(sch.decode())
            await self.store.x("insert into meta (key, val) values ('app_schema', %s) on conflict (key) do update set val = excluded.val", (sh,))
        with open(os.path.join(HERE, "compact.sql"), "rb") as f:
            await self.store.x(f.read().decode())
        have = await self.store.q1("select hash from app_config order by id desc limit 1")
        if not have or have["hash"] != self.cfg.hash:
            await self.store.x("insert into app_config (yaml, hash, by, at) values (%s, %s, %s, %s)",
                               (self.cfg.text, self.cfg.hash, "onto-api", self.clock.now()))
        await self.start_reader()
        if not await self.store.q1("select 1 as x from approval_rule limit 1"):
            await self.seed_rules()
        self.vectors = Vectors(self.cfg, self.store)
        await self.vectors.install()
        self.engine.fns = self.reader.fns = self.vectors.fns()
        if self.vectors.on:
            self.engine.knn = self.reader.knn = (vectors_mod.KNN, self.vectors.knn())
        if self.vectors.on:
            self.tasks.append(asyncio.ensure_future(self.vectors.loop(self.head_cond)))
        self.changes = Changes(self)
        self.links = linksmod.Links(self.cfg, self.store, self.changes.adir)
        self.ontologies = Ontologies(self)
        self.catalog = Catalog(self.cfg, self)
        self.auth = authmod.Auth(self)
        await self.auth.start()
        await self.ontologies.start(self.force_pin, self.pin_sync)
        await self.store.index()
        self.graphs_v = await self.store.head()
        if self.store.ix_start():
            self.tasks.append(self.store._ix_task)
        if self.catalog.on and self.register:
            self.tasks.append(asyncio.ensure_future(self.catalog.register_loop()))

    async def start_reader(self):
        ro = "-c default_transaction_read_only=on"
        url = os.environ.get("ONTO_READ_PG_URL")
        role = None
        if not url:
            role = f"{self.schema}_reader"
            try:
                await self.store.x(f"""do $$ begin if not exists (select 1 from pg_roles where rolname = '{role}') then create role {role} nologin; end if; end $$;
                    grant usage on schema {self.schema}, {self.lib}, public to {role};
                    grant select on all tables in schema {self.schema} to {role};
                    alter default privileges in schema {self.schema} grant select on tables to {role};
                    revoke all on {', '.join(authmod.TABLES)} from {role}""")
                try:
                    await self.store.x(f"grant {role} to current_user")
                except Exception:
                    pass
            except Exception as e:
                print(f"read-only role {role}: {type(e).__name__}: {e}"[:300] + "; queries run in read-only transactions as the main user", file=sys.stderr, flush=True)
                role = None
        self.reader_role = role
        self.store.reader_role = role
        self.read_db = url or self.db
        opts = (f"-c role={role} " if role else "") + ro
        self.reader = Engine(self.engine_path, self.read_db, size=engines_size(), args=["--read-only"], options=opts, tag="ro-")
        await self.reader.start()
        lib, schema = self.lib, self.schema

        async def configure(c):
            await c.execute(f"set search_path = {schema}, {lib}, public")
            await c.execute("begin read write; select sp_ro_session(); commit")

        self.rpool = AsyncConnectionPool(enginemod.with_params(self.read_db, options=opts), min_size=1, max_size=8,
                                         kwargs={"row_factory": dict_row, "autocommit": True, "cursor_factory": storemod.TimedCursor}, configure=configure, open=False)
        await self.rpool.open()

    async def whoami(self):
        out = {}
        for name, e in (("writer", self.engine), ("reader", self.reader)):
            out[name] = await e.call("whoami", schema=self.schema)
        async with self.rpool.connection() as c:
            r = await (await c.execute("select current_user as user, current_setting('transaction_read_only') = 'on' as read_only, sp_ro() as ro")).fetchone()
        out["stream"] = {k: r[k] for k in ("user", "read_only", "ro")}
        out["role"] = self.reader_role
        return out

    def publish(self):
        if self.catalog.on and self.register:
            asyncio.ensure_future(self.catalog.register())

    async def seed_rules(self):
        cols = ("name", "pattern", "change_class", "writer_kinds", "writers", "review_required", "approver_group", "quorum", "checks", "predicates",
                "object_namespaces", "retire_share", "agent_approvers")
        for r in rules_mod.seed_rules(self.cfg):
            await self.store.x(f"""insert into approval_rule ({', '.join(cols)}, origin, created, created_by, updated)
                                   values ({', '.join(['%s'] * len(cols))}, 'config', %s, 'config', %s)""",
                               [r[k] for k in cols] + [self.clock.now(), self.clock.now()])

    async def stop(self):
        for t in self.tasks:
            t.cancel()
        await self.engine.stop()
        if self.reader:
            await self.reader.stop()
        if self.rpool:
            await self.rpool.close()
        if self.pool:
            await self.pool.close()

    def notify(self):
        async def n():
            async with self.cond:
                self.cond.notify_all()
        asyncio.ensure_future(n())

    def head_changed(self):
        self.cache.clear()

        async def n():
            async with self.head_cond:
                self.head_cond.notify_all()
        asyncio.ensure_future(n())

    SNAP = ("cs", "cs_approval", "comment", "cs_check", "watch", "workspace", "release", "saved_query", "event", "audit", "data_graph")

    async def mark(self, name):
        data = {}
        for t in self.SNAP:
            if t in ("event", "audit"):
                data[t] = (await self.store.q1(f"select coalesce(max(id), 0) as m from {t}"))["m"]
            else:
                data[t] = [dict(r) for r in await self.store.q(f"select * from {t}")]
        v = await self.store.head()
        await self.store.x("insert into admin_mark (name, version, data, at) values (%s, %s, %s, %s) on conflict (name) do update set version = excluded.version, data = excluded.data, at = excluded.at",
                           (name, v, json.dumps(data, default=str), self.clock.now()))
        return v

    async def sync_graphs(self):
        if not self.cfg.graph_prefixes:
            return
        h = await self.store.head()
        if h == self.graphs_v:
            return
        for r in await self.store.q("select distinct unnest(graphs) as k from vmeta where version > %s", (self.graphs_v or 0,)):
            if r["k"] not in self.cfg.graphs and self.cfg.dynamic_key(r["k"]):
                self.cfg.add_graph(r["k"])
        self.graphs_v = h

    async def settings(self, text, person=None):
        try:
            pairs = await self.vectors.settings(text)
        except Exception as e:
            raise EngineError({"error": f"embeddings: {type(e).__name__}: {e}"[:500]})
        if person is not None and pairs and any(k == "hnsw.iterative_scan" for k, _ in pairs) and any(storemod.vis_now()):
            v = await self.store.vis_gids(person)
            cap = int(self.vectors.exact_below)
            n = (await self.store.q1(f"""select count(*) as n from (select 1 from quad_head q where q.g = any(%s)
                                         and exists (select 1 from node_vec v where v.term = q.s) limit {cap}) z""", (v,)))["n"]
            if n < cap:
                pairs = pairs + [("quadra.knn_vis", "{" + ",".join(str(int(g)) for g in v) + "}")]
        return [x for kv in pairs for x in kv], len(pairs) or None

    async def sparql_rows(self, text, version=None):
        sp, n = await self.settings(text)
        r = await self.reader.call("query", [text] + sp, schema=self.schema, union_default="1", as_of=version, settings=n)
        return [{v: row[i] for i, v in enumerate(r["vars"]) if row[i] is not None} for row in r["rows"]]

    def vis_args(self, person):
        asof, hide = VIS.get()
        if isinstance(asof, Exception):
            raise asof
        rm = self.cfg.readable_markings(person)
        ms = sorted(m for m in rm if m)
        pre = [p for p, m in self.store.prefix_markings() if m in rm]
        return {"vis": "1", "markings": " ".join(ms), "graph_prefixes": " ".join(pre), "asof": asof, "hide": " ".join(hide)}

    async def query(self, text, person, version=None, limit=None, run=None):
        lim = self.cfg.limits_for(person)
        fed = None
        if re.search(r"SERVICE", text, re.I):
            eps = await self.catalog.endpoints() if self.catalog.on else {}
            eps.update({u: {} for u in (self.cfg.raw.get("federation") or {}).get("endpoints", [])})
            try:
                text, fed = await federate.rewrite(text, set(eps), self.catalog.peer_token, timeout=lim["timeout_ms"] / 1000)
            except federate.FederationError as e:
                raise EngineError({"error": str(e)})
            version_cache = False
        else:
            version_cache = True
        await self.sync_graphs()
        vis = self.vis_args(person)
        key = hashlib.sha256(f"{text}\0{version}\0{json.dumps(vis, sort_keys=True)}\0{limit}".encode()).hexdigest()
        if version is not None and version_cache and key in self.cache:
            return self.cache[key]
        await self.store.sync_graph_meta()
        sp, n = await self.settings(text, person)
        t0 = time.perf_counter()
        r = await self.reader.call("query", [text] + sp, run=run, schema=self.schema, union_default="1", as_of=version, settings=n, **vis,
                                   limit=limit or lim["page_rows"], timeout_ms=lim["timeout_ms"], max_patterns=lim["max_patterns"],
                                   max_cost=lim.get("max_cost") or None, base=self.cfg.instance.get("base_iri", ""))
        r["ms"] = round((time.perf_counter() - t0) * 1000)
        if fed is not None:
            r["services"] = fed
        if version is not None and version_cache:
            self.cache[key] = r
        return r

    async def rewrite(self, text, lim):
        if not re.search(r"SERVICE", text, re.I):
            return text, None
        eps = await self.catalog.endpoints() if self.catalog.on else {}
        eps.update({u: {} for u in (self.cfg.raw.get("federation") or {}).get("endpoints", [])})
        try:
            return await federate.rewrite(text, set(eps), self.catalog.peer_token, timeout=lim["timeout_ms"] / 1000)
        except federate.FederationError as e:
            raise EngineError({"error": str(e)})

    async def stream(self, text, person, version=None, batch=2000):
        lim = self.cfg.limits_for(person)
        text, _ = await self.rewrite(text, lim)
        await self.sync_graphs()
        vis = self.vis_args(person)
        await self.store.sync_graph_meta()
        sp, n = await self.settings(text, person)
        plan = await self.reader.call("query", [text] + sp, schema=self.schema, union_default="1", as_of=version, plan="1", settings=n, **vis,
                                      timeout_ms=lim["timeout_ms"], max_patterns=lim["max_patterns"], max_cost=lim.get("max_cost") or None,
                                      base=self.cfg.instance.get("base_iri", ""))

        async def rows():
            async with self.rpool.connection() as c:
                async with c.transaction():
                    await self.session_for(c, plan, sp)
                    await c.execute("set local join_collapse_limit = 1")
                    await c.execute(f"set local statement_timeout = {int(lim['timeout_ms'])}")
                    async with c.cursor(name="sparql_stream", row_factory=tuple_row) as cur:
                        cur.itersize = batch
                        await cur.execute(plan["sql"])
                        while True:
                            part = await cur.fetchmany(batch)
                            if not part:
                                break
                            yield part
        return plan, rows()


    async def session_for(self, c, plan, sp):
        await c.execute("delete from pg_temp.sp_qterm")
        qt = plan.get("qterms") or []
        if qt:
            await c.execute("""insert into pg_temp.sp_qterm (id, kind, lex, dt, lang, h)
                               select z.id::bigint, z.k::smallint, z.lex, z.dt, z.lang, sp_hash(z.k::int, z.lex, z.dt, z.lang)
                               from unnest(%s::text[], %s::text[], %s::text[], %s::text[], %s::text[]) z(id, k, lex, dt, lang)""",
                            [[r[i] for r in qt] for i in range(5)])
            await c.execute("select setval('pg_temp.sp_qterm_seq', %s)", (max(int(r[0]) for r in qt) - vectors_mod.RO_BASE,))
        for i in range(0, len(sp), 2):
            await c.execute("select set_config(%s, %s, true)", (sp[i], sp[i + 1]))

    async def explain(self, text, person, version=None, analyze=False):
        lim = self.cfg.limits_for(person)
        text, _ = await self.rewrite(text, lim)
        await self.sync_graphs()
        vis = self.vis_args(person)
        await self.store.sync_graph_meta()
        sp, n = await self.settings(text, person)
        plan = await self.reader.call("query", [text] + sp, schema=self.schema, union_default="1", as_of=version, plan="1", settings=n, **vis,
                                      timeout_ms=lim["timeout_ms"], max_patterns=lim["max_patterns"], base=self.cfg.instance.get("base_iri", ""))
        async with self.rpool.connection() as c:
            async with c.transaction():
                await self.session_for(c, plan, sp)
                await c.execute("set local join_collapse_limit = 1")
                await c.execute(f"set local statement_timeout = {int(lim['timeout_ms'])}")
                cur = await c.execute(("explain (analyze, buffers) " if analyze else "explain ") + plan["sql"])
                lines = [r["QUERY PLAN"] for r in await cur.fetchall()]
                who = await (await c.execute("select current_user as user, current_setting('transaction_read_only') = 'on' as read_only")).fetchone()
        return {"sql": plan["sql"], "plan": lines, "cost": plan.get("cost"), "user": who["user"], "read_only": who["read_only"]}


VIS = storemod.VIS
VIS_KEY = re.compile(r"[^\s,]+")


def vis_time(v):
    v = (v or "").strip()
    if not v:
        return None
    try:
        t = dt.datetime.fromisoformat(v.replace("Z", "+00:00"))
    except ValueError:
        raise Rejected(f"asof must be an ISO 8601 date or time, not {v[:60]}")
    if t.tzinfo is None:
        t = t.replace(tzinfo=dt.timezone.utc)
    return t.isoformat()


def vis_keys(v):
    return tuple(VIS_KEY.findall(v or ""))


def request_vis(headers, params=None):
    params = params or {}
    asof = vis_time(headers.get("x-quadra-asof")) or vis_time(params.get("asof"))
    hide = tuple(sorted(set(vis_keys(headers.get("x-quadra-hide")) + vis_keys(params.get("hide")))))
    return asof, hide


ROUTE_GROUPS = [("session", ("/api/session", "/api/me", "/api/auth", "/api/login", "/api/logout", "/api/setup", "/api/index/status")),
                ("sparql", ("/sparql", "/api/query", "/api/typed-query")), ("graph", ("/api/graph/",)), ("search", ("/api/search",)),
                ("similar", ("/api/similar",)), ("facts", ("/api/terms/facts",)), ("terms", ("/api/terms", "/api/resolve", "/api/impact")),
                ("schema", ("/api/schema", "/api/ontology", "/api/graphs", "/api/catalog", "/api/deprecations", "/api/config")),
                ("vectors", ("/api/vectors", "/api/embeddings", "/api/imports")),
                ("changes", ("/api/changesets", "/api/validate", "/api/comments", "/api/watch", "/api/events", "/api/workspaces", "/api/rules",
                             "/api/queries", "/api/artifacts", "/api/load")),
                ("versions", ("/api/versions", "/api/diff", "/api/releases")),
                ("admin", ("/api/admin", "/api/audit", "/api/users", "/api/tokens", "/api/roles", "/api/sessions"))]
CUT_ROUTES = {"/api/session", "/api/me", "/api/auth", "/api/index/status", "/sparql", "/api/query", "/api/query/explain", "/api/query/cancel",
              "/api/typed-query", "/api/search", "/api/similar", "/api/terms", "/api/terms/facts", "/api/terms/preview", "/api/terms/thread",
              "/api/terms/count", "/api/graph/node", "/api/graph/nb", "/api/graph/reach", "/api/graph/uses", "/api/schema", "/api/ontology", "/api/embeddings", "/api/config"}


def route_group(path):
    if path == "/api/queries":
        return "sparql"
    for g, ps in ROUTE_GROUPS:
        for x in ps:
            if path == x or path.startswith(x if x.endswith("/") else x + "/"):
                return g
    return "other"


def route_gate(cfg, p, path, method, vis):
    g = route_group(path)
    if g == "session":
        return None
    role = cfg.role_of(p)
    rs = ([cfg.roles.get(r) or {} for r in (p.get("roles") or [])] or [{}]) if p.get("_user") else [role]
    allow = None if any(not isinstance(r.get("routes"), list) for r in rs) else {x for r in rs for x in r["routes"]}
    if allow is not None and g not in allow:
        return f"this token may not call {path} (route group {g})", 403
    asof, hide = vis
    if isinstance(asof, Exception):
        return None
    if not asof and any(r.get("asof") == "required" for r in rs):
        return "this token must send X-Quadra-Asof", 400
    if (asof or hide) and not (path in CUT_ROUTES or (path == "/api/queries" and method == "GET")):
        return f"{path} does not apply X-Quadra-Asof or X-Quadra-Hide; call it without them", 400
    return None


def j(data, status=200, headers=None):
    return Response(json.dumps(data, default=str), status_code=status, media_type="application/json", headers=headers)


def err(msg, status=400, **extra):
    return j(dict({"error": msg}, **extra), status)


def make(app: App):
    cfg = app.cfg

    async def who(req: Request):
        p, ck = await app.auth.identify(req)
        if not p:
            return None
        if ck and not app.auth.csrf_ok(req, ck) and req.url.path not in ("/api/login", "/api/logout"):
            req.state.auth_err = ("CSRF token missing or wrong", 403)
            return None
        req.state.csrf = authmod.csrf_for(ck) if ck else None
        try:
            VIS.set(request_vis(req.headers, req.query_params if req.url.path == "/sparql" else None))
        except Rejected as e:
            VIS.set((e, ()))
        storemod.GIDS.set({})
        g = route_gate(cfg, p, req.url.path, req.method, VIS.get())
        if g:
            req.state.auth_err = g
            return None
        p = dict(p)
        if cfg.kind_of(p) == "agent":
            p["_model"] = req.headers.get("x-onto-model")
            p["_prompt_hash"] = req.headers.get("x-onto-prompt-hash")
        return p

    def unauth(req):
        return err(*getattr(req.state, "auth_err", ("sign in required", 401)))

    async def audit(p, action, target="", result="ok", error="", rule=None, detail=""):
        await app.store.x("""insert into audit (at, person, kind, model, prompt_hash, action, target, base_version, result, error, rule, detail)
                             values (%s, %s, %s, %s, %s, %s, %s, (select max(id) from version), %s, %s, %s, %s)""",
                          (app.clock.now(), p["id"] if p else "", cfg.kind_of(p) if p else "", (p or {}).get("_model"), (p or {}).get("_prompt_hash"),
                           action, str(target), result, error[:500], rule, detail[:2000]))

    def authed(fn, action=None):
        def names(req):
            a = action
            t = req.path_params.get("id", "")
            if a == "changeset":
                a = "changeset." + req.path_params.get("act", "")
            if a and a.startswith("token."):
                t = f"token:{t}" if t else ""
            elif t and str(t).isdigit() and not a.startswith("user."):
                t = f"CS-{t}"
            return a, getattr(req.state, "audit_target", t)

        async def h(req: Request):
            p = await who(req)
            if not p:
                return unauth(req)
            try:
                out = await fn(req, p)
                if action:
                    a, t = names(req)
                    await audit(p, a, t, "ok", rule=getattr(req.state, "audit_rule", None), detail=getattr(req.state, "audit_detail", ""))
                return out
            except Rejected as e:
                if action:
                    a, t = names(req)
                    await audit(p, a, t, "rejected", str(e), rule=",".join((e.extra or {}).get("rules") or []) or None)
                return err(str(e), e.status, **e.extra)
            except EngineError as e:
                if action:
                    a, t = names(req)
                    await audit(p, a, t, "error", str(e))
                return err(str(e), 400, **{k: v for k, v in e.body.items() if k != "error"})
        return h

    async def body(req):
        try:
            b = await req.json()
        except Exception:
            return {}
        return b if isinstance(b, dict) else {}

    def person_view(p):
        return {"id": p["id"], "name": p.get("name", p["id"]), "title": p.get("title", ""), "role": p.get("role"), "roles": authmod.roles_of(p),
                "admin": bool(p.get("admin")), "kind": cfg.kind_of(p), "groups": p.get("groups", []), "group_labels": [cfg.group_label(g) for g in p.get("groups", [])],
                "board": cfg.board in p.get("groups", []), "can": cfg.role_of(p).get("can", []) + (["approve"] if cfg.board in p.get("groups", []) else [])}

    async def session(req, p):
        head = await app.store.head()
        return j({"person": person_view(p), "instance": cfg.public(), "head": head, "now": app.clock.now().isoformat(), "mcp": cfg.mcp_for(p),
                  "counts": await counts(p), "auth": app.auth.mode, "source": app.auth.mode_source, "csrf": req.state.csrf})

    def needs_me_sql(p):
        if cfg.kind_of(p) == "agent":
            return ("""status = 'proposed' and author <> %s and action <> 'setRule' and exists (select 1 from jsonb_array_elements(required) x
                       cross join lateral jsonb_array_elements_text(coalesce(x->'rules', '[]'::jsonb)) rr
                       join approval_rule ar on rr = 'R-' || lpad(ar.id::text, 3, '0')
                       where ar.active and ar.agent_approvers && %s::text[])""", [p["id"], [p["id"], p.get("role") or "", "*"]])
        return ("status = 'proposed' and author <> %s and exists (select 1 from jsonb_array_elements(required) x where x->>'group' = any(%s))",
                [p["id"], list(p.get("groups", []))])

    async def counts(p):
        f, fa = needs_me_sql(p)
        nm, nmc = await app.store.count_cap(f"select 1 from cs where status = 'proposed' and {f}", fa)
        ncs, ncsc = await app.store.count_cap("select 1 from cs", None)
        nws, nwsc = await app.store.count_cap("select 1 from workspace", None)
        npr, nprc = await app.store.count_cap("select 1 from cs where status in ('proposed', 'approved') and action = 'promote'", None)
        dn, dcap = await app.store.count_cap("select 1 from ix where status = 'deprecated' and marking = any(%s)", (list(cfg.readable_markings(p)),))
        nr = await app.store.q1("select count(*) as n from approval_rule where active")
        return {"rules": nr["n"], "needs_me": nm, "needs_me_capped": nmc, "changesets": ncs, "changesets_capped": ncsc, "workspaces": nws, "workspaces_capped": nwsc,
                "promotions": npr, "promotions_capped": nprc, "deprecations": dn, "deprecations_capped": dcap}

    async def fixtures(req):
        if not cfg.dev.get("fixture_logins"):
            return err("not found", 404)
        return j([{"id": p["id"], "name": p.get("name", p["id"]), "title": p.get("title", ""), "kind": cfg.kind_of(p), "token": p["token"]}
                  for p in cfg.people.values() if p.get("token") and cfg.kind_of(p) == "human"])

    def admin_only(p):
        if not cfg.can(p, "users"):
            raise Rejected("this needs the admin role", 403)

    def session_cookie(req, r, tok):
        r.set_cookie(authmod.SESSION_COOKIE, tok, max_age=int(app.auth.max.total_seconds()), path="/", httponly=True, samesite="strict",
                     secure=app.auth.secure(req))
        r.delete_cookie(authmod.FIXTURE_COOKIE, path="/")

    def agent(req):
        return "".join(c if " " <= c <= "~" else "?" for c in req.headers.get("user-agent", ""))[:authmod.MAX_AGENT]

    def paging(req):
        try:
            size = int(req.query_params.get("size") or 50)
            page = int(req.query_params.get("page") or 1)
            off = req.query_params.get("offset")
            off = int(off) if off not in (None, "") else None
        except ValueError:
            raise Rejected("page, size and offset must be numbers", 400)
        size = min(max(size, 1), 200)
        if off is not None:
            off = max(off, 0)
            page = off // size + 1
        else:
            page = max(page, 1)
            off = (page - 1) * size
        return page, size, off

    def clear_session(r):
        r.delete_cookie(authmod.SESSION_COOKIE, path="/")
        return r

    async def auth_info(req):
        await app.auth.refresh()
        out = {"mode": app.auth.mode, "source": app.auth.mode_source, "switchable": app.auth.switchable, "password": app.auth.mode == "users",
               "fixture_logins": app.auth.fixtures and app.auth.mode == "users", "setup": await app.auth.setup_open(), "policy": app.auth.policy()}
        p, ck = await app.auth.identify(req)
        if p and cfg.can(p, "users"):
            w, a = app.auth.live_sql()
            r = await app.store.q1(f"""select (select count(*) from auth_user) as users,
                                      (select count(*) from auth_user where not disabled and kind = 'human' and %s = any(roles)) as admins,
                                      (select count(*) from auth_session where {w}) as sessions""", [authmod.ADMIN] + a)
            out.update(listen=dict(app.listen, https=app.auth.secure(req)), users=r["users"], admins=r["admins"], sessions=r["sessions"])
        return j(out)

    async def auth_mode(req, p):
        admin_only(p)
        b = await body(req)
        m = b.get("mode")
        req.state.audit_target = m if isinstance(m, str) else ""
        was, u, ended = await app.auth.set_mode(m, b.get("admin"), p["id"])
        req.state.audit_detail = f"mode: {was} -> {m}" + (f"; first admin: {u['id']}" if u else "") + (f"; sessions ended: {ended}" if ended else "")
        out = {"ok": True, "mode": m, "source": app.auth.mode_source, "sessions_ended": ended}
        if u:
            p2, tok = await app.auth.open_session(u, app.auth.ip(req), agent(req))
            out.update(person=person_view(p2), csrf=authmod.csrf_for(tok))
            r = j(out)
            session_cookie(req, r, tok)
            return r
        r = j(out)
        return clear_session(r) if m == "none" else r

    async def auth_policy(req, p):
        admin_only(p)
        pol, detail = await app.auth.set_policy(await body(req))
        req.state.audit_detail = detail
        return j({"policy": pol})

    async def list_sessions(req, uid, current):
        page, size, off = paging(req)
        total, items = await app.auth.sessions(uid, current, page, size)
        return j({"total": total, "page": page, "size": size, "offset": off, "items": items})

    async def me_sessions(req, p):
        if not p.get("_user"):
            return j({"total": 0, "page": 1, "size": 50, "offset": 0, "items": []})
        return await list_sessions(req, p["id"], p.get("_session"))

    async def me_sessions_end(req, p):
        if not p.get("_user"):
            raise Rejected("this identity has no user account", 400)
        n = await app.auth.end_sessions(p["id"], p.get("_session"))
        req.state.audit_target = p["id"]
        req.state.audit_detail = f"sessions ended: {n}"
        return j({"ok": True, "ended": n})

    async def user_sessions(req, p):
        uid = req.path_params["id"]
        if uid != p["id"]:
            admin_only(p)
        await app.auth.get(uid)
        return await list_sessions(req, uid, p.get("_session"))

    async def user_sessions_end(req, p):
        admin_only(p)
        uid = req.path_params["id"]
        await app.auth.get(uid)
        n = await app.auth.end_sessions(uid, p.get("_session") if uid == p["id"] else None)
        req.state.audit_detail = f"sessions ended: {n}"
        return j({"ok": True, "ended": n})

    async def session_end(req, p):
        sid = req.path_params["id"]
        req.state.audit_target = f"session:{sid}"
        owner, h = await app.auth.end_session(sid, None if cfg.can(p, "users") else p["id"])
        req.state.audit_detail = f"user: {owner}"
        r = j({"ok": True, "current": h == p.get("_session")})
        return clear_session(r) if h == p.get("_session") else r

    async def user_unlock(req, p):
        admin_only(p)
        uid = req.path_params["id"]
        await app.auth.unlock(uid)
        return j(authmod.user_view(await app.auth.get(uid), await app.auth.locked_user(uid)))

    async def setup(req):
        b = await body(req)
        await app.auth.refresh()
        try:
            p, tok = await app.auth.setup(b, app.auth.ip(req), agent(req))
        except Rejected as e:
            await audit(None, "auth.setup", str(b.get("username") or "")[:200], "rejected", str(e))
            return err(str(e), e.status)
        await audit(p, "auth.setup", p["id"])
        r = j({"ok": True, "person": person_view(p), "csrf": authmod.csrf_for(tok)}, 201)
        session_cookie(req, r, tok)
        return r

    async def login(req):
        b = await body(req)
        await app.auth.refresh()
        if app.auth.mode == "none":
            return err("sign-in is off: auth mode is none", 400)
        if "username" not in b and b.get("id") is not None:
            if not app.auth.fixtures:
                return err("not found", 404)
            p = cfg.people.get(b.get("id"))
            if not p:
                return err("unknown person", 404)
            if cfg.kind_of(p) != "human":
                return err(f"{cfg.kind_of(p)} identities use their token over REST or MCP", 403)
            r = j({"ok": True, "token": p["token"], "csrf": authmod.csrf_for(p["token"])})
            r.set_cookie(authmod.FIXTURE_COOKIE, p["token"], path="/", httponly=True, samesite="strict", secure=app.auth.secure(req))
            r.delete_cookie(authmod.SESSION_COOKIE, path="/")
            return r
        username = b.get("username")
        pw = b.get("password")
        if not isinstance(username, str) or not username.strip() or not isinstance(pw, str) or not pw:
            return err("username and password required", 400)
        username = username.strip().lower()[:200]
        res, why = await app.auth.login(username, pw, app.auth.ip(req), agent(req))
        if not res:
            left, until = await app.auth.failures(username, app.auth.ip(req))
            if why == "locked":
                await audit(None, "auth.login", username, "rejected", "too many failed sign-ins")
                return err("too many failed sign-ins; try again later", 429, unlocks_at=authmod.iso(until))
            await audit(None, "auth.login", username, "rejected", "wrong username or password")
            return err("wrong username or password", 401, attempts_left=left)
        p, tok = res
        await audit(p, "auth.login", username)
        r = j({"ok": True, "person": person_view(p), "csrf": authmod.csrf_for(tok)})
        session_cookie(req, r, tok)
        return r

    async def logout(req):
        p, ck = await app.auth.identify(req)
        if p and p.get("_session"):
            await app.auth.logout(p)
            await audit(p, "auth.logout", p["id"])
        r = j({"ok": True})
        r.delete_cookie(authmod.SESSION_COOKIE, path="/")
        r.delete_cookie(authmod.FIXTURE_COOKIE, path="/")
        return r

    async def me(req, p):
        out = {"person": person_view(p), "auth": app.auth.mode, "via": p.get("_via"), "csrf": req.state.csrf}
        if p.get("_session_expires"):
            out["session_expires"] = authmod.iso(p["_session_expires"])
        return j(out)

    async def me_password(req, p):
        if not p.get("_user"):
            raise Rejected("this identity has no user account", 400)
        b = await body(req)
        cur, new = b.get("current"), b.get("password")
        if not isinstance(cur, str) or not isinstance(new, str):
            raise Rejected("current and password required", 400)
        u = await app.auth.get(p["id"])
        if await app.auth.locked_user(p["id"]):
            raise Rejected("too many failed sign-ins; try again later", 429, {"unlocks_at": authmod.iso((await app.auth.failures(p["id"], ""))[1])})
        if not authmod.verify_password(u["password"], cur if len(cur) <= authmod.MAX_PASSWORD else ""):
            await app.store.x("insert into auth_attempt (at, username, ip, ok) values (%s, %s, %s, false)", (app.clock.now(), p["id"], app.auth.ip(req)))
            raise Rejected("current password is wrong", 403)
        await app.auth.set_password(p["id"], new, keep_session=p.get("_session"))
        return j({"ok": True})

    async def roles_ep(req, p):
        rs = [{"id": k, "kind": (v or {}).get("kind", "human"), "can": list((v or {}).get("can") or [])} for k, v in cfg.roles.items()]
        rs.append({"id": authmod.ADMIN, "kind": "human", "can": list(authmod.ADMIN_CAN)})
        return j({"roles": rs, "groups": [{"id": k, "label": cfg.group_label(k)} for k in cfg.groups]})

    async def users_list(req, p):
        admin_only(p)
        w, a = ["true"], []
        q = (req.query_params.get("q") or "").strip().lower()
        if q:
            w.append("(u.id like %s or lower(u.name) like %s)")
            a += [f"%{q}%", f"%{q}%"]
        k = req.query_params.get("kind")
        if k:
            w.append("u.kind = %s")
            a.append(k)
        rl = req.query_params.get("role")
        rw, ra = (["%s = any(roles)"], [rl]) if rl else ([], [])
        st = req.query_params.get("state") or ""
        states = {"": "true", "active": "not disabled and not locked", "locked": "not disabled and locked", "disabled": "disabled"}
        if st not in states:
            raise Rejected("state must be active, locked or disabled", 400)
        page, size, off = paging(req)
        now = app.clock.now()
        base = f"""with b as (select u.*, (select count(*) from auth_attempt t where t.username = u.id and not t.ok and t.at > greatest(%s,
                     coalesce((select max(o.at) from auth_attempt o where o.username = u.id and o.ok), '-infinity'), coalesce(u.unlocked, '-infinity'))) >= %s as locked
                     from auth_user u where {' and '.join(w)})"""
        ba = [now - app.auth.lock_win, app.auth.lock_n] + a
        rws = " and ".join(rw) or "true"
        cs = await app.store.q1(f"""{base} select count(*) as n_all, count(*) filter (where not disabled and not locked) as active,
                                   count(*) filter (where not disabled and locked) as locked, count(*) filter (where disabled) as disabled from b where {rws}""", ba + ra)
        rc = await app.store.q(f"{base} select r, count(*) as n from b, unnest(b.roles) r where {states[st]} group by r", ba)
        wh = f"{states[st]} and {rws}"
        total = cs["n_all" if not st else st]
        rows = await app.store.q(f"{base} select * from b where {wh} order by id limit %s offset %s", ba + ra + [size, off])
        sw, sa = app.auth.live_sql()
        sess = {r["user_id"]: r["n"] for r in await app.store.q(f"select user_id, count(*) as n from auth_session where user_id = any(%s) and {sw} group by user_id",
                                                               [[u["id"] for u in rows]] + sa)} if rows else {}
        items = [dict(authmod.user_view(u, u["locked"]), sessions=sess.get(u["id"], 0)) for u in rows]
        return j({"total": total, "page": page, "size": size, "offset": off, "counts": {"all": cs["n_all"], "active": cs["active"], "locked": cs["locked"], "disabled": cs["disabled"]},
                  "roles": {r["r"]: r["n"] for r in rc}, "items": items})

    async def users_create(req, p):
        admin_only(p)
        b = await body(req)
        u = await app.auth.create(b, p["id"])
        req.state.audit_target = u["id"]
        req.state.audit_detail = f"kind: {u['kind']}; roles: {','.join(u['roles'])}; groups: {','.join(u['groups'])}"
        return j(authmod.user_view(u), 201)

    async def users_get(req, p):
        uid = req.path_params["id"]
        if uid != p["id"]:
            admin_only(p)
        u = await app.auth.get(uid)
        return j(authmod.user_view(u, await app.auth.locked_user(uid)))

    async def users_update(req, p):
        admin_only(p)
        uid = req.path_params["id"]
        u, detail = await app.auth.update(uid, await body(req), p)
        req.state.audit_detail = detail
        return j(authmod.user_view(u, await app.auth.locked_user(uid)))

    async def users_password(req, p):
        admin_only(p)
        b = await body(req)
        await app.auth.set_password(req.path_params["id"], b.get("password"))
        return j({"ok": True})

    async def tokens_list(req, p):
        uid = req.query_params.get("user") or p["id"]
        if uid != p["id"]:
            admin_only(p)
        w, a = ["user_id = %s"], [uid]
        st = req.query_params.get("state")
        if st == "active":
            w.append("revoked is null and (expires is null or expires > %s)")
            a.append(app.clock.now())
        try:
            page = max(1, int(req.query_params.get("page") or 1))
        except ValueError:
            raise Rejected("page must be a number", 400)
        wh = " and ".join(w)
        total = (await app.store.q1(f"select count(*) as n from auth_token where {wh}", a))["n"]
        rows = await app.store.q(f"select * from auth_token where {wh} order by id desc limit 50 offset %s", a + [(page - 1) * 50])
        return j({"total": total, "page": page, "items": [authmod.token_view(t) for t in rows]})

    async def tokens_issue(req, p):
        b = await body(req)
        owner = b.get("user") or p["id"]
        if not isinstance(owner, str):
            raise Rejected("user must be a user id", 400)
        if owner != p["id"]:
            admin_only(p)
        u = await app.auth.get(owner)
        if u["disabled"]:
            raise Rejected(f"user {owner} is disabled", 409)
        limit = list(u["roles"]) if owner != p["id"] else [r for r in authmod.roles_of(p) if r in u["roles"]]
        want = b.get("roles")
        if want is None:
            want = [r for r in limit if r != authmod.ADMIN]
        if not isinstance(want, list) or not all(isinstance(r, str) for r in want):
            raise Rejected("roles must be a list of role names", 400)
        for r in want:
            if r not in limit:
                raise Rejected(f"role {r} is not held by {owner}" if r not in u["roles"] else f"role {r} is outside this sign-in's roles", 403)
        t, tok = await app.auth.issue_token(owner, b.get("name"), list(dict.fromkeys(want)), b.get("expires_days"), p["id"])
        req.state.audit_target = f"token:{t['id']}"
        req.state.audit_detail = f"user: {owner}; roles: {','.join(t['roles'])}"
        return j(dict(authmod.token_view(t), token=tok), 201)

    async def tokens_revoke(req, p):
        tid = req.path_params["id"]
        if not str(tid).isdigit():
            raise Rejected(f"unknown token {tid}", 404)
        t = await app.store.q1("select * from auth_token where id = %s", (int(tid),))
        if not t:
            raise Rejected(f"unknown token {tid}", 404)
        if t["user_id"] != p["id"]:
            admin_only(p)
        if not t["revoked"]:
            t = await app.store.q1("update auth_token set revoked = %s where id = %s returning *", (app.clock.now(), int(tid)))
        req.state.audit_target = f"token:{tid}"
        return j(authmod.token_view(t))

    def ver(req):
        v = req.query_params.get("version")
        if v in (None, "", "latest", "head"):
            return None
        if v.isdigit():
            return int(v)
        return v

    async def resolve_version(v):
        if v is None or isinstance(v, int):
            return v
        r = await app.store.q1("select version from release where name = %s", (v,))
        if not r:
            raise Rejected(f"unknown version or release {v}", 404)
        return r["version"]

    def lst(req, k):
        return [x for x in req.query_params.getlist(k) if x]

    async def search(req, p):
        f = {"q": req.query_params.get("q", ""), "type": lst(req, "type"), **{k: req.query_params.getlist(k) for k in ("prefix", "status", "owner", "graph")}}
        page = max(1, int(req.query_params.get("page", "1")))
        size = min(200, int(req.query_params.get("size", cfg.limits.get("search_page", 50))))
        r = await app.store.search(f, p, page, size, req.query_params.get("sort", "relevance"))
        if app.store.ix["full"]:
            r = dict(r, index="rebuilding")
        return j(r)

    async def similar(req, p):
        return j(await app.store.similar(req.query_params.get("text", ""), p, int(req.query_params.get("limit", "10"))))

    def term_iri(req):
        iri = req.query_params.get("iri", "")
        if ":" in iri and not iri.startswith(("urn:", "http:", "https:")):
            iri = cfg.prefixes.expand(iri)
        return iri

    async def term_or_redirect(iri, t):
        if not t:
            r = await app.store.resolve(iri)
            if r["iri"] != iri:
                return j({"redirect": r})
            return err("not found", 404)
        if t.get("forbidden"):
            return err("restricted", 403)
        return None

    async def watching(iri, p):
        return bool(await app.store.q1("select 1 as x from watch where person = %s and target = %s", (p["id"], iri)))

    async def term(req, p):
        iri = term_iri(req)
        v = await resolve_version(ver(req))
        t = await app.store.term(iri, p, v, size=min(200, int(req.query_params.get("size", "50"))))
        bad = await term_or_redirect(iri, t)
        if bad:
            return bad
        oc = None if any(storemod.vis_now()) else await app.store.q1("""with m as materialized (select id, status from cs where subjects @> array[%s])
                                   select id from m where status in ('proposed', 'approved') order by id desc limit 1""", (iri,))
        t["open_changeset"] = await app.changes.card(oc["id"]) if oc else None
        t["watching"] = await watching(iri, p)
        t["link"] = (await app.links.resolve([iri], p, v)).get(iri)
        return j(t)

    async def term_preview(req, p):
        iri = term_iri(req)
        t = await app.store.preview(iri, p, await resolve_version(ver(req)))
        bad = await term_or_redirect(iri, t)
        if bad:
            return bad
        t["watching"] = await watching(iri, p)
        return j(t)

    def source_preds():
        return [terms.DERIVED] + list(cfg.raw.get("source_predicates") or ["https://example.org/lifecycle/referencesDoc"])

    async def facts(req, p):
        v = await resolve_version(ver(req))
        kind = req.query_params.get("set")
        preds = source_preds() if kind == "sources" else app.store.SKOS_MATCH if kind == "mappings" else (lst(req, "pred") or None)
        r = await app.store.facts(term_iri(req), p, v, req.query_params.get("dir", "out"), preds,
                                  req.query_params.get("after"), min(500, int(req.query_params.get("size", "50"))))
        if kind == "sources":
            await app.links.attach(r["items"], p, v)
        return j(r)

    async def history(req, p):
        return j(await app.store.history(term_iri(req), req.query_params.get("before"), min(200, int(req.query_params.get("size", "50")))))

    async def resolve(req, p):
        return j(await app.store.resolve(req.query_params["iri"], await resolve_version(ver(req))))

    async def term_changesets(req, p):
        iri = term_iri(req)
        size = min(200, int(req.query_params.get("size", "50")))
        before = req.query_params.get("before")
        rows = await app.store.q("""with m as materialized (select id from cs where subjects @> array[%s] and id < %s)
                                    select c.id, c.title, c.status, c.author, c.action, c.updated from cs c join (select id from m order by id desc limit %s) z using (id)
                                    order by c.id desc""", (iri, int(before) if before else storemod.VMAX, size + 1))
        nxt = rows[size - 1]["id"] if len(rows) > size else None
        return j({"items": [{"ref": ref(r["id"]), "id": r["id"], "title": r["title"], "status": r["status"], "action": r["action"],
                             "author": r["author"], "author_name": (cfg.people.get(r["author"]) or {}).get("name", r["author"]),
                             "updated": r["updated"].isoformat()} for r in rows[:size]], "next": nxt})

    def cur_dec(s):
        if not s:
            return {}
        try:
            return json.loads(base64.urlsafe_b64decode(s.encode() + b"==").decode())
        except ValueError:
            return {}

    def cur_enc(d):
        return base64.urlsafe_b64encode(json.dumps(d, separators=(",", ":")).encode()).decode().rstrip("=")

    async def consumers_page(iri, p, after=None, scan=500, size=200):
        t = await app.store.tid(iri)
        gids = await app.store.readable_gids(p)
        cur = cur_dec(after)
        nxt = {}
        consumers = []
        if t is None:
            return consumers, None
        ty = await app.store.tid(terms.RDF_TYPE)
        dl = {k: ck for k, ck in cfg.consumers.items() if ck.get("adapter") == "data-links"}
        if dl and ty is not None:
            cands = []
            for d, col, other, keys in (("o", "s", "o", ("p", "o", "g")), ("i", "o", "s", ("s", "p", "g"))):
                c = cur.get(d)
                if c == "-":
                    nxt[d] = "-"
                    continue
                w, a = f"q.{col} = %s and q.g = any(%s)", [t, gids]
                if c:
                    w += f" and ({', '.join('q.' + k for k in keys)}) > (%s, %s, %s)"
                    a += [int(x) for x in c.split(".")]
                kl = ", ".join("q." + k for k in keys)
                rows = await app.store.q(f"select q.{other} as x, array[{kl}] as k from quad_head q where {w} order by {kl} limit %s", a + [scan + 1])
                if len(rows) > scan:
                    rows = rows[:scan]
                    nxt[d] = ".".join(str(x) for x in rows[-1]["k"])
                else:
                    nxt[d] = "-"
                cands += [r["x"] for r in rows]
            cids = {k: await app.store.tid(ck.get("class", "")) for k, ck in dl.items()}
            cids = {k: v for k, v in cids.items() if v is not None}
            if cands and cids:
                rows = await app.store.q("""select distinct x.id, t.lex, k.c from unnest(%s::bigint[]) x(id) cross join unnest(%s::bigint[]) k(c)
                                            join term t on t.id = x.id
                                            where exists (select 1 from quad_head y where y.s = x.id and y.p = %s and y.o = k.c) order by t.lex limit %s""",
                                         (list(set(cands)), list(cids.values()), ty, size))
                by = {v: k for k, v in cids.items()}
                for r in rows:
                    k = by[r["c"]]
                    consumers.append({"kind": k, "label": dl[k].get("label", k), "iri": r["lex"], "qname": cfg.prefixes.qname(r["lex"]), "name": None})
        for k, ck in cfg.consumers.items():
            if ck.get("adapter") == "derived-graph":
                c = cur.get("d:" + k)
                g = cfg.graphs.get(ck.get("graph", ""))
                gi = await app.store.tid(g["iri"]) if g else None
                if c == "-" or gi is None:
                    nxt["d:" + k] = "-"
                    continue
                rows = await app.store.q("select distinct q.s, sp_ntid(q.s) as nt from quad_head q where q.o = %s and q.g = %s and q.s > %s order by q.s limit %s",
                                         (t, gi, int(c or -1), size + 1))
                nxt["d:" + k] = str(rows[size - 1]["s"]) if len(rows) > size else "-"
                for r in rows[:size]:
                    consumers.append({"kind": k, "label": ck.get("label", k), "iri": r["nt"][1:-1], "qname": cfg.prefixes.short(r["nt"]), "name": None})
            elif ck.get("adapter") == "git-scan" and not after:
                root = os.path.expanduser(ck.get("path", ""))
                if os.path.isdir(root):
                    qn = cfg.prefixes.qname(iri)
                    for h in await git_grep(root, ck.get("globs", ["*"]), [iri] + ([qn] if qn else [])):
                        consumers.append({"kind": k, "label": ck.get("label", k), "iri": None, "name": h})
        lab = await app.store.labels([c["iri"] for c in consumers if c["iri"]])
        for c in consumers:
            if c["iri"]:
                c["name"] = lab.get(c["iri"]) or c["qname"]
        more = any(v != "-" for v in nxt.values())
        return consumers, cur_enc(nxt) if more else None

    async def consumers_count(iri, p):
        t = await app.store.tid(iri)
        if t is None:
            return 0, False
        cap = app.store.cap
        gids = await app.store.readable_gids(p)
        ty = await app.store.tid(terms.RDF_TYPE)
        n, capped = 0, False
        dl = [ck for ck in cfg.consumers.values() if ck.get("adapter") == "data-links"]
        cids = [x for x in [await app.store.tid(ck.get("class", "")) for ck in dl] if x is not None]
        if cids and ty is not None:
            r = await app.store.q1(f"""
                with o as (select q.o as x from quad_head q where q.s = %(t)s and q.g = any(%(g)s) limit {cap + 1}),
                     i as (select q.s as x from quad_head q where q.o = %(t)s and q.g = any(%(g)s) limit {cap + 1})
                select (select count(*) from o) > {cap} or (select count(*) from i) > {cap} as cut,
                       (select count(*) from (select distinct z.x, k.c from (select x from o union select x from i) z cross join unnest(%(c)s::bigint[]) k(c)
                         where exists (select 1 from quad_head y where y.s = z.x and y.p = %(ty)s and y.o = k.c)) w) as n""",
                {"t": t, "g": gids, "c": cids, "ty": ty})
            n += r["n"]
            capped = capped or r["cut"]
        for k, ck in cfg.consumers.items():
            if ck.get("adapter") == "derived-graph":
                g = cfg.graphs.get(ck.get("graph", ""))
                gi = await app.store.tid(g["iri"]) if g else None
                if gi is not None:
                    m, c = await app.store.count_cap("select distinct q.s from quad_head q where q.o = %s and q.g = %s", (t, gi))
                    n += m
                    capped = capped or c
            elif ck.get("adapter") == "git-scan":
                root = os.path.expanduser(ck.get("path", ""))
                if os.path.isdir(root):
                    qn = cfg.prefixes.qname(iri)
                    hits = await git_grep(root, ck.get("globs", ["*"]), [iri] + ([qn] if qn else []))
                    n += len(hits)
        return min(n, cap), capped or n > cap

    TAB_COUNTS = {"facts", "links", "sources", "mappings", "history", "changesets", "consumers", "comments"}

    async def term_count(req, p):
        iri = term_iri(req)
        tab = req.query_params.get("tab", "facts")
        if tab not in TAB_COUNTS:
            return err("unknown tab", 400)
        if any(storemod.vis_now()) and tab in ("changesets", "comments", "history", "consumers"):
            return err(f"the {tab} tab does not apply X-Quadra-Asof or X-Quadra-Hide", 400)
        if tab == "consumers":
            n, c = await consumers_count(iri, p)
        else:
            v = await resolve_version(ver(req))
            preds = source_preds() if tab == "sources" else app.store.SKOS_MATCH if tab == "mappings" else None
            n, c = await app.store.tab_count(iri, p, tab, v, preds)
        return j({"tab": tab, "n": n, "capped": c, "cap": app.store.cap})

    async def term_thread(req, p):
        t = await app.store.tid(term_iri(req))
        size = max(1, min(100, int(req.query_params.get("size") or 20)))
        off = max(0, int(req.query_params.get("after") or 0))
        rows = [] if t is None else await app.store.q(storemod.THREAD_SQL, {
            "t": t, "g": await app.store.readable_gids(p), "ty": await app.store.tid(terms.RDF_TYPE) or -1,
            "dp": [i for i in await app.store.tids(cfg.def_preds)], "n": size, "off": off})
        lab = await app.store.labels([r["author"][1] for r in rows if r["author"] and r["author"][0] == "1"])
        items = []
        for r in rows:
            au = r["author"]
            iri = bool(au) and au[0] == "1"
            items.append({"iri": r["iri"], "body": r["body"] or "", "author": (lab.get(au[1]) or terms.local_name(au[1])) if iri else (au[1] if au else None),
                          "author_iri": au[1] if iri else None, "created": r["created"]})
        total = rows[0]["total"] if rows else 0
        return j({"items": items, "total": total, "next": str(off + len(rows)) if off + len(rows) < total else None})

    async def term_consumers(req, p):
        items, nxt = await consumers_page(term_iri(req), p, req.query_params.get("after"))
        return j({"items": items, "next": nxt})

    async def impact_of(iri, p, after=None):
        t = await app.store.tid(iri)
        gids = await app.store.readable_gids(p)
        inc, inc_capped = await app.store.count_cap("select 1 from quad_head where o = %s and g = any(%s)", (t if t is not None else -1, gids))
        open_cs = await app.store.q("""with m as materialized (select id, status from cs where subjects @> array[%s])
                                       select c.id, c.title, c.status from cs c join (select id from m where status in ('proposed', 'approved') order by id desc limit 50) z using (id)
                                       order by c.id desc""", (iri,))
        consumers, nxt = await consumers_page(iri, p, after)
        return {"iri": iri, "incoming": inc, "incoming_capped": inc_capped, "open_changesets": [{"ref": ref(r["id"]), "id": r["id"], "title": r["title"], "status": r["status"]} for r in open_cs],
                "consumers": consumers, "next": nxt}

    async def impact(req, p):
        if req.query_params.get("changeset"):
            c = await app.changes.get_row(int(req.query_params["changeset"].replace("CS-", "")))
            if not c:
                return err("not found", 404)
            subs = [s for s in c["subjects"] if cfg.graph_key_for(s)][:20]
            out = {"changeset": ref(c["id"]), "consumers": [], "open_changesets": [], "incoming": 0}
            seen = set()
            for s in subs:
                im = await impact_of(s, p)
                out["incoming"] += im["incoming"]
                out["incoming_capped"] = out.get("incoming_capped") or im["incoming_capped"]
                out["consumers_more"] = out.get("consumers_more") or bool(im["next"])
                for x in im["consumers"]:
                    k = (x["kind"], x["iri"], x["name"])
                    if k not in seen:
                        seen.add(k)
                        out["consumers"].append(x)
                for x in im["open_changesets"]:
                    if x["id"] != c["id"] and x["id"] not in {y["id"] for y in out["open_changesets"]}:
                        out["open_changesets"].append(x)
            return j(out)
        return j(await impact_of(req.query_params["iri"], p, req.query_params.get("after")))

    async def schema_ep(req, p):
        mod = req.query_params.get("module")
        v = await resolve_version(ver(req))
        q = """SELECT ?c ?kind ?label WHERE { GRAPH ?g { ?c a ?kind . OPTIONAL { ?c <http://www.w3.org/2000/01/rdf-schema#label> ?label } }
               FILTER(?kind IN (<http://www.w3.org/2002/07/owl#Class>, <http://www.w3.org/2000/01/rdf-schema#Class>, <http://www.w3.org/2002/07/owl#ObjectProperty>,
               <http://www.w3.org/2002/07/owl#DatatypeProperty>, <http://www.w3.org/1999/02/22-rdf-syntax-ns#Property>)) }"""
        r = await app.query(q, p, v, limit=20000)
        out = {"classes": [], "properties": []}
        seen = set()
        for row in r["rows"]:
            c, kind, label = row
            iri = c[1:-1]
            g = cfg.graph_key_for(iri)
            if mod and (cfg.graphs.get(g) or {}).get("module") != mod:
                continue
            if iri in seen:
                continue
            seen.add(iri)
            e = {"iri": iri, "qname": cfg.prefixes.qname(iri), "label": terms.parse(label)["value"] if label else terms.local_name(iri)}
            (out["classes"] if kind.endswith("Class>") else out["properties"]).append(e)
        for k in out:
            out[k].sort(key=lambda e: e["qname"] or e["iri"])
        return j(out)

    def sparql_json(r):
        if r["form"] == "ask":
            return {"head": {}, "boolean": r["boolean"]}
        return {"head": {"vars": r["vars"]}, "results": {"bindings": [
            {v: terms.parse(row[i]) for i, v in enumerate(r["vars"]) if row[i] is not None} for row in r["rows"]]}}

    def fmt_result(r, accept):
        if r["form"] in ("construct", "describe"):
            qs = {("", s, p_, o) for s, p_, o in r["triples"]}
            if "json" in accept:
                return storemod.jsonld(qs), "application/ld+json"
            if "n-quads" in accept or "n-triples" in accept:
                return "".join(f"{s} {p_} {o} .\n" for s, p_, o in r["triples"]), "application/n-triples"
            return storemod.turtle(qs, cfg.prefixes), "text/turtle"
        if "text/csv" in accept or "text/tab-separated-values" in accept:
            tsv = "tab" in accept
            out = io.StringIO()
            if r["form"] == "ask":
                return ("true\n" if r["boolean"] else "false\n"), "text/csv"
            w = csv.writer(out, delimiter="\t" if tsv else ",", lineterminator="\n" if tsv else "\r\n")
            w.writerow([("?" if tsv else "") + v for v in r["vars"]])
            for row in r["rows"]:
                w.writerow([(x or "") if tsv else ((terms.parse(x) or {}).get("value", "") if x else "") for x in row])
            return out.getvalue(), "text/tab-separated-values" if tsv else "text/csv"
        if "sparql-results+xml" in accept:
            js = sparql_json(r)
            x = ['<?xml version="1.0"?>\n<sparql xmlns="http://www.w3.org/2005/sparql-results#"><head>']
            for v in js["head"].get("vars", []):
                x.append(f'<variable name="{v}"/>')
            x.append("</head>")
            if "boolean" in js:
                x.append(f"<boolean>{'true' if js['boolean'] else 'false'}</boolean>")
            else:
                x.append("<results>")
                for b in js["results"]["bindings"]:
                    x.append("<result>")
                    for k, t in b.items():
                        if t["type"] == "uri":
                            x.append(f'<binding name="{k}"><uri>{xesc(t["value"])}</uri></binding>')
                        elif t["type"] == "bnode":
                            x.append(f'<binding name="{k}"><bnode>{xesc(t["value"])}</bnode></binding>')
                        else:
                            a = f' xml:lang="{t["xml:lang"]}"' if "xml:lang" in t else (f' datatype="{t["datatype"]}"' if "datatype" in t else "")
                            x.append(f'<binding name="{k}"><literal{a}>{xesc(t["value"])}</literal></binding>')
                    x.append("</result>")
                x.append("</results>")
            x.append("</sparql>")
            return "".join(x), "application/sparql-results+xml"
        return json.dumps(sparql_json(r)), "application/sparql-results+json"

    STREAM_TYPES = ("application/sparql-results+json", "application/sparql-results+xml", "text/csv", "text/tab-separated-values",
                    "application/n-triples", "application/n-quads", "text/turtle", "application/ld+json")

    def xml_binding(k, x):
        t = terms.parse(x)
        if t["type"] == "uri":
            return f'<binding name="{k}"><uri>{xesc(t["value"])}</uri></binding>'
        if t["type"] == "bnode":
            return f'<binding name="{k}"><bnode>{xesc(t["value"])}</bnode></binding>'
        a = f' xml:lang="{t["xml:lang"]}"' if "xml:lang" in t else (f' datatype="{t["datatype"]}"' if "datatype" in t else "")
        return f'<binding name="{k}"><literal{a}>{xesc(t["value"])}</literal></binding>'

    def ttl_term(nt):
        if nt.startswith("<"):
            q = cfg.prefixes.qname(nt[1:-1])
            return q if q and re.fullmatch(r"[A-Za-z][\w\-.]*:[\w:][\w\-.:]*", q) and not q.endswith(".") else nt
        return nt

    def jsonld_node(s, p_, o):
        t = terms.parse(o)
        n = {"@id": s[1:-1] if s.startswith("<") else s}
        if p_ == "<" + terms.RDF_TYPE + ">":
            n["@type"] = [t["value"]]
            return n
        if t["type"] == "uri":
            v = {"@id": t["value"]}
        elif t["type"] == "bnode":
            v = {"@id": "_:" + t["value"]}
        else:
            v = {"@value": t["value"]}
            if t.get("datatype"):
                v["@type"] = t["datatype"]
            if t.get("xml:lang"):
                v["@language"] = t["xml:lang"]
        n[p_[1:-1]] = [v]
        return n

    async def stream_result(plan, rows, accept):
        form, vs = plan["form"], plan["vars"]
        if form in ("construct", "describe"):
            if "ld+json" in accept:
                mt, head, tail = "application/ld+json", "[", "]\n"
                fmt = lambda r, first: ("" if first else ",\n") + json.dumps(jsonld_node(*r))
            else:
                mt = "application/n-quads" if "n-quads" in accept else "application/n-triples" if "n-triples" in accept else "text/turtle"
                tail = ""
                if mt == "text/turtle":
                    head = "".join(f"@prefix {n}: <{i}> .\n" for n, i in sorted(cfg.prefixes.by_name.items())) + "\n"
                    fmt = lambda r, first: f"{ttl_term(r[0])} {'a' if r[1] == '<' + terms.RDF_TYPE + '>' else ttl_term(r[1])} {ttl_term(r[2])} .\n"
                else:
                    head = ""
                    fmt = lambda r, first: f"{r[0]} {r[1]} {r[2]} .\n"
        elif form == "ask":
            mt = "text/csv" if "text/csv" in accept or "tab-separated" in accept else "application/sparql-results+xml" if "results+xml" in accept else "application/sparql-results+json"
            head = tail = ""
            fmt = None
        elif "text/csv" in accept or "tab-separated" in accept:
            tsv = "tab-separated" in accept
            mt = "text/tab-separated-values" if tsv else "text/csv"
            head, tail = ("\t".join("?" + v for v in vs) + "\n") if tsv else (",".join(vs) + "\r\n"), ""

            def fmt(r, first):
                out = io.StringIO()
                csv.writer(out, delimiter="\t" if tsv else ",", lineterminator="\n" if tsv else "\r\n").writerow(
                    [(x or "") if tsv else ((terms.parse(x) or {}).get("value", "") if x else "") for x in r])
                return out.getvalue()
        elif "results+xml" in accept:
            mt = "application/sparql-results+xml"
            head = '<?xml version="1.0"?>\n<sparql xmlns="http://www.w3.org/2005/sparql-results#"><head>' + "".join(f'<variable name="{v}"/>' for v in vs) + "</head><results>\n"
            tail = "</results></sparql>\n"
            fmt = lambda r, first: "<result>" + "".join(xml_binding(k, x) for k, x in zip(vs, r) if x is not None) + "</result>\n"
        else:
            mt = "application/sparql-results+json"
            head, tail = json.dumps({"head": {"vars": vs}})[:-1] + ', "results": {"bindings": [\n', "]}}\n"
            fmt = lambda r, first: ("" if first else ",\n") + json.dumps({k: terms.parse(x) for k, x in zip(vs, r) if x is not None})

        async def body():
            if form == "ask":
                b = False
                async for part in rows:
                    b = bool(part and part[0][0])
                    break
                if mt == "text/csv":
                    yield ("true\n" if b else "false\n").encode()
                elif "xml" in mt:
                    yield f'<?xml version="1.0"?>\n<sparql xmlns="http://www.w3.org/2005/sparql-results#"><head></head><boolean>{"true" if b else "false"}</boolean></sparql>\n'.encode()
                else:
                    yield json.dumps({"head": {}, "boolean": b}).encode()
                return
            yield head.encode()
            first = True
            async for part in rows:
                buf = []
                for r in part:
                    buf.append(fmt(r, first))
                    first = False
                yield "".join(buf).encode()
            yield tail.encode()
        return StreamingResponse(body(), media_type=mt, headers={"X-Onto-Truncated": "0", "X-Onto-Streamed": "1"})

    async def sparql_ep(req: Request):
        p = await who(req)
        if not p:
            return unauth(req)
        ct = req.headers.get("content-type", "")
        q = u = None
        if req.method == "GET":
            q = req.query_params.get("query")
        elif ct.startswith("application/sparql-query"):
            q = (await req.body()).decode()
        elif ct.startswith("application/sparql-update"):
            u = (await req.body()).decode()
        else:
            form = await req.form()
            q, u = form.get("query"), form.get("update")
        try:
            if u is not None:
                c = await app.changes.propose("sparqlUpdate", {"update": u}, p, title=req.query_params.get("title"),
                                              meta={"model": p.get("_model"), "prompt_hash": p.get("_prompt_hash")})
                await audit(p, "sparqlUpdate", c["ref"])
                return j({"changeset": c["ref"], "id": c["id"], "status": c["status"], "edits": c["edits"][:500], "adds": c["adds"],
                          "retires": c["retires"], "checks": c["checks"]}, 202, {"Location": f"/api/changesets/{c['id']}"})
            if not q:
                return err("query or update required")
            v = await resolve_version(ver(req))
            accept = req.headers.get("accept", "") or req.query_params.get("format", "")
            if any(t in accept for t in STREAM_TYPES):
                plan, rows = await app.stream(q, p, v)
                await audit(p, "sparql", "")
                return await stream_result(plan, rows, accept)
            r = await app.query(q, p, v)
            body_, mt = fmt_result(r, accept)
            await audit(p, "sparql", "")
            return Response(body_, media_type=mt, headers={"X-Onto-Truncated": "1" if r.get("truncated") else "0"})
        except Rejected as e:
            await audit(p, "sparql", "", "rejected", str(e))
            return err(str(e), e.status, **e.extra)
        except EngineError as e:
            await audit(p, "sparql", "", "rejected", str(e))
            return err(str(e), 400, **{k: v for k, v in e.body.items() if k != "error"})

    async def ui_query_cancel(req, p):
        b = await body(req)
        hit = await app.reader.cancel(f"{p['id']}:{b.get('run', '')}", app.pool)
        return j({"cancelled": True, "was_running": hit})

    async def ui_query(req, p):
        b = await body(req)
        text = b.get("query", "")
        page = max(1, int(b.get("page", 1)))
        size = min(1000, int(b.get("size", 100)))
        v = await resolve_version(b.get("version") if b.get("version") not in ("", "latest", None) else None)
        if b.get("changeset"):
            c = await app.changes.get_row(int(str(b["changeset"]).replace("CS-", "")))
            res = await app.changes.stage(c["update_text"], p, checks=[text])
            r = res["checks"][0]
            if "error" in r:
                raise Rejected(r["error"])
            r["ms"] = 0
        else:
            run = b.get("run")
            r = await app.query(text, p, v, run=f"{p['id']}:{run}" if run else None)
        out = {"form": r["form"], "ms": r.get("ms"), "cost": r.get("cost"), "truncated": r.get("truncated", False)}
        if r["form"] == "ask":
            out["boolean"] = r["boolean"]
        elif r["form"] == "select":
            rows = r["rows"]
            out["vars"] = r["vars"]
            out["total"] = len(rows)
            sl = rows[(page - 1) * size: page * size]
            lab = await app.store.labels([x[1:-1] for row in sl for x in row if x and x.startswith("<")])
            out["rows"] = [[app.store.term_view(x, lab) for x in row] for row in sl]
        else:
            out["total"] = len(r["triples"])
            sl = r["triples"][(page - 1) * size: page * size]
            out["vars"] = ["subject", "predicate", "object"]
            out["rows"] = [[app.store.term_view(x) for x in row] for row in sl]
        out["page"], out["size"] = page, size
        await audit(p, "sparql", "")
        return j(out)

    async def typed_query(req, p):
        b = await body(req)
        kind = b.get("kind")
        v = await resolve_version(b.get("version"))
        if kind == "term":
            return j(await app.store.term(b["iri"], p, v))
        if kind == "links":
            return j(await app.store.facts(b["iri"], p, v, b.get("direction", "out"), [b["predicate"]] if b.get("predicate") else None, b.get("after"),
                                           min(500, int(b.get("size", 100)))))
        if kind == "instances":
            cls = b["class"]
            q = f"SELECT DISTINCT ?i WHERE {{ GRAPH ?g {{ ?i a ?c }} GRAPH ?h {{ ?c <{terms.RDFS}subClassOf>* <{cls}> }} }}"
            q2 = f"SELECT DISTINCT ?i WHERE {{ GRAPH ?g {{ ?i a <{cls}> }} }}"
            r = await app.query(q2, p, v)
            try:
                r2 = await app.query(q, p, v)
                rows = {x[0] for x in r["rows"]} | {x[0] for x in r2["rows"]}
            except EngineError:
                rows = {x[0] for x in r["rows"]}
            return j({"items": sorted(x[1:-1] for x in rows)})
        if kind == "closure":
            pred, iri = b["predicate"], b["iri"]
            q = (f"SELECT DISTINCT ?x WHERE {{ <{iri}> <{pred}>+ ?x }}" if b.get("direction", "out") == "out"
                 else f"SELECT DISTINCT ?x WHERE {{ ?x <{pred}>+ <{iri}> }}")
            r = await app.query(q, p, v)
            return j({"items": sorted(x[0][1:-1] for x in r["rows"] if x[0])})
        if kind == "select":
            pats = " . ".join(b["patterns"])
            q = f"SELECT * WHERE {{ {pats} {''.join(' FILTER(' + f + ')' for f in b.get('filters', []))} }}"
            r = await app.query(q, p, v)
            return j(sparql_json(r))
        return err("kind must be term, links, instances, closure or select")

    def cs_filters(req, p):
        w, a = ["true"], []
        st = req.query_params.get("state", "")
        if st == "needs_me":
            f, fa = needs_me_sql(p)
            w.append(f)
            a += fa
        elif st == "failing":
            w.append("status in ('proposed', 'approved') and (not checks_ok or exists (select 1 from cs_check k where k.cs = cs.id and k.state = 'failure'))")
        elif st in ("proposed", "approved", "applied", "rejected", "withdrawn"):
            w.append("status = %s")
            a.append(st)
        elif st == "auto":
            w.append("status = 'applied' and standing_rule is not null")
        elif st == "open":
            w.append("status in ('proposed', 'approved')")
        for k, col in (("author", "author"), ("action", "action")):
            if req.query_params.get(k):
                w.append(f"{col} = %s")
                a.append(req.query_params[k])
        if req.query_params.get("kind"):
            w.append("author_kind = %s")
            a.append(req.query_params["kind"])
        if req.query_params.get("origin"):
            w.append("origin->>'app' = %s")
            a.append(req.query_params["origin"])
        if req.query_params.get("prefix"):
            pf = req.query_params["prefix"]
            ns = [n["iri"] for n in cfg.namespaces if n["prefix"] == pf]
            w.append("exists (select 1 from unnest(subjects) s where s like %s)")
            a.append((ns[0] if ns else pf) + "%")
        if req.query_params.get("graph"):
            w.append("%s = any(graphs)")
            a.append(req.query_params["graph"])
        if req.query_params.get("rule"):
            w.append("%s = any(rules)")
            a.append(req.query_params["rule"])
        if req.query_params.get("workspace"):
            w.append("workspace = %s")
            a.append(int(req.query_params["workspace"]))
        if req.query_params.get("q"):
            w.append("(title ilike %s or ('CS-' || id) ilike %s)")
            a += ["%" + req.query_params["q"] + "%"] * 2
        return " and ".join(w), a

    async def cs_list(req, p):
        w, a = cs_filters(req, p)
        page = max(1, int(req.query_params.get("page", "1")))
        size = min(100, int(req.query_params.get("size", "25")))
        order = "created asc, id asc" if req.query_params.get("age", "oldest") == "oldest" and req.query_params.get("state") in ("needs_me", "proposed", "approved", "failing", "open") else "id desc"
        total = (await app.store.q1(f"select count(*) as n from cs where {w}", a))["n"]
        rows = await app.store.q(f"select id from cs where {w} order by {order} limit %s offset %s", a + [size, (page - 1) * size])
        items = [await app.changes.view(r["id"], p, full=False) for r in rows]
        return j({"total": total, "page": page, "size": size, "items": items})

    async def cs_counts(req, p):
        out = {}
        for st in ("needs_me", "proposed", "failing", "approved", "applied", "auto", "rejected", "withdrawn"):
            w, a = cs_filters(type("R", (), {"query_params": _QP({**dict(req.query_params), "state": st})})(), p)
            out[st] = (await app.store.q1(f"select count(*) as n from cs where {w}", a))["n"]
        authors = await app.store.q("select author, count(*) as n from cs group by author order by n desc")
        actions = await app.store.q("select action, count(*) as n from cs group by action order by n desc")
        origins = await app.store.q("select origin->>'app' as o, count(*) as n from cs where origin is not null group by 1 order by n desc")
        used = await app.store.q("select r, count(*) as n from cs, unnest(rules) r group by r order by r")
        names = {rules_mod.rref(x["id"]): x["name"] for x in await app.store.q("select id, name from approval_rule")}
        return j({"states": out, "authors": [{"id": r["author"], "name": (cfg.people.get(r["author"]) or {}).get("name", r["author"]), "n": r["n"]} for r in authors],
                  "actions": [{"action": r["action"], "label": storemod.action_label(r["action"], cfg.actions), "n": r["n"]} for r in actions],
                  "origins": [{"app": r["o"], "n": r["n"]} for r in origins],
                  "rules": [{"ref": r["r"], "name": names.get(r["r"], r["r"]), "n": r["n"]} for r in used]})

    def cid(req):
        return int(str(req.path_params["id"]).replace("CS-", ""))

    async def cs_get(req, p):
        v = await app.changes.view(cid(req), p)
        if not v:
            return err("not found", 404)
        v["watching"] = bool(await app.store.q1("select 1 as x from watch where target = %s and person = %s", (f"cs:{v['id']}", p["id"])))
        return j(v)

    async def cs_propose(req, p):
        b = await body(req)
        meta = {"model": p.get("_model") or b.get("model"), "prompt_hash": p.get("_prompt_hash") or b.get("prompt_hash")}
        action = b.get("action")
        params = b.get("params") or {}
        if action == "edits" or b.get("edits"):
            action = b.get("domain_action") and "edits" or "edits"
            params = {"edits": b.get("edits") or params.get("edits"), "title": b.get("title")}
        return j(await app.changes.propose(action, params, p, b.get("title"), b.get("note", ""), b.get("origin"), b.get("workspace"), meta), 201)

    async def cs_validate(req, p):
        b = await body(req)
        text, title, cls0 = await app.changes.build(b.get("action"), b.get("params") or {}, p)
        res, graphs, subjects, cls, checks = await app.changes.evaluate(text, p, cls0)
        req_, auto, ext, gating, used = await app.changes.requirements(graphs, cls, p, res["edits"], b.get("origin"))
        P = cfg.prefixes
        return j({"title": title, "class": cls, "graphs": graphs, "adds": res["adds"], "retires": res["retires"], "checks": checks, "required": req_, "auto_rule": auto, "external_checks": ext,
                  "edits": [{"op": e[0], "s": P.short(e[2]), "p": P.short(e[3]), "o": P.short(e[4])} for e in res["edits"][:500]]})

    async def cs_action(req, p):
        i = cid(req)
        b = await body(req)
        act = req.path_params["act"]
        ch = app.changes
        if act in ("approve", "reject"):
            v = await ch.decide(i, p, act, b.get("note", ""))
            req.state.audit_rule = v.pop("decided_via", None)
            return j(v)
        if act == "amend":
            return j(await ch.amend(i, p, b.get("params"), b.get("title"), b.get("note")))
        if act == "withdraw":
            return j(await ch.withdraw(i, p))
        if act == "return":
            return j(await ch.return_to_review(i, p, b.get("note", "")))
        if act == "comment":
            await ch.comment(f"cs:{i}", p, b["body"])
            return j(await ch.view(i, p))
        if act == "checks":
            return j(await ch.post_check(i, p, b["name"], b["state"], b.get("summary", ""), b.get("details_url", "")))
        if act == "derived":
            return j(await ch.attach(i, p, b.get("action"), b.get("params") or {}, b.get("title"), b.get("note", "")), 201)
        if act == "revert":
            return j(await ch.propose("revert", {"changeset": i}, p), 201)
        return err("unknown action", 404)

    async def upload(req, p):
        data = await req.body()
        if not data:
            return err("empty body")
        h = app.changes.put_artifact(data)
        return j({"artifact": h, "bytes": len(data)}, 201)

    LOAD_TYPES = {"text/turtle": "ttl", "application/n-triples": "nt", "application/n-quads": "nq", "application/trig": "trig"}

    async def bulk_load(req, p):
        qp = req.query_params
        syn = qp.get("syntax") or LOAD_TYPES.get(req.headers.get("content-type", "").split(";")[0].strip()) or "ttl"
        if qp.get("artifact"):
            path, h = app.changes.artifact_path(qp["artifact"]), qp["artifact"]
        else:
            tmp = os.path.join(app.changes.adir, f".load-{os.getpid()}-{time.monotonic_ns()}")
            sha, n = hashlib.sha256(), 0
            try:
                with open(tmp, "wb") as f:
                    async for chunk in req.stream():
                        sha.update(chunk)
                        n += len(chunk)
                        f.write(chunk)
                if not n:
                    return err("empty body")
                h = sha.hexdigest()
                path = os.path.join(app.changes.adir, h)
                os.replace(tmp, path)
            finally:
                if os.path.exists(tmp):
                    os.remove(tmp)
        res = await app.changes.bulk_load([path], p, graph=qp.get("graph"), replace=qp.get("replace") in ("1", "true"), syntax=syn,
                                          title=qp.get("title"), params={"artifact": h, "filename": os.path.basename(qp.get("filename", ""))})
        return j(res, 201)

    def may_load_vectors(p):
        return cfg.board in p.get("groups", []) or cfg.can(p, "vectors")

    async def vectors_ep(req, p):
        if not app.vectors.on:
            return err("embeddings are off in the config", 404)
        qp = req.query_params
        model = qp.get("model") or app.vectors.model
        if req.method == "GET":
            if not qp.get("model"):
                return j({"default": app.vectors.model, "dim": app.vectors.dim, "models": await app.vectors.models()})
            size = max(1, min(10000, int(qp.get("size", 1000))))
            items = await app.vectors.hashes(model, qp.get("after"), size)
            return j({"model": model, "items": items, "next": items[-1]["node"] if len(items) == size else None})
        if not may_load_vectors(p):
            raise Rejected("loading vectors needs the ontology board or the vectors permission", 403)
        if req.method == "DELETE":
            b = await body(req)
            return j({"model": model, "deleted": await app.vectors.drop(model, b.get("nodes"))})

        async def lines():
            rest = b""
            async for chunk in req.stream():
                rest += chunk
                *done, rest = rest.split(b"\n")
                for x in done:
                    yield x.decode()
            if rest:
                yield rest.decode()

        try:
            res = await app.vectors.load(model, lines(), p["id"], qp.get("source") or "api")
        except ValueError as e:
            raise Rejected(str(e))
        return j(res, 201 if not res["rejected"] else 207)

    async def imports_ep(req, p):
        qp = req.query_params
        kind = qp.get("kind") or ""
        if kind not in ("", "quads", "vectors"):
            raise Rejected("kind must be quads or vectors")
        page = max(1, int(qp.get("page") or 1))
        return j(await app.changes.imports(kind, page))

    async def import_rows_ep(req, p):
        qp = req.query_params
        after = qp.get("after") or None
        if after and not after.isdigit():
            raise Rejected("after must be a next key from a previous page")
        if not (qp.get("id") or "").isdigit():
            raise Rejected("id is required")
        size = max(1, min(10000, int(qp.get("size") or 1000)))
        return j(await app.changes.import_rows(int(qp["id"]), after, size))

    async def explain_ep(req, p):
        b = await body(req)
        if not b.get("query"):
            return err("query required")
        v = await resolve_version(b.get("version") if b.get("version") not in ("", "latest", None) else None)
        return j(await app.explain(b["query"], p, v, analyze=bool(b.get("analyze"))))

    async def admin_engines(req, p):
        if cfg.board not in p.get("groups", []):
            raise Rejected("board only", 403)
        return j(await app.whoami())

    def validity_graph(x):
        g = cfg.graphs.get(x) or cfg.graph_by_iri.get(x)
        k = None if g else (x if cfg.prefix_graph(x) and cfg.dynamic_key(x) else cfg.dynamic_key_for_iri(x))
        if not g and k and cfg.prefix_graph(k):
            g = {"key": k, "iri": cfg.graph_iri(k), "marking": (cfg.modules.get(k.partition("/")[0]) or {}).get("marking", "")}
        if not g:
            raise Rejected(f"unknown graph {str(x)[:200]}", 404)
        return g

    async def graph_validity(req, p):
        if req.method == "GET":
            gs = req.query_params.getlist("graph")
            if not gs:
                return err("graph required")
            return j({"items": await app.store.graph_validity([validity_graph(x) for x in gs[:1000]])})
        if not (cfg.board in p.get("groups", []) or cfg.kind_of(p) == "service"):
            raise Rejected("graph validity needs the ontology board", 403)
        b = await body(req)
        items = []
        for x in b.get("graphs") or []:
            if not isinstance(x, dict) or not x.get("graph"):
                raise Rejected("each entry needs graph")
            keys = x.get("keys") or []
            if not isinstance(keys, list) or any(not isinstance(k, str) or not VIS_KEY.fullmatch(k) for k in keys):
                raise Rejected("keys must be a list of strings without spaces or commas")
            f, t = vis_time(x.get("valid_from")), vis_time(x.get("valid_to"))
            if f and t and dt.datetime.fromisoformat(f) >= dt.datetime.fromisoformat(t):
                raise Rejected(f"valid_from must be before valid_to for {x['graph']}")
            g = validity_graph(x["graph"])
            items.append({"iri": g["iri"], "key": g["key"], "marking": g.get("marking") or "", "valid_from": f, "valid_to": t, "keys": sorted(set(keys))})
        if not items:
            return err("graphs required")
        n = await app.store.set_graph_validity(items)
        app.cache.clear()
        return j({"updated": n})

    async def artifact_get(req, p):
        path = app.changes.artifact_path(req.path_params["sha"])
        name = os.path.basename(req.query_params.get("name", "")).replace('"', "")
        if name:
            mt = mimetypes.guess_type(name)[0] or "application/octet-stream"
            return FileResponse(path, media_type=mt, filename=name, content_disposition_type="attachment",
                                headers={"X-Content-Type-Options": "nosniff"})
        with open(path, "rb") as f:
            head = f.read(65536)
        if head.startswith(b"%PDF-"):
            mt = "application/pdf"
        else:
            try:
                head.decode("utf-8")
                text = b"\0" not in head
            except UnicodeDecodeError as e:
                text = e.start > len(head) - 4 and b"\0" not in head
            mt = "text/plain; charset=utf-8" if text else "application/octet-stream"
        return FileResponse(path, media_type=mt, headers={"X-Content-Type-Options": "nosniff", "Content-Disposition": "inline"})

    async def versions(req, p):
        return j(await app.store.versions(max(1, int(req.query_params.get("page", "1"))), min(200, int(req.query_params.get("size", "50"))),
                                          req.query_params.get("releases") == "1", req.query_params.get("prefix"), req.query_params.get("breaking") == "1"))

    async def head(req, p):
        after = req.query_params.get("wait_after")
        timeout = min(30.0, float(req.query_params.get("timeout", "10")))
        h = await app.store.head()
        if after is not None and h <= int(after):
            end = time.monotonic() + timeout
            while h <= int(after) and time.monotonic() < end:
                async with app.head_cond:
                    try:
                        await asyncio.wait_for(app.head_cond.wait(), timeout=max(0.01, end - time.monotonic()))
                    except asyncio.TimeoutError:
                        pass
                h = await app.store.head()
        rels = await app.store.q("select name from release where version = %s", (h,))
        return j({"version": h, "releases": [r["name"] for r in rels], "ready": after is None or h > int(after)})

    async def qint(req, name, default=None, lo=0, hi=None):
        v = req.query_params.get(name)
        if v is None or v == "":
            if default is None:
                raise Rejected(f"{name} is required", 400, {"param": name})
            return default
        try:
            n = int(v)
        except ValueError:
            raise Rejected(f"{name} must be an integer", 400, {"param": name})
        if n < lo or (hi is not None and n > hi):
            raise Rejected(f"{name} must be between {lo} and {hi}" if hi is not None else f"{name} must be at least {lo}", 400, {"param": name})
        return n

    async def diff_versions(req):
        h = await app.store.head()
        return await qint(req, "from", hi=h), await qint(req, "to", hi=h)

    async def diff(req, p):
        a, b = await diff_versions(req)
        size = await qint(req, "size", 200, 1, 1000)
        after = req.query_params.get("after") or None
        if after and (len(after.split(".")) != 4 or not all(x.isdigit() for x in after.split("."))):
            raise Rejected("after must be a next key from a previous page", 400, {"param": "after"})
        return j(await app.store.diff(a, b, p, after, size))

    async def diff_count(req, p):
        a, b = await diff_versions(req)
        return j(await app.store.diff_count(a, b, p))

    async def release(req, p):
        if not cfg.can(p, "release"):
            raise Rejected("this role cannot name releases", 403)
        b = await body(req)
        v = int(b.get("version") or await app.store.head())
        await app.store.x("insert into release (name, version, by, at) values (%s, %s, %s, %s)", (b["name"], v, p["id"], app.clock.now()))
        await app.changes.event("release", None, {"name": b["name"], "version": v})
        return j({"name": b["name"], "version": v}, 201)

    async def deprecations(req, p):
        page = max(1, int(req.query_params.get("page", "1")))
        ms = list(cfg.readable_markings(p))
        total, tcap = await app.store.count_cap("select 1 from ix where status = 'deprecated' and marking = any(%s)", (ms,))
        rows = await app.store.q(f"""select i.*, (select count(*) from (select 1 from quad_head q where q.o = i.term limit {app.store.cap + 1}) z) as uses
                                    from ix i where status = 'deprecated' and marking = any(%s) order by label limit 50 offset %s""", (ms, (page - 1) * 50))
        lab = await app.store.labels([r["replaced_by"] for r in rows])
        return j({"total": total, "total_capped": tcap, "page": page, "items": [dict(app.store.item(r), uses=min(r["uses"], app.store.cap), uses_capped=r["uses"] > app.store.cap, replaced_by_label=lab.get(r["replaced_by"])) for r in rows]})

    async def audit_list(req, p):
        page = max(1, int(req.query_params.get("page", "1")))
        w, a = ["true"], []
        for k in ("person", "result", "kind", "action", "rule"):
            if req.query_params.get(k):
                w.append(f"{k} = %s")
                a.append(req.query_params[k])
        wh = " and ".join(w)
        total = (await app.store.q1(f"select count(*) as n from audit where {wh}", a))["n"]
        rows = await app.store.q(f"select * from audit where {wh} order by id desc limit 50 offset %s", a + [(page - 1) * 50])
        return j({"total": total, "page": page, "items": rows})

    async def workspaces(req, p):
        if req.method == "POST":
            b = await body(req)
            return j({"id": await app.changes.workspace_new(b.get("name", "Workspace"), p)}, 201)
        page = max(1, int(req.query_params.get("page", "1")))
        total = (await app.store.q1("select count(*) as n from workspace"))["n"]
        rows = await app.store.q("""select w.*, (select count(*) from cs where cs.workspace = w.id) as members,
                                    (select count(*) from cs where cs.workspace = w.id and status = 'approved') as approved
                                    from workspace w order by id desc limit 50 offset %s""", ((page - 1) * 50,))
        return j({"total": total, "page": page, "items": rows})

    async def rules_list(req, p):
        rows = await app.store.q("select * from approval_rule where active order by id")
        pend = await app.store.q("select id, params from cs where action = 'setRule' and status in ('proposed', 'approved')")
        pending = {}
        new_pending = []
        for c in pend:
            if c["params"].get("id"):
                pending[c["params"]["id"]] = ref(c["id"])
            else:
                new_pending.append(ref(c["id"]))
        applied = {r["rule"]: r["n"] for r in await app.store.q(
            "select standing_rule as rule, count(*) as n from cs where standing_rule like 'R-%%' and status = 'applied' group by 1")}
        items = [rules_mod.view(cfg, r, applied=applied.get(rules_mod.rref(r["id"]), 0), pending=pending.get(r["id"])) for r in rows]
        counts = {"all": len(items), "review": sum(1 for i in items if i["review_required"]), "no_review": sum(1 for i in items if not i["review_required"]),
                  "pending": sum(1 for i in items if i["pending"]) + len(new_pending)}
        q = (req.query_params.get("q") or "").lower()
        st = req.query_params.get("state", "all")
        ns = req.query_params.get("namespace")
        wr = req.query_params.get("writer")
        ap = req.query_params.get("approver")
        cl = req.query_params.get("class")

        def keep(i):
            if q and q not in (i["name"] + " " + i["pattern"] + " " + (i["approver_label"] or "") + " " + " ".join(i["graphs"])).lower():
                return False
            if st == "review" and not i["review_required"]:
                return False
            if st == "no_review" and i["review_required"]:
                return False
            if st == "pending" and not i["pending"]:
                return False
            if ns and not any(g == ns or g.startswith(ns + "/") for g in i["graphs"]):
                return False
            if wr and wr not in (i["writer_kinds"] or ["human", "agent", "service"]) and wr not in i["writers"]:
                return False
            if ap and i["approver_group"] != ap:
                return False
            if cl and i["change_class"] != cl:
                return False
            return True

        items = [i for i in items if keep(i)]
        sort = req.query_params.get("sort", "graph")
        items.sort(key=lambda i: (i["pattern"] if sort == "graph" else i["name"].lower() if sort == "name" else -len(i["graphs"])))
        page = max(1, int(req.query_params.get("page", "1")))
        size = min(100, int(req.query_params.get("size", "25")))
        graphs = [{"key": k, "iri": g["iri"], "steward": g["steward"], "steward_label": cfg.group_label(g["steward"] or ""), "marking": g["marking"],
                   "read_only": g["read_only"], "derived": bool(g.get("derived")),
                   "rules": [rules_mod.rref(r["id"]) for r in rows if rules_mod.pattern_match(r["pattern"], k)]} for k, g in sorted(cfg.listed_graphs().items())]
        return j({"counts": counts, "total": len(items), "page": page, "size": size, "items": items[(page - 1) * size: page * size],
                  "graphs": graphs, "pending_new": new_pending, "groups": [{"id": k, "label": cfg.group_label(k)} for k in cfg.groups],
                  "agents": [{"id": k, "label": f"{k} (role)"} for k, rc in cfg.roles.items() if rc.get("kind") == "agent"]
                            + [{"id": k, "label": pp.get("name", k)} for k, pp in cfg.people.items() if cfg.kind_of(pp) == "agent"],
                  "rule_approver": {"group": cfg.board, "label": cfg.group_label(cfg.board)}})

    async def rule_get(req, p):
        rid = int(str(req.path_params["id"]).replace("R-", ""))
        r = await app.store.q1("select * from approval_rule where id = %s", (rid,))
        if not r:
            return err("not found", 404)
        rr = rules_mod.rref(rid)
        applied = await app.store.q("""select id, title, adds, retires, applied_version, updated from cs where standing_rule = %s and status = 'applied'
                                       order by id desc limit 20""", (rr,))
        n = (await app.store.q1("select count(*) as n from cs where standing_rule = %s and status = 'applied'", (rr,)))["n"]
        pend = await app.store.q1("select id from cs where action = 'setRule' and status in ('proposed', 'approved') and (params->>'id')::int = %s", (rid,))
        v = rules_mod.view(cfg, r, applied=n, pending=ref(pend["id"]) if pend else None)
        v["applied_items"] = [{"ref": ref(a["id"]), "id": a["id"], "title": a["title"], "facts": a["adds"] + a["retires"], "version": a["applied_version"],
                               "at": a["updated"].isoformat()} for a in applied]
        v["last_change"] = ref(r["cs"]) if r["cs"] else None
        return j(v)

    async def ontology_ep(req, p):
        return j(await app.ontologies.view())

    async def ontology_check(req, p):
        if not cfg.can(p, "release"):
            raise Rejected("this role cannot recheck the ontology pin", 403)
        if not app.ontologies.on:
            raise Rejected("the config pins no ontology", 404)
        b = await body(req)
        try:
            cand = app.ontologies.resolve(b.get("tag"))
        except OntologyError as e:
            raise Rejected(str(e))
        r = await app.ontologies.recheck(cand)
        r["pins"] = [{k: x[k] for k in ("name", "ref", "commit", "upper")} for x in cand.view()]
        return j(r)

    gv = gviewmod.GraphView(app)

    async def gv_node(req, p):
        return j(await gv.node(req.query_params.get("iri"), p, await resolve_version(ver(req)), lst(req, "ex")))

    async def gv_nb(req, p):
        qp = req.query_params
        if not qp.get("iri"):
            raise Rejected("'iri'")
        q = {k: qp.get(k) for k in ("iri", "p", "dir", "sort", "text", "off", "size")}
        q.update({k: lst(req, k) for k in ("ex", "cls_off", "gr_off", "pred_off")})
        return j(await gv.nb(q, p, await resolve_version(ver(req))))

    async def gv_reach(req, p):
        if not req.query_params.get("iri"):
            raise Rejected("'iri'")
        return j(await gv.reach(req.query_params["iri"], int(req.query_params.get("hops") or 2), p, await resolve_version(ver(req))))

    async def gv_uses(req, p):
        qp = req.query_params
        if not qp.get("iri"):
            raise Rejected("'iri'")
        return j(await gv.uses(qp["iri"], qp.get("text"), qp.get("off"), qp.get("size") or 25, p, await resolve_version(ver(req))))

    async def graphs_ep(req, p):
        await app.sync_graphs()
        ms = cfg.readable_markings(p)
        gs = [g for g in cfg.listed_graphs().values() if g["marking"] in ms]
        ids = {}
        for g in gs:
            t = None if g.get("prefix") else await app.store.tid(g["iri"])
            if t is not None:
                ids[t] = g["key"]
        ck = ("graphs", await app.store.head()) + tuple(g["key"] for g in gs)
        if ck in app.cache:
            n, ng = app.cache[ck]
        else:
            n, ng = {}, {}
            if ids:
                for r in await app.store.q("select g, count(*) as n from quad_head where g = any(%s) group by g", (list(ids),)):
                    n[ids[r["g"]]] = r["n"]
            for g in gs:
                if g.get("prefix"):
                    ng[g["key"]] = (await app.store.q1("select count(*) as n from data_graph where kind = %s", (g["module"],)))["n"]
                    n[g["key"]] = (await app.store.q1("select count(*) as n from quad_head q join term t on t.id = q.g where t.kind = 1 and starts_with(t.lex, %s)",
                                                      (g["prefix"],)))["n"]
            app.cache[ck] = (n, ng)
        kind = req.query_params.get("kind")
        out = []
        for g in sorted(gs, key=lambda g: g["key"]):
            k = "ontology" if g.get("ontology") else (g.get("module") or g["key"])
            if kind and k != kind:
                continue
            out.append({"key": g["key"], "iri": g["iri"], "kind": k, "kind_label": "Ontology" if g.get("ontology") else cfg.kind_label(k),
                        "label": g.get("label") or (cfg.kind_label(k) + (" " + g["key"].split("/", 1)[1] if "/" in g["key"] and k != g["key"] and not g.get("prefix") else "")),
                        "read_only": bool(g.get("read_only") or g.get("ontology")), "triples": n.get(g["key"], 0)}
                       | ({"prefix": g["prefix"], "graphs": ng[g["key"]]} if g.get("prefix") else {}))
        return j({"items": out, "kinds": [{"kind": k, "label": cfg.kind_label(k), "multiple": cfg.is_multi(k)} for k in cfg.kinds]})

    async def catalog_ep(req, p):
        c = app.catalog
        if not c.on:
            return j({"enabled": False})
        try:
            servers = await c.entries(fresh=True)
            e = None
        except Exception as ex:
            servers, e = [], f"{type(ex).__name__}: {ex}"
        return j({"enabled": True, "url": c.url, "server": cfg.server_id, "registered": bool(c.registered), "register_error": c.last_error,
                  "error": e, "servers": servers})

    async def config_ep(req, p):
        if cfg.board not in p.get("groups", []):
            raise Rejected("board only", 403)
        rows = await app.store.q("select id, hash, by, at, yaml from app_config order by id desc limit 20")
        return j({"versions": rows})

    async def comments(req, p):
        if req.method == "POST":
            b = await body(req)
            await app.changes.comment(b["target"], p, b["body"])
        t = req.query_params.get("target") or (await body(req)).get("target")
        lim = min(200, int(req.query_params.get("limit", "100")))
        bf = req.query_params.get("before")
        rows = (await app.store.q("select * from comment where target = %s and id < %s order by id desc limit %s",
                                  (t, int(bf) if bf else storemod.VMAX, lim)))[::-1]
        return j([{"id": r["id"], "person": r["person"], "name": (cfg.people.get(r["person"]) or {}).get("name", r["person"]),
                   "kind": cfg.kind_of(cfg.people.get(r["person"]) or {}), "body": r["body"], "at": r["at"].isoformat()} for r in rows])

    async def watch(req, p):
        b = await body(req)
        t = b["target"]
        if b.get("on", True):
            await app.store.x("insert into watch values (%s, %s) on conflict do nothing", (p["id"], t))
        else:
            await app.store.x("delete from watch where person = %s and target = %s", (p["id"], t))
        return j({"target": t, "watching": bool(b.get("on", True))})

    async def queries(req, p):
        if req.method == "POST":
            b = await body(req)
            r = await app.store.q1("insert into saved_query (name, body, owner, owner_kind, scope, created) values (%s, %s, %s, %s, %s, %s) returning id",
                                   (b["name"], b["body"], p["id"], cfg.kind_of(p), b.get("scope", ""), app.clock.now()))
            return j({"id": r["id"]}, 201)
        sc = req.query_params.get("scope", "mine")
        w, a = ["true"], []
        if sc == "mine":
            w.append("owner = %s")
            a.append(p["id"])
        elif sc == "team":
            w.append("owner <> %s and owner_kind = 'human'")
            a.append(p["id"])
        elif sc == "agents":
            w.append("owner_kind = 'agent'")
        elif sc == "all":
            pass
        if req.query_params.get("q"):
            w.append("name ilike %s")
            a.append("%" + req.query_params["q"] + "%")
        wh = " and ".join(w)
        cnt = await app.store.q1("""select count(*) filter (where owner = %s) as mine, count(*) filter (where owner <> %s and owner_kind = 'human') as team,
                                    count(*) filter (where owner_kind = 'agent') as agents, count(*) as total from saved_query""", (p["id"], p["id"]))
        rows = await app.store.q(f"select * from saved_query where {wh} order by name limit 200", a)
        return j({"counts": cnt, "items": [dict(r, form=query_form(r["body"])) for r in rows]})

    async def events(req: Request):
        p = await who(req)
        if not p:
            return unauth(req)
        since = int(req.query_params.get("since", req.headers.get("last-event-id", "0")) or 0)
        origin = req.query_params.get("origin")
        csf = req.query_params.get("cs")

        async def fetch(after):
            w, a = ["id > %s"], [after]
            if csf:
                w.append("cs = %s")
                a.append(int(csf.replace("CS-", "")))
            if origin:
                w.append("(origin_app = %s or kind = 'head.moved')")
                a.append(origin)
            rows = await app.store.q(f"select * from event where {' and '.join(w)} order by id limit 500", a)
            out = []
            for r in rows:
                e = {"id": r["id"], "at": r["at"].isoformat(), "kind": r["kind"], "version": r["version"], "data": r["data"]}
                if r["cs"]:
                    c = await app.store.q1("select status, origin from cs where id = %s", (r["cs"],))
                    e.update({"changeset": ref(r["cs"]), "status": c["status"] if c else None, "origin": (c or {}).get("origin")})
                out.append(e)
            return out

        if "text/event-stream" not in req.headers.get("accept", ""):
            wait = min(30.0, float(req.query_params.get("wait", "0")))
            evs = await fetch(since)
            end = time.monotonic() + wait
            while not evs and time.monotonic() < end:
                async with app.cond:
                    try:
                        await asyncio.wait_for(app.cond.wait(), timeout=end - time.monotonic())
                    except asyncio.TimeoutError:
                        pass
                evs = await fetch(since)
            return j({"events": evs, "cursor": evs[-1]["id"] if evs else since})

        async def gen():
            cur = since
            while True:
                evs = await fetch(cur)
                for e in evs:
                    cur = e["id"]
                    yield f"id: {e['id']}\nevent: {e['kind']}\ndata: {json.dumps(e, default=str)}\n\n"
                if await req.is_disconnected():
                    break
                async with app.cond:
                    try:
                        await asyncio.wait_for(app.cond.wait(), timeout=15)
                    except asyncio.TimeoutError:
                        yield ": keepalive\n\n"
        return StreamingResponse(gen(), media_type="text/event-stream")

    async def index_status(req, p):
        w = req.query_params.get("while")
        timeout = min(30.0, float(req.query_params.get("timeout", "0") or 0))
        o = app.store.ix_status()
        if w:
            end = time.monotonic() + timeout
            key = lambda o: o["state"] + (":" + ("held" if o.get("held") else "")) if ":" in w else o["state"]
            while key(o) == w and time.monotonic() < end:
                async with app.cond:
                    try:
                        await asyncio.wait_for(app.cond.wait(), timeout=max(0.01, end - time.monotonic()))
                    except asyncio.TimeoutError:
                        pass
                o = app.store.ix_status()
        return j(o)

    async def admin_ix(req, p):
        if not cfg.dev.get("clock"):
            return err("not found", 404)
        if (await body(req)).get("release"):
            app.store.ix_hold.set()
        return j(app.store.ix_status())

    async def admin_clock(req, p):
        if not cfg.dev.get("clock"):
            return err("not found", 404)
        b = await body(req)
        if "set" in b:
            app.clock.set(b["set"])
        if b.get("advance_ms"):
            app.clock.advance(int(b["advance_ms"]))
        if b.get("settle"):
            async with app.changes.lock:
                pass
            await asyncio.sleep(0)
        return j({"now": app.clock.now().isoformat(), "fixed": app.clock.fixed is not None})

    SNAP = App.SNAP

    async def embeddings(req, p):
        return j(dict(app.vectors.state, on=app.vectors.on, function=vectors_fn, knn=vectors_mod.KNN if app.vectors.on else None,
                      models=await app.vectors.models() if app.vectors.on else []))

    async def admin_embed(req, p):
        if not app.vectors.on:
            return err("embeddings are off in the config", 404)
        if cfg.board not in p.get("groups", []):
            raise Rejected("board only", 403)
        return j(dict(await app.vectors.sync(), on=True, function=vectors_fn))

    async def admin_mark(req, p):
        if not cfg.dev.get("reset"):
            return err("not found", 404)
        if cfg.board not in p.get("groups", []):
            raise Rejected("board only", 403)
        b = await body(req)
        v = await app.mark(b.get("name", "default"))
        return j({"name": b.get("name", "default"), "version": v})

    async def admin_reset(req, p):
        if not cfg.dev.get("reset"):
            return err("not found", 404)
        if cfg.board not in p.get("groups", []):
            raise Rejected("board only", 403)
        b = await body(req)
        mark = None
        if b.get("mark"):
            mark = await app.store.q1("select * from admin_mark where name = %s", (b["mark"],))
            if not mark:
                raise Rejected("unknown mark", 404)
        to = int(mark["version"] if mark and b.get("to_version") is None else b.get("to_version", 0))
        async with app.changes.lock:
            async with app.pool.connection() as c:
                async with c.transaction():
                    M = storemod.VMAX
                    ixa = await app.store.reset_begin(c, to)
                    await c.execute("delete from quad_head where added_in > %s", (to,))
                    await c.execute("""insert into quad_head (id, g, s, p, o, added_in) select id, g, s, p, o, added_in from quad_hist
                                       where added_in <= %s and retired_in > %s on conflict do nothing""", (to, to))
                    await c.execute("delete from quad_hist where added_in > %s or retired_in > %s", (to, to))
                    await c.execute("delete from closure where added_in > %s", (to,))
                    await c.execute("update closure set retired_in = %s where retired_in > %s", (M, to))
                    await c.execute("delete from graph where added_in > %s", (to,))
                    await c.execute("update graph set retired_in = %s where retired_in > %s", (M, to))
                    await c.execute("delete from edit where version > %s", (to,))
                    await c.execute("delete from import_version where version > %s", (to,))
                    await c.execute("delete from feed where version > %s", (to,))
                    await c.execute("delete from version where id > %s", (to,))
                    await c.execute("delete from changeset where id > %s", (to,))
                    await c.execute("delete from vmeta where version > %s", (to,))
                    await c.execute("delete from alias where since_version > %s", (to,))
                    await c.execute("truncate pred_stats")
                    await c.execute("insert into pred_stats (p, part_group, n, ns, no) select p, 0, count(*), count(distinct s), count(distinct o) from quad_head group by p")
                    await c.execute("truncate approval_rule restart identity")
                    await app.store.reset_end(c, to, ixa)
                    if mark:
                        d = mark["data"]
                        for t in SNAP:
                            if t not in d:
                                continue
                            if t in ("event", "audit"):
                                await c.execute(f"delete from {t} where id > %s", (d[t],))
                                continue
                            await c.execute(f"delete from {t}")
                            rows = d[t]
                            if rows:
                                cols = list(rows[0].keys())
                                await c.execute(f"insert into {t} ({', '.join(cols)}) select {', '.join(cols)} from jsonb_populate_recordset(null::{t}, %s)",
                                                (json.dumps(rows, default=str),))
                        for t, col in (("cs", "id"), ("cs_approval", "id"), ("comment", "id"), ("workspace", "id"), ("saved_query", "id")):
                            await c.execute(f"select setval(pg_get_serial_sequence('{t}', '{col}'), greatest(1, coalesce((select max({col}) from {t}), 0) + 1), false)")
                    else:
                        keep = await (await c.execute("select coalesce(max(cs), 0) as m from vmeta")).fetchone()
                        await c.execute("delete from release where version > %s", (to,))
                        await c.execute("delete from cs_approval where cs > %s", (keep["m"],))
                        await c.execute("delete from cs_check where cs > %s", (keep["m"],))
                        await c.execute("delete from comment where target like 'cs:%%' and substr(target, 4)::bigint > %s", (keep["m"],))
                        await c.execute("delete from cs where id > %s", (keep["m"],))
                        await c.execute("delete from workspace where id > coalesce((select max(workspace) from cs), 0)")
        await app.seed_rules()
        for c in await app.store.q("select * from cs where action = 'setRule' and status = 'applied' order by id"):
            c = dict(c)
            c["params"] = dict(c["params"])
            if not c["params"].get("previous"):
                c["params"]["id"] = None
            await app.changes.apply_rule(c)
        keep = {r["key"] for r in await app.store.q("select key from data_graph")}
        for k in [k for k in cfg.graphs if cfg.dynamic_key(k) and k not in keep]:
            cfg.graph_by_iri.pop(cfg.graphs.pop(k)["iri"], None)
        app.store._ids.clear()
        app.head_changed()
        app.publish()
        await app.changes.event("head.moved", None, {"version": to, "reset": True})
        return j({"version": await app.store.head()})

    async def admin_migrate(req, p):
        b = await body(req)
        return j(await app.changes.migrate(b.get("items", []), p))

    async def api_missing(req):
        for r in routes[:-4]:
            if r.matches(req.scope)[0] == Match.PARTIAL:
                return err("method not allowed", 405, path=req.url.path, method=req.method)
        return err("not found", 404, path=req.url.path)

    async def icon(req):
        name = req.url.path.lstrip("/")
        return FileResponse(os.path.join(WEB, name), media_type="image/x-icon" if name.endswith(".ico") else "image/png")

    async def index(req):
        return FileResponse(os.path.join(WEB, "index.html"), headers={"Cache-Control": "no-cache"})

    A = authed
    ANY = ["GET", "POST", "PUT", "PATCH", "DELETE"]
    routes = [
        Route("/api/session", A(session)),
        Route("/api/login/fixtures", fixtures),
        Route("/api/auth", auth_info),
        Route("/api/auth/mode", A(auth_mode, "auth.mode"), methods=["POST"]),
        Route("/api/auth/policy", A(auth_policy, "auth.policy"), methods=["PATCH"]),
        Route("/api/me/sessions", A(me_sessions)),
        Route("/api/me/sessions", A(me_sessions_end, "auth.sessions"), methods=["DELETE"]),
        Route("/api/sessions/{id}", A(session_end, "session.revoke"), methods=["DELETE"]),
        Route("/api/login", login, methods=["POST"]),
        Route("/api/setup", setup, methods=["POST"]),
        Route("/api/logout", logout, methods=["POST"]),
        Route("/api/me", A(me)),
        Route("/api/me/password", A(me_password, "auth.password"), methods=["POST"]),
        Route("/api/roles", A(roles_ep)),
        Route("/api/users", A(users_list)),
        Route("/api/users", A(users_create, "user.create"), methods=["POST"]),
        Route("/api/users/{id}", A(users_get)),
        Route("/api/users/{id}", A(users_update, "user.update"), methods=["PATCH"]),
        Route("/api/users/{id}/password", A(users_password, "user.password"), methods=["POST"]),
        Route("/api/users/{id}/unlock", A(user_unlock, "user.unlock"), methods=["POST"]),
        Route("/api/users/{id}/sessions", A(user_sessions)),
        Route("/api/users/{id}/sessions", A(user_sessions_end, "user.sessions"), methods=["DELETE"]),
        Route("/api/tokens", A(tokens_list)),
        Route("/api/tokens", A(tokens_issue, "token.issue"), methods=["POST"]),
        Route("/api/tokens/{id}", A(tokens_revoke, "token.revoke"), methods=["DELETE"]),
        Route("/api/search", A(search)),
        Route("/api/similar", A(similar)),
        Route("/api/terms", A(term)),
        Route("/api/terms/facts", A(facts)),
        Route("/api/terms/history", A(history)),
        Route("/api/terms/preview", A(term_preview)),
        Route("/api/terms/changesets", A(term_changesets)),
        Route("/api/terms/consumers", A(term_consumers)),
        Route("/api/terms/thread", A(term_thread)),
        Route("/api/terms/count", A(term_count)),
        Route("/api/resolve", A(resolve)),
        Route("/api/impact", A(impact)),
        Route("/api/schema", A(schema_ep)),
        Route("/sparql", sparql_ep, methods=["GET", "POST"]),
        Route("/api/query", A(ui_query, "sparql"), methods=["POST"]),
        Route("/api/graph/node", A(gv_node, "sparql")),
        Route("/api/graph/nb", A(gv_nb, "sparql")),
        Route("/api/graph/reach", A(gv_reach, "sparql")),
        Route("/api/graph/uses", A(gv_uses, "sparql")),
        Route("/api/query/cancel", A(ui_query_cancel, "sparql"), methods=["POST"]),
        Route("/api/query/explain", A(explain_ep), methods=["POST"]),
        Route("/api/vectors", A(vectors_ep, "vectors"), methods=["GET", "POST", "DELETE"]),
        Route("/api/admin/engines", A(admin_engines)),
        Route("/api/typed-query", A(typed_query, "query"), methods=["POST"]),
        Route("/api/changesets", A(cs_list)),
        Route("/api/changesets", A(cs_propose, "propose"), methods=["POST"]),
        Route("/api/changesets/counts", A(cs_counts)),
        Route("/api/validate", A(cs_validate, "validate"), methods=["POST"]),
        Route("/api/changesets/{id}", A(cs_get)),
        Route("/api/changesets/{id}/{act}", A(cs_action, "changeset"), methods=["POST"]),
        Route("/api/artifacts", A(upload, "artifact"), methods=["POST"]),
        Route("/api/load", A(bulk_load, "load"), methods=["POST"]),
        Route("/api/artifacts/{sha}", A(artifact_get)),
        Route("/api/versions", A(versions)),
        Route("/api/versions/head", A(head)),
        Route("/api/diff", A(diff)),
        Route("/api/imports", A(imports_ep)),
        Route("/api/imports/rows", A(import_rows_ep)),
        Route("/api/diff/count", A(diff_count)),
        Route("/api/releases", A(release, "release"), methods=["POST"]),
        Route("/api/deprecations", A(deprecations)),
        Route("/api/audit", A(audit_list)),
        Route("/api/workspaces", A(workspaces), methods=["GET", "POST"]),
        Route("/api/rules", A(rules_list)),
        Route("/api/rules/{id}", A(rule_get)),
        Route("/api/config", A(config_ep)),
        Route("/api/ontology", A(ontology_ep)),
        Route("/api/ontology/check", A(ontology_check, "ontology.check"), methods=["POST"]),
        Route("/api/graphs", A(graphs_ep)),
        Route("/api/graphs/validity", A(graph_validity)),
        Route("/api/graphs/validity", A(graph_validity, "graph.validity"), methods=["POST"]),
        Route("/api/catalog", A(catalog_ep)),
        Route("/api/comments", A(comments), methods=["GET", "POST"]),
        Route("/api/watch", A(watch), methods=["POST"]),
        Route("/api/queries", A(queries), methods=["GET", "POST"]),
        Route("/api/events", events),
        Route("/api/embeddings", A(embeddings)),
        Route("/api/admin/embed", A(admin_embed, "embed"), methods=["POST"]),
        Route("/api/admin/clock", A(admin_clock), methods=["POST"]),
        Route("/api/admin/ix", A(admin_ix), methods=["POST"]),
        Route("/api/index/status", A(index_status)),
        Route("/api/admin/reset", A(admin_reset, "reset"), methods=["POST"]),
        Route("/api/admin/mark", A(admin_mark), methods=["POST"]),
        Route("/api/admin/migrate", A(admin_migrate, "migrate"), methods=["POST"]),
        Route("/favicon.ico", icon),
        Route("/apple-touch-icon.png", icon),
        Mount("/web", StaticFiles(directory=WEB)),
        Route("/api/{path:path}", api_missing, methods=ANY),
        Route("/sparql/{path:path}", api_missing, methods=ANY),
        Route("/", index),
        Route("/{path:path}", index),
    ]

    async def lifespan(_):
        try:
            await app.start()
        except BaseException as e:
            print(f"startup failed: {e}", file=sys.stderr, flush=True)
            await app.stop()
            raise
        yield
        await app.stop()

    s = Starlette(routes=routes, lifespan=lifespan)
    s.add_middleware(GZipMiddleware, minimum_size=2000)

    inner = s

    async def asgi(scope, receive, send):
        if scope["type"] != "http":
            return await inner(scope, receive, send)
        st = [500]

        async def snd(msg):
            if msg["type"] == "http.response.start":
                st[0] = msg["status"]
                msg = dict(msg)
                msg["headers"] = list(msg.get("headers", [])) + [(b"x-onto-now", app.clock.now().isoformat().encode())]
            await send(msg)
        path = scope["path"]
        if not (path.startswith("/api/") or path.startswith("/sparql")):
            return await inner(scope, receive, snd)
        t0 = time.perf_counter()
        try:
            return await inner(scope, receive, snd)
        finally:
            storemod.log(f"api {scope['method']} {path} {st[0]} {(time.perf_counter() - t0) * 1000:.0f}ms")
    return asgi


class _QP(dict):
    def getlist(self, k):
        v = self.get(k)
        return [v] if v else []


def query_form(text):
    import re
    t = re.sub(r"#[^\n]*", "", text)
    t = re.sub(r"(?is)^\s*((PREFIX|BASE)\s+[^\n]*\n?)*", "", t).strip().upper()
    for f in ("SELECT", "CONSTRUCT", "ASK", "DESCRIBE", "INSERT", "DELETE"):
        if t.startswith(f):
            return f
    return "SELECT"


async def git_grep(root, globs, needles, limit=50, timeout=5):
    args = ["git", "-C", root, "grep", "-l", "-F", "-I"]
    for n in needles:
        if n:
            args += ["-e", n]
    args += ["--"] + list(globs)
    try:
        pr = await asyncio.create_subprocess_exec(*args, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL)
    except OSError:
        return []
    hits = []
    try:
        async with asyncio.timeout(timeout):
            while len(hits) < limit:
                line = await pr.stdout.readline()
                if not line:
                    break
                hits.append(line.decode(errors="replace").rstrip("\n"))
    except TimeoutError:
        pass
    if pr.returncode is None:
        pr.kill()
    await pr.wait()
    return hits
