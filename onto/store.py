import asyncio
import contextvars
import hashlib
import json
import os
import re
import sys
import time

from psycopg import AsyncCursor

from . import terms

SLOW_MS = float(os.environ.get("QUADRA_SLOW_MS") or 200)


def log(line):
    print("quadra info: " + line, file=sys.stderr, flush=True)


class TimedCursor(AsyncCursor):
    async def execute(self, query, params=None, **kw):
        t0 = time.perf_counter()
        try:
            return await super().execute(query, params, **kw)
        finally:
            ms = (time.perf_counter() - t0) * 1000
            if ms >= SLOW_MS:
                q = query if isinstance(query, str) else query.decode() if isinstance(query, bytes) else query.as_string(self.connection)
                log(f"slow sql {ms:.0f}ms {' '.join(q.split())[:300]}")

VMAX = 9223372036854775807

IX_BUILD_SQL = """
insert into ix (term, iri, qname, label, definition, types, prefix, graph, status, owner, marking, replaced_by, since, search)
select t.id, t.lex, pf.qn, x.label, x.def, x.types, coalesce(ns.prefix, ''), coalesce(ns.gkey, ''),
  case when x.dep then 'deprecated' else coalesce(x.status, ns.status, 'draft') end,
  coalesce(ns.owner, ''), coalesce(ns.marking, ''), x.rby, x.since,
  setweight(to_tsvector('simple', x.label || ' ' || regexp_replace(x.label, '[_./:-]', ' ', 'g')), 'A')
  || setweight(to_tsvector('simple', coalesce(pf.qn, '') || ' ' || regexp_replace(t.lex, '[_./:#-]', ' ', 'g')), 'B')
  || setweight(to_tsvector('simple', x.def), 'C')
from ix_todo d
join term t on t.id = d.term and t.kind = 1
left join lateral (select * from ix_ns n where starts_with(t.lex, n.base) order by length(n.base) desc limit 1) ns on true
left join lateral (select n.name || ':' || substr(t.lex, length(n.base) + 1) as qn from ix_pfx n
                   where starts_with(t.lex, n.base) and length(t.lex) > length(n.base)
                     and substr(t.lex, length(n.base) + 1) ~ '^[A-Za-z0-9_][A-Za-z0-9_.:/-]*$' and right(t.lex, 1) <> '.'
                   order by length(n.base) desc limit 1) pf on true
cross join lateral (select
  coalesce(nullif((select o.lex from quad_head q join term o on o.id = q.o left join graph_meta gm on gm.gid = q.g where q.s = t.id and q.p = any(%(lp)s)
                   order by array_position(%(lp)s, q.p), gm.valid_to is not null, gm.valid_to desc, gm.valid_from desc nulls last, o.lang <> 'en', o.lex limit 1), ''),
           (select nullif(concat_ws(' · ', f.c, coalesce(f.k || ': ' || f.v, f.k, f.v, case when f.c is not null then substring(t.lex from '[#/:]([^#/:]+)$') end)), '') from (select (select coalesce((select l.lex from quad_head lq join term l on l.id = lq.o where lq.s = q.o and lq.p = any(%(lp)s) order by array_position(%(lp)s, lq.p), l.lang <> 'en', l.lex limit 1), substring(ct.lex from '[#/:]([^#/:]+)$'), ct.lex) from quad_head q join term ct on ct.id = q.o where q.s = t.id and q.p = %(ty)s and ct.kind = 1 and not starts_with(ct.lex, 'http://www.w3.org/') order by ct.lex limit 1) as c, (select coalesce((select l.lex from quad_head lq join term l on l.id = lq.o where lq.s = q.o and lq.p = any(%(lp)s) order by array_position(%(lp)s, lq.p), l.lang <> 'en', l.lex limit 1), substring(o.lex from '[#/:]([^#/:]+)$'), o.lex) from quad_head q join term o on o.id = q.o join term pt on pt.id = q.p where q.s = t.id and o.kind = 1 and q.p <> %(ty)s and pt.lex ~* '(kind|type|category|status|severity|role|state)$' order by pt.lex, o.lex limit 1) as k, (select o.lex from quad_head q join term o on o.id = q.o join term pt on pt.id = q.p where q.s = t.id and o.kind = 3 and q.p <> all(%(lp)s) and q.p <> all(%(dp)s) and length(o.lex) between 1 and 80 and strpos(o.lex, chr(10)) = 0 order by pt.lex !~* '(name|title|value|code|key|id|number|summary)$', pt.lex, o.lex limit 1) as v) f), 
           substring(t.lex from '[#/:]([^#/:]+)$'), t.lex) as label,
  coalesce((select o.lex from quad_head q join term o on o.id = q.o left join graph_meta gm on gm.gid = q.g where q.s = t.id and q.p = any(%(dp)s)
            order by array_position(%(dp)s, q.p), gm.valid_to is not null, gm.valid_to desc, gm.valid_from desc nulls last, o.lex limit 1), '') as def,
  array(select z.lex from (select distinct o.lex from quad_head q join term o on o.id = q.o where q.s = t.id and q.p = %(ty)s) z
        order by z.lex like 'http://www.w3.org/%%', z.lex) as types,
  nullif((select o.lex from quad_head q join term o on o.id = q.o where q.s = t.id and q.p = %(st)s limit 1), '') as status,
  exists (select 1 from quad_head q join term o on o.id = q.o where q.s = t.id and q.p = %(de)s and o.lex = 'true') as dep,
  (select o.lex from quad_head q join term o on o.id = q.o where q.s = t.id and q.p = %(rb)s limit 1) as rby,
  (select min(added_in) from quad_head q where q.s = t.id) as since) x
where exists (select 1 from quad_head q where q.s = t.id)
"""



IX_COLS = "term, iri, qname, label, definition, types, prefix, graph, status, owner, marking, replaced_by, since, search"

CUT_H_SQL = """
select coalesce(array_agg(m.gid), '{}') as h from graph_meta m
where (%(asof)s::timestamptz is not null and not ((m.valid_from is null or m.valid_from <= %(asof)s::timestamptz)
                                                 and (m.valid_to is null or m.valid_to > %(asof)s::timestamptz)))
   or (cardinality(%(hide)s::text[]) > 0 and m.keys && (array['']::text[] || %(hide)s::text[]))
"""


def cut_sql(src):
    body = IX_BUILD_SQL[IX_BUILD_SQL.index("select "):].replace("from ix_todo d", "from cut_a d").replace("quad_head ", "cut_q ")
    return f"""
with cut_q as not materialized (select * from quad_head where not (g = any(%(cut_h)s::bigint[]))),
cut_a as materialized ({src}),
cut_born as materialized (select d.term from cut_a d
  where exists (select 1 from quad_head q where q.s = d.term and q.p = %(ty)s and q.g = any(%(cut_h)s::bigint[]))
    and not exists (select 1 from quad_head q where q.s = d.term and q.p = %(ty)s and not (q.g = any(%(cut_h)s::bigint[]))))
select (select coalesce(array_agg(term), '{{}}') from cut_a) as a,
       (select coalesce(jsonb_agg(to_jsonb(r)), '[]') from ({body}) r({IX_COLS}) where r.term not in (select term from cut_born)) as r
"""


CUT_ALL = """select q.s as term from quad_head q where q.g = any(%(cut_h)s::bigint[]) group by q.s
  union select q.s from (select distinct q.s from quad_head q where q.g = any(%(cut_h)s::bigint[])) d join quad_head q on q.o = d.s
  where not exists (select 1 from quad_head l where l.s = q.s and l.p = any(%(lp)s))"""

CUT_SOME = """select z.t as term from unnest(%(cut_t)s::bigint[]) z(t)
  where exists (select 1 from quad_head q where q.s = z.t and q.g = any(%(cut_h)s::bigint[]))
     or exists (select 1 from quad_head q join quad_head h on h.s = q.o and h.g = any(%(cut_h)s::bigint[]) where q.s = z.t
                and not exists (select 1 from quad_head l where l.s = z.t and l.p = any(%(lp)s)))"""

VIS = contextvars.ContextVar("vis", default=(None, ()))
GIDS = contextvars.ContextVar("gids", default=None)


def vis_now():
    asof, hide = VIS.get()
    if isinstance(asof, Exception):
        raise asof
    return asof, tuple(hide or ())


THREAD_SQL = """
with c as (select distinct x.id from (
  select q.o as id from quad_head q join term p on p.id = q.p join term o on o.id = q.o
   where q.s = %(t)s and q.g = any(%(g)s::bigint[]) and o.kind = 1 and p.lex ~* '[#/:](has_?)?comments?$'
  union all
  select z.s from (select q.s from quad_head q where q.o = %(t)s and q.p <> %(ty)s and q.g = any(%(g)s::bigint[]) limit 5000) z
   where exists (select 1 from quad_head ty join term k on k.id = ty.o where ty.s = z.s and ty.p = %(ty)s and k.lex ~* '[#/:][a-z_]*comment$')) x),
d as (select n.lex as iri,
  (select o.lex from quad_head q join term p on p.id = q.p join term o on o.id = q.o where q.s = c.id and o.kind = 3 and q.g = any(%(g)s::bigint[])
     and (q.p = any(%(dp)s::bigint[]) or p.lex ~* '[#/:](body|text|content|description|comment|value)$') order by length(o.lex) desc, o.lex limit 1) as body,
  (select array[o.kind::text, o.lex] from quad_head q join term p on p.id = q.p join term o on o.id = q.o where q.s = c.id and q.g = any(%(g)s::bigint[])
     and o.kind in (1, 3) and p.lex ~* '[#/:](author|creator|created_?by|reporter|user)$' order by o.kind, o.lex limit 1) as author,
  (select o.lex from quad_head q join term p on p.id = q.p join term o on o.id = q.o where q.s = c.id and o.kind = 3 and q.g = any(%(g)s::bigint[])
     and p.lex ~* '[#/:](created|created_?at|date_?created|date|timestamp|issued)$' order by o.lex limit 1) as created
  from c join term n on n.id = c.id)
select iri, body, author, created, count(*) over () as total from d order by created nulls last, iri limit %(n)s offset %(off)s
"""


def qsrc(v):
    if v is None:
        return "(select id, g, s, p, o, added_in from quad_head)"
    v = int(v)
    return (f"(select id, g, s, p, o, added_in from quad_head where added_in <= {v} union all "
            f"select id, g, s, p, o, added_in from quad_hist where added_in <= {v} and retired_in > {v})")


class Store:
    lateral_max = 64

    def __init__(self, cfg, pool, schema):
        self.cfg, self.pool, self.schema = cfg, pool, schema
        self._ids = {}
        self._meta_n = -1
        self._meta_lock = None
        self.cap = int((cfg.limits or {}).get("count_cap", 10000))
        self.ix_bg = False
        self.ix = {"full": False, "failed": False, "held": False, "reason": "", "started": None, "finished": None, "terms": 0, "error": "", "passes": 0}
        self.ix_hold = asyncio.Event()
        self.ix_hold.set()
        self.ix_now = lambda: None
        self.ix_changed = lambda: None
        self.ix_done = lambda: None
        self._ix_dirty = asyncio.Event()
        self._ix_task = None

    async def q(self, sql, args=None):
        async with self.pool.connection() as c:
            cur = await c.execute(sql, args)
            return await cur.fetchall() if cur.description else []

    async def q1(self, sql, args=None):
        r = await self.q(sql, args)
        return r[0] if r else None

    async def x(self, sql, args=None):
        async with self.pool.connection() as c:
            await c.execute(sql, args)

    async def head(self):
        r = await self.q1("select coalesce(max(id), 0) as v from version")
        return r["v"]

    async def tid(self, iri):
        if iri in self._ids:
            return self._ids[iri]
        r = await self.q1("select id from term where h = sp_hash(1, %s, '', '')", (iri,))
        if r:
            self._ids[iri] = r["id"]
            return r["id"]
        return None

    async def tids(self, iris):
        out = []
        for i in iris:
            t = await self.tid(i)
            out.append(t if t is not None else -1)
        return out

    def readable_graphs(self, person):
        ms = self.cfg.readable_markings(person)
        return [g["iri"] for g in self.cfg.graphs.values() if g["marking"] in ms]

    def static_graphs(self):
        return [g for g in list(self.cfg.graphs.values()) if g.get("iri") and not self.cfg.prefix_graph(g["key"])]

    def prefix_markings(self):
        return [(pre, (self.cfg.modules.get(m) or {}).get("marking") or "") for pre, m in self.cfg.graph_prefixes]

    async def sync_graph_meta(self):
        if len(self.static_graphs()) == self._meta_n:
            return
        import asyncio
        if self._meta_lock is None:
            self._meta_lock = asyncio.Lock()
        async with self._meta_lock:
            gs = self.static_graphs()
            if len(gs) == self._meta_n:
                return
            iris, keys, marks = [g["iri"] for g in gs], [g["key"] for g in gs], [g.get("marking") or "" for g in gs]
            pm = self.prefix_markings()
            pres, pmarks = [p for p, _ in pm], [m for _, m in pm]
            async with self.pool.connection() as c:
                async with c.transaction():
                    await c.execute("""insert into graph_meta (gid, iri, key, marking)
                                       select sp_intern(row(1, x.i, '', '')::rt), x.i, x.k, x.m from unnest(%s::text[], %s::text[], %s::text[]) as x(i, k, m)
                                       on conflict (gid) do update set iri = excluded.iri, key = excluded.key, marking = excluded.marking
                                       where (graph_meta.iri, graph_meta.key, graph_meta.marking) is distinct from (excluded.iri, excluded.key, excluded.marking)""",
                                    (iris, keys, marks))
                    await c.execute("""update graph_meta m set marking = x.m from unnest(%s::text[], %s::text[]) as x(p, m)
                                       where starts_with(m.iri, x.p) and m.marking <> x.m""", (pres, pmarks))
                    await c.execute("""delete from graph_meta where not (iri = any(%s::text[]))
                                       and not exists (select 1 from unnest(%s::text[]) p where starts_with(iri, p))""", (iris, pres))
            self._meta_n = len(gs)

    async def graph_validity(self, gs):
        await self.sync_graph_meta()
        rows = {r["iri"]: r for r in await self.q("select iri, key, valid_from, valid_to, keys from graph_meta where iri = any(%s::text[])", ([g["iri"] for g in gs],))}
        import datetime
        utc = datetime.timezone.utc
        out = []
        for g in sorted(gs, key=lambda g: g["key"]):
            r = rows.get(g["iri"]) or {}
            out.append({"graph": g["key"], "iri": g["iri"], "valid_from": r["valid_from"].astimezone(utc).isoformat() if r.get("valid_from") else None,
                        "valid_to": r["valid_to"].astimezone(utc).isoformat() if r.get("valid_to") else None, "keys": r.get("keys") or []})
        return out

    async def set_graph_validity(self, items):
        await self.sync_graph_meta()
        async with self.pool.connection() as c:
            cur = await c.execute("""insert into graph_meta (gid, iri, key, marking, valid_from, valid_to, keys)
                                     select sp_intern(row(1, u.i, '', '')::rt), u.i, u.g, u.m, u.f, u.t,
                                            coalesce((select array_agg(e) from jsonb_array_elements_text(u.k) e), '{}')
                                     from unnest(%s::text[], %s::text[], %s::text[], %s::timestamptz[], %s::timestamptz[], %s::jsonb[]) as u(i, g, m, f, t, k)
                                     on conflict (gid) do update set valid_from = excluded.valid_from, valid_to = excluded.valid_to, keys = excluded.keys""",
                                  ([x["iri"] for x in items], [x["key"] for x in items], [x["marking"] for x in items],
                                   [x["valid_from"] for x in items], [x["valid_to"] for x in items], [json.dumps(x["keys"]) for x in items]))
            n = cur.rowcount
        async with self.pool.connection() as c:
            async with c.transaction():
                await self._lock(c)
                args = await self._ix_args()
                await self._todo(c, "select distinct q.s from quad_head q join term g on g.id = q.g where g.kind = 1 and g.lex = any(%(gi)s::text[])",
                                 dict(args, gi=[x["iri"] for x in items]))
                await self._reindex_todo(c, args)
        return n

    async def readable_gids(self, person):
        d = GIDS.get()
        key = tuple(sorted(self.cfg.readable_markings(person)))
        if d is not None and key in d:
            return d[key]
        ids = await self.vis_gids(person)
        if d is not None:
            d[key] = ids
        return ids

    def short(self, nt):
        return self.cfg.prefixes.short(nt)

    async def labels(self, iris, cut=None):
        iris = [i for i in set(iris) if i]
        if not iris:
            return {}
        rows = await self.q(*self.cut_wrap("select term, iri, label from ix where iri = any(%s)", [iris], cut))
        out = {r["iri"]: r["label"] for r in rows}
        if not cut:
            hs, cr = await self.cut_rows([r["term"] for r in rows])
            for r in rows:
                if r["term"] in cr:
                    c = cr[r["term"]]
                    if c:
                        out[r["iri"]] = c["label"]
                    else:
                        out.pop(r["iri"], None)
        return out

    def ix_rows(self):
        ns = []
        for n in self.cfg.namespaces:
            gk = self.cfg.graph_key_for(n["iri"])
            g = self.cfg.graph_info(gk) if gk else None
            ns.append((n["iri"], n["prefix"], gk or "", (g or {}).get("steward") or "", (g or {}).get("marking") or "", self.cfg.default_status(g)))
        pf = sorted({base: name for name, base in self.cfg.prefixes.pairs}.items())
        return ns, [(b, n) for b, n in pf]

    def ix_hash(self):
        ns, pf = self.ix_rows()
        return hashlib.sha256(json.dumps([ns, pf, self.cfg.label_preds, self.cfg.def_preds, "label2", "current"]).encode()).hexdigest()

    async def _ix_args(self):
        return {"lp": await self.tids(self.cfg.label_preds), "dp": await self.tids(self.cfg.def_preds),
                "ty": await self.tid(terms.RDF_TYPE) or -1, "st": await self.tid(terms.STATUS) or -1,
                "de": await self.tid(terms.DEPRECATED) or -1, "rb": await self.tid(terms.REPLACED_BY) or -1}

    async def _todo(self, c, sql, args=None):
        await c.execute("drop table if exists ix_todo")
        await c.execute("create temp table ix_todo (term bigint primary key) on commit drop")
        await c.execute("insert into ix_todo " + sql + " on conflict do nothing", args)

    async def _reindex_todo(self, c, args):
        await c.execute("insert into ix_todo select distinct q.s from ix_todo d join quad_head q on q.o = d.term "
                        "where not exists (select 1 from quad_head l where l.s = q.s and l.p = any(%(lp)s)) on conflict do nothing", args)
        await c.execute("delete from ix using ix_todo d where ix.term = d.term")
        await c.execute(IX_BUILD_SQL, args)

    async def _lock(self, c):
        await c.execute("select pg_advisory_xact_lock(hashtext(current_schema() || ':ix'))")

    async def _head(self, c):
        return (await (await c.execute("select coalesce(max(id), 0) as v from version")).fetchone())["v"]

    async def _rebuild(self, c, args, why="requested"):
        t0 = time.monotonic()
        head = await self._head(c)
        ns, pf = self.ix_rows()
        await c.execute("delete from ix_ns")
        await c.execute("delete from ix_pfx")
        async with c.cursor() as cur:
            await cur.executemany("insert into ix_ns (base, prefix, gkey, owner, marking, status) values (%s, %s, %s, %s, %s, %s)", ns)
            await cur.executemany("insert into ix_pfx (base, name) values (%s, %s)", pf)
        await c.execute("delete from ix")
        await self._todo(c, "select distinct s from quad_head")
        n = (await c.execute(IX_BUILD_SQL, args)).rowcount
        await c.execute("""insert into ix_state (id, version, config) values (1, %s, %s)
                           on conflict (id) do update set version = excluded.version, config = excluded.config""", (head, self.ix_hash()))
        log(f"ix rebuild {why} {n} terms {(time.monotonic() - t0) * 1000:.0f}ms")
        return n

    async def _stale(self, c):
        st = await (await c.execute("select version, config from ix_state where id = 1")).fetchone()
        if not st:
            return "new"
        if st["config"] != self.ix_hash():
            return "config"
        return None

    async def _incremental(self, c, args):
        st = await (await c.execute("select version from ix_state where id = 1")).fetchone()
        head = await self._head(c)
        if head <= st["version"]:
            return
        await self._todo(c, "select distinct s from edit_all where version > %s and version <= %s", (st["version"], head))
        await self._reindex_todo(c, args)
        await c.execute("update ix_state set version = %s where id = 1", (head,))

    async def catch_up(self, c):
        await self._lock(c)
        args = await self._ix_args()
        why = await self._stale(c)
        if why:
            await self._rebuild(c, args, why)
        else:
            await self._incremental(c, args)

    async def index(self):
        if not self.ix_bg:
            async with self.pool.connection() as c:
                async with c.transaction():
                    await self.catch_up(c)
            return
        if not self._ix_task:
            self._ix_dirty.set()
            return
        async with self.pool.connection() as c:
            async with c.transaction():
                got = await (await c.execute("select pg_try_advisory_xact_lock(hashtext(current_schema() || ':ix')) as ok")).fetchone()
                if not got["ok"] and not self.ix["full"]:
                    await self._lock(c)
                    got = {"ok": True}
                if got["ok"] and not await self._stale(c):
                    await self._incremental(c, await self._ix_args())
                    return
        self._ix_dirty.set()

    def ix_status(self):
        s = self.ix
        o = {"state": "rebuilding" if s["full"] else "failed" if s["failed"] else "starting" if self.ix_bg and not s["passes"] else "ready",
             "started": s["started"], "finished": s["finished"], "terms": s["terms"]}
        if s["full"]:
            o["reason"] = s["reason"]
        if s["failed"]:
            o["error"] = s["error"]
        if s["held"]:
            o["held"] = True
        return o

    def _ix_set(self, full, why=None):
        s = self.ix
        if full and not s["full"]:
            s.update(full=True, failed=False, reason=why or "", started=self.ix_now())
        elif not full and s["full"]:
            s.update(full=False, finished=self.ix_now())
        self.ix_changed()

    async def _ix_hold(self):
        if not self.ix_hold.is_set():
            self.ix["held"] = True
            self.ix_changed()
            await self.ix_hold.wait()
            self.ix["held"] = False

    async def _ix_work(self):
        async with self.pool.connection() as c:
            why = await self._stale(c)
        if why:
            self._ix_set(True, why)
        n = None
        async with self.pool.connection() as c:
            async with c.transaction():
                await self._lock(c)
                args = await self._ix_args()
                why = await self._stale(c)
                if why:
                    self._ix_set(True, why)
                    n = await self._rebuild(c, args, why)
                    await self._ix_hold()
                else:
                    await self._incremental(c, args)
                v = (await (await c.execute("select version from ix_state where id = 1")).fetchone())["version"]
        if n is not None:
            self.ix["terms"] = n
        if await self.head() > v:
            self._ix_dirty.set()
            return
        self.ix["passes"] += 1
        if self.ix["full"]:
            self._ix_set(False)
            self.ix_done()
        else:
            self.ix_changed()

    async def _ix_loop(self):
        while True:
            await self._ix_dirty.wait()
            self._ix_dirty.clear()
            try:
                await self._ix_work()
            except asyncio.CancelledError:
                raise
            except Exception as e:
                log(f"ix rebuild failed: {e}")
                self.ix.update(full=False, failed=True, error=str(e), passes=self.ix["passes"] + 1)
                self.ix_changed()

    def ix_start(self):
        if self.ix_bg and not self._ix_task:
            self._ix_task = asyncio.ensure_future(self._ix_loop())
        return self._ix_task

    async def rebuild(self):
        async with self.pool.connection() as c:
            async with c.transaction():
                await self._lock(c)
                await self._rebuild(c, await self._ix_args())

    async def reset_begin(self, c, to):
        await self.catch_up(c)
        await self._todo(c, "select distinct s from edit_all where version > %s", (to,))
        return await self._ix_args()

    async def reset_end(self, c, to, args):
        await self._reindex_todo(c, args)
        await c.execute("update ix_state set version = %s where id = 1", (to,))

    async def count_cap(self, sql, args, cap=None, cut=None):
        cap = cap or self.cap
        r = await self.q1(*self.cut_wrap(f"select count(*) as n from ({sql} limit {cap + 1}) z", args, cut))
        return min(r["n"], cap), r["n"] > cap

    async def cut_h(self):
        asof, hide = vis_now()
        if not asof and not hide:
            return None
        return (await self.q1(CUT_H_SQL, {"asof": asof, "hide": list(hide)}))["h"] or None

    async def cut(self, vis=None):
        hs = await self.cut_h()
        if not hs:
            return None
        args = dict(await self._ix_args(), cut_h=hs)
        r = await self.q1(cut_sql(CUT_ALL), args)
        return {"h": hs, "a": r["a"], "r": json.dumps(r["r"])}

    async def cut_rows(self, ids):
        hs = await self.cut_h()
        ids = [i for i in ids if i is not None and i >= 0]
        if not hs or not ids:
            return None, {}
        r = await self.q1(cut_sql(CUT_SOME), dict(await self._ix_args(), cut_h=hs, cut_t=ids))
        rows = {x["term"]: x for x in r["r"]}
        return hs, {t: rows.get(t) for t in r["a"]}

    async def vis_gids(self, person):
        asof, hide = vis_now()
        await self.sync_graph_meta()
        a = {"ms": [""] + sorted(m for m in self.cfg.readable_markings(person) if m)}
        sql = "select 0::bigint as id union all select m.gid from graph_meta m where m.marking = any(%(ms)s)"
        if asof:
            a["asof"] = asof
            sql += " and (m.valid_from is null or m.valid_from <= %(asof)s::timestamptz) and (m.valid_to is null or m.valid_to > %(asof)s::timestamptz)"
        if hide:
            a["hide"] = [""] + list(hide)
            sql += " and not (m.keys && %(hide)s::text[])"
        rm = self.cfg.readable_markings(person)
        pre = [p for p, m in self.prefix_markings() if m in rm]
        if pre:
            a["pre"] = pre
            sql += (" union all select gr.id from graph gr join term t on t.id = gr.id where t.kind = 1"
                    " and exists (select 1 from unnest(%(pre)s::text[]) x where starts_with(t.lex, x)) and not exists (select 1 from graph_meta m where m.gid = gr.id)")
        return [r["id"] for r in await self.q(sql, a)]

    async def cut_hidden(self, t):
        hs, rows = await self.cut_rows([t])
        return bool(hs) and t in rows and rows[t] is None

    @staticmethod
    def cut_wrap(sql, args, cut):
        if not cut or not cut["a"]:
            return sql, args
        head = (f"ix as not materialized (select {IX_COLS} from ix where term not in (select unnest(%s::bigint[])) "
                f"union all select {IX_COLS} from jsonb_populate_recordset(null::ix, %s::jsonb))")
        sql = sql.lstrip()
        sql = "with " + head + ", " + sql[5:] if sql.startswith("with ") else "with " + head + " " + sql
        return sql, [cut["a"], cut["r"]] + list(args or [])

    def _filters(self, f, person, skip=None):
        w, a = [], []
        ms = list(self.cfg.readable_markings(person))
        w.append("marking = any(%s)")
        a.append(ms)
        for dim, col in (("prefix", "prefix"), ("status", "status"), ("owner", "owner"), ("graph", "graph")):
            vals = f.get(dim) or []
            if vals and dim != skip:
                w.append(f"{col} = any(%s)")
                a.append(vals)
        if f.get("type") and skip != "type":
            w.append("types && %s")
            a.append(f["type"])
        q = (f.get("q") or "").strip()
        if q:
            w.append("(search @@ plainto_tsquery('simple', %s) or lower(label) like %s or lower(iri) like %s or lower(qname) like %s)")
            like = "%" + q.lower().replace("%", "") + "%"
            a += [q, like, like, like]
        return " and ".join(w) or "true", a

    async def _facet(self, dim, f, person, ms, cut=None):
        w, a = self._filters(f, person, skip=dim)
        cap = self.cap
        if dim == "type":
            rows = await self.q(*self.cut_wrap(f"""with s as (select types from ix where {w} limit {cap + 1}),
                                    c as (select k, count(*) as n from s, unnest(s.types) k group by k)
                                    select c.k, c.n, (select count(*) from s) > {cap} as capped from c left join ix l on l.iri = c.k
                                    order by lower(coalesce(l.label, substring(c.k from '[#/:]([^#/:]+)$'), c.k)) collate "C", c.k collate "C" limit 500""", a, cut))
        else:
            sql = f"""with s as (select {dim} as k from ix where {w} limit {cap + 1})
                      select k, count(*) as n, (select count(*) from s) > {cap} as capped from s group by k"""
            rows = await self.q(*self.cut_wrap(sql, a, cut))
        return [(r["k"], r["n"], r["capped"]) for r in rows]

    async def search(self, f, person, page=1, size=50, sort="relevance"):
        cut = await self.cut()
        w, a = self._filters(f, person)
        ms = list(self.cfg.readable_markings(person))
        q = (f.get("q") or "").strip()
        cap = self.cap
        page = max(1, min(page, max(1, cap // size)))
        total, capped = await self.count_cap(f"select 1 from ix where {w}", a, cut=cut)
        if sort == "relevance" and q:
            rows = await self.q(*self.cut_wrap(f"""select ix.* from ix join (select term from ix where {w} and lower(label) = %s
                                    union select term from (select term from ix where {w} limit {cap}) c) z using (term)
                                  order by ts_rank(search, plainto_tsquery('simple', %s)) desc, (lower(label) = %s) desc,
                                           similarity(lower(label), %s) desc, label limit %s offset %s""",
                                a + [q.lower()] + a + [q, q.lower(), q.lower(), size, (page - 1) * size], cut))
        else:
            order = "since desc nulls last, label" if sort == "recent" else "label"
            rows = await self.q(*self.cut_wrap(f"select * from ix where {w} order by {order} limit %s offset %s", a + [size, (page - 1) * size], cut))
        facets = {d: await self._facet(d, f, person, ms, cut) for d in ("prefix", "status", "owner", "type")}
        tl = await self.labels([k for k, _, _ in facets["type"]], cut)
        types_all = set()
        for r in rows:
            types_all.update(r["types"])
        tl.update(await self.labels(list(types_all), cut))
        hi = await self.with_instances([r["term"] for r in rows], person, cut)
        lab = {"prefix": lambda k: k + ":" if k else "(none)", "type": lambda k: tl.get(k) or terms.local_name(k),
               "status": self.cfg.status_label, "owner": self.cfg.group_label}
        return {"total": total, "total_capped": capped, "cap": cap, "page": page, "size": size,
                "items": [dict(self.item(r, tl), has_instances=r["term"] in hi) for r in rows],
                "facets": {d: sorted(({"value": k, "label": lab[d](k), "n": n, "capped": c} for k, n, c in facets[d]),
                                     key=lambda e: ((e["label"] or "").encode().lower(), (e["value"] or "").encode())) for d in facets}}

    async def with_instances(self, ids, person, cut=None):
        ids = [i for i in ids if i is not None and i >= 0]
        ty = await self.tid(terms.RDF_TYPE)
        if not ids or ty is None:
            return set()
        rows = await self.q("select t from unnest(%s::bigint[]) t where exists (select 1 from quad_head q where q.p = %s and q.o = t and q.g = any(%s)"
                            " and not (q.g = any(%s::bigint[])))", (ids, ty, await self.readable_gids(person), cut["h"] if cut else []))
        return {r["t"] for r in rows}

    def item(self, r, tl=None):
        tl = tl or {}
        return {"iri": r["iri"], "qname": r["qname"], "label": r["label"], "definition": r["definition"],
                "types": [{"iri": t, "label": tl.get(t) or terms.local_name(t)} for t in r["types"]],
                "prefix": r["prefix"], "graph": r["graph"], "status": r["status"], "status_label": self.cfg.status_label(r["status"]),
                "owner": r["owner"], "owner_label": self.cfg.group_label(r["owner"]), "marking": r["marking"],
                "replaced_by": r["replaced_by"], "since": r["since"]}

    async def similar(self, text, person, limit=10):
        ms = list(self.cfg.readable_markings(person))
        cut = await self.cut()
        rows = await self.q(*self.cut_wrap("""select *, greatest(similarity(lower(label), lower(%s)), similarity(lower(definition), lower(%s))) as score
                               from ix where marking = any(%s) and (lower(label) %% lower(%s) or lower(definition) %% lower(%s))
                               order by score desc limit %s""", [text, text, ms, text, text, limit], cut))
        return [dict(self.item(r), score=round(r["score"], 3)) for r in rows]

    async def resolve(self, iri, version=None):
        seen = [iri]
        cur = iri
        rb = await self.tid(terms.REPLACED_BY)
        for _ in range(8):
            t = await self.tid(cur)
            if t is None or rb is None:
                break
            r = await self.q1(f"select o.lex from {qsrc(version)} q join term o on o.id = q.o where q.s = %s and q.p = %s limit 1", (t, rb))
            if not r or r["lex"] in seen:
                break
            cur = r["lex"]
            seen.append(cur)
        return {"iri": cur, "chain": seen}

    SKOS_MATCH = [terms.SKOS + x for x in ("exactMatch", "closeMatch", "broadMatch", "narrowMatch", "relatedMatch")]

    @staticmethod
    def cursor(v):
        try:
            return [int(x) for x in v.split(".")] if v else None
        except ValueError:
            return None

    async def facts(self, iri, person, version=None, direction="out", preds=None, after=None, size=50, skip=None):
        t = await self.tid(iri)
        if t is None:
            return {"items": [], "next": None}
        if await self.cut_hidden(t):
            return {"items": [], "next": None}
        gids = await self.readable_gids(person)
        col, other = ("s", "o") if direction == "out" else ("o", "s")
        keys = ("p", "o", "g") if direction == "out" else ("s", "p", "g")
        w = f"q.{col} = %s and q.g = any(%s)"
        a = [t, gids]
        if preds is not None:
            pids = [x for x in await self.tids(list(preds)) if x >= 0] if preds else []
            w += " and q.p = any(%s)"
            a.append(pids or [-1])
        if skip:
            sids = [x for x in await self.tids(list(skip)) if x >= 0]
            if sids:
                w += " and q.p <> all(%s)"
                a.append(sids)
        cur = self.cursor(after) if isinstance(after, str) else after
        if cur and len(cur) == 3:
            w += f" and (q.{keys[0]}, q.{keys[1]}, q.{keys[2]}) > (%s, %s, %s)"
            a += cur
        kl = ", ".join(f"q.{k}" for k in keys)
        rows = await self.q(f"""
            select z.id, sp_ntid(z.p) as p, sp_ntid(z.x) as x, sp_ntid(z.g) as g, z.added_in, z.k,
              (select string_agg(sp_ntid(qs.source), ' ') from quad_source qs where qs.quad = z.id) as src,
              (select m.cs from vmeta m where m.version = z.added_in) as cs
            from (select q.id, q.p, q.{other} as x, q.g, q.added_in, array[{kl}] as k
                  from {qsrc(version)} q where {w} order by {kl} limit %s) z order by z.k""", a + [size + 1])
        nxt = None
        if len(rows) > size:
            rows = rows[:size]
            nxt = ".".join(str(x) for x in rows[-1]["k"])
        iris = []
        for r in rows:
            for k in ("p", "x"):
                if r[k] and r[k].startswith("<"):
                    iris.append(r[k][1:-1])
        lab = await self.labels(iris)
        items = []
        for r in rows:
            items.append({"p": self.term_view(r["p"], lab), "value": self.term_view(r["x"], lab), "graph": r["g"][1:-1] if r["g"] else "",
                          "since": r["added_in"], "cs": r["cs"], "source": [self.term_view(s, lab) for s in (r["src"] or "").split()]})
        return {"items": items, "next": nxt}

    def term_view(self, nt, lab=None):
        lab = lab or {}
        t = terms.parse(nt)
        if t is None:
            return None
        if t["type"] == "uri":
            return {"kind": "iri", "iri": t["value"], "qname": self.cfg.prefixes.qname(t["value"]), "label": lab.get(t["value"]),
                    "nt": nt}
        if t["type"] == "literal":
            dt = t.get("datatype")
            return {"kind": "literal", "value": t["value"], "datatype": dt, "dt_short": self.cfg.prefixes.qname(dt) if dt else None,
                    "lang": t.get("xml:lang"), "nt": nt}
        return {"kind": "bnode", "value": t["value"], "nt": nt}

    async def head_row(self, iri, person):
        r = await self.q1("select * from ix where iri = %s", (iri,))
        t = await self.tid(iri)
        if not r and t is None:
            return None, None, None
        hs, cr = await self.cut_rows([t] if t is not None else [])
        if t in cr:
            if not cr[t]:
                return None, None, None
            r = dict(cr[t], since=cr[t].get("since"))
        if r and r["marking"] not in self.cfg.readable_markings(person):
            return {"iri": iri, "forbidden": True}, t, r
        tl = await self.labels(r["types"] if r else [])
        base = self.item(r, tl) if r else {"iri": iri, "qname": self.cfg.prefixes.qname(iri), "label": terms.local_name(iri), "types": [],
                                            "status": "", "status_label": "", "owner": "", "owner_label": "", "marking": "", "definition": ""}
        base["has_instances"] = t is not None and t in await self.with_instances([t], person)
        return base, t, r

    async def redirects_in(self, t, limit=20):
        rb = await self.tid(terms.REPLACED_BY)
        if rb is None or t is None:
            return [], False
        rows = await self.q("""select s.lex, z.added_in from (select q.s, q.added_in from quad_head q where q.p = %s and q.o = %s order by q.s limit %s) z
                               join term s on s.id = z.s order by z.s""", (rb, t, limit + 1))
        return [{"iri": x["lex"], "qname": self.cfg.prefixes.qname(x["lex"]), "since": x["added_in"]} for x in rows[:limit]], len(rows) > limit

    async def term(self, iri, person, version=None, size=50):
        base, t, r = await self.head_row(iri, person)
        if base is None or base.get("forbidden"):
            return base
        gk = self.cfg.graph_key_for(iri)
        g = self.cfg.graphs.get(gk) if gk else None
        redirects, more = await self.redirects_in(t)
        rel = await self.q1("select name from release where version >= %s order by version limit 1", (r["since"] if r and r["since"] else VMAX,))
        ns = self.cfg.ns_for(iri)
        base.update({
            "facts": await self.facts(iri, person, version, "out", size=size), "redirects_in": redirects, "redirects_more": more,
            "namespace": (ns["prefix"] + ":") if ns else "", "module": g["module"] if g else None, "graph_iri": g["iri"] if g else None,
            "read_only": bool(g and g["read_only"]) or self.cfg.in_ontology(iri), "marking_label": self.cfg.markings.get(base.get("marking") or "", {}).get("label", ""),
            "release": rel["name"] if rel else None, "version": version,
        })
        return base

    async def tab_count(self, iri, person, tab, version=None, preds=None):
        t = await self.tid(iri)
        if tab == "changesets":
            return await self.count_cap("select 1 from cs where subjects @> array[%s]", (iri,))
        if tab == "comments":
            return await self.count_cap("select 1 from comment where target = %s", (iri,))
        if t is None or await self.cut_hidden(t):
            return 0, False
        if tab == "history":
            return await self.count_cap("""
                with recursive v(version) as (
                  (select e.version from edit_all e where e.s = %(t)s order by e.version desc limit 1)
                  union all
                  select (select e.version from edit_all e where e.s = %(t)s and e.version < v.version order by e.version desc limit 1) from v where v.version is not null)
                select version from v where version is not null""", {"t": t})
        gids = await self.readable_gids(person)
        col = "o" if tab == "links" else "s"
        w, a = f"q.{col} = %s and q.g = any(%s)", [t, gids]
        if preds is not None:
            pids = [x for x in await self.tids(list(preds)) if x >= 0]
            w += " and q.p = any(%s)"
            a.append(pids or [-1])
        return await self.count_cap(f"select 1 from {qsrc(version)} q where {w}", a)

    async def preview(self, iri, person, version=None, size=6):
        base, t, r = await self.head_row(iri, person)
        if base is None or base.get("forbidden"):
            return base
        base["facts"] = (await self.facts(iri, person, version, "out", size=size, skip=[terms.RDF_TYPE, terms.RDFS + "label"]))["items"]
        return base

    async def history(self, iri, before=None, limit=50, cap=1000):
        t = await self.tid(iri)
        if t is None:
            return {"items": [], "next": None}
        b = int(before) if before else VMAX
        rows = await self.q(f"""
            with recursive v(version) as (
              (select e.version from edit_all e where e.s = %(t)s and e.version < %(b)s order by e.version desc limit 1)
              union all
              select (select e.version from edit_all e where e.s = %(t)s and e.version < v.version order by e.version desc limit 1) from v where v.version is not null)
            select z.version, c.adds, c.retires, c.n > {cap} as capped, m.title, m.cs, m.author, m.at, m.action
            from (select version from v where version is not null limit %(n)s) z
            left join vmeta m on m.version = z.version
            cross join lateral (select count(*) filter (where y.op = 1) as adds, count(*) filter (where y.op = 2) as retires, count(*) as n
                                from (select e.op from edit_all e where e.s = %(t)s and e.version = z.version limit {cap + 1}) y) c
            order by z.version desc""", {"t": t, "b": b, "n": limit + 1})
        nxt = None
        if len(rows) > limit:
            rows = rows[:limit]
            nxt = rows[-1]["version"]
        return {"items": [{"version": r["version"], "adds": r["adds"], "retires": r["retires"], "capped": r["capped"], "title": r["title"], "cs": r["cs"],
                           "author": r["author"], "at": r["at"].isoformat() if r["at"] else None, "action": r["action"]} for r in rows], "next": nxt}

    async def versions(self, page=1, size=50, releases=False, prefix=None, breaking=False):
        w, a = ["v.id > 0"], []
        if releases:
            w.append("exists (select 1 from release r where r.version = v.id)")
        if prefix:
            g = [k for k, gg in self.cfg.graphs.items() if any(n["prefix"] == prefix and self.cfg.graph_key_for(n["iri"]) == k for n in self.cfg.namespaces)]
            w.append("m.graphs && %s")
            a.append(g or ["-"])
        if breaking:
            w.append("exists (select 1 from cs where cs.id = m.cs and cs.class = 'breaking')")
        wh = " and ".join(w)
        total = (await self.q1(f"select count(*) as n from version v left join vmeta m on m.version = v.id where {wh}", a))["n"]
        nrel = (await self.q1("select count(*) as n from release"))["n"]
        rows = await self.q(f"""select v.id, coalesce(m.adds, v.adds) as adds, coalesce(m.retires, v.retires) as retires, v.at, m.title, m.cs, m.author, m.action, m.kind, m.graphs, m.at as mat,
                                  (select array_agg(name order by name) from release r where r.version = v.id) as rels
                                from version v left join vmeta m on m.version = v.id where {wh}
                                order by v.id desc limit %s offset %s""", a + [size, (page - 1) * size])
        head = await self.head()
        return {"total": total, "releases": nrel, "head": head, "items": [
            {"version": r["id"], "adds": r["adds"], "retires": r["retires"], "at": (r["mat"] or r["at"]).isoformat(),
             "title": r["title"] or "", "cs": r["cs"], "author": r["author"], "action": r["action"], "kind": r["kind"],
             "graphs": r["graphs"] or [], "releases": r["rels"] or [], "latest": r["id"] == head} for r in rows]}

    async def _diff_rows(self, lo, hi, gids, key, n):
        k0 = key or (-1, -1, -1, -1)
        cols = "e.version, e.seq, e.op, e.g, e.s, e.p, e.o"
        if hi - lo <= self.lateral_max:
            rows = await self.q(f"""select {cols} from version vs cross join lateral (
                                      select {cols} from edit_all e where e.version = vs.id and e.g = any(%(g)s) and (e.s, e.p, e.o, e.g) > (%(s)s, %(p)s, %(o)s, %(gg)s)
                                      order by e.s, e.p, e.o, e.g, e.seq limit %(n)s) e
                                    where vs.id > %(lo)s and vs.id <= %(hi)s""",
                                {"lo": lo, "hi": hi, "g": gids, "s": k0[0], "p": k0[1], "o": k0[2], "gg": k0[3], "n": n})
            per = {}
            for r in rows:
                per.setdefault(r["version"], []).append(r)
            cut = [max((r["s"], r["p"], r["o"], r["g"]) for r in rs) for rs in per.values() if len(rs) >= n]
        else:
            rows = await self.q(f"""select {cols} from edit_all e where (e.s, e.p, e.o, e.g) > (%(s)s, %(p)s, %(o)s, %(gg)s)
                                      and e.version > %(lo)s and e.version <= %(hi)s and e.g = any(%(g)s)
                                    order by e.s, e.p, e.o, e.g, e.version, e.seq limit %(n)s""",
                                {"lo": lo, "hi": hi, "g": gids, "s": k0[0], "p": k0[1], "o": k0[2], "gg": k0[3], "n": n})
            cut = [(rows[-1]["s"], rows[-1]["p"], rows[-1]["o"], rows[-1]["g"])] if len(rows) >= n else []
        if not cut:
            return rows, None
        edge = min(cut)
        keep = [r for r in rows if (r["s"], r["p"], r["o"], r["g"]) < edge]
        if keep:
            return keep, max((r["s"], r["p"], r["o"], r["g"]) for r in keep)
        full = await self.q(f"""select {cols} from edit_all e where e.s = %s and e.p = %s and e.o = %s and e.g = %s and e.version > %s and e.version <= %s""",
                            (edge[0], edge[1], edge[2], edge[3], lo, hi))
        return full, edge

    @staticmethod
    def _net(rows):
        by = {}
        for r in rows:
            by.setdefault((r["s"], r["p"], r["o"], r["g"]), []).append(r)
        out = []
        for k in sorted(by):
            es = sorted(by[k], key=lambda r: (r["version"], r["seq"]))
            if es[0]["op"] == es[-1]["op"]:
                out.append((k, es[-1]["op"], es[-1]["version"]))
        return out

    async def diff(self, a, b, person, after=None, size=200, budget=20000):
        lo, hi = min(a, b), max(a, b)
        gids = await self.readable_gids(person)
        key = tuple(int(x) for x in after.split(".")) if after else None
        size = max(1, min(1000, size))
        facts, scanned = [], 0
        while True:
            rows, key = await self._diff_rows(lo, hi, gids, key, size)
            facts += self._net(rows)
            scanned += len(rows)
            if key is None or len(facts) >= size or scanned >= budget:
                break
        if len(facts) > size:
            facts = facts[:size]
            key = facts[-1][0]
        ids = sorted({x for k, _, _ in facts for x in (k[0], k[1], k[2])})
        nt = {r["id"]: r["nt"] for r in await self.q("select u as id, sp_ntid(u) as nt from unnest(%s::bigint[]) u", (ids,))} if ids else {}
        items = [{"op": "+" if op == 1 else "-", "s": self.short(nt[k[0]]), "p": self.short(nt[k[1]]), "o": self.short(nt[k[2]]),
                  "s_iri": nt[k[0]][1:-1] if nt[k[0]].startswith("<") else nt[k[0]], "version": v} for k, op, v in facts]
        return {"from": lo, "to": hi, "items": items, "next": ".".join(map(str, key)) if key else None}

    async def diff_count(self, a, b, person, cap=10000, budget=200000):
        lo, hi = min(a, b), max(a, b)
        gids = await self.readable_gids(person)
        key, adds, rets, scanned = None, 0, 0, 0
        while True:
            rows, key = await self._diff_rows(lo, hi, gids, key, 5000)
            for _, op, _ in self._net(rows):
                if op == 1:
                    adds += 1
                else:
                    rets += 1
            scanned += len(rows)
            if key is None or adds + rets > cap or scanned >= budget:
                break
        return {"from": lo, "to": hi, "adds": adds, "retires": rets, "capped": key is not None, "cap": cap}


def action_label(key, acts):
    if key in acts:
        return acts[key].get("label", key)
    return {"importRdf": "Import", "bulkLoad": "Bulk load", "sparqlUpdate": "SPARQL update", "setValue": "Change value", "addValue": "Add value",
            "removeValue": "Remove value", "createTerm": "Add term", "deprecate": "Deprecate", "setStatus": "Change status",
            "attachSource": "Add citation", "map": "Add mapping", "promote": "Promote", "revert": "Revert", "migration": "Import",
            "workspace": "Workspace"}.get(key, key)


def turtle(qs, prefixes):
    by = {}
    for g, s, p, o in qs:
        by.setdefault(s, {}).setdefault(p, set()).add(o)
    used = set()

    def sh(nt):
        if nt.startswith("<"):
            q = prefixes.qname(nt[1:-1])
            if q and not re.fullmatch(r"[A-Za-z][\w\-.]*:[\w:][\w\-.:]*", q) or (q and q.endswith(".")):
                q = None
            if q:
                used.add(q.split(":", 1)[0])
                return q
            return nt
        if nt.startswith('"'):
            t = terms.parse(nt)
            dt = t.get("datatype")
            if dt == terms.XSD + "integer" and re.fullmatch(r"[+-]?\d+", t["value"]):
                return t["value"]
            if dt == terms.XSD + "boolean" and t["value"] in ("true", "false"):
                return t["value"]
            if dt:
                q = prefixes.qname(dt)
                if q and re.fullmatch(r"[A-Za-z][\w\-.]*:[\w:][\w\-.:]*", q) and not q.endswith("."):
                    used.add(q.split(":", 1)[0])
                    return '"' + terms.esc(t["value"]) + '"^^' + q
        return nt

    body = []
    for s in sorted(by):
        preds = by[s]
        order = sorted(preds, key=lambda p: (p != "<" + terms.RDF_TYPE + ">", p))
        lines = []
        for p in order:
            ps = "a" if p == "<" + terms.RDF_TYPE + ">" else sh(p)
            objs = sorted(sh(o) for o in preds[p])
            lines.append("    " + ps + " " + (",\n        ".join(objs)))
        body.append(sh(s) + "\n" + " ;\n".join(lines) + " .\n")
    head = "".join(f"@prefix {n}: <{prefixes.by_name[n]}> .\n" for n in sorted(used))
    return head + ("\n" if head else "") + "\n".join(body)


def jsonld(qs):
    import json
    graphs = {}
    for g, s, p, o in qs:
        node = graphs.setdefault(g, {}).setdefault(s, {"@id": s[1:-1] if s.startswith("<") else s})
        t = terms.parse(o)
        if t["type"] == "uri":
            v = {"@id": t["value"]}
        else:
            v = {"@value": t["value"]}
            if t.get("datatype"):
                v["@type"] = t["datatype"]
            if t.get("xml:lang"):
                v["@language"] = t["xml:lang"]
        key = "@type" if p == "<" + terms.RDF_TYPE + ">" else p[1:-1]
        if key == "@type":
            node.setdefault("@type", []).append(t["value"])
        else:
            node.setdefault(key, []).append(v)
    out = []
    for g in sorted(graphs):
        nodes = [graphs[g][s] for s in sorted(graphs[g])]
        if g:
            out.append({"@id": g[1:-1], "@graph": nodes})
        else:
            out.extend(nodes)
    return json.dumps(out, indent=1, sort_keys=True)
