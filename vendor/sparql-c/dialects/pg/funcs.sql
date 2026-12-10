create type rt as (k smallint, v text, dt text, lang text);
create type sp_avg_st as (s rt, n bigint, err boolean);
create type sp_gc_st as (t text, n bigint, lang text, err boolean);

create function sp_hash(k integer, v text, dt text, lang text) returns bytea language sql immutable parallel safe as $$
  select sha256(convert_to(k::text || ':' || length(v) || ':' || v || length(dt) || ':' || dt || '@' || lower(lang), 'UTF8'))
$$;

create function sp_ro() returns boolean language sql stable parallel safe as $$
  select coalesce(current_setting('sp.ro', true), '') = 'on'
$$;

create function sp_qv(bigint) returns rt language plpgsql volatile as $$
declare r rt;
begin
  select q.kind, q.lex, q.dt, q.lang into r from pg_temp.sp_qterm q where q.id = $1;
  return r;
end
$$;

create function sp_v(bigint) returns rt language sql volatile as $$
  select case when $1 >= 4611686018427387904 then sp_qv($1)
    else (select row(t.kind, t.lex, coalesce(d.lex, ''), t.lang)::rt from term t left join term d on d.id = t.dt where t.id = $1) end
$$;

create function sp_lit(v text, dt text) returns rt language sql immutable parallel safe as $$
  select row(3, v, dt, '')::rt
$$;

create function sp_str(v text) returns rt language sql immutable parallel safe as $$
  select row(3, v, 'http://www.w3.org/2001/XMLSchema#string', '')::rt
$$;

create function sp_bool(b boolean) returns rt language sql immutable parallel safe as $$
  select case when b is null then null::rt else row(3, case when b then 'true' else 'false' end, 'http://www.w3.org/2001/XMLSchema#boolean', '')::rt end
$$;

create function sp_int(n bigint) returns rt language sql immutable parallel safe as $$
  select case when n is null then null::rt else row(3, n::text, 'http://www.w3.org/2001/XMLSchema#integer', '')::rt end
$$;

create function sp_ntype(r rt) returns integer language sql immutable parallel safe as $$
  select case
    when r is null or r.k <> 3 then 0
    when r.dt in ('http://www.w3.org/2001/XMLSchema#integer', 'http://www.w3.org/2001/XMLSchema#long',
                  'http://www.w3.org/2001/XMLSchema#int', 'http://www.w3.org/2001/XMLSchema#short',
                  'http://www.w3.org/2001/XMLSchema#byte', 'http://www.w3.org/2001/XMLSchema#nonPositiveInteger',
                  'http://www.w3.org/2001/XMLSchema#negativeInteger', 'http://www.w3.org/2001/XMLSchema#nonNegativeInteger',
                  'http://www.w3.org/2001/XMLSchema#positiveInteger', 'http://www.w3.org/2001/XMLSchema#unsignedLong',
                  'http://www.w3.org/2001/XMLSchema#unsignedInt', 'http://www.w3.org/2001/XMLSchema#unsignedShort',
                  'http://www.w3.org/2001/XMLSchema#unsignedByte')
      then case when r.v ~ '^[+-]?[0-9]+$' then 1 else 0 end
    when r.dt = 'http://www.w3.org/2001/XMLSchema#decimal'
      then case when r.v ~ '^[+-]?([0-9]+(\.[0-9]*)?|\.[0-9]+)$' then 2 else 0 end
    when r.dt in ('http://www.w3.org/2001/XMLSchema#float', 'http://www.w3.org/2001/XMLSchema#double')
      then case when r.v ~ '^([+-]?([0-9]+(\.[0-9]*)?|\.[0-9]+)([eE][+-]?[0-9]+)?|[+-]?INF|NaN)$'
                then case when r.dt = 'http://www.w3.org/2001/XMLSchema#float' then 3 else 4 end else 0 end
    else 0 end
$$;

create function sp_dbl(r rt) returns double precision language sql immutable parallel safe as $$
  select case r.v when 'INF' then 'Infinity'::float8 when '+INF' then 'Infinity'::float8
    when '-INF' then '-Infinity'::float8 when 'NaN' then 'NaN'::float8 else r.v::float8 end
$$;

create function sp_num(r rt) returns numeric language sql immutable parallel safe as $$
  select case when sp_ntype(r) in (1, 2) then r.v::numeric when sp_ntype(r) in (3, 4) then sp_dbl(r)::numeric end
$$;

create function sp_dbl_lex(t integer, x double precision) returns text language plpgsql immutable parallel safe as $$
declare s text;
begin
  if x is null then return null; end if;
  if x = 'NaN'::float8 then return 'NaN'; end if;
  if x = 'Infinity'::float8 then return 'INF'; end if;
  if x = '-Infinity'::float8 then return '-INF'; end if;
  s := case when t = 3 then x::float4::text else x::text end;
  if position('e' in s) = 0 then return s; end if;
  return split_part(s, 'e', 1) || 'E' || split_part(s, 'e', 2)::integer;
end
$$;

create function sp_dbl_sci(t integer, x double precision) returns text language plpgsql immutable parallel safe as $$
declare s text; m text; ip text; fp text; dg text; e integer; lz integer; neg boolean;
begin
  if x is null then return null; end if;
  if x = 'NaN'::float8 then return 'NaN'; end if;
  if x = 'Infinity'::float8 then return 'INF'; end if;
  if x = '-Infinity'::float8 then return '-INF'; end if;
  if x = 0 then return '0.0E0'; end if;
  neg := x < 0;
  s := case when t = 3 then abs(x)::float4::text else abs(x)::text end;
  if position('e' in s) > 0 then
    m := split_part(s, 'e', 1); e := split_part(s, 'e', 2)::integer;
  else
    m := s; e := 0;
  end if;
  ip := split_part(m, '.', 1); fp := split_part(m, '.', 2);
  dg := ip || fp; e := e + length(ip) - 1;
  lz := length(dg) - length(ltrim(dg, '0'));
  dg := ltrim(dg, '0'); e := e - lz;
  dg := rtrim(dg, '0');
  if dg = '' then return '0.0E0'; end if;
  return case when neg then '-' else '' end || substr(dg, 1, 1) || '.' || case when length(dg) > 1 then substr(dg, 2) else '0' end || 'E' || e;
end
$$;

create function sp_dec_plain(n numeric) returns text language plpgsql immutable parallel safe as $$
declare s text;
begin
  if n is null then return null; end if;
  s := n::text;
  if position('.' in s) > 0 then s := rtrim(rtrim(s, '0'), '.'); end if;
  if s = '-0' then s := '0'; end if;
  return s;
end
$$;

create function sp_dec_lex(n numeric) returns text language plpgsql immutable parallel safe as $$
declare s text;
begin
  if n is null then return null; end if;
  s := n::text;
  if position('.' in s) > 0 then
    s := rtrim(s, '0');
    if right(s, 1) = '.' then s := s || '0'; end if;
  end if;
  if s = '-0' or s = '-0.0' then s := substr(s, 2); end if;
  return s;
end
$$;

create function sp_dec_canon(n numeric) returns text language sql immutable parallel safe as $$
  select case when position('.' in sp_dec_lex(n)) > 0 then sp_dec_lex(n) else sp_dec_lex(n) || '.0' end
$$;

create function sp_mknum(t integer, n numeric, d double precision) returns rt language sql immutable parallel safe as $$
  select case t
    when 1 then row(3, trunc(n)::text, 'http://www.w3.org/2001/XMLSchema#integer', '')::rt
    when 2 then row(3, sp_dec_lex(n), 'http://www.w3.org/2001/XMLSchema#decimal', '')::rt
    when 3 then row(3, sp_dbl_lex(3, d), 'http://www.w3.org/2001/XMLSchema#float', '')::rt
    when 4 then row(3, sp_dbl_lex(4, d), 'http://www.w3.org/2001/XMLSchema#double', '')::rt
    when 12 then row(3, sp_dec_canon(n), 'http://www.w3.org/2001/XMLSchema#decimal', '')::rt
    when 13 then row(3, sp_dbl_sci(3, d), 'http://www.w3.org/2001/XMLSchema#float', '')::rt
    when 14 then row(3, sp_dbl_sci(4, d), 'http://www.w3.org/2001/XMLSchema#double', '')::rt
  end
$$;

create function sp_arith(op text, a rt, b rt) returns rt language plpgsql immutable parallel safe as $$
declare ta integer; tb integer; t integer; na numeric; nb numeric; da float8; db float8; r float8;
begin
  ta := sp_ntype(a); tb := sp_ntype(b);
  if ta = 0 or tb = 0 then return null; end if;
  t := greatest(ta, tb);
  if op = '/' and t = 1 then t := 2; end if;
  if t <= 2 then
    na := a.v::numeric; nb := b.v::numeric;
    if op = '+' then return sp_mknum(t, na + nb, null);
    elsif op = '-' then return sp_mknum(t, na - nb, null);
    elsif op = '*' then return sp_mknum(t, na * nb, null);
    else
      if nb = 0 then return null; end if;
      return sp_mknum(t, na / nb, null);
    end if;
  end if;
  da := case when ta <= 2 then a.v::numeric::float8 else sp_dbl(a) end;
  db := case when tb <= 2 then b.v::numeric::float8 else sp_dbl(b) end;
  begin
    if op = '+' then r := da + db;
    elsif op = '-' then r := da - db;
    elsif op = '*' then r := da * db;
    elsif db = 0 then
      r := case when da > 0 then 'Infinity'::float8 when da < 0 then '-Infinity'::float8 else 'NaN'::float8 end;
    else r := da / db;
    end if;
  exception when others then return null;
  end;
  return sp_mknum(t, null, r);
end
$$;

create function sp_neg(a rt) returns rt language sql immutable parallel safe as $$
  select case sp_ntype(a) when 0 then null::rt
    when 1 then sp_mknum(1, -(a.v::numeric), null) when 2 then sp_mknum(2, -(a.v::numeric), null)
    else sp_mknum(sp_ntype(a), null, -sp_dbl(a)) end
$$;

create function sp_pos(a rt) returns rt language sql immutable parallel safe as $$
  select case when sp_ntype(a) = 0 then null::rt else a end
$$;

create function sp_isstr(r rt) returns boolean language sql immutable parallel safe as $$
  select r.k = 3 and r.dt in ('http://www.w3.org/2001/XMLSchema#string', 'http://www.w3.org/1999/02/22-rdf-syntax-ns#langString')
$$;

create function sp_issimple(r rt) returns boolean language sql immutable parallel safe as $$
  select r.k = 3 and r.dt = 'http://www.w3.org/2001/XMLSchema#string'
$$;

create function sp_islang(r rt) returns boolean language sql immutable parallel safe as $$
  select r.k = 3 and r.dt = 'http://www.w3.org/1999/02/22-rdf-syntax-ns#langString'
$$;

create function sp_isbool(r rt) returns boolean language sql immutable parallel safe as $$
  select r.k = 3 and r.dt = 'http://www.w3.org/2001/XMLSchema#boolean' and r.v in ('true', 'false', '1', '0')
$$;

create function sp_isdt(r rt) returns boolean language sql immutable parallel safe as $$
  select r.k = 3 and r.dt = 'http://www.w3.org/2001/XMLSchema#dateTime'
    and r.v ~ '^-?[0-9]{4,}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]+)?(Z|[+-][0-9]{2}:[0-9]{2})?$'
$$;

create function sp_isdate(r rt) returns boolean language sql immutable parallel safe as $$
  select r.k = 3 and r.dt = 'http://www.w3.org/2001/XMLSchema#date'
    and r.v ~ '^-?[0-9]{4,}-[0-9]{2}-[0-9]{2}(Z|[+-][0-9]{2}:[0-9]{2})?$'
$$;

create function sp_ts(r rt) returns timestamptz language plpgsql immutable parallel safe as $$
begin
  if sp_isdt(r) then
    if r.v ~ '(Z|[+-][0-9]{2}:[0-9]{2})$' then return r.v::timestamptz; end if;
    return (r.v::timestamp) at time zone 'UTC';
  elsif sp_isdate(r) then
    if r.v ~ '(Z|[+-][0-9]{2}:[0-9]{2})$' then
      return (substr(r.v, 1, 10) || 'T00:00:00' || substr(r.v, 11))::timestamptz;
    end if;
    return (r.v::timestamp) at time zone 'UTC';
  end if;
  return null;
exception when others then return null;
end
$$;

create function sp_boolv(r rt) returns boolean language sql immutable parallel safe as $$
  select case when sp_isbool(r) then r.v in ('true', '1') end
$$;

create function sp_known(r rt) returns boolean language sql immutable parallel safe as $$
  select sp_ntype(r) > 0 or sp_isstr(r) or sp_isbool(r) or sp_isdt(r) or sp_isdate(r)
$$;

create function sp_hastz(r rt) returns boolean language sql immutable parallel safe as $$
  select r.v ~ '(Z|[+-][0-9]{2}:[0-9]{2})$'
$$;

create function sp_cmp(a rt, b rt) returns integer language plpgsql immutable parallel safe as $$
declare ta integer; tb integer; x float8; y float8; m numeric; n numeric; s timestamptz; t timestamptz;
begin
  if a is null or b is null or a.k <> 3 or b.k <> 3 then return null; end if;
  ta := sp_ntype(a); tb := sp_ntype(b);
  if ta > 0 and tb > 0 then
    if ta >= 3 or tb >= 3 then
      x := case when ta <= 2 then a.v::numeric::float8 else sp_dbl(a) end;
      y := case when tb <= 2 then b.v::numeric::float8 else sp_dbl(b) end;
      if x = 'NaN'::float8 or y = 'NaN'::float8 then return null; end if;
      return case when x < y then -1 when x > y then 1 else 0 end;
    end if;
    m := a.v::numeric; n := b.v::numeric;
    return case when m < n then -1 when m > n then 1 else 0 end;
  end if;
  if sp_issimple(a) and sp_issimple(b) then
    return case when a.v collate "C" < b.v collate "C" then -1 when a.v collate "C" > b.v collate "C" then 1 else 0 end;
  end if;
  if sp_isbool(a) and sp_isbool(b) then
    return case when sp_boolv(a) = sp_boolv(b) then 0 when sp_boolv(a) then 1 else -1 end;
  end if;
  if (sp_isdt(a) and sp_isdt(b)) or (sp_isdate(a) and sp_isdate(b)) then
    s := sp_ts(a); t := sp_ts(b);
    if sp_hastz(a) = sp_hastz(b) then
      return case when s < t then -1 when s > t then 1 else 0 end;
    end if;
    if s < t - interval '14 hours' then return -1; end if;
    if s > t + interval '14 hours' then return 1; end if;
    return null;
  end if;
  return null;
end
$$;

create function sp_same(a rt, b rt) returns boolean language sql immutable parallel safe as $$
  select a.k = b.k and a.v = b.v and a.dt = b.dt and lower(a.lang) = lower(b.lang)
$$;

create function sp_eq(a rt, b rt) returns boolean language plpgsql immutable parallel safe as $$
declare c integer;
begin
  if a is null or b is null then return null; end if;
  if a.k <> 3 or b.k <> 3 then return a.k = b.k and a.v = b.v; end if;
  if sp_same(a, b) then return true; end if;
  c := sp_cmp(a, b);
  if c is not null then return c = 0; end if;
  if (sp_isdt(a) and sp_isdt(b)) or (sp_isdate(a) and sp_isdate(b)) then return null; end if;
  if sp_ntype(a) > 0 and sp_ntype(b) > 0 then return false; end if;
  if sp_islang(a) or sp_islang(b) then return false; end if;
  if sp_known(a) and sp_known(b) then return false; end if;
  return null;
end
$$;

create function sp_ne(a rt, b rt) returns boolean language sql immutable parallel safe as $$
  select not sp_eq(a, b)
$$;

create function sp_ebv(r rt) returns boolean language sql immutable parallel safe as $$
  select case
    when r is null or r.k <> 3 then null
    when r.dt = 'http://www.w3.org/2001/XMLSchema#boolean' then coalesce(sp_boolv(r), false)
    when sp_ntype(r) between 1 and 2 then r.v::numeric <> 0
    when sp_ntype(r) >= 3 then sp_dbl(r) <> 0 and sp_dbl(r) <> 'NaN'::float8
    when sp_isstr(r) then length(r.v) > 0
    when r.dt in ('http://www.w3.org/2001/XMLSchema#integer', 'http://www.w3.org/2001/XMLSchema#decimal',
                  'http://www.w3.org/2001/XMLSchema#float', 'http://www.w3.org/2001/XMLSchema#double') then false
    else null end
$$;

create function sp_okind(r rt) returns integer language sql immutable parallel safe as $$
  select case when r is null then 0 when r.k = 2 then 1 when r.k = 1 then 2 else 3 end
$$;

create function sp_ocls(r rt) returns integer language sql immutable parallel safe as $$
  select case when r is null or r.k <> 3 then 0 when sp_ntype(r) > 0 then 1 when sp_isdt(r) then 2
    when sp_issimple(r) then 3 else 4 end
$$;

create function sp_onum(r rt) returns numeric language sql immutable parallel safe as $$
  select case when sp_ntype(r) in (1, 2) then r.v::numeric when sp_ntype(r) in (3, 4) then
    case when sp_dbl(r) = 'NaN'::float8 then null else sp_dbl(r)::numeric end end
$$;

create function sp_ots(r rt) returns timestamptz language sql immutable parallel safe as $$
  select case when sp_isdt(r) then sp_ts(r) end
$$;

create function sp_ordcmp(a rt, b rt) returns integer language plpgsql immutable parallel safe as $$
declare x integer; y integer; m numeric; n numeric; s timestamptz; t timestamptz;
begin
  x := sp_okind(a); y := sp_okind(b);
  if x <> y then return sign(x - y); end if;
  if a is null then return 0; end if;
  x := sp_ocls(a); y := sp_ocls(b);
  if x <> y then return sign(x - y); end if;
  if x = 1 then
    m := sp_onum(a); n := sp_onum(b);
    if m is distinct from n then return case when m is null then -1 when n is null then 1 when m < n then -1 else 1 end; end if;
  elsif x = 2 then
    s := sp_ots(a); t := sp_ots(b);
    if s is distinct from t then return case when s is null then -1 when t is null then 1 when s < t then -1 else 1 end; end if;
  end if;
  if a.v collate "C" < b.v collate "C" then return -1; end if;
  if a.v collate "C" > b.v collate "C" then return 1; end if;
  if a.dt collate "C" < b.dt collate "C" then return -1; end if;
  if a.dt collate "C" > b.dt collate "C" then return 1; end if;
  if a.lang < b.lang then return -1; end if;
  if a.lang > b.lang then return 1; end if;
  return 0;
end
$$;

create function sp_compat(a rt, b rt) returns boolean language sql immutable parallel safe as $$
  select sp_isstr(a) and sp_isstr(b) and (sp_issimple(b) or (sp_islang(a) and lower(a.lang) = lower(b.lang)))
$$;

create function sp_like(a rt, v text) returns rt language sql immutable parallel safe as $$
  select row(3, v, a.dt, a.lang)::rt
$$;

create function sp_f_str(r rt) returns rt language sql immutable parallel safe as $$
  select case when r.k in (1, 3) then sp_str(r.v) end
$$;

create function sp_f_lang(r rt) returns rt language sql immutable parallel safe as $$
  select case when r.k = 3 then sp_str(r.lang) end
$$;

create function sp_f_datatype(r rt) returns rt language sql immutable parallel safe as $$
  select case when r.k = 3 then row(1, r.dt, '', '')::rt end
$$;

create function sp_f_langmatches(a rt, b rt) returns rt language sql immutable parallel safe as $$
  select case when sp_isstr(a) and sp_isstr(b) then sp_bool(
    case when b.v = '*' then a.v <> '' else lower(a.v) = lower(b.v) or lower(a.v) like replace(replace(lower(b.v), '%', '\%'), '_', '\_') || '-%' end) end
$$;

create function sp_resolve(base text, ref text) returns text language plpgsql immutable parallel safe as $$
declare m text[];
begin
  if ref ~ '^[A-Za-z][A-Za-z0-9+.-]*:' then return ref; end if;
  if base is null or base = '' then return null; end if;
  if ref = '' then return split_part(base, '#', 1); end if;
  if left(ref, 1) = '#' then return split_part(base, '#', 1) || ref; end if;
  m := regexp_match(base, '^([A-Za-z][A-Za-z0-9+.-]*:)(//[^/?#]*)?([^?#]*)');
  if left(ref, 2) = '//' then return m[1] || ref; end if;
  if left(ref, 1) = '/' then return m[1] || coalesce(m[2], '') || ref; end if;
  if left(ref, 1) = '?' then return m[1] || coalesce(m[2], '') || m[3] || ref; end if;
  return m[1] || coalesce(m[2], '') || regexp_replace(m[3], '[^/]*$', '') || ref;
end
$$;

create function sp_f_iri(r rt, base text) returns rt language sql immutable parallel safe as $$
  select case when r.k = 1 then r when sp_issimple(r) then
    case when sp_resolve(base, r.v) is not null then row(1, sp_resolve(base, r.v), '', '')::rt end end
$$;

create function sp_f_bnode(r rt, salt text) returns rt language sql volatile parallel safe as $$
  select case when r is null then row(2, 'n' || replace(gen_random_uuid()::text, '-', ''), '', '')::rt
    when sp_issimple(r) then row(2, 'n' || md5(salt || r.v), '', '')::rt end
$$;

create function sp_f_abs(r rt) returns rt language sql immutable parallel safe as $$
  select case sp_ntype(r) when 0 then null::rt when 1 then sp_mknum(1, abs(r.v::numeric), null)
    when 2 then sp_mknum(2, abs(r.v::numeric), null) else sp_mknum(sp_ntype(r), null, abs(sp_dbl(r))) end
$$;

create function sp_f_ceil(r rt) returns rt language sql immutable parallel safe as $$
  select case sp_ntype(r) when 0 then null::rt when 1 then r
    when 2 then sp_mknum(2, ceil(r.v::numeric), null) else sp_mknum(sp_ntype(r), null, ceil(sp_dbl(r))) end
$$;

create function sp_f_floor(r rt) returns rt language sql immutable parallel safe as $$
  select case sp_ntype(r) when 0 then null::rt when 1 then r
    when 2 then sp_mknum(2, floor(r.v::numeric), null) else sp_mknum(sp_ntype(r), null, floor(sp_dbl(r))) end
$$;

create function sp_f_round(r rt) returns rt language sql immutable parallel safe as $$
  select case sp_ntype(r) when 0 then null::rt when 1 then r
    when 2 then sp_mknum(2, floor(r.v::numeric + 0.5), null) else sp_mknum(sp_ntype(r), null, floor(sp_dbl(r) + 0.5)) end
$$;

create function sp_f_concat(variadic a rt[]) returns rt language plpgsql immutable parallel safe as $$
declare x rt; s text := ''; lang text; same boolean := true; first boolean := true;
begin
  foreach x in array a loop
    if x is null or not sp_isstr(x) then return null; end if;
    s := s || x.v;
    if first then lang := lower(x.lang); first := false;
    elsif lang is distinct from lower(x.lang) then same := false; end if;
  end loop;
  if same and lang is not null and lang <> '' then
    return row(3, s, 'http://www.w3.org/1999/02/22-rdf-syntax-ns#langString', a[1].lang)::rt;
  end if;
  return sp_str(s);
end
$$;

create function sp_f_concat0() returns rt language sql immutable parallel safe as $$ select sp_str('') $$;

create function sp_f_strlen(r rt) returns rt language sql immutable parallel safe as $$
  select case when sp_isstr(r) then sp_int(char_length(r.v)) end
$$;

create function sp_f_ucase(r rt) returns rt language sql immutable parallel safe as $$
  select case when sp_isstr(r) then sp_like(r, upper(r.v)) end
$$;

create function sp_f_lcase(r rt) returns rt language sql immutable parallel safe as $$
  select case when sp_isstr(r) then sp_like(r, lower(r.v)) end
$$;

create function sp_f_encode_for_uri(r rt) returns rt language sql immutable parallel safe as $$
  select case when sp_isstr(r) then sp_str(coalesce((
    select string_agg(case when b between 48 and 57 or b between 65 and 90 or b between 97 and 122 or b in (45, 46, 95, 126)
      then chr(b) else '%' || upper(lpad(to_hex(b), 2, '0')) end, '' order by i)
    from (select i, get_byte(convert_to(r.v, 'UTF8'), i) b from generate_series(0, octet_length(convert_to(r.v, 'UTF8')) - 1) i) x), '')) end
$$;

create function sp_f_contains(a rt, b rt) returns rt language sql immutable parallel safe as $$
  select case when sp_compat(a, b) then sp_bool(strpos(a.v, b.v) > 0) end
$$;

create function sp_f_strstarts(a rt, b rt) returns rt language sql immutable parallel safe as $$
  select case when sp_compat(a, b) then sp_bool(left(a.v, char_length(b.v)) = b.v) end
$$;

create function sp_f_strends(a rt, b rt) returns rt language sql immutable parallel safe as $$
  select case when sp_compat(a, b) then sp_bool(right(a.v, char_length(b.v)) = b.v or b.v = '') end
$$;

create function sp_f_strbefore(a rt, b rt) returns rt language sql immutable parallel safe as $$
  select case when sp_compat(a, b) then
    case when b.v = '' then sp_like(a, '') when strpos(a.v, b.v) = 0 then sp_str('')
      else sp_like(a, substr(a.v, 1, strpos(a.v, b.v) - 1)) end end
$$;

create function sp_f_strafter(a rt, b rt) returns rt language sql immutable parallel safe as $$
  select case when sp_compat(a, b) then
    case when b.v = '' then sp_like(a, a.v) when strpos(a.v, b.v) = 0 then sp_str('')
      else sp_like(a, substr(a.v, strpos(a.v, b.v) + char_length(b.v))) end end
$$;

create function sp_dtpart(r rt, n integer) returns text language sql immutable parallel safe as $$
  select (regexp_match(r.v, '^(-?[0-9]{4,})-([0-9]{2})-([0-9]{2})T([0-9]{2}):([0-9]{2}):([0-9]{2}(?:\.[0-9]+)?)(Z|[+-][0-9]{2}:[0-9]{2})?$'))[n]
$$;

create function sp_f_year(r rt) returns rt language sql immutable parallel safe as $$
  select case when sp_isdt(r) then sp_int(sp_dtpart(r, 1)::bigint) end
$$;

create function sp_f_month(r rt) returns rt language sql immutable parallel safe as $$
  select case when sp_isdt(r) then sp_int(sp_dtpart(r, 2)::bigint) end
$$;

create function sp_f_day(r rt) returns rt language sql immutable parallel safe as $$
  select case when sp_isdt(r) then sp_int(sp_dtpart(r, 3)::bigint) end
$$;

create function sp_f_hours(r rt) returns rt language sql immutable parallel safe as $$
  select case when sp_isdt(r) then sp_int(sp_dtpart(r, 4)::bigint) end
$$;

create function sp_f_minutes(r rt) returns rt language sql immutable parallel safe as $$
  select case when sp_isdt(r) then sp_int(sp_dtpart(r, 5)::bigint) end
$$;

create function sp_f_seconds(r rt) returns rt language sql immutable parallel safe as $$
  select case when sp_isdt(r) then sp_mknum(2, sp_dtpart(r, 6)::numeric, null) end
$$;

create function sp_f_timezone(r rt) returns rt language plpgsql immutable parallel safe as $$
declare z text; h integer; m integer; s text;
begin
  if not coalesce(sp_isdt(r), false) then return null; end if;
  z := sp_dtpart(r, 7);
  if z is null then return null; end if;
  if z = 'Z' then return sp_lit('PT0S', 'http://www.w3.org/2001/XMLSchema#dayTimeDuration'); end if;
  h := substr(z, 2, 2)::integer; m := substr(z, 5, 2)::integer;
  if h = 0 and m = 0 then return sp_lit('PT0S', 'http://www.w3.org/2001/XMLSchema#dayTimeDuration'); end if;
  s := case when left(z, 1) = '-' then '-' else '' end || 'PT' || case when h > 0 then h || 'H' else '' end || case when m > 0 then m || 'M' else '' end;
  return sp_lit(s, 'http://www.w3.org/2001/XMLSchema#dayTimeDuration');
end
$$;

create function sp_f_tz(r rt) returns rt language sql immutable parallel safe as $$
  select case when sp_isdt(r) then sp_str(coalesce(sp_dtpart(r, 7), '')) end
$$;

create function sp_f_now() returns rt language sql stable parallel safe as $$
  select sp_lit(to_char(now() at time zone 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS.US"Z"'), 'http://www.w3.org/2001/XMLSchema#dateTime')
$$;

create function sp_f_uuid() returns rt language sql volatile parallel safe as $$
  select row(1, 'urn:uuid:' || gen_random_uuid()::text, '', '')::rt
$$;

create function sp_f_struuid() returns rt language sql volatile parallel safe as $$
  select sp_str(gen_random_uuid()::text)
$$;

create function sp_f_hash(r rt, alg text) returns rt language sql immutable parallel safe as $$
  select case when sp_issimple(r) then sp_str(case alg
    when 'md5' then md5(convert_to(r.v, 'UTF8'))
    when 'sha1' then encode(public.digest(convert_to(r.v, 'UTF8'), 'sha1'), 'hex')
    when 'sha256' then encode(sha256(convert_to(r.v, 'UTF8')), 'hex')
    when 'sha384' then encode(sha384(convert_to(r.v, 'UTF8')), 'hex')
    when 'sha512' then encode(sha512(convert_to(r.v, 'UTF8')), 'hex') end) end
$$;

create function sp_f_strlang(a rt, b rt) returns rt language sql immutable parallel safe as $$
  select case when sp_issimple(a) and sp_issimple(b) and b.v ~ '^[A-Za-z]{1,8}(-[A-Za-z0-9]{1,8})*$'
    then row(3, a.v, 'http://www.w3.org/1999/02/22-rdf-syntax-ns#langString', b.v)::rt end
$$;

create function sp_f_strdt(a rt, b rt) returns rt language sql immutable parallel safe as $$
  select case when sp_issimple(a) and b.k = 1 and b.v <> 'http://www.w3.org/1999/02/22-rdf-syntax-ns#langString'
    then row(3, a.v, b.v, '')::rt end
$$;

create function sp_re_flags(f text) returns text language plpgsql immutable parallel safe as $$
declare o text := ''; m boolean := false; c text;
begin
  if f is null then return ''; end if;
  foreach c in array regexp_split_to_array(f, '') loop
    if c = 'm' then m := true;
    elsif c in ('i', 'x', 'q') then o := o || c;
    elsif c <> 's' then return null;
    end if;
  end loop;
  if m then o := o || 'w'; end if;
  return case when o = '' then '' else '(?' || o || ')' end;
end
$$;

create function sp_re(p text, f text) returns text language plpgsql immutable parallel safe as $$
declare fl text; o text := ''; i integer := 1; n integer; c text; br boolean := false; first boolean := false;
begin
  fl := sp_re_flags(f);
  if fl is null then return null; end if;
  if coalesce(position('q' in f), 0) > 0 or coalesce(position('s' in f), 0) > 0 then return fl || p; end if;
  n := length(p);
  while i <= n loop
    c := substr(p, i, 1);
    if c = '\' then
      o := o || substr(p, i, 2); i := i + 2; first := false; continue;
    end if;
    if br then
      if c = ']' and not first then br := false; end if;
      if not (first and c = '^') then first := false; end if;
      o := o || c;
    elsif c = '[' then
      br := true; first := true; o := o || c;
    elsif c = '.' then
      o := o || '[^\n]';
    else
      o := o || c;
    end if;
    i := i + 1;
  end loop;
  return fl || o;
end
$$;

create function sp_f_regex(a rt, p rt, f rt) returns rt language plpgsql immutable parallel safe as $$
declare fl text;
begin
  if not coalesce(sp_isstr(a), false) or not coalesce(sp_issimple(p), false) then return null; end if;
  if f is not null and not coalesce(sp_issimple(f), false) then return null; end if;
  fl := sp_re(p.v, f.v);
  if fl is null then return null; end if;
  return sp_bool(a.v ~ fl);
exception when others then return null;
end
$$;

create function sp_re_ok(p text, f text) returns text language plpgsql immutable parallel safe as $$
declare r text;
begin
  r := sp_re(p, f);
  if r is null then return null; end if;
  perform '' ~ r;
  return r;
exception when others then return null;
end
$$;

create function sp_ts_lex(v text, dt text) returns timestamptz language plpgsql immutable parallel safe as $$
begin
  return sp_ts(row(3, v, dt, '')::rt);
end
$$;

create function sp_repl_xpath(r text) returns text language plpgsql immutable parallel safe as $$
declare o text := ''; i integer := 1; c text; n text;
begin
  while i <= length(r) loop
    c := substr(r, i, 1); n := substr(r, i + 1, 1);
    if c = '\' then
      if n = '\' then o := o || '\\'; i := i + 2;
      elsif n = '$' then o := o || '$'; i := i + 2;
      else return null;
      end if;
    elsif c = '$' then
      if n ~ '^[0-9]$' then
        o := o || case when n = '0' then '\&' else '\' || n end; i := i + 2;
      else return null;
      end if;
    else
      o := o || c; i := i + 1;
    end if;
  end loop;
  return o;
end
$$;

create function sp_f_replace(a rt, p rt, r rt, f rt) returns rt language plpgsql immutable parallel safe as $$
declare fl text; rp text;
begin
  if not coalesce(sp_isstr(a), false) or not coalesce(sp_issimple(p), false) or not coalesce(sp_issimple(r), false) then return null; end if;
  if f is not null and not coalesce(sp_issimple(f), false) then return null; end if;
  fl := sp_re(p.v, f.v);
  rp := sp_repl_xpath(r.v);
  if fl is null or rp is null then return null; end if;
  if '' ~ fl then return null; end if;
  return sp_like(a, regexp_replace(a.v, fl, rp, 'g'));
exception when others then return null;
end
$$;

create function sp_f_substr(a rt, s rt, l rt) returns rt language plpgsql immutable parallel safe as $$
declare b numeric; e numeric; st integer; en integer; n integer;
begin
  if not coalesce(sp_isstr(a), false) or sp_ntype(s) = 0 then return null; end if;
  if l is not null and sp_ntype(l) = 0 then return null; end if;
  b := sp_onum(s);
  if b is null then return sp_like(a, ''); end if;
  b := floor(b + 0.5);
  if l is null then e := 'Infinity'::numeric;
  else
    e := sp_onum(l);
    if e is null then return sp_like(a, ''); end if;
    e := b + floor(e + 0.5);
  end if;
  n := char_length(a.v);
  st := greatest(b, 1)::integer;
  if e = 'Infinity'::numeric then en := n + 1; else en := least(e, n + 1)::integer; end if;
  if en <= st then return sp_like(a, ''); end if;
  return sp_like(a, substr(a.v, st, en - st));
end
$$;

create function sp_cast(r rt, dt text) returns rt language plpgsql immutable parallel safe as $$
declare t integer; v text;
begin
  if r is null or r.k = 2 then return null; end if;
  if r.k <> 3 and dt = 'http://www.w3.org/2001/XMLSchema#string' then return sp_str(r.v); end if;
  if r.k <> 3 then return null; end if;
  t := sp_ntype(r);
  if dt = 'http://www.w3.org/2001/XMLSchema#string' then
    if t = 1 then return sp_str(r.v::numeric::text); end if;
    if t = 2 then return sp_str(sp_dec_plain(r.v::numeric)); end if;
    if t in (3, 4) then
      if sp_dbl(r) = 0 then return sp_str('0'); end if;
      if abs(sp_dbl(r)) >= 1e-6 and abs(sp_dbl(r)) < 1e6 then
        return sp_str(sp_dec_plain((case when t = 3 then sp_dbl(r)::float4::text else sp_dbl(r)::text end)::numeric));
      end if;
      return sp_str(sp_dbl_sci(t, sp_dbl(r)));
    end if;
    if sp_isbool(r) then return sp_str(case when sp_boolv(r) then 'true' else 'false' end); end if;
    return sp_str(r.v);
  end if;
  v := btrim(r.v, E' \t\n\r');
  if dt = 'http://www.w3.org/2001/XMLSchema#integer' then
    if t in (1, 2) then return sp_mknum(1, trunc(v::numeric), null); end if;
    if t in (3, 4) then
      if sp_dbl(r) in ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8) then return null; end if;
      return sp_mknum(1, trunc(sp_dbl(r)::numeric), null);
    end if;
    if sp_isbool(r) then return sp_int(case when sp_boolv(r) then 1 else 0 end); end if;
    if sp_isstr(r) and v ~ '^[+-]?[0-9]+$' then return sp_mknum(1, v::numeric, null); end if;
    return null;
  elsif dt = 'http://www.w3.org/2001/XMLSchema#decimal' then
    if t in (1, 2) then return sp_mknum(12, v::numeric, null); end if;
    if t in (3, 4) then
      if sp_dbl(r) in ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8) then return null; end if;
      return sp_mknum(12, sp_dbl(r)::numeric, null);
    end if;
    if sp_isbool(r) then return sp_mknum(12, case when sp_boolv(r) then 1 else 0 end, null); end if;
    if sp_isstr(r) and v ~ '^[+-]?([0-9]+(\.[0-9]*)?|\.[0-9]+)$' then return sp_mknum(12, v::numeric, null); end if;
    return null;
  elsif dt in ('http://www.w3.org/2001/XMLSchema#double', 'http://www.w3.org/2001/XMLSchema#float') then
    if t in (1, 2) then return sp_mknum(case when dt like '%double' then 14 else 13 end, null, v::numeric::float8); end if;
    if t in (3, 4) then return sp_mknum(case when dt like '%double' then 14 else 13 end, null, sp_dbl(r)); end if;
    if sp_isbool(r) then return sp_mknum(case when dt like '%double' then 14 else 13 end, null, case when sp_boolv(r) then 1 else 0 end); end if;
    if sp_isstr(r) and v ~ '^([+-]?([0-9]+(\.[0-9]*)?|\.[0-9]+)([eE][+-]?[0-9]+)?|[+-]?INF|NaN)$' then
      return sp_mknum(case when dt like '%double' then 14 else 13 end, null, sp_dbl(row(3, v, '', '')::rt));
    end if;
    return null;
  elsif dt = 'http://www.w3.org/2001/XMLSchema#boolean' then
    if t in (1, 2) then return sp_bool(v::numeric <> 0); end if;
    if t in (3, 4) then return sp_bool(sp_dbl(r) <> 0 and sp_dbl(r) <> 'NaN'::float8); end if;
    if sp_isbool(r) then return sp_bool(sp_boolv(r)); end if;
    if sp_isstr(r) and v in ('true', '1') then return sp_bool(true); end if;
    if sp_isstr(r) and v in ('false', '0') then return sp_bool(false); end if;
    return null;
  elsif dt = 'http://www.w3.org/2001/XMLSchema#dateTime' then
    if sp_isdt(r) then return r; end if;
    if sp_isstr(r) and sp_isdt(sp_lit(v, dt)) then return sp_lit(v, dt); end if;
    return null;
  end if;
  return null;
end
$$;

create function sp_nt_esc(s text) returns text language sql immutable parallel safe as $$
  select replace(replace(replace(replace(s, '\', '\\'), '"', '\"'), E'\n', '\n'), E'\r', '\r')
$$;

create function sp_nt(r rt) returns text language sql immutable parallel safe as $$
  select case r.k
    when 1 then '<' || r.v || '>'
    when 2 then '_:' || r.v
    when 3 then '"' || sp_nt_esc(r.v) || '"' || case when r.lang <> '' then '@' || r.lang
      when r.dt = 'http://www.w3.org/2001/XMLSchema#string' then '' else '^^<' || r.dt || '>' end
  end
$$;

create function sp_ntid(bigint) returns text language sql volatile as $$
  select case when $1 >= 4611686018427387904 then sp_nt(sp_qv($1)) else (
  select case t.kind when 1 then '<' || t.lex || '>' when 2 then '_:' || t.lex
    when 3 then '"' || sp_nt_esc(t.lex) || '"' || case when t.lang <> '' then '@' || t.lang
      when d.lex = 'http://www.w3.org/2001/XMLSchema#string' then '' else '^^<' || d.lex || '>' end end
  from term t left join term d on d.id = t.dt where t.id = $1) end
$$;

create function sp_ro_session() returns void language plpgsql volatile as $$
begin
  create temp table if not exists sp_qterm (id bigint primary key, kind smallint not null, lex text not null, dt text not null, lang text not null, h bytea not null unique);
  create temp sequence if not exists sp_qterm_seq;
  perform set_config('sp.ro', 'on', false);
end
$$;

create function sp_lookup(r rt) returns bigint language sql stable parallel safe as $$
  select id from term where h = sp_hash(r.k, r.v, r.dt, r.lang)
$$;

create function sp_intern(r rt) returns bigint language plpgsql volatile as $$
declare i bigint; d bigint; hh bytea; t integer;
begin
  if r is null then return null; end if;
  hh := sp_hash(r.k, r.v, r.dt, r.lang);
  select id into i from term where h = hh;
  if found then return i; end if;
  if sp_ro() then
    select id into i from pg_temp.sp_qterm where h = hh;
    if found then return i; end if;
    i := 4611686018427387904 + nextval('pg_temp.sp_qterm_seq');
    insert into pg_temp.sp_qterm (id, kind, lex, dt, lang, h) values (i, r.k, r.v, r.dt, r.lang, hh);
    return i;
  end if;
  if r.k = 3 then d := sp_intern(row(1, r.dt, '', '')::rt); end if;
  t := sp_ntype(r);
  insert into term (id, kind, lex, dt, lang, h, num, dbl, ts)
  values (nextval('term_seq'), r.k, r.v, d, r.lang, hh,
          case when t in (1, 2) then r.v::numeric end,
          case when t > 0 then case when t in (1, 2) then r.v::numeric::float8 else sp_dbl(r) end end,
          case when r.k = 3 then sp_ts(r) end)
  on conflict (h) do nothing returning id into i;
  if i is null then select id into i from term where h = hh; end if;
  return i;
end
$$;

create function sp_sum_step(st rt, x rt) returns rt language sql immutable parallel safe as $$
  select case when st.k = -1 or x is null then st when sp_ntype(x) = 0 then row(-1, '', '', '')::rt
    else coalesce(sp_arith('+', st, x), row(-1, '', '', '')::rt) end
$$;

create function sp_err_final(st rt) returns rt language sql immutable parallel safe as $$
  select case when st.k = -1 then null::rt else st end
$$;

create function sp_agg_canon(r rt) returns rt language sql immutable parallel safe as $$
  select case when r is null then null::rt
    when sp_ntype(r) in (3, 4) then row(3, sp_dbl_sci(sp_ntype(r), sp_dbl(r)), r.dt, '')::rt else r end
$$;

create function sp_sum_final(st rt) returns rt language sql immutable parallel safe as $$
  select sp_agg_canon(sp_err_final(st))
$$;

create aggregate sp_sum(rt) (sfunc = sp_sum_step, stype = rt, finalfunc = sp_sum_final,
  initcond = '(3,0,http://www.w3.org/2001/XMLSchema#integer,"")');

create function sp_avg_step(st sp_avg_st, x rt) returns sp_avg_st language sql immutable parallel safe as $$
  select case when st.err or x is null then st when sp_ntype(x) = 0 then row(st.s, st.n, true)::sp_avg_st
    else row(coalesce(sp_arith('+', st.s, x), st.s), st.n + 1, sp_arith('+', st.s, x) is null)::sp_avg_st end
$$;

create function sp_avg_final(st sp_avg_st) returns rt language sql immutable parallel safe as $$
  select case when st.err then null::rt when st.n = 0 then sp_int(0) else sp_agg_canon(sp_arith('/', st.s, sp_int(st.n))) end
$$;

create aggregate sp_avg(rt) (sfunc = sp_avg_step, stype = sp_avg_st, finalfunc = sp_avg_final,
  initcond = '("(3,0,http://www.w3.org/2001/XMLSchema#integer,\\"\\")",0,f)');

create function sp_min_step(st rt, x rt) returns rt language sql immutable parallel safe as $$
  select case when x is null then st when st is null then x when sp_ordcmp(x, st) < 0 then x else st end
$$;

create function sp_max_step(st rt, x rt) returns rt language sql immutable parallel safe as $$
  select case when x is null then st when st is null then x when sp_ordcmp(x, st) > 0 then x else st end
$$;

create aggregate sp_min(rt) (sfunc = sp_min_step, stype = rt);
create aggregate sp_max(rt) (sfunc = sp_max_step, stype = rt);

create function sp_sample_step(st rt, x rt) returns rt language sql immutable parallel safe as $$
  select coalesce(st, x)
$$;

create aggregate sp_sample(rt) (sfunc = sp_sample_step, stype = rt);

create function sp_gc_step(st sp_gc_st, x rt, sep text) returns sp_gc_st language sql immutable parallel safe as $$
  select case when st.err or x is null then st when x.k = 2 then row(st.t, st.n, st.lang, true)::sp_gc_st
    else row(case when st.n = 0 then x.v else st.t || sep || x.v end, st.n + 1,
             case when st.n = 0 then lower(x.lang) when st.lang = lower(x.lang) then st.lang else '' end, false)::sp_gc_st end
$$;

create function sp_gc_final(st sp_gc_st) returns rt language sql immutable parallel safe as $$
  select case when st.err then null::rt else sp_str(st.t) end
$$;

create aggregate sp_group_concat(rt, text) (sfunc = sp_gc_step, stype = sp_gc_st, finalfunc = sp_gc_final,
  initcond = '("",0,"",f)');

create function sp_begin(action text, params text) returns bigint language plpgsql as $$
declare v bigint;
begin
  lock table version in exclusive mode;
  select coalesce(max(id), 0) + 1 into v from version;
  insert into changeset (id, base_version, action, params, status) values (v, v - 1, action, params, 'applied');
  insert into version (id, changeset) values (v, v);
  return v;
end
$$;

create function sp_finish(v bigint) returns void language plpgsql as $$
declare r record; lo bigint; hi bigint;
begin
  for r in select distinct e.g, e.p from edit e join closure_pred c on c.p = e.p where e.version = v loop
    perform sp_closure_refresh(r.g, r.p, v);
  end loop;
  insert into pred_stats (p, part_group, n, ns, no)
  select q.p, 0, count(*), count(distinct q.s), count(distinct q.o) from quad_head q
  where q.p in (select distinct p from edit where version = v) group by q.p
  on conflict (p, part_group) do update set n = excluded.n, ns = excluded.ns, no = excluded.no;
  delete from pred_stats ps where ps.p in (select distinct p from edit where version = v)
    and not exists (select 1 from quad_head q where q.p = ps.p);
  if exists (select 1 from pg_attribute where attrelid = to_regclass('pred_stats') and attname = 'nd' and not attisdropped) then
    update pred_stats ps set nd = (select count(*) from (select 1 from quad_head q where q.p = ps.p group by q.s, q.o having count(*) > 1) d)
    where ps.p in (select distinct p from edit where version = v);
  end if;
  select min(seq), max(seq) into lo, hi from edit where version = v;
  update version set adds = (select count(*) from edit where version = v and op = 1),
                     retires = (select count(*) from edit where version = v and op = 2) where id = v;
  update changeset set edit_hash = (select sha256(convert_to(coalesce(string_agg(op || ' ' || g || ' ' || s || ' ' || p || ' ' || o, E'\n' order by g, s, p, o, op), ''), 'UTF8'))
    from edit where version = v) where id = v;
  insert into feed (version, first_seq, last_seq) values (v, lo, hi);
end
$$;

create function sp_closure_refresh(gg bigint, pp bigint, v bigint) returns void language plpgsql as $$
begin
  create temp table if not exists sp_cl_new (a bigint, d bigint) on commit drop;
  truncate sp_cl_new;
  insert into sp_cl_new
  with recursive c(a, d) as (
    select s, o from quad_head where g = gg and p = pp
    union
    select c.a, q.o from c join quad_head q on q.s = c.d and q.g = gg and q.p = pp
  ) select a, d from c;
  update closure c set retired_in = v
  where c.g = gg and c.p = pp and c.retired_in = 9223372036854775807
    and not exists (select 1 from sp_cl_new n where n.a = c.a and n.d = c.d);
  delete from closure where g = gg and p = pp and added_in = v and retired_in = v;
  insert into closure (g, p, a, d, added_in)
  select gg, pp, n.a, n.d, v from sp_cl_new n
  where not exists (select 1 from closure c where c.g = gg and c.p = pp and c.a = n.a and c.d = n.d and c.retired_in = 9223372036854775807);
end
$$;

create function sp_register_closure(iri text) returns void language plpgsql as $$
declare pp bigint; r record; v bigint;
begin
  pp := sp_intern(row(1, iri, '', '')::rt);
  insert into closure_pred values (pp) on conflict do nothing;
  select coalesce(max(id), 0) into v from version;
  for r in select distinct g from quad_head where p = pp loop
    perform sp_closure_refresh(r.g, pp, v);
  end loop;
end
$$;

create function sp_vs(bigint) returns rt language sql stable parallel safe as $$
  select row(t.kind, t.lex, coalesce(d.lex, ''), t.lang)::rt from term t left join term d on d.id = t.dt where t.id = $1
$$;
