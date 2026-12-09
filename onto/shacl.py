from . import terms

INT = "http://www.w3.org/2001/XMLSchema#integer"


def lit(s):
    return "'" + str(s).replace("'", "''") + "'"


def tid(iri):
    return f"(select id from term where h = sp_hash(1, {lit(iri)}, '', ''))"


def iri(nt):
    return nt[1:-1] if nt and nt.startswith("<") and nt.endswith(">") else None


def focus_iris(iris):
    arr = "array[" + ",".join(lit(i) for i in iris) + "]::text[]" if iris else "array[]::text[]"
    return f"select t.id from term t where t.h in (select sp_hash(1, x, '', '') from unnest({arr}) x)"


def sql_checks(rows, focus, limit=1000):
    ctes = [f"f as materialized ({focus})", f"ty as (select {tid(terms.RDF_TYPE)} as id)"]
    typed, parts, names = {}, [], []

    def add(r, kind, val, body):
        parts.append(f"(select {len(names)} as n, sp_ntid(z.f) as focus, z.x as extra from ({body}) z limit {limit})")
        names.append((r, kind, val))

    for r in rows:
        tc, path = iri(r.get("tc")), iri(r.get("path"))
        if not tc or not path:
            continue
        if tc not in typed:
            typed[tc] = f"t{len(typed)}"
            ctes.append(f"{typed[tc]} as materialized (select f.id from f where exists (select 1 from quad_head q where q.s = f.id "
                        f"and q.p = (select id from ty) and q.o = {tid(tc)}))")
        t, p = typed[tc], tid(path)
        vals = f"from {t} t join quad_head q on q.s = t.id and q.p = {p} join term o on o.id = q.o"
        cnt = f"'\"' || c.n || '\"^^<{INT}>'"
        if r.get("min"):
            n = int(terms.parse(r["min"])["value"])
            add(r, "minCount", n, f"select t.id as f, {cnt} as x from {t} t cross join lateral "
                                  f"(select count(distinct q.o) as n from quad_head q where q.s = t.id and q.p = {p}) c where c.n < {n}")
        if r.get("max"):
            n = int(terms.parse(r["max"])["value"])
            add(r, "maxCount", n, f"select t.id as f, {cnt} as x from {t} t cross join lateral "
                                  f"(select count(distinct q.o) as n from quad_head q where q.s = t.id and q.p = {p}) c where c.n > {n}")
        if r.get("dt") and iri(r["dt"]):
            add(r, "datatype", r["dt"], f"select distinct t.id as f, sp_ntid(q.o) as x {vals} where o.kind <> 3 or o.dt is distinct from {tid(iri(r['dt']))}")
        if r.get("cls") and iri(r["cls"]):
            add(r, "class", r["cls"], f"select distinct t.id as f, sp_ntid(q.o) as x {vals} where not exists (select 1 from quad_head k "
                                      f"where k.s = q.o and k.p = (select id from ty) and k.o = {tid(iri(r['cls']))})")
        if r.get("pat"):
            pat = terms.parse(r["pat"])["value"]
            add(r, "pattern", pat, f"select distinct t.id as f, sp_ntid(q.o) as x {vals} where not (o.lex ~ {lit(pat)})")
    if not parts:
        return None, []
    return "with " + ", ".join(ctes) + " " + " union all ".join(parts), names
