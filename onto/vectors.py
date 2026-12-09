import array
import asyncio
import gc
import hashlib
import json
import math
import re
import struct
import sys
from collections import OrderedDict
from decimal import Decimal

import httpx

FN = "urn:quadra:similar"
KNN = "urn:quadra:knn"
SQL_FN = "quadra_similar"
RO_BASE = 4611686018427387904

STR = re.compile(r'"""(.*?)"""|\'\'\'(.*?)\'\'\'|"((?:[^"\\\n]|\\.)*)"|\'((?:[^\'\\\n]|\\.)*)\'', re.S)
ESC = {"t": "\t", "n": "\n", "r": "\r", "b": "\b", "f": "\f", '"': '"', "'": "'", "\\": "\\"}
INT = re.compile(r"[+]?\d+(?![\w.])")


def unescape(s):
    return re.sub(r"\\(.)", lambda m: ESC.get(m.group(1), m.group(0)), s)


def h(text):
    return hashlib.sha256(text.encode()).hexdigest()


def guc(model, text):
    return "quadra.q_" + hashlib.sha256((model + "\n" + text).encode()).hexdigest()[:40]


def lit(s):
    return "'" + str(s).replace("'", "''") + "'"


def call_names(text, iri):
    names = ["<" + iri + ">"]
    for pfx, ns in re.findall(r"(?i)PREFIX\s+([A-Za-z][\w.-]*)?:\s*<([^>]*)>", text):
        if iri.startswith(ns) and re.fullmatch(r"[A-Za-z_][\w.-]*", iri[len(ns):]):
            names.append((pfx or "") + ":" + iri[len(ns):])
    return names


def name_re(text, iri, tail):
    return re.compile(r"(?<![\w:<])(" + "|".join(re.escape(n) for n in call_names(text, iri)) + r")" + tail)


def depth1(text, i, close=")"):
    out, depth = [], 1
    while i < len(text) and depth:
        ch = text[i]
        if ch in "\"'":
            sm = STR.match(text, i)
            if not sm:
                break
            if depth == 1:
                out.append(("s", unescape(next(g for g in sm.groups() if g is not None))))
            i = sm.end()
            continue
        if depth == 1:
            m = INT.match(text, i)
            if m and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] in "_:?$")):
                out.append(("n", int(m.group(0))))
                i = m.end()
                continue
        depth += ch == "("
        depth -= ch == ")"
        i += 1
    return out


def query_calls(text, model):
    want, ks = [], []
    for m in name_re(text, FN, r"\s*\(").finditer(text):
        items = [v for t, v in depth1(text, m.end()) if t == "s"]
        mo = next((v[6:] for v in items if v.startswith("model=") and v[6:]), model)
        want += [(mo, v) for v in items if not v.startswith("model=")]
    for m in name_re(text, KNN, r"\s*").finditer(text):
        i = m.end()
        if i < len(text) and text[i] == "(":
            items = depth1(text, i + 1)
        else:
            sm = STR.match(text, i)
            items = [("s", unescape(next(g for g in sm.groups() if g is not None)))] if sm else []
        strs = [v for t, v in items if t == "s"]
        mo = next((v[6:] for v in strs if v.startswith("model=") and v[6:]), model)
        ks += [v for t, v in items if t == "n"] or [10]
        if items and items[0][0] == "s" and not items[0][1].startswith("model=") and items[0][1] != "exact":
            want.append((mo, items[0][1]))
    return list(dict.fromkeys(want)), ks


COPY_HEAD = b"PGCOPY\n\xff\r\n\x00" + b"\x00" * 8
COPY_TAIL = b"\xff\xff"


def f4_mid(d, f):
    bits = struct.unpack("<I", struct.pack("<f", f))[0]
    bits += 1 if (d > f) == (f >= 0) else -1
    o = struct.unpack("<f", struct.pack("<I", bits))[0]
    r, e = Decimal(repr(d)), Decimal(d)
    if r == e:
        return f
    return max(f, o) if r > e else min(f, o)


def f4_bytes(vec):
    a = array.array("d", vec)
    f = array.array("f", a)
    q = array.array("Q", a.tobytes())
    if any((x & 0x1FFFFFFF) == 0x10000000 for x in q):
        for i, d in enumerate(a):
            if (q[i] & 0x1FFFFFFF) == 0x10000000 and f[i] != d and not math.isinf(f[i]):
                f[i] = f4_mid(d, f[i])
    if sys.byteorder == "little":
        f.byteswap()
    return f.tobytes()


def copy_text(s):
    b = s.encode()
    return struct.pack(">i", len(b)) + b


def copy_vec(vec, dim):
    return struct.pack(">ihh", 4 + 4 * dim, dim, 0) + f4_bytes(vec)


def vec_lit(v):
    return "[" + ",".join(repr(float(x)) for x in v) + "]"


def index_name(model):
    return "node_vec_hnsw_" + hashlib.md5(model.encode()).hexdigest()[:12]


class Vectors:
    def __init__(self, cfg, store):
        e = cfg.raw.get("embeddings")
        e = e if isinstance(e, dict) else {}
        self.url = (e.get("url") or "").rstrip("/")
        self.on = bool(self.url) or bool(e.get("dim") and e.get("model"))
        self.auto = bool(self.url) and e.get("index", True) is not False
        self.store = store
        self.model = e.get("model") or "nomic-embed-text"
        self.dim = int(e.get("dim") or 768)
        self.doc_prefix = e.get("document_prefix", "search_document: ")
        self.query_prefix = e.get("query_prefix", "search_query: ")
        self.batch = int(e.get("batch") or 64)
        self.queue = int(e.get("queue_batch") or 512)
        self.timeout = float(e.get("timeout_s") or 60)
        self.max_scan = e.get("max_scan_tuples")
        self.ef = int(e.get("ef_search") or 40)
        self.exact_below = int(e.get("exact_below") or 20000)
        self.lock = asyncio.Lock()
        self.cache = OrderedDict()
        self.state = {"model": self.model, "dim": self.dim, "url": self.url, "terms": 0, "embedded": 0, "error": None}

    def fns(self):
        return f"{FN}={SQL_FN}" if self.on else None

    def knn(self):
        if not self.on:
            return None
        m = f"coalesce(nullif({{model}}, ''), {lit(self.model)})"
        q = f"quadra_vec(row({{kind}}, {{arg}}, '', '')::rt, {m})"
        kv = "coalesce(current_setting('quadra.knn_vis', true), '')"
        return (f"with a as materialized (select v.term as s from node_vec v where v.model = {m} and not {{exact}} and {kv} = '' and {{vis(v.term)}} "
                f"order by v.vec operator(public.<=>) {q} limit {{k}}) "
                f"select a.s from a where (select count(*) from a) >= {{k}} "
                f"union all (select z.s from (select v.term as s, (v.vec operator(public.<=>) (select {q})) + 0 as d from node_vec v "
                f"where v.model = {m} and ({kv} = '' or v.term in (select q.s from quad_head q where q.g = any(nullif({kv}, '')::bigint[]))) "
                f"order by d offset 0) z where (select count(*) from a) < {{k}} and {{vis(z.s)}} order by z.d limit {{k}})")

    async def install(self):
        if not self.on:
            return
        st = self.store
        await st.x("create extension if not exists vector with schema public")
        await st.x("create table if not exists vec_state (id integer primary key, model text not null, dim integer not null)")
        cur = await st.q1("select model, dim from vec_state where id = 1")
        if cur and cur["dim"] != self.dim:
            await st.x("drop table if exists node_vec; drop table if exists vec_model; drop table if exists term_vec; drop table if exists text_vec")
        await st.x(f"""create table if not exists node_vec (term bigint not null, model text not null, h text not null, src smallint not null default 0,
                                                        vec public.vector({self.dim}) not null, primary key (term, model));
                       create table if not exists vec_model (model text primary key, dim integer not null, idx text not null)""")
        if await st.q1("select 1 as x from information_schema.tables where table_schema = current_schema() and table_name = 'term_vec'"):
            old = (cur or {}).get("model") or self.model
            await st.x("""insert into node_vec (term, model, h, src, vec) select term, %s, encode(h, 'hex'), 0, vec from term_vec
                          on conflict do nothing""", (old,))
            await st.x("drop table term_vec")
        await st.x("drop table if exists text_vec")
        await st.x("alter table node_vec add column if not exists imp bigint; create index if not exists node_vec_imp on node_vec (imp, term) where imp is not null")
        await st.x("alter table node_vec add column if not exists th text")
        await st.x("insert into vec_state (id, model, dim) values (1, %s, %s) on conflict (id) do update set model = excluded.model, dim = excluded.dim",
                   (self.model, self.dim))
        await self.ensure_index(self.model)
        await st.x("drop function if exists quadra_vec(rt)")
        await st.x(f"""
create or replace function quadra_qvec(m text, body text) returns public.vector language sql stable parallel safe as $$
  select nullif(current_setting('quadra.q_' || left(encode(sha256(convert_to(m || E'\\n' || body, 'UTF8')), 'hex'), 40), true), '')::public.vector
$$;
create or replace function quadra_vec(r rt, m text) returns public.vector language sql stable as $$
  select case when r.k in (1, 2) then (select v.vec from term t join node_vec v on v.term = t.id and v.model = m where t.h = sp_hash(r.k, r.v, r.dt, r.lang))
              when r.k = 3 then quadra_qvec(m, r.v) end
$$;
create or replace function quadra_model(o rt) returns text language sql immutable as $$
  select case when o.v like 'model=_%' then substr(o.v, 7) else {lit(self.model)} end
$$;
create or replace function quadra_similar(a rt, b rt, o rt) returns rt language sql stable as $$
  select case when z.x is null or z.y is null then null::rt
              else row(3, (1 - (z.x operator(public.<=>) z.y))::float8::text, 'http://www.w3.org/2001/XMLSchema#double', '')::rt end
  from (select quadra_vec(a, quadra_model(o)) as x, quadra_vec(b, quadra_model(o)) as y) z
$$;
create or replace function quadra_similar(a rt, b rt) returns rt language sql stable as $$
  select quadra_similar(a, b, null::rt)
$$;""")
        await self.grant_reader()

    async def grant_reader(self):
        r = getattr(self.store, "reader_role", None)
        if r:
            await self.store.x(f"grant select on node_vec, vec_model, vec_state to {r}")

    async def ensure_index(self, model):
        idx = index_name(model)
        await self.store.x(f"create index if not exists {idx} on node_vec using hnsw (vec public.vector_cosine_ops) where model = {lit(model)}")
        await self.store.x("insert into vec_model (model, dim, idx) values (%s, %s, %s) on conflict (model) do nothing", (model, self.dim, idx))

    async def embed(self, texts, model=None):
        out = []
        async with httpx.AsyncClient(timeout=self.timeout) as c:
            for i in range(0, len(texts), self.batch):
                r = await c.post(self.url + "/embeddings", json={"model": model or self.model, "input": texts[i:i + self.batch]})
                r.raise_for_status()
                data = sorted(r.json()["data"], key=lambda d: d["index"])
                for d in data:
                    if len(d["embedding"]) != self.dim:
                        raise ValueError(f"{model or self.model} returned {len(d['embedding'])} dimensions; the config says {self.dim}")
                    out.append(d["embedding"])
        return out

    BODY = "ix.label || case when ix.definition <> '' then E'\\n' || ix.definition else '' end"

    async def sync(self):
        if not self.auto:
            return self.state
        async with self.lock:
            st = self.store
            try:
                await st.x("delete from node_vec v where v.src = 0 and v.model = %s and not exists (select 1 from ix where ix.term = v.term)", (self.model,))
                n = 0
                while True:
                    part = await st.q(f"""select ix.term, {self.BODY} as body from ix left join node_vec v on v.term = ix.term and v.model = %s
                                          where v.term is null or (v.src = 0 and v.h <> encode(sha256(convert_to({self.BODY}, 'UTF8')), 'hex'))
                                          limit %s""", (self.model, self.queue))
                    if not part:
                        break
                    vecs = await self.embed([self.doc_prefix + r["body"] for r in part])
                    buf = bytearray(COPY_HEAD)
                    for r, v in zip(part, vecs):
                        buf += struct.pack(">hiq", 3, 8, r["term"]) + copy_text(h(r["body"])) + copy_vec(v, self.dim)
                    buf += COPY_TAIL
                    async with st.pool.connection() as c:
                        await c.execute("create temp table if not exists vec_in (term bigint, h text, vec public.vector)")
                        await c.execute("truncate vec_in")
                        async with c.cursor() as cur:
                            async with cur.copy("copy vec_in (term, h, vec) from stdin (format binary)") as cp:
                                await cp.write(bytes(buf))
                        await c.execute("""insert into node_vec (term, model, h, src, vec) select term, %s, h, 0, vec from vec_in
                                           on conflict (term, model) do update set h = excluded.h, vec = excluded.vec where node_vec.src = 0""", (self.model,))
                    del buf, vecs
                    gc.collect()
                    n += len(part)
                total = (await st.q1("select count(*) as n from node_vec where model = %s and src = 0", (self.model,)))["n"]
                self.state.update(terms=total, embedded=self.state["embedded"] + n, error=None)
            except Exception as e:
                self.state["error"] = f"{type(e).__name__}: {e}"[:500]
                print(f"embeddings: {self.state['error']}", file=sys.stderr, flush=True)
        return self.state

    async def settings(self, text):
        if not self.on or ("similar" not in text and "knn" not in text):
            return []
        want, ks = query_calls(text, self.model)
        need = [w for w in want if w not in self.cache]
        if need and not self.url:
            raise ValueError("embeddings have no url in the config, so text queries cannot be embedded; compare nodes instead")
        by = {}
        for mo, t in need:
            by.setdefault(mo, []).append(t)
        for mo, ts in by.items():
            for t, v in zip(ts, await self.embed([self.query_prefix + t for t in ts], mo)):
                self.cache[(mo, t)] = vec_lit(v)
                if len(self.cache) > 2048:
                    self.cache.popitem(last=False)
        out = []
        for w in want:
            self.cache.move_to_end(w)
            out.append((guc(*w), self.cache[w]))
        if ks:
            out.append(("hnsw.iterative_scan", "strict_order"))
            out.append(("hnsw.ef_search", str(min(1000, max(self.ef, max(ks))))))
            if self.max_scan:
                out.append(("hnsw.max_scan_tuples", str(int(self.max_scan))))
        return out

    def row_bytes(self, r, n):
        node, hv, vec = r.get("node"), r.get("hash"), r.get("vector")
        if not isinstance(node, str) or not node or any(ch in node for ch in "<> \"{}|\\^`\n"):
            return None, {"row": n, "error": "node must be an IRI"}
        if not isinstance(hv, str) or not hv:
            return None, {"row": n, "node": node, "error": "hash is required"}
        if not isinstance(vec, list) or len(vec) != self.dim or not all(isinstance(x, (int, float)) for x in vec):
            return None, {"row": n, "node": node, "error": f"vector must be {self.dim} numbers"}
        return struct.pack(">h", 4) + copy_text(node) + copy_text(hv) + struct.pack(">iq", 8, n) + copy_vec(vec, self.dim), None

    async def flush(self, c, model, buf, imp, tot):
        buf += COPY_TAIL
        async with c.transaction():
            await c.execute("create temp table if not exists vec_load (iri text, h text, n bigint, vec public.vector)")
            await c.execute("truncate vec_load")
            async with c.cursor() as cur:
                async with cur.copy("copy vec_load (iri, h, n, vec) from stdin (format binary)") as cp:
                    await cp.write(bytes(buf))
            await c.execute("""insert into term (id, kind, lex, lang, h) select nextval('term_seq'), 1, x, '', sp_hash(1, x, '', '')
                               from (select distinct iri as x from vec_load) z where not exists (select 1 from term t where t.h = sp_hash(1, z.x, '', ''))
                               on conflict (h) do nothing""")
            cur = await c.execute("""with w as (insert into node_vec (term, model, h, src, vec, imp)
                                     select distinct on (t.id) t.id, %s, z.h, 1, z.vec, %s from vec_load z join term t on t.h = sp_hash(1, z.iri, '', '')
                                     order by t.id, z.n desc
                                     on conflict (term, model) do update set h = excluded.h, vec = excluded.vec, src = excluded.src, imp = excluded.imp
                                     where node_vec.h <> excluded.h or node_vec.src <> excluded.src returning (xmax = 0) as ins)
                                     select count(*) filter (where ins) as ins, count(*) as n, (select count(distinct iri) from vec_load) as uniq from w""", (model, imp))
            got = await cur.fetchone()
            await c.execute("""update node_vec v set th = (select encode(sha256(convert_to(ix.label || case when ix.definition <> '' then E'\\n' || ix.definition else '' end, 'UTF8')), 'hex') from ix where ix.term = v.term) where v.model = %s and v.imp = %s and v.src = 1""", (model, imp))
        tot["inserted"] += got["ins"]
        tot["updated"] += got["n"] - got["ins"]
        tot["unchanged"] += got["uniq"] - got["n"]

    async def load(self, model, lines, author="", source="", batch=2000):
        if not self.on:
            raise ValueError("embeddings are off in the config")
        if not re.fullmatch(r"[\w.:/@+-]{1,200}", model or ""):
            raise ValueError("model must be 1-200 characters of letters, digits and . : / @ + - _")
        imp = (await self.store.q1("insert into vec_import (model, author, source) values (%s, %s, %s) returning id", (model, author or "", source or "")))["id"]
        tot = {"import": imp, "model": model, "received": 0, "inserted": 0, "updated": 0, "unchanged": 0, "rejected": 0, "errors": []}
        async with self.store.pool.connection() as c:
            buf, good = bytearray(COPY_HEAD), 0
            async for line in lines:
                line = line.strip()
                if not line:
                    continue
                try:
                    r = json.loads(line)
                except ValueError:
                    r = None
                row, bad = self.row_bytes(r if isinstance(r, dict) else {"node": None}, tot["received"])
                tot["received"] += 1
                if bad:
                    tot["rejected"] += 1
                    if len(tot["errors"]) < 50:
                        tot["errors"].append(bad)
                    continue
                buf += row
                good += 1
                if good >= batch:
                    await self.flush(c, model, buf, imp, tot)
                    buf, good = bytearray(COPY_HEAD), 0
            if good:
                await self.flush(c, model, buf, imp, tot)
        await self.store.x("update vec_import set received = %s, inserted = %s, updated = %s, unchanged = %s, rejected = %s where id = %s",
                           (tot["received"], tot["inserted"], tot["updated"], tot["unchanged"], tot["rejected"], imp))
        await self.ensure_index(model)
        await self.store.x("analyze node_vec")
        return tot

    async def models(self):
        return [dict(r) for r in await self.store.q("""select m.model, m.dim, count(v.term) as vectors, count(v.term) filter (where v.src = 1) as loaded,
                                                      count(v.term) filter (where v.th is not null and v.th is distinct from (select encode(sha256(convert_to(ix.label || case when ix.definition <> '' then E'\\n' || ix.definition else '' end, 'UTF8')), 'hex') from ix where ix.term = v.term)) as stale
                                                      from vec_model m left join node_vec v on v.model = m.model group by m.model, m.dim order by m.model""")]

    async def hashes(self, model, after=None, size=1000):
        return [dict(r) for r in await self.store.q("""select t.lex as node, v.h as hash, (v.th is not null and v.th is distinct from (select encode(sha256(convert_to(ix.label || case when ix.definition <> '' then E'\\n' || ix.definition else '' end, 'UTF8')), 'hex') from ix where ix.term = v.term)) as stale
                                                      from node_vec v join term t on t.id = v.term
                                                      where v.model = %s and (%s::text is null or t.lex > %s) order by t.lex limit %s""",
                                                   (model, after, after, size))]

    async def drop(self, model, nodes=None):
        if nodes:
            r = await self.store.q("""delete from node_vec v using term t where t.id = v.term and v.model = %s and v.src = 1
                                      and t.h = any(select sp_hash(1, x, '', '') from unnest(%s::text[]) x) returning v.term""", (model, nodes))
        else:
            r = await self.store.q("delete from node_vec where model = %s and src = 1 returning term", (model,))
        return len(r)

    async def loop(self, cond):
        while True:
            await self.sync()
            async with cond:
                try:
                    await asyncio.wait_for(cond.wait(), 60)
                except asyncio.TimeoutError:
                    pass
