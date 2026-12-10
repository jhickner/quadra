create table meta (key text primary key, val text not null);

create sequence term_seq;
create sequence quad_seq;
create sequence edit_seq;
create sequence version_seq;
create sequence load_seq;

create table namespace (
  id serial primary key,
  prefix text not null unique,
  module text,
  owner text
);

create table term (
  id bigint primary key,
  kind smallint not null,
  ns integer,
  lex text not null,
  dt bigint,
  lang text not null default '',
  num numeric,
  dbl double precision,
  ts timestamptz,
  h bytea not null unique
);
create index term_ns on term (ns);

create table term_text (
  term bigint not null,
  g bigint not null,
  kind text not null,
  body text not null,
  marking text not null default ''
);
create index term_text_fts on term_text using gin (to_tsvector('simple', body));

create table graph (
  id bigint primary key,
  module text,
  chip_family text,
  marking text not null default '',
  part_group integer not null default 0,
  added_in bigint not null,
  retired_in bigint not null default 9223372036854775807
);

create table quad_head (
  id bigint primary key,
  g bigint not null,
  s bigint not null,
  p bigint not null,
  o bigint not null,
  added_in bigint not null,
  unique (g, s, p, o)
);
create index quad_head_pos on quad_head (p, o, s);
create index quad_head_osp on quad_head (o, s, p);

create table quad_hist (
  id bigint not null,
  g bigint not null,
  s bigint not null,
  p bigint not null,
  o bigint not null,
  added_in bigint not null,
  retired_in bigint not null
);
create index quad_hist_sp on quad_hist (s, p, added_in);
create index quad_hist_po on quad_hist (p, o, added_in);

create table changeset (
  id bigint primary key,
  base_version bigint not null,
  action text not null,
  params text,
  edit_hash bytea,
  status text not null,
  created timestamptz not null default now()
);

create table version (
  id bigint primary key,
  at timestamptz not null default now(),
  changeset bigint not null,
  adds bigint not null default 0,
  retires bigint not null default 0,
  checkpoint boolean not null default false,
  release text
);

create table edit (
  changeset bigint not null,
  version bigint not null,
  seq bigint not null default nextval('edit_seq'),
  op smallint not null,
  quad bigint not null,
  g bigint not null,
  s bigint not null,
  p bigint not null,
  o bigint not null,
  primary key (changeset, seq)
);
create index edit_version on edit (version, seq);

create table feed (
  version bigint primary key,
  first_seq bigint,
  last_seq bigint,
  at timestamptz not null default now()
);

create table quad_source (
  quad bigint not null,
  source bigint not null,
  run text
);

create table alias (
  old_term bigint not null,
  new_term bigint not null,
  kind text not null,
  since_version bigint not null,
  until_version bigint not null default 9223372036854775807
);

create table closure_pred (p bigint primary key);

create table closure (
  g bigint not null,
  p bigint not null,
  a bigint not null,
  d bigint not null,
  added_in bigint not null,
  retired_in bigint not null default 9223372036854775807
);
create index closure_ad on closure (p, g, a, d);
create index closure_da on closure (p, g, d, a);

create table pred_stats (
  p bigint not null,
  part_group integer not null,
  n bigint not null,
  ns bigint not null,
  no bigint not null,
  nd bigint,
  primary key (p, part_group)
);
