from . import terms
from .store import qsrc

RAW = 200000
LIST = 20000
DEG = 10000
FRONT = 20000
RRAW = 50000
RFRONT = 5000
UCAP = 1000000
TYPE = "http://www.w3.org/1999/02/22-rdf-syntax-ns#type"
LABEL = "http://www.w3.org/2000/01/rdf-schema#label"


def edges(src, at, dir=None, pred=None):
    out, inn = dir != "in", dir != "out"
    pf = " and q.p = %(pid)s" if pred else ""
    parts = []
    if out:
        parts.append(f"(select q.p, 'out'::text as d, q.o as x, q.g from {src} q join term k on k.id = q.o where q.s {at} and q.g = any(%(g)s) and q.p <> %(ty)s and k.kind = 1{pf})")
    if inn:
        parts.append(f"(select q.p, 'in'::text as d, q.s as x, q.g from {src} q where q.o {at} and q.g = any(%(g)s){pf})")
    return " union all ".join(parts)


class GraphView:
    def __init__(self, app):
        self.app = app

    @property
    def st(self):
        return self.app.store

    async def gids(self, person):
        await self.app.sync_graphs()
        await self.st.sync_graph_meta()
        v = self.app.vis_args(person)
        a = {"ms": [""] + [m for m in v["markings"].split() if m]}
        sql = "select gr.id from graph gr where gr.id = 0 or exists (select 1 from graph_meta m where m.gid = gr.id and m.marking = any(%(ms)s)"
        if v.get("asof"):
            a["asof"] = v["asof"]
            sql += " and (m.valid_from is null or m.valid_from <= %(asof)s::timestamptz) and (m.valid_to is null or m.valid_to > %(asof)s::timestamptz)"
        if v.get("hide"):
            a["hide"] = [""] + v["hide"].split()
            sql += " and not (m.keys && %(hide)s::text[])"
        sql += ")"
        pre = v.get("graph_prefixes", "").split()
        if pre:
            for i, x in enumerate(pre):
                a[f"p{i}"] = x
            sql += (" or (not exists (select 1 from graph_meta m where m.gid = gr.id) and exists (select 1 from term t where t.id = gr.id and t.kind = 1 and (false"
                    + "".join(f" or starts_with(t.lex, %(p{i})s)" for i in range(len(pre))) + ")))")
        return [r["id"] for r in await self.st.q(sql, a)]

    async def ids(self, iris):
        return [i for i in await self.st.tids(list(iris or [])) if i >= 0]

    def keep(self, key, v, head=None):
        if len(self.app.cache) > 4000:
            self.app.cache.clear()
        self.app.cache[("gv", head) + key] = v
        return v

    def empty(self, iri):
        return {"iri": iri, "label": None, "qname": self.st.cfg.prefixes.qname(iri) if iri else None, "props": [], "groups": [], "classes": [], "graphs": [],
                "home": "", "home_key": None, "hop1": 0, "capped": False, "uses": False}

    async def node(self, iri, person, version=None, ex=()):
        g = await self.gids(person)
        if not iri:
            r = await self.st.q1("select iri from ix where marking = any(%s) order by label limit 1", (list(self.st.cfg.readable_markings(person)),))
            if not r:
                return self.empty(None)
            iri = r["iri"]
        key = ("node", tuple(g), version, iri, tuple(ex or ()))
        head = await self.st.head()
        hit = self.app.cache.get(("gv", head) + key)
        if hit is not None:
            return hit
        t, ty = await self.st.tid(iri), await self.st.tid(TYPE)
        o = self.empty(iri)
        if t is None:
            return o
        src = qsrc(version)
        a = {"t": t, "g": g, "ty": ty if ty is not None else -1, "ex": await self.ids(ex)}
        rows = await self.st.q(f"""
            with e as materialized (select z.p, z.d, z.x, z.g from ({edges(src, "= %(t)s")}) z limit {RAW + 1}),
            t as materialized (select u.x, c.o as c from (select distinct x from e) u join {src} c on c.s = u.x and c.p = %(ty)s and c.g = any(%(g)s))
            select y.k, sp_ntid(y.a) as a, y.d, sp_ntid(y.b) as b, y.n, (select m.key from graph_meta m where y.k = 'g' and m.gid = y.b limit 1) as gk from (
              select 'p'::text as k, e.p as a, e.d, null::bigint as b, count(distinct e.x) as n from e where e.x <> all(%(ex)s) group by e.p, e.d
              union all select 'c', e.p, e.d, t.c, count(distinct e.x) from e join t on t.x = e.x where e.x <> all(%(ex)s) group by e.p, e.d, t.c
              union all select 'k', null, null, t.c, count(distinct t.x) from t group by t.c
              union all select 'g', null, null, e.g, count(*) from e where e.g <> 0 group by e.g
              union all select 'n', null, null, null, count(distinct e.x) from e
              union all select 'r', null, null, null, count(*) from e) y""", a)
        props = await self.st.q(f"""select sp_ntid(z.p) as p, sp_ntid(z.o) as o from (select distinct q.p, q.o from {src} q join term k on k.id = q.o
                                    where q.s = %(t)s and q.g = any(%(g)s) and (k.kind = 3 or q.p = %(ty)s)) z join term pt on pt.id = z.p join term ot on ot.id = z.o
                                    order by pt.lex collate "C", ot.lex collate "C" limit 60""", a)
        home = await self.st.q1(f"""select sp_ntid(q.g) as g, (select m.key from graph_meta m where m.gid = q.g limit 1) as gk from {src} q where q.s = %(t)s and q.g = any(%(g)s) and q.g <> 0
                                    group by q.g order by count(*) desc, q.g limit 1""", a)
        uz = await self.st.q1(f"select exists (select 1 from {src} q where q.p = %(t)s and q.g = any(%(g)s)) as u", a)
        o["uses"] = bool(uz and uz["u"])
        gs, ks, grs, hop1, raw = [], [], [], 0, 0
        for r in rows:
            k, n = r["k"], r["n"]
            if k == "p":
                gs.append({"p": r["a"], "d": r["d"], "cls": None, "cn": 0, "n": n})
            elif k == "k" and r["b"]:
                ks.append((r["b"], n))
            elif k == "g" and r["b"]:
                grs.append((r["b"], r["gk"], n))
            elif k == "n":
                hop1 = n
            elif k == "r":
                raw = n
        for r in rows:
            if r["k"] != "c" or not r["b"]:
                continue
            for x in gs:
                if x["p"] == r["a"] and x["d"] == r["d"] and (x["cls"] is None or r["n"] > x["cn"] or (r["n"] == x["cn"] and r["b"].encode() < x["cls"].encode())):
                    x["cls"], x["cn"] = r["b"], r["n"]
        gs.sort(key=lambda x: (-x["n"], x["p"].encode(), x["d"].encode()))
        ks.sort(key=lambda x: (-x[1], x[0].encode()))
        grs.sort(key=lambda x: (-x[2], x[0].encode()))
        iris = [iri] + [v[1:-1] for v in [x["p"] for x in gs] + [x["cls"] for x in gs] + [k for k, _ in ks] + [r[c] for r in props for c in ("p", "o")]
                        if v and v.startswith("<")]
        lab = await self.st.labels(iris)
        tv = self.st.term_view
        o["label"] = lab.get(iri)
        o["props"] = [{"p": tv(r["p"], lab), "o": tv(r["o"], lab)} for r in props]
        o["groups"] = [{"p": tv(x["p"], lab), "dir": x["d"], "n": x["n"], "cls": tv(x["cls"], lab) if x["cls"] else None} for x in gs]
        o["classes"] = [{"c": tv(k, lab), "n": n} for k, n in ks]
        o["graphs"] = [{"iri": k[1:-1], "key": gk, "n": n} for k, gk, n in grs]
        o["home"] = home["g"][1:-1] if home and home["g"] else ""
        o["home_key"] = home["gk"] if home else None
        o["hop1"] = hop1
        o["capped"] = raw > RAW
        return self.keep(key, o, head)

    async def nb(self, q, person, version=None):
        g = await self.gids(person)
        sort = q.get("sort") or "name"
        text = (q.get("text") or "").lower()
        size, off = max(1, min(500, int(q.get("size") or 20))), max(0, int(q.get("off") or 0))
        lists = {k: tuple(q.get(k) or ()) for k in ("ex", "cls_off", "gr_off", "pred_off")}
        key = ("nb", tuple(g), version, q["iri"], q.get("p") or "", q.get("dir") or "", sort, text, off, size) + tuple(lists.values())
        head = await self.st.head()
        hit = self.app.cache.get(("gv", head) + key)
        if hit is not None:
            return hit
        out = {"rows": [], "total": 0, "capped": False}
        t, ty = await self.st.tid(q["iri"]), await self.st.tid(TYPE)
        pid = await self.st.tid(q["p"]) if q.get("p") else None
        if t is None or (q.get("p") and pid is None):
            return out
        src = qsrc(version)
        a = {"t": t, "g": g, "ty": ty if ty is not None else -1, "ex": await self.ids(lists["ex"]), "gr": await self.ids(lists["gr_off"]),
             "po": await self.ids(lists["pred_off"]), "pid": pid}
        w = "z.x <> all(%(ex)s) and z.g <> all(%(gr)s) and z.p <> all(%(po)s)"
        if lists["cls_off"]:
            a["co"] = await self.ids(lists["cls_off"])
            w += f" and not exists (select 1 from {src} c where c.s = z.x and c.p = %(ty)s and c.o = any(%(co)s) and c.g = any(%(g)s))"
        jx = ""
        if text:
            a["tx"], a["lb"] = text, await self.st.tid(LABEL) or -1
            jx = " join term xt on xt.id = z.x"
            w += (f" and (strpos(lower(xt.lex), %(tx)s) > 0 or exists (select 1 from {src} l join term lt on lt.id = l.o where l.s = z.x and l.p = %(lb)s"
                  " and l.g = any(%(g)s) and strpos(lower(lt.lex), %(tx)s) > 0))")
        if pid is None:
            lst = (f"select e.x, e.p, e.d, null::bigint as deg, row_number() over (order by pt.lex collate \"C\", xt.lex collate \"C\", e.d) as ord "
                   f"from e join term pt on pt.id = e.p join term xt on xt.id = e.x order by ord limit {size} offset {off}")
        elif sort == "deg":
            lst = (f"select u.x, null::bigint as p, null::text as d, u.deg, row_number() over (order by u.deg desc, xt.lex collate \"C\") as ord from "
                   f"(select v.x, (select count(distinct y) from (select d.o as y from {src} d where d.s = v.x and d.g = any(%(g)s) union all "
                   f"select d.s from {src} d where d.o = v.x and d.g = any(%(g)s) limit {DEG}) w) as deg from (select distinct x from e) v) u "
                   f"join term xt on xt.id = u.x order by ord limit {size} offset {off}")
        else:
            lst = (f"select u.x, null::bigint as p, null::text as d, null::bigint as deg, row_number() over (order by xt.lex collate \"C\") as ord "
                   f"from (select distinct x from e) u join term xt on xt.id = u.x order by ord limit {size} offset {off}")
        res = await self.st.q(f"""
            with e as materialized (select distinct z.p, z.d, z.x from (select * from ({edges(src, "= %(t)s", q.get("dir"), pid)}) w0 limit {RAW + 1}) z{jx} where {w} limit {LIST + 1})
            select sp_ntid(r.x) as x, sp_ntid(r.p) as p, r.d, r.deg,
              (select sp_ntid(min(c.o)) from {src} c where c.s = r.x and c.p = %(ty)s and c.g = any(%(g)s)) as cls, tt.total, tt.ne
            from (select count(distinct x) as total, count(*) as ne from e) tt left join ({lst}) r on true order by r.ord""", a)
        lab = await self.st.labels([r[c][1:-1] for r in res for c in ("x", "p", "cls") if r[c] and r[c].startswith("<")])
        tv = self.st.term_view
        ne = 0
        for r in res:
            out["total"], ne = r["total"], r["ne"]
            if not r["x"]:
                continue
            e = {"x": tv(r["x"], lab), "cls": tv(r["cls"], lab) if r["cls"] else None}
            if r["p"]:
                e["p"], e["dir"] = tv(r["p"], lab), r["d"]
            e["deg"] = r["deg"]
            out["rows"].append(e)
        out["capped"] = ne > LIST
        return self.keep(key, out, head)

    async def uses(self, iri, text, off, size, person, version=None):
        g = await self.gids(person)
        tx = (text or "").lower()
        size, off = max(1, min(200, int(size or 25))), max(0, int(off or 0))
        out = {"n": 0, "capped": False, "off": off, "size": size, "rows": []}
        head = await self.st.head()
        pk = ("uses", tuple(g), version, iri, tx, off, size)
        hit = self.app.cache.get(("gv", head) + pk)
        if hit is not None:
            return hit
        t, ty = await self.st.tid(iri), await self.st.tid(TYPE)
        if t is None:
            return out
        src = qsrc(version)
        a = {"t": t, "g": g, "ty": ty if ty is not None else -1, "tx": tx}
        jw = ""
        if tx:
            jw = (" and (strpos(lower((select lex from term where id = q.o)), %(tx)s) > 0 or strpos(lower((select lex from term where id = q.s)), %(tx)s) > 0"
                  " or exists (select 1 from ix where ix.term = q.s and strpos(lower(ix.label), %(tx)s) > 0))")
        base = f"select distinct q.s, q.o from {src} q where q.p = %(t)s and q.g = any(%(g)s){jw}"
        ck = ("gv", head, "usesn", tuple(g), version, iri, tx)
        cn = self.app.cache.get(ck)
        if cn is None:
            r = await self.st.q1(f"select count(*) as n from ({base} limit {UCAP + 1}) z", a)
            cn = {"n": min(r["n"], UCAP), "capped": r["n"] > UCAP}
            self.app.cache[ck] = cn
        out.update(cn)
        res = await self.st.q(f"""select sp_ntid(z.s) as s, sp_ntid(z.o) as o,
              (select sp_ntid(min(c.o)) from {src} c where c.s = z.s and c.p = %(ty)s and c.g = any(%(g)s)) as cls
            from ({base} order by q.o, q.s limit {size} offset {off}) z order by z.o, z.s""", a)
        lab = await self.st.labels([r[c][1:-1] for r in res for c in ("s", "o", "cls") if r[c] and r[c].startswith("<")])
        tv = self.st.term_view
        out["rows"] = [{"s": tv(r["s"], lab), "o": tv(r["o"], lab), "cls": tv(r["cls"], lab) if r["cls"] else None} for r in res]
        return self.keep(pk, out, head)

    async def reach(self, iri, hops, person, version=None):
        g = await self.gids(person)
        hops = max(1, min(3, int(hops)))
        key = ("reach", tuple(g), version, iri, hops)
        head = await self.st.head()
        hit = self.app.cache.get(("gv", head) + key)
        if hit is not None:
            return hit
        out = {"hops": hops, "n": 0, "capped": False}
        t, ty = await self.st.tid(iri), await self.st.tid(TYPE)
        if t is None:
            return out
        src = qsrc(version)
        a = {"t": t, "g": g, "ty": ty if ty is not None else -1}
        sql = f"with f1 as materialized (select distinct z.x from (select w.x from ({edges(src, '= %(t)s')}) w limit {RRAW}) z where z.x <> %(t)s limit {RFRONT})"
        if hops >= 2:
            sql += f", r2 as materialized (select w.x from ({edges(src, 'in (select x from f1)')}) w limit {RRAW})"
        if hops >= 3:
            sql += (f", f2 as materialized (select distinct x from r2 where x <> %(t)s limit {RFRONT}), "
                    f"r3 as materialized (select w.x from ({edges(src, 'in (select x from f2)')}) w limit {RRAW})")
        sql += (f" select (select count(*) from (select x from f1{' union select x from r2' if hops >= 2 else ''}{' union select x from r3' if hops >= 3 else ''}) b"
                f" where b.x <> %(t)s) as n, ((select count(*) from f1) >= {RFRONT}")
        if hops >= 2:
            sql += f" or (select count(*) from r2) >= {RRAW}"
        if hops >= 3:
            sql += f" or (select count(*) from f2) >= {RFRONT} or (select count(*) from r3) >= {RRAW}"
        sql += ") as capped"
        r = await self.st.q1(sql, a)
        out["n"], out["capped"] = r["n"], bool(r["capped"])
        return self.keep(key, out, head)
