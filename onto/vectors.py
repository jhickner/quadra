import asyncio
import hashlib
import re
import sys

import httpx

FN = "urn:quadra:similar"
SQL_FN = "quadra_similar"

STR = re.compile(r'"""(.*?)"""|\'\'\'(.*?)\'\'\'|"((?:[^"\\\n]|\\.)*)"|\'((?:[^\'\\\n]|\\.)*)\'', re.S)
ESC = {"t": "\t", "n": "\n", "r": "\r", "b": "\b", "f": "\f", '"': '"', "'": "'", "\\": "\\"}


def unescape(s):
    return re.sub(r"\\(.)", lambda m: ESC.get(m.group(1), m.group(0)), s)


def h(text):
    return hashlib.sha256(text.encode()).digest()


def call_names(text):
    names = ["<" + FN + ">"]
    for pfx, iri in re.findall(r"(?i)PREFIX\s+([A-Za-z][\w.-]*)?:\s*<([^>]*)>", text):
        if FN.startswith(iri) and re.fullmatch(r"[A-Za-z_][\w.-]*", FN[len(iri):]):
            names.append(pfx + ":" + FN[len(iri):])
    return names


def similar_texts(text):
    out = []
    pat = re.compile(r"(?<![\w:<])(" + "|".join(re.escape(n) for n in call_names(text)) + r")\s*\(")
    for m in pat.finditer(text):
        i, depth = m.end(), 1
        while i < len(text) and depth:
            ch = text[i]
            if ch in "\"'":
                sm = STR.match(text, i)
                if not sm:
                    break
                if depth == 1:
                    out.append(unescape(next(g for g in sm.groups() if g is not None)))
                i = sm.end()
                continue
            depth += ch == "("
            depth -= ch == ")"
            i += 1
    return list(dict.fromkeys(out))


def vec_lit(v):
    return "[" + ",".join(repr(float(x)) for x in v) + "]"


class Vectors:
    def __init__(self, cfg, store):
        e = cfg.raw.get("embeddings")
        self.on = isinstance(e, dict) and bool(e.get("url"))
        e = e if isinstance(e, dict) else {}
        self.store = store
        self.url = (e.get("url") or "").rstrip("/")
        self.model = e.get("model") or "nomic-embed-text"
        self.dim = int(e.get("dim") or 768)
        self.doc_prefix = e.get("document_prefix", "search_document: ")
        self.query_prefix = e.get("query_prefix", "search_query: ")
        self.batch = int(e.get("batch") or 64)
        self.queue = int(e.get("queue_batch") or 512)
        self.timeout = float(e.get("timeout_s") or 60)
        self.lock = asyncio.Lock()
        self.state = {"model": self.model, "dim": self.dim, "url": self.url, "terms": 0, "embedded": 0, "error": None}

    def fns(self):
        return f"{FN}={SQL_FN}" if self.on else None

    async def install(self):
        if not self.on:
            return
        st = self.store
        await st.x("create extension if not exists vector with schema public")
        await st.x("create table if not exists vec_state (id integer primary key, model text not null, dim integer not null)")
        cur = await st.q1("select model, dim from vec_state where id = 1")
        if cur and (cur["model"] != self.model or cur["dim"] != self.dim):
            await st.x("drop table if exists term_vec; drop table if exists text_vec")
        await st.x(f"""create table if not exists term_vec (term bigint primary key, h bytea not null, vec public.vector({self.dim}) not null);
                       create index if not exists term_vec_hnsw on term_vec using hnsw (vec public.vector_cosine_ops);
                       create table if not exists text_vec (h bytea primary key, body text not null, vec public.vector({self.dim}) not null);""")
        await st.x("insert into vec_state (id, model, dim) values (1, %s, %s) on conflict (id) do update set model = excluded.model, dim = excluded.dim",
                   (self.model, self.dim))
        await st.x("""
create or replace function quadra_vec(r rt) returns public.vector language sql stable as $$
  select case when r.k in (1, 2) then (select v.vec from term t join term_vec v on v.term = t.id where t.h = sp_hash(r.k, r.v, r.dt, r.lang))
              when r.k = 3 then (select x.vec from text_vec x where x.h = sha256(convert_to(r.v, 'UTF8'))) end
$$;
create or replace function quadra_similar(a rt, b rt) returns rt language sql stable as $$
  select case when z.x is null or z.y is null then null::rt
              else row(3, (1 - (z.x operator(public.<=>) z.y))::float8::text, 'http://www.w3.org/2001/XMLSchema#double', '')::rt end
  from (select quadra_vec(a) as x, quadra_vec(b) as y) z
$$;""")

    async def embed(self, texts):
        out = []
        async with httpx.AsyncClient(timeout=self.timeout) as c:
            for i in range(0, len(texts), self.batch):
                r = await c.post(self.url + "/embeddings", json={"model": self.model, "input": texts[i:i + self.batch]})
                r.raise_for_status()
                data = sorted(r.json()["data"], key=lambda d: d["index"])
                for d in data:
                    if len(d["embedding"]) != self.dim:
                        raise ValueError(f"{self.model} returned {len(d['embedding'])} dimensions; the config says {self.dim}")
                    out.append(d["embedding"])
        return out

    async def sync(self):
        if not self.on:
            return self.state
        async with self.lock:
            st = self.store
            try:
                await st.x("delete from term_vec v where not exists (select 1 from ix where ix.term = v.term)")
                n = 0
                while True:
                    part = await st.q("""select ix.term, ix.label || case when ix.definition <> '' then E'\\n' || ix.definition else '' end as body
                                         from ix left join term_vec v on v.term = ix.term
                                         where v.term is null or v.h <> sha256(convert_to(ix.label || case when ix.definition <> '' then E'\\n' || ix.definition else '' end, 'UTF8'))
                                         limit %s""", (self.queue,))
                    if not part:
                        break
                    vecs = await self.embed([self.doc_prefix + r["body"] for r in part])
                    await st.x("""insert into term_vec (term, h, vec) select t, h, v::public.vector from unnest(%s::bigint[], %s::bytea[], %s::text[]) z(t, h, v)
                                  on conflict (term) do update set h = excluded.h, vec = excluded.vec""",
                               ([r["term"] for r in part], [h(r["body"]) for r in part], [vec_lit(v) for v in vecs]))
                    n += len(part)
                total = (await st.q1("select count(*) as n from term_vec"))["n"]
                self.state.update(terms=total, embedded=self.state["embedded"] + n, error=None)
            except Exception as e:
                self.state["error"] = f"{type(e).__name__}: {e}"[:500]
                print(f"embeddings: {self.state['error']}", file=sys.stderr, flush=True)
        return self.state

    async def prepare(self, text):
        if not self.on or "similar" not in text:
            return
        texts = similar_texts(text)
        if not texts:
            return
        have = {bytes(r["h"]) for r in await self.store.q("select h from text_vec where h = any(%s)", ([h(t) for t in texts],))}
        need = [t for t in texts if h(t) not in have]
        if not need:
            return
        vecs = await self.embed([self.query_prefix + t for t in need])
        async with self.store.pool.connection() as c:
            async with c.cursor() as cur:
                await cur.executemany("insert into text_vec (h, body, vec) values (%s, %s, %s::public.vector) on conflict (h) do nothing",
                                      [(h(t), t, vec_lit(v)) for t, v in zip(need, vecs)])

    async def loop(self, cond):
        while True:
            await self.sync()
            async with cond:
                try:
                    await asyncio.wait_for(cond.wait(), 60)
                except asyncio.TimeoutError:
                    pass
