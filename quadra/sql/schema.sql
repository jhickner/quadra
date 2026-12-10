select pg_advisory_xact_lock(7275617762);
create extension if not exists pg_trgm with schema public;

create table if not exists cs (
  id bigserial primary key,
  title text not null,
  note text not null default '',
  action text not null,
  params jsonb not null default '{}',
  update_text text not null default '',
  class text not null default 'additive',
  author text not null,
  author_kind text not null default 'human',
  model text,
  prompt_hash text,
  origin jsonb,
  workspace bigint,
  base_version bigint not null,
  staged_head bigint,
  status text not null,
  review_note text not null default '',
  edits jsonb not null default '[]',
  adds integer not null default 0,
  retires integer not null default 0,
  edit_hash text not null default '',
  graphs text[] not null default '{}',
  subjects text[] not null default '{}',
  checks jsonb not null default '[]',
  checks_ok boolean not null default true,
  required jsonb not null default '[]',
  client_edits boolean not null default false,
  standing_rule text,
  ext_required text[] not null default '{}',
  rules text[] not null default '{}',
  gating text[] not null default '{shacl,rules}',
  applied_version bigint,
  created timestamptz not null,
  updated timestamptz not null
);
create index if not exists cs_status on cs (status, updated);
create index if not exists cs_subjects on cs using gin (subjects);

create table if not exists cs_approval (
  id bigserial primary key,
  cs bigint not null,
  person text not null,
  groups text[] not null default '{}',
  decision text not null,
  hash text not null default '',
  note text not null default '',
  valid boolean not null default true,
  at timestamptz not null
);
create index if not exists cs_approval_cs on cs_approval (cs);
alter table cs_approval add column if not exists kind text not null default 'human';
alter table cs_approval add column if not exists rule text;

create table if not exists cs_check (
  cs bigint not null,
  name text not null,
  state text not null,
  summary text not null default '',
  details_url text not null default '',
  by text not null default '',
  at timestamptz not null,
  primary key (cs, name)
);

create table if not exists comment (
  id bigserial primary key,
  target text not null,
  person text not null,
  body text not null,
  at timestamptz not null
);
create index if not exists comment_target on comment (target, at);

create table if not exists watch (
  person text not null,
  target text not null,
  primary key (person, target)
);

create table if not exists workspace (
  id bigserial primary key,
  name text not null,
  author text not null,
  status text not null default 'open',
  applied_version bigint,
  created timestamptz not null
);

create table if not exists release (
  name text primary key,
  version bigint not null,
  by text not null,
  at timestamptz not null
);

create table if not exists saved_query (
  id bigserial primary key,
  name text not null,
  body text not null,
  owner text not null,
  owner_kind text not null default 'human',
  scope text not null default '',
  params jsonb not null default '[]',
  created timestamptz not null
);

create table if not exists audit (
  id bigserial primary key,
  at timestamptz not null,
  person text not null,
  kind text not null,
  model text,
  prompt_hash text,
  action text not null,
  target text not null default '',
  base_version bigint,
  result text not null,
  error text not null default ''
);
create index if not exists audit_at on audit (at desc);
alter table audit add column if not exists rule text;

create table if not exists event (
  id bigserial primary key,
  at timestamptz not null,
  kind text not null,
  cs bigint,
  version bigint,
  origin_app text,
  data jsonb not null default '{}'
);

create table if not exists app_config (
  id serial primary key,
  yaml text not null,
  hash text not null,
  by text not null,
  at timestamptz not null
);

create table if not exists vmeta (
  version bigint primary key,
  cs bigint,
  title text not null,
  author text not null,
  action text not null,
  kind text not null default 'change',
  graphs text[] not null default '{}',
  adds integer not null default 0,
  retires integer not null default 0,
  config integer,
  at timestamptz not null
);

create table if not exists ix (
  term bigint primary key,
  iri text not null,
  qname text,
  label text not null,
  definition text not null default '',
  types text[] not null default '{}',
  prefix text not null default '',
  graph text not null default '',
  status text not null default '',
  owner text not null default '',
  marking text not null default '',
  replaced_by text,
  since bigint,
  search tsvector
);
create index if not exists ix_search on ix using gin (search);
create index if not exists ix_label_trgm on ix using gin (lower(label) gin_trgm_ops);
create index if not exists ix_iri_trgm on ix using gin (lower(iri) gin_trgm_ops);
create index if not exists ix_qname_trgm on ix using gin (lower(qname) gin_trgm_ops);
create index if not exists ix_types on ix using gin (types);

create table if not exists approval_rule (
  id serial primary key,
  name text not null,
  pattern text not null,
  change_class text not null default 'all',
  writer_kinds text[] not null default '{}',
  writers text[] not null default '{}',
  review_required boolean not null default true,
  approver_group text,
  quorum integer not null default 1,
  checks text[] not null default '{shacl,rules}',
  predicates text[] not null default '{}',
  object_namespaces text[] not null default '{}',
  retire_share real,
  active boolean not null default true,
  origin text not null default 'config',
  created timestamptz not null,
  created_by text not null,
  updated timestamptz not null,
  cs bigint
);

alter table approval_rule add column if not exists agent_approvers text[] not null default '{}';

create table if not exists admin_mark (
  name text primary key,
  version bigint not null,
  data jsonb not null,
  at timestamptz not null
);

create unique index if not exists ix_iri on ix (iri);
create index if not exists ix_label on ix (label);
create index if not exists ix_label_lower on ix (lower(label));
create index if not exists ix_since on ix (since desc nulls last);
create index if not exists ix_status on ix (status, marking);
create index if not exists ix_def_trgm on ix using gin (lower(definition) gin_trgm_ops);

alter table ix drop column if exists dated;
alter table ix drop column if exists dtyped;
create table if not exists ix_dated (term bigint primary key, dated boolean not null default true, typed boolean not null default false);

create table if not exists ix_ver (
  term bigint not null,
  g bigint not null,
  vf timestamptz,
  vt timestamptz,
  keys text[] not null default '{}',
  lp boolean not null default false,
  typed boolean not null default false,
  hasdef boolean not null default false,
  label text not null,
  types text[] not null default '{}',
  tg bigint not null default 0,
  primary key (term, g)
);
create table if not exists ix_vtxt (
  term bigint not null,
  g bigint not null,
  definition text not null default '',
  search tsvector,
  primary key (term, g)
);
do $$
begin
  if exists (select 1 from information_schema.columns where table_schema = current_schema() and table_name = 'ix_ver' and column_name = 'tg') then return; end if;
  create temp table ix_mtg on commit drop as select t.term, t.g, case when i.definition is not distinct from t.definition and i.search is not distinct from t.search then 0::bigint
    else min(t.g) over (partition by t.term, t.definition, t.search) end as tg from ix_vtxt t left join ix i on i.term = t.term;
  create temp table ix_mtx on commit drop as select t.* from ix_vtxt t join ix_mtg m on m.term = t.term and m.g = t.g where m.tg = t.g;
  create temp table ix_mver on commit drop as select v.*, coalesce(m.tg, 0) as tg from ix_ver v left join ix_mtg m on m.term = v.term and m.g = v.g;
  drop index if exists ix_ver_vf, ix_ver_vt, ix_ver_keys, ix_ver_label_trgm, ix_vtxt_search;
  truncate ix_ver, ix_vtxt;
  alter table ix_ver add column tg bigint not null default 0;
  insert into ix_ver (term, g, vf, vt, keys, lp, typed, hasdef, label, types, tg)
    select term, g, vf, vt, keys, lp, typed, hasdef, label, types, tg from ix_mver;
  insert into ix_vtxt (term, g, definition, search) select term, g, definition, search from ix_mtx;
  drop table ix_mtg, ix_mtx, ix_mver;
end $$;
create index if not exists ix_ver_vf on ix_ver (vf);
create index if not exists ix_ver_vt on ix_ver (vt);
create index if not exists ix_ver_keys on ix_ver using gin (keys);
create index if not exists ix_ver_label_trgm on ix_ver using gin (lower(label) gin_trgm_ops);
create index if not exists ix_vtxt_search on ix_vtxt using gin (search);

create or replace aggregate quadra_text_cat(text[]) (sfunc = array_cat, stype = text[], initcond = '{}');

create table if not exists ix_ns (
  base text primary key,
  prefix text not null,
  gkey text not null,
  owner text not null,
  marking text not null,
  status text not null
);

create table if not exists ix_pfx (
  base text primary key,
  name text not null
);

create table if not exists ix_state (
  id integer primary key default 1,
  version bigint not null,
  config text not null
);



create index if not exists quad_head_spo on quad_head (s, p, o);
create index if not exists edit_s on edit (s, version);
create index if not exists edit_vkey on edit (version, s, p, o, g, seq);
create index if not exists edit_key on edit (s, p, o, g, version, seq);
create index if not exists watch_target on watch (target);
create index if not exists quad_source_quad on quad_source (quad);
create index if not exists comment_target_id on comment (target, id);
create index if not exists release_version on release (version);

create table if not exists graph_meta (
  gid bigint primary key,
  iri text not null,
  key text not null default '',
  marking text not null default '',
  valid_from timestamptz,
  valid_to timestamptz,
  keys text[] not null default '{}'
);
create index if not exists graph_meta_iri on graph_meta (iri);
create index if not exists graph_meta_keys on graph_meta using gin (keys);
create or replace function quadra_hidden_gids(text[]) returns bigint[] language sql stable set enable_seqscan = off as $$ select coalesce(array_agg(gid), '{}') from graph_meta where keys && $1 $$;

create table if not exists quadra_mclass (id smallint primary key, marking text not null unique);
insert into quadra_mclass values (0, '') on conflict do nothing;
create table if not exists quadra_gprefix (prefix text primary key, marking text not null);
alter table graph add column if not exists mc smallint not null default -2;
create index if not exists graph_vis on graph (id) include (mc);
create index if not exists graph_mc on graph (mc, id);
create or replace function quadra_gmc(bigint) returns smallint language sql stable set search_path from current as $$
  select case when $1 = 0 then 0::smallint else coalesce(
    (select coalesce(c.id, -1::smallint) from graph_meta m left join quadra_mclass c on c.marking = m.marking where m.gid = $1),
    (select coalesce(c.id, -1::smallint) from term t join quadra_gprefix p on starts_with(t.lex, p.prefix) left join quadra_mclass c on c.marking = p.marking
      where t.id = $1 and t.kind = 1 order by length(p.prefix) desc limit 1),
    -1::smallint) end
$$;
create or replace function quadra_gmc_trg() returns trigger language plpgsql set search_path from current as $$
begin
  new.mc := quadra_gmc(new.id);
  return new;
end $$;
drop trigger if exists graph_mc_ins on graph;
create trigger graph_mc_ins before insert on graph for each row execute function quadra_gmc_trg();
create or replace function quadra_meta_mc_trg() returns trigger language plpgsql set search_path from current as $$
begin
  if tg_op = 'INSERT' then
    update graph g set mc = quadra_gmc(g.id) from (select distinct gid from nm) z where g.id = z.gid and g.mc <> quadra_gmc(g.id);
  elsif tg_op = 'DELETE' then
    update graph g set mc = quadra_gmc(g.id) from (select distinct gid from om) z where g.id = z.gid and g.mc <> quadra_gmc(g.id);
  else
    update graph g set mc = quadra_gmc(g.id) from (select gid from nm union select gid from om) z where g.id = z.gid and g.mc <> quadra_gmc(g.id);
  end if;
  return null;
end $$;
drop trigger if exists graph_meta_mc_ins on graph_meta;
create trigger graph_meta_mc_ins after insert on graph_meta referencing new table as nm for each statement execute function quadra_meta_mc_trg();
drop trigger if exists graph_meta_mc_upd on graph_meta;
create trigger graph_meta_mc_upd after update on graph_meta referencing new table as nm old table as om for each statement execute function quadra_meta_mc_trg();
drop trigger if exists graph_meta_mc_del on graph_meta;
create trigger graph_meta_mc_del after delete on graph_meta referencing old table as om for each statement execute function quadra_meta_mc_trg();
create or replace function quadra_mc_refresh() returns bigint language sql set search_path from current as $$
  with u as (update graph g set mc = quadra_gmc(g.id) where g.mc <> quadra_gmc(g.id) returning 1) select count(*) from u
$$;

create table if not exists import_version (version bigint primary key);
create index if not exists quad_head_added on quad_head (added_in);
create index if not exists quad_hist_added on quad_hist (added_in);
create index if not exists quad_hist_retired on quad_hist (retired_in);
create index if not exists quad_hist_osp on quad_hist (o, s, p);
create or replace view edit_all as
  select e.changeset, e.version, e.seq, e.op, e.quad, e.g, e.s, e.p, e.o from edit e
  union all
  select i.version, i.version, q.id, 1::smallint, q.id, q.g, q.s, q.p, q.o from import_version i join quad_head q on q.added_in = i.version
  union all
  select i.version, i.version, h.id, 1::smallint, h.id, h.g, h.s, h.p, h.o from import_version i join quad_hist h on h.added_in = i.version
  union all
  select i.version, i.version, h.id, 2::smallint, h.id, h.g, h.s, h.p, h.o from import_version i join quad_hist h on h.retired_in = i.version;

create table if not exists vec_import (
  id bigserial primary key,
  model text not null,
  author text not null default '',
  source text not null default '',
  at timestamptz not null default now(),
  received bigint not null default 0,
  inserted bigint not null default 0,
  updated bigint not null default 0,
  unchanged bigint not null default 0,
  rejected bigint not null default 0
);

alter table audit add column if not exists detail text not null default '';

create table if not exists auth_user (
  id text primary key,
  name text not null default '',
  title text not null default '',
  kind text not null default 'human',
  roles text[] not null default '{}',
  groups text[] not null default '{}',
  password text,
  disabled boolean not null default false,
  unlocked timestamptz,
  last_login timestamptz,
  created timestamptz not null,
  updated timestamptz not null,
  created_by text not null default ''
);

create table if not exists auth_session (
  hash text primary key,
  user_id text not null references auth_user (id) on delete cascade,
  created timestamptz not null,
  seen timestamptz not null,
  expires timestamptz not null,
  ip text not null default ''
);
create index if not exists auth_session_user on auth_session (user_id);

create table if not exists auth_token (
  id bigserial primary key,
  hash text not null unique,
  user_id text not null references auth_user (id) on delete cascade,
  name text not null,
  roles text[] not null default '{}',
  created timestamptz not null,
  expires timestamptz,
  last_used timestamptz,
  revoked timestamptz,
  created_by text not null default ''
);
create index if not exists auth_token_user on auth_token (user_id);

create table if not exists auth_attempt (
  at timestamptz not null,
  username text not null,
  ip text not null default '',
  ok boolean not null
);
create index if not exists auth_attempt_user on auth_attempt (username, at desc);
create index if not exists auth_attempt_ip on auth_attempt (ip, at desc);

alter table auth_session add column if not exists id text;
alter table auth_session add column if not exists user_agent text not null default '';
update auth_session set id = md5(hash || random()::text) where id is null;
alter table auth_session alter column id set not null;
create unique index if not exists auth_session_id on auth_session (id);

create table if not exists auth_setting (
  id integer primary key check (id = 1),
  mode text check (mode in ('none', 'users')),
  policy jsonb not null default '{}',
  updated timestamptz
);
alter table auth_setting add column if not exists updated timestamptz;
drop table if exists auth_setup;

create table if not exists cnt_g (k smallint not null, x bigint not null, g bigint not null, n bigint not null, primary key (k, x, g));
create index if not exists cnt_g_gk on cnt_g (g, k);
create table if not exists cnt_all (k smallint not null, x bigint not null, n bigint not null, kind smallint not null default 1, lex text not null default '', primary key (k, x));
create index if not exists cnt_all_n on cnt_all (k, n desc, lex collate "C");
create table if not exists cnt_dup (s bigint not null, p bigint not null, o bigint not null, primary key (s, p, o));
create table if not exists cnt_tot (k smallint primary key, n bigint not null);
create index if not exists cnt_dup_o on cnt_dup (o);
create table if not exists nb_g (t bigint not null, p bigint not null, d smallint not null, g bigint not null, n bigint not null, primary key (t, p, d, g));
create table if not exists nb_all (t bigint not null, p bigint not null, d smallint not null, n bigint not null, primary key (t, p, d));
create table if not exists cnt_state (id integer primary key default 1 check (id = 1), ready boolean not null default false);
alter table cnt_state add column if not exists rev integer not null default 0;
insert into cnt_state (id, ready, rev) select 1, not exists (select 1 from quad_head), 3 on conflict (id) do nothing;
update cnt_state set ready = false where rev <> 3;

create or replace view cnt_ids as select
  (select id from term where h = sp_hash(1, 'http://www.w3.org/1999/02/22-rdf-syntax-ns#type', '', '')) as ty,
  (select id from term where h = sp_hash(1, 'http://www.w3.org/2002/07/owl#Class', '', '')) as oc,
  (select id from term where h = sp_hash(1, 'http://www.w3.org/2000/01/rdf-schema#Class', '', '')) as rc,
  (select id from term where h = sp_hash(1, 'http://www.w3.org/2002/07/owl#DatatypeProperty', '', '')) as dp,
  (select id from term where h = sp_hash(1, 'http://www.w3.org/2002/07/owl#ObjectProperty', '', '')) as op;

create or replace function cnt_keys(qs bigint, qp bigint, qo bigint) returns table (k smallint, x bigint) language sql stable as $$
  select v.k, v.x from term ks, term ko, cnt_ids t, lateral (values
    (6::smallint, qp, true), (2::smallint, qp, ko.kind = 3), (3::smallint, qp, ko.kind = 1), (4::smallint, qs, ks.kind = 1), (1::smallint, qo, qp = t.ty),
    (5::smallint, qs, qp = t.ty and ks.kind = 1 and ko.kind <> 2 and not starts_with(ko.lex, 'http://www.w3.org/')),
    (8::smallint, qs, qp = t.ty and (qo = t.oc or qo = t.rc)), (9::smallint, qs, qp = t.ty and qo = t.dp), (10::smallint, qs, qp = t.ty and qo = t.op)) v(k, x, ok)
  where ks.id = qs and ko.id = qo and v.ok
$$;

create or replace function nb_keys(qs bigint, qp bigint, qo bigint) returns table (t bigint, p bigint, d smallint) language sql stable as $$
  select v.t, qp, v.d from term ks, term ko, cnt_ids i, lateral (values (qs, 0::smallint, ks.kind = 1 and ko.kind = 1 and qp is distinct from i.ty), (qo, 1::smallint, ko.kind = 1)) v(t, d, ok)
  where ks.id = qs and ko.id = qo and v.ok
$$;

create or replace function cnt_trg() returns trigger language plpgsql as $$
declare sg bigint := case when tg_op = 'DELETE' then -1 else 1 end;
begin
  if tg_op = 'TRUNCATE' then
    truncate cnt_g, cnt_all, cnt_dup, cnt_tot, nb_g, nb_all;
    return null;
  end if;
  if not coalesce((select ready from cnt_state where id = 1), false) then return null; end if;
  with z as materialized (select c.k, c.x, q.g, count(*) * sg as n from d q cross join lateral cnt_keys(q.s, q.p, q.o) c group by 1, 2, 3),
  a as (insert into cnt_g as t (k, x, g, n) select k, x, g, n from z order by 1, 2, 3 on conflict (k, x, g) do update set n = t.n + excluded.n),
  dz as (select k, x, sum(n) as d from z group by 1, 2),
  b as (insert into cnt_all as t (k, x, n, kind, lex) select dz.k, dz.x, dz.d, m.kind, m.lex from dz join term m on m.id = dz.x order by 1, 2
    on conflict (k, x) do update set n = t.n + excluded.n returning t.k, t.x, t.n)
  insert into cnt_tot as t (k, n) select b.k, sum(case when b.n > 0 and b.n - dz.d <= 0 then 1 when b.n <= 0 and b.n - dz.d > 0 then -1 else 0 end)
    from b join dz on dz.k = b.k and dz.x = b.x group by b.k order by b.k on conflict (k) do update set n = t.n + excluded.n;
  with z as materialized (select e.t, e.p, e.d, q.g, count(*) * sg as n from d q cross join lateral nb_keys(q.s, q.p, q.o) e group by 1, 2, 3, 4),
  a as (insert into nb_g as w (t, p, d, g, n) select t, p, d, g, n from z order by 1, 2, 3, 4 on conflict (t, p, d, g) do update set n = w.n + excluded.n)
  insert into nb_all as w (t, p, d, n) select t, p, d, sum(n) from z group by 1, 2, 3 order by 1, 2, 3 on conflict (t, p, d) do update set n = w.n + excluded.n;
  if sg > 0 then
    insert into cnt_dup select distinct q.s, q.p, q.o from d q where exists (select 1 from quad_head h where h.s = q.s and h.p = q.p and h.o = q.o and h.g <> q.g) on conflict do nothing;
  else
    delete from cnt_dup c using (select distinct s, p, o from d) q where c.s = q.s and c.p = q.p and c.o = q.o
      and (select count(*) from quad_head h where h.s = q.s and h.p = q.p and h.o = q.o) < 2;
  end if;
  return null;
end $$;

drop trigger if exists cnt_ins on quad_head;
create trigger cnt_ins after insert on quad_head referencing new table as d for each statement execute function cnt_trg();
drop trigger if exists cnt_del on quad_head;
create trigger cnt_del after delete on quad_head referencing old table as d for each statement execute function cnt_trg();
drop trigger if exists cnt_trunc on quad_head;
create trigger cnt_trunc after truncate on quad_head for each statement execute function cnt_trg();

create or replace function cnt_build() returns bigint language plpgsql as $$
begin
  lock table quad_head in share mode;
  truncate cnt_g, cnt_all, cnt_dup, cnt_tot, nb_g, nb_all;
  insert into cnt_g (k, x, g, n) select c.k, c.x, q.g, count(*) from quad_head q cross join lateral cnt_keys(q.s, q.p, q.o) c group by 1, 2, 3;
  insert into cnt_all (k, x, n, kind, lex) select z.k, z.x, z.n, m.kind, m.lex from (select k, x, sum(n) as n from cnt_g group by 1, 2) z join term m on m.id = z.x;
  insert into cnt_dup select s, p, o from quad_head group by 1, 2, 3 having count(*) > 1;
  insert into cnt_tot select k, count(*) filter (where n > 0) from cnt_all group by k;
  insert into nb_g (t, p, d, g, n) select e.t, e.p, e.d, q.g, count(*) from quad_head q cross join lateral nb_keys(q.s, q.p, q.o) e group by 1, 2, 3, 4;
  insert into nb_all (t, p, d, n) select t, p, d, sum(n) from nb_g group by 1, 2, 3;
  update cnt_state set ready = true, rev = 3 where id = 1;
  return (select count(*) from cnt_all);
end $$;

alter table pred_stats add column if not exists nd bigint;
update pred_stats ps set nd = (select count(*) from (select 1 from quad_head q where q.p = ps.p group by q.s, q.o having count(*) > 1) d) where nd is null;
