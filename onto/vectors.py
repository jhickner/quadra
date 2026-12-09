import asyncio
import hashlib
import json
import re
import sys
from collections import OrderedDict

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
        return (f"select v.term as s from node_vec v where v.model = {m} and {{vis(v.term)}} "
                f"order by case when {{exact}} then (v.vec operator(public.<=>) {q}) + 0 else v.vec operator(public.<=>) {q} end limit {{k}}")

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
                    await st.x("""insert into node_vec (term, model, h, src, vec) select t, %s, h, 0, v::public.vector
                                  from unnest(%s::bigint[], %s::text[], %s::text[]) z(t, h, v)
                                  on conflict (term, model) do update set h = excluded.h, vec = excluded.vec where node_vec.src = 0""",
                               (self.model, [r["term"] for r in part], [h(r["body"]) for r in part], [vec_lit(v) for v in vecs]))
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

    async def put(self, model, rows, src=1):
        bad, iris, hs, vs = [], [], [], []
        for i, r in enumerate(rows):
            node, hv, vec = r.get("node"), r.get("hash"), r.get("vector")
            if not isinstance(node, str) or not node or any(ch in node for ch in "<> \"{}|\\^`\n"):
                bad.append({"row": i, "error": "node must be an IRI"})
            elif not isinstance(hv, str) or not hv:
                bad.append({"row": i, "node": node, "error": "hash is required"})
            elif not isinstance(vec, list) or len(vec) != self.dim or not all(isinstance(x, (int, float)) for x in vec):
                bad.append({"row": i, "node": node, "error": f"vector must be {self.dim} numbers"})
            else:
                iris.append(node)
                hs.append(hv)
                vs.append(vec_lit(vec))
        res = {"inserted": 0, "updated": 0, "unchanged": 0}
        if iris:
            async with self.store.pool.connection() as c:
                async with c.transaction():
                    await c.execute("""insert into term (id, kind, lex, lang, h) select nextval('term_seq'), 1, x, '', sp_hash(1, x, '', '')
                                       from (select distinct x from unnest(%s::text[]) x) z where not exists (select 1 from term t where t.h = sp_hash(1, z.x, '', ''))
                                       on conflict (h) do nothing""", (iris,))
                    cur = await c.execute("""insert into node_vec (term, model, h, src, vec)
                                             select distinct on (t.id) t.id, %s, z.h, %s, z.v::public.vector
                                             from unnest(%s::text[], %s::text[], %s::text[]) with ordinality z(iri, h, v, n)
                                             join term t on t.h = sp_hash(1, z.iri, '', '') order by t.id, z.n desc
                                             on conflict (term, model) do update set h = excluded.h, vec = excluded.vec, src = excluded.src
                                             where node_vec.h <> excluded.h or node_vec.src <> excluded.src
                                             returning (xmax = 0) as ins""", (model, src, iris, hs, vs))
                    got = await cur.fetchall()
            res["inserted"] = sum(1 for r in got if r["ins"])
            res["updated"] = len(got) - res["inserted"]
            res["unchanged"] = len(set(iris)) - len(got)
        res["rejected"] = bad
        return res

    async def load(self, model, lines, batch=2000):
        if not self.on:
            raise ValueError("embeddings are off in the config")
        if not re.fullmatch(r"[\w.:/@+-]{1,200}", model or ""):
            raise ValueError("model must be 1-200 characters of letters, digits and . : / @ + - _")
        tot = {"model": model, "received": 0, "inserted": 0, "updated": 0, "unchanged": 0, "rejected": 0, "errors": []}
        rows = []

        async def flush():
            r = await self.put(model, rows)
            for k in ("inserted", "updated", "unchanged"):
                tot[k] += r[k]
            for b in r["rejected"]:
                b["row"] += tot["received"] - len(rows)
            tot["rejected"] += len(r["rejected"])
            tot["errors"] += r["rejected"][:max(0, 50 - len(tot["errors"]))]
            rows.clear()

        async for line in lines:
            line = line.strip()
            if not line:
                continue
            try:
                rows.append(json.loads(line))
            except ValueError:
                rows.append({"node": None})
            tot["received"] += 1
            if len(rows) >= batch:
                await flush()
        if rows:
            await flush()
        await self.ensure_index(model)
        await self.store.x("analyze node_vec")
        return tot

    async def models(self):
        return [dict(r) for r in await self.store.q("""select m.model, m.dim, count(v.term) as vectors, count(v.term) filter (where v.src = 1) as loaded
                                                      from vec_model m left join node_vec v on v.model = m.model group by m.model, m.dim order by m.model""")]

    async def hashes(self, model, after=None, size=1000):
        return [dict(r) for r in await self.store.q("""select t.lex as node, v.h as hash from node_vec v join term t on t.id = v.term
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
