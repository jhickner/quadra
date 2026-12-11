#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "api.h"
#include "auth.h"
#include "catalog.h"
#include "changes.h"
#include "codelinks.h"
#include "ix.h"
#include "mcp.h"
#include "ontology.h"
#include "endpoint.h"
#include "query.h"
#include "seed.h"
#include "vectors.h"

static const char *USAGE =
    "usage: quadra [--config YAML] [--db URL] [--schema NAME] COMMAND ...\n"
    "\n"
    "Team data graph server: Git-pinned ontology, validated loads, change sets and approvals over Postgres, SPARQL 1.1 with SERVICE,\n"
    "quadra:similar() vector similarity and quadra:knn nearest-neighbour search on pgvector HNSW by node, text or query vector \"[0.12, ...]\" (PREFIX quadra: <urn:quadra:>; embeddings: in the config).\n"
    "With embeddings.chunks (properties; whole, default 2000; size, default 1500; overlap, default 200 characters) text values up to whole are embedded as one passage\n"
    "and longer ones split into size-character passages, kept beside their term: hits return the term once,\n"
    "scored by its best passage, and quadra:snippet(?t, \"text\") gives that passage.\n"
    "Queries run as a read-only database role (QUADRA_READ_PG_URL to supply your own).\n"
    "\n"
    "options:\n"
    "  --config YAML   instance config (QUADRA_CONFIG; none: empty instance, no sign-in)\n"
    "  --db URL        Postgres URL (QUADRA_PG_URL)\n"
    "  --schema NAME   dataset schema (QUADRA_SCHEMA, default onto)\n"
    "\n"
    "commands:\n"
    "  serve [--host H] [--port N] [--accept-breaking]   run the HTTP API, SPARQL endpoint, MCP endpoint and web UI\n"
    "  init [--example DIR] [--reset] [--if-empty]       create the dataset schema; --example loads an example instance\n"
    "  load FILE... [--graph G] [--replace] [--syntax ttl|nt|nq|trig] [--title T]\n"
    "                                                    bulk-load RDF files as one version: streamed through COPY, SHACL-checked, rolled back on violations\n"
    "  ontology show | check [--tag T] | apply [--accept-breaking]\n"
    "                                                    pinned ontology: show the pin, dry-run a tag against the data, or apply the configured pin\n"
    "  catalog [--host H] [--port N] [--token T]... [--catalog-schema S]\n"
    "                                                    run the shared catalog that servers register their graphs in\n"
    "  example-repos [--src DIR] [--out DIR]             build Git ontology repos from example folders, one tag per version folder\n"
    "  embed                                             embed the label and definition of every term, and the chunks of embeddings.chunks properties\n"
    "  vectors load FILE... --model ID [--chunks] | models | drop --model ID\n"
    "                                                    vectors computed elsewhere: JSON lines {\"node\": IRI, \"hash\": H, \"vector\": [numbers]};\n"
    "                                                    --chunks: passage vectors {\"node\": IRI, \"property\": IRI, \"text\": passage, \"vector\": [numbers]}\n"
    "  mcp [--url URL] [--token T] [--model M] [--prompt-hash H] [--list]\n"
    "                                                    MCP server on stdio for a running quadra (QUADRA_URL, QUADRA_TOKEN); tools follow the caller's role\n"
    "  code lint|link --repo R --work DIR [...]          code link tools: lint tags and shipping ranges, link code to the ontology\n"
    "  user add ID [--name N] [--title T] [--kind human|service|agent] [--admin] [--role R]... [--group G]... [--password-stdin]\n"
    "  user passwd ID [--password-stdin] | token ID --name N [--role R]... [--days N] | list\n"
    "                                                    user accounts: add one (the first admin too), reset a password, issue an API token\n"
    "  sql [--person ID] [--asof TIME] QUERY             print the SQL a SPARQL query translates to, with that person's graph visibility at TIME\n"
    "  db start|stop [--pg-port N]                       start or stop the local Postgres cluster in var/pg\n";

typedef struct {
  int argc;
  char **argv;
} args;

static const char *opt(args *a, const char *name) {
  for (int i = 0; i < a->argc - 1; i++)
    if (!strcmp(a->argv[i], name)) return a->argv[i + 1];
  return 0;
}

static int flag(args *a, const char *name) {
  for (int i = 0; i < a->argc; i++)
    if (!strcmp(a->argv[i], name)) return 1;
  return 0;
}

static int positional(args *a, const char **out, int max, const char *const *valued) {
  int n = 0;
  for (int i = 0; i < a->argc; i++) {
    if (a->argv[i][0] == '-' && a->argv[i][1]) {
      for (int k = 0; valued[k]; k++)
        if (!strcmp(a->argv[i], valued[k])) {
          i++;
          break;
        }
      continue;
    }
    if (n < max) out[n++] = a->argv[i];
  }
  return n;
}

static const char *env(const char *k, const char *d) {
  const char *v = getenv(k);
  return v && *v ? v : d;
}

static int engines(void) {
  const char *v = getenv("QUADRA_ENGINES");
  if (v && atoi(v) > 0) return atoi(v);
  long n = quadra_ncpu();
  if (n < 4) n = 4;
  if (n > 32) n = 32;
  return (int)n;
}

static quadra_app *start(const char *config, const char *db, const char *schema, int reg, int sync, int force, quadra_ctx *x, jmp_buf *jb) {
  quadra_app_opts o = {config, db, getenv("QUADRA_READ_PG_URL"), schema, ".", reg, sync, force, reg && sync};
  quadra_err e = {0};
  quadra_app *app = quadra_app_new(&o, &e);
  if (!app) {
    fprintf(stderr, "%s\n", e.msg);
    exit(1);
  }
  quadra_ctx_init(x, app);
  x->jb = jb;
  quadra_app_start(app, x);
  return app;
}

static int finish(quadra_app *app, quadra_ctx *x, int rc) {
  if (app) {
    quadra_ctx_free(x);
    quadra_app_free(app);
  }
  return rc;
}

static void out_json(quadra_ctx *x, const qj *v) {
  char *t = qj_text(&x->a, v);
  puts(t);
}

static long file_next(void *ctx, char *buf, size_t n) { return (long)fread(buf, 1, n, (FILE *)ctx); }

static int cmd_example_repos(const char *src, const char *out) {
  quadra_arena a = {0};
  quadra_mkdirs(out);
  DIR *d = opendir(src);
  if (!d) {
    fprintf(stderr, "cannot open %s\n", src);
    return 1;
  }
  char *names[256];
  int n = 0;
  struct dirent *de;
  while ((de = readdir(d)) && n < 256)
    if (de->d_name[0] != '.') names[n++] = quadra_strdup(&a, de->d_name);
  closedir(d);
  for (int i = 1; i < n; i++)
    for (int j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) {
      char *t = names[j];
      names[j] = names[j - 1];
      names[j - 1] = t;
    }
  const char *genv[] = {"GIT_AUTHOR_NAME=example", "GIT_AUTHOR_EMAIL=example@example.org", "GIT_COMMITTER_NAME=example", "GIT_COMMITTER_EMAIL=example@example.org",
                        "GIT_AUTHOR_DATE=2026-01-01T00:00:00Z", "GIT_COMMITTER_DATE=2026-01-01T00:00:00Z", 0, 0};
  const char *path = getenv("PATH"), *home = getenv("HOME");
  genv[6] = quadra_printf(&a, "PATH=%s", path ? path : "/usr/bin:/bin");
  const char *genv2[9];
  memcpy(genv2, genv, sizeof genv);
  genv2[7] = quadra_printf(&a, "HOME=%s", home ? home : "/tmp");
  genv2[8] = 0;
  for (int i = 0; i < n; i++) {
    const char *dir = quadra_printf(&a, "%s/%s", src, names[i]);
    if (!quadra_is_dir(dir)) continue;
    const char *repo = quadra_printf(&a, "%s/%s", out, names[i]);
    char *tags = 0;
    if (quadra_is_dir(quadra_printf(&a, "%s/.git", repo))) quadra_run(&a, (const char *[]){"git", "tag", 0}, repo, 0, &tags, 0, 0);
    else {
      quadra_mkdirs(repo);
      if (quadra_run(&a, (const char *[]){"git", "init", "-q", "-b", "main", 0}, repo, 0, 0, 0, 0)) return 1;
    }
    DIR *vd = opendir(dir);
    char *vers[256];
    int nv = 0;
    while ((de = readdir(vd)) && nv < 256)
      if (de->d_name[0] != '.') vers[nv++] = quadra_strdup(&a, de->d_name);
    closedir(vd);
    for (int k = 1; k < nv; k++)
      for (int j = k; j > 0; j--) {
        int ma = 0, mi = 0, pa = 0, mb = 0, nb = 0, pb = 0;
        sscanf(vers[j - 1] + (vers[j - 1][0] == 'v'), "%d.%d.%d", &ma, &mi, &pa);
        sscanf(vers[j] + (vers[j][0] == 'v'), "%d.%d.%d", &mb, &nb, &pb);
        if (ma * 1000000 + mi * 1000 + pa <= mb * 1000000 + nb * 1000 + pb) break;
        char *t = vers[j];
        vers[j] = vers[j - 1];
        vers[j - 1] = t;
      }
    for (int k = 0; k < nv; k++) {
      const char *tag = vers[k], *vdir = quadra_printf(&a, "%s/%s", dir, tag);
      if (!quadra_is_dir(vdir)) continue;
      int have = 0;
      if (tags) {
        char *dup = quadra_strdup(&a, tags), *save = 0;
        for (char *t = strtok_r(dup, "\n", &save); t; t = strtok_r(0, "\n", &save))
          if (!strcmp(t, tag)) have = 1;
      }
      if (have) continue;
      DIR *rd = opendir(repo);
      while ((de = readdir(rd)))
        if (strcmp(de->d_name, ".") && strcmp(de->d_name, "..") && strcmp(de->d_name, ".git")) unlink(quadra_printf(&a, "%s/%s", repo, de->d_name));
      closedir(rd);
      DIR *fd = opendir(vdir);
      while ((de = readdir(fd))) {
        if (de->d_name[0] == '.') continue;
        size_t fl;
        char *data = quadra_read_file(&a, quadra_printf(&a, "%s/%s", vdir, de->d_name), &fl);
        if (data) quadra_write_file(quadra_printf(&a, "%s/%s", repo, de->d_name), data, fl);
      }
      closedir(fd);
      quadra_run(&a, (const char *[]){"git", "add", "-A", 0}, repo, 0, 0, 0, 0);
      quadra_run(&a, (const char *[]){"git", "commit", "-q", "-m", quadra_printf(&a, "%s %s", names[i], tag), 0}, repo, genv2, 0, 0, 0);
      quadra_run(&a, (const char *[]){"git", "tag", tag, 0}, repo, 0, 0, 0, 0);
    }
    char *all = 0;
    quadra_run(&a, (const char *[]){"git", "tag", "--sort=version:refname", 0}, repo, 0, &all, 0, 0);
    printf("%s %s\n", repo, quadra_trim(&a, quadra_replace(&a, all ? all : "", "\n", " ")));
  }
  quadra_arena_reset(&a);
  return 0;
}

static int cmd_db(args *a) {
  const char *action = a->argc ? a->argv[0] : "";
  const char *port = opt(a, "--pg-port") ? opt(a, "--pg-port") : "5498";
  quadra_arena ar = {0};
  if (!strcmp(action, "start")) {
    if (!quadra_is_file("var/pg/PG_VERSION")) {
      quadra_mkdirs("var");
      if (quadra_run(&ar, (const char *[]){"initdb", "-D", "var/pg", "-U", "onto", "--auth=trust", "-E", "UTF8", 0}, 0, 0, 0, 0, 0)) return 1;
    }
    int rc = quadra_run(&ar, (const char *[]){"pg_ctl", "-D", "var/pg", "-o", quadra_printf(&ar, "-p %s -k /tmp -c listen_addresses=127.0.0.1 -c max_connections=300 -c shared_buffers=512MB -c work_mem=64MB -c maintenance_work_mem=512MB -c random_page_cost=1.1 -c effective_cache_size=4GB -c max_wal_size=4GB", port), "-l",
                                              "var/pg.log", "-w", "start", 0},
                        0, 0, 0, 0, 0);
    quadra_run(&ar, (const char *[]){"createdb", "-h", "127.0.0.1", "-p", port, "-U", "onto", "onto", 0}, 0, 0, 0, 0, 0);
    return rc;
  }
  if (!strcmp(action, "stop")) return quadra_run(&ar, (const char *[]){"pg_ctl", "-D", "var/pg", "-w", "stop", 0}, 0, 0, 0, 0, 0);
  fputs(USAGE, stderr);
  return 2;
}

int main(int argc, char **argv) {
  const char *config = env("QUADRA_CONFIG", "");
  const char *db = env("QUADRA_PG_URL", "postgresql://onto@127.0.0.1:5498/onto");
  const char *schema = env("QUADRA_SCHEMA", "onto");
  int i = 1;
  for (; i < argc; i++) {
    if (!strcmp(argv[i], "--config") && i + 1 < argc) config = argv[++i];
    else if (!strcmp(argv[i], "--db") && i + 1 < argc) db = argv[++i];
    else if (!strcmp(argv[i], "--schema") && i + 1 < argc) schema = argv[++i];
    else if (!strcmp(argv[i], "--engine") && i + 1 < argc) i++;
    else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
      fputs(USAGE, stdout);
      return 0;
    } else break;
  }
  if (i >= argc) {
    fputs(USAGE, stderr);
    return 2;
  }
  const char *cmd = argv[i];
  args a = {argc - i - 1, argv + i + 1};
  if (flag(&a, "-h") || flag(&a, "--help")) {
    fputs(USAGE, stdout);
    return 0;
  }
  if (!strcmp(cmd, "db")) return cmd_db(&a);
  if (!strcmp(cmd, "example-repos"))
    return cmd_example_repos(opt(&a, "--src") ? opt(&a, "--src") : "examples/two-teams/ontologies", opt(&a, "--out") ? opt(&a, "--out") : "var/ontologies");
  if (!strcmp(cmd, "mcp")) return quadra_mcp_main(a.argc, a.argv);
  if (!strcmp(cmd, "code")) return quadra_code_main(config, a.argc, a.argv);
  quadra_ctx x;
  jmp_buf jb;
  quadra_app *volatile app = 0;
  if (setjmp(jb)) {
    fprintf(stderr, "%s\n", x.err.msg);
    return finish(app, &x, 1);
  }
  if (!strcmp(cmd, "catalog")) {
    quadra_catalog_server cs = {db, opt(&a, "--catalog-schema") ? opt(&a, "--catalog-schema") : "catalog", 0};
    quadra_app *app = calloc(1, sizeof *app);
    if (!app) abort();
    pthread_mutex_init(&app->mu, 0);
    pthread_mutex_init(&app->apply_mu, 0);
    pthread_cond_init(&app->cv, 0);
    app->db_url = db;
    app->read_url = db;
    app->schema = cs.schema;
    app->tids = quadra_tids_new();
    app->qcache = quadra_qcache_new();
    quadra_err e = {0};
    quadra_conn_opts co = {db, 0, 0, 0};
    quadra_conn *c = quadra_conn_open(&co, &app->lib, &e);
    if (!c) {
      fprintf(stderr, "%s\n", e.msg);
      return 1;
    }
    char sql[256];
    snprintf(sql, sizeof sql, "create schema if not exists %s", cs.schema);
    if (quadra_exec_cmd(c->pg, sql, 0, 0, 0, &e)) {
      fprintf(stderr, "%s\n", e.msg);
      return 1;
    }
    app->lib = strdup(app->lib);
    quadra_conn_close(c);
    quadra_ctx_init(&x, app);
    x.jb = &jb;
    quadra_catalog_init(&x, &cs);
    quadra_ctx_free(&x);
    quadra_arena ta = {0};
    cs.tokens = qj_arr(&ta);
    for (int k = 0; k < a.argc - 1; k++)
      if (!strcmp(a.argv[k], "--token")) qj_push(cs.tokens, qj_str(&ta, a.argv[k + 1]));
    if (!cs.tokens->n && getenv("DGS_CATALOG_TOKEN") && *getenv("DGS_CATALOG_TOKEN")) qj_push(cs.tokens, qj_str(&ta, getenv("DGS_CATALOG_TOKEN")));
    quadra_server_opts so = {opt(&a, "--host") ? opt(&a, "--host") : "127.0.0.1", opt(&a, "--port") ? atoi(opt(&a, "--port")) : 7490, 4, quadra_catalog_handle, &cs, app, 0};
    if (quadra_serve(&so, &e)) {
      fprintf(stderr, "%s\n", e.msg);
      return 1;
    }
    return 0;
  }
  if (!strcmp(cmd, "user")) {
    app = start(config, db, schema, 0, 0, 0, &x, &jb);
    return finish(app, &x, quadra_user_main(&x, a.argc, a.argv));
  }
  if (!strcmp(cmd, "serve")) {
    app = start(config, db, schema, 1, 1, flag(&a, "--accept-breaking"), &x, &jb);
    quadra_ctx_free(&x);
    quadra_listen_start(app);
    int w = engines();
    app->workers = w < 16 ? 16 : w;
    quadra_server_opts so = {opt(&a, "--host") ? opt(&a, "--host") : "127.0.0.1", opt(&a, "--port") ? atoi(opt(&a, "--port")) : 7480, w < 16 ? 16 : w,
                             quadra_api_handle, 0, app, quadra_ctx_warm};
    app->auth.listen_host = so.host;
    app->auth.listen_port = so.port;
    quadra_err e = {0};
    int rc = quadra_serve(&so, &e);
    if (rc) fprintf(stderr, "%s\n", e.msg);
    return finish(app, &x, rc ? 1 : 0);
  }
  if (!strcmp(cmd, "init")) {
    if (flag(&a, "--reset")) {
      quadra_err e = {0};
      quadra_conn_opts co = {db, 0, 0, 0};
      quadra_conn *c = quadra_conn_open(&co, 0, &e);
      if (!c || !spg_store_create(c->g, schema)) {
        if (c) quadra_conn_fail(c, &e);
        fprintf(stderr, "%s\n", e.msg);
        return finish(app, &x, 1);
      }
      quadra_conn_close(c);
    }
    app = start(config, db, schema, 0, 1, 0, &x, &jb);
    const char *ex = opt(&a, "--example");
    if (ex && flag(&a, "--if-empty") && Q10(&x, "select 1 as x from vmeta where kind <> 'ontology' limit 1")) puts("dataset already holds data; seed skipped");
    else if (ex) {
      const char *dir = quadra_realpath(&x.a, ex);
      if (!dir) dir = ex;
      qj *out = quadra_seed(&x, dir);
      quadra_mark(&x, "seed");
      quadra_buf b = {0};
      qj *v;
      QJ_EACH(k, v, out) {
        const char *s = qj_s(v) ? qj_s(v) : qj_gs(v, "changeset");
        if (s) quadra_buf_printf(&b, "%s%s", b.n ? " " : "", s);
      }
      printf("seeded %lld versions; %s\n", quadra_head(&x), b.n ? b.p : "no change sets");
      quadra_buf_free(&b);
    } else quadra_ix_rebuild(&x);
    return finish(app, &x, 0);
  }
  if (!strcmp(cmd, "load")) {
    app = start(config, db, schema, 0, 0, 0, &x, &jb);
    const char *files[1024];
    static const char *valued[] = {"--graph", "--syntax", "--title", 0};
    int nf = positional(&a, files, 1024, valued);
    if (!nf) {
      fputs("load needs at least one file\n", stderr);
      return finish(app, &x, 2);
    }
    qj *paths = qj_arr(&x.a), *person = qj_obj(&x.a), *g = qj_arr(&x.a), *params = qj_obj(&x.a);
    quadra_buf names = {0};
    for (int k = 0; k < nf; k++) {
      const char *ap = quadra_realpath(&x.a, files[k]);
      qj_push(paths, qj_str(&x.a, ap ? ap : files[k]));
      const char *sl = strrchr(files[k], '/');
      quadra_buf_printf(&names, "%s%s", k ? " " : "", sl ? sl + 1 : files[k]);
    }
    qj_set(person, "id", qj_str(&x.a, "cli"));
    qj_set(person, "_system", qj_bool(&x.a, 1));
    qj_push(g, qj_str(&x.a, app->cfg->board));
    qj_set(person, "groups", g);
    qj_set(params, "filename", qj_str(&x.a, names.p));
    quadra_buf_free(&names);
    jmp_buf lj;
    x.jb = &lj;
    if (setjmp(lj)) {
      qj *o = qj_obj(&x.a);
      qj_set(o, "error", qj_str(&x.a, x.err.msg));
      qj_merge(o, x.err.extra);
      out_json(&x, o);
      return finish(app, &x, 3);
    }
    out_json(&x, quadra_bulk_load(&x, paths, person, opt(&a, "--graph"), flag(&a, "--replace"), opt(&a, "--syntax"), opt(&a, "--title"), params));
    return finish(app, &x, 0);
  }
  if (!strcmp(cmd, "ontology")) {
    const char *action = a.argc ? a.argv[0] : "";
    app = start(config, db, schema, 0, 0, 0, &x, &jb);
    if (!app->cfg->ontology) {
      fputs("the config pins no ontology\n", stderr);
      return finish(app, &x, 2);
    }
    if (!strcmp(action, "show")) {
      out_json(&x, quadra_ontology_view(&x));
      return finish(app, &x, 0);
    }
    if (!strcmp(action, "check")) {
      qj *r = quadra_ontology_recheck(&x, quadra_ontology_resolve(&x, opt(&a, "--tag")), 200);
      out_json(&x, r);
      return finish(app, &x, qj_gb(r, "ok") ? 0 : 3);
    }
    if (!strcmp(action, "apply")) {
      quadra_pinned *want = quadra_ontology_resolve(&x, 0);
      quadra_pinned *act = quadra_ontology_active(app);
      qj *o = qj_obj(&x.a);
      if (act && qj_eq(quadra_pinned_key(&x, act), quadra_pinned_key(&x, want))) {
        qj_set(o, "applied", qj_bool(&x.a, 0));
        qj_set(o, "pinned", quadra_pinned_view(&x, want));
        out_json(&x, o);
        return finish(app, &x, 0);
      }
      qj *r;
      if (act) r = quadra_ontology_recheck(&x, want, 200);
      else {
        r = qj_obj(&x.a);
        qj_set(r, "ok", qj_bool(&x.a, 1));
        qj_set(r, "undefined", qj_arr(&x.a));
        qj_set(r, "shacl", qj_arr(&x.a));
      }
      if (!qj_gb(r, "ok") && !flag(&a, "--accept-breaking")) {
        out_json(&x, r);
        return finish(app, &x, 3);
      }
      long long v = quadra_ontology_apply(&x, want, r);
      qj_set(o, "applied", qj_bool(&x.a, 1));
      qj_set(o, "version", qj_int(&x.a, v));
      qj_set(o, "report", r);
      out_json(&x, o);
      return finish(app, &x, 0);
    }
    fputs(USAGE, stderr);
    return finish(app, &x, 2);
  }
  if (!strcmp(cmd, "sql")) {
    if (!a.argc) {
      fputs("sql needs a SPARQL query\n", stderr);
      return finish(app, &x, 2);
    }
    app = start(config, db, schema, 0, 0, 0, &x, &jb);
    quadra_query_opts o;
    quadra_query_opts_init(&o);
    o.union_default = 1;
    if (opt(&a, "--person")) {
      qj *p = quadra_cfg_person(app->cfg, opt(&a, "--person"));
      if (!p) {
        fprintf(stderr, "unknown person %s\n", opt(&a, "--person"));
        return finish(app, &x, 2);
      }
      if (opt(&a, "--asof")) {
        quadra_err ve = {0};
        x.vis_asof = quadra_vis_time(&x, opt(&a, "--asof"), &ve);
        if (ve.msg[0]) {
          fprintf(stderr, "%s\n", ve.msg);
          return finish(app, &x, 2);
        }
      }
      quadra_sync_graph_meta(&x);
      o.allow_sql = quadra_vis_sql(&x, p, 0, &o.acl_all);
    }
    const char *q = a.argv[a.argc - 1];
    quadra_plan p;
    quadra_err e = {0};
    quadra_conn *c = quadra_ro(&x);
    if (quadra_query_plan(c, q, strlen(q), &o, &x.a, &p, &e)) {
      fprintf(stderr, "%s\n", e.msg);
      return finish(app, &x, 1);
    }
    quadra_query_end(c);
    puts(p.sql);
    return finish(app, &x, 0);
  }
  if (!strcmp(cmd, "embed")) {
    app = start(config, db, schema, 0, 1, 0, &x, &jb);
    if (!quadra_vectors_on(app)) {
      fputs("embeddings are off in the config\n", stderr);
      return finish(app, &x, 1);
    }
    quadra_vectors_stop(app);
    qj *st = quadra_vectors_sync(&x);
    if (quadra_vectors_chunks_on(app)) st = quadra_chunks_sync(&x);
    out_json(&x, st);
    int bad = qj_truthy(qj_get(st, "error")) || qj_truthy(qj_path(st, "chunks.error"));
    return finish(app, &x, bad);
  }
  if (!strcmp(cmd, "vectors")) {
    const char *action = a.argc ? a.argv[0] : "";
    app = start(config, db, schema, 0, 0, 0, &x, &jb);
    quadra_vectors_stop(app);
    if (!quadra_vectors_on(app)) {
      fputs("embeddings are off in the config\n", stderr);
      return finish(app, &x, 1);
    }
    const char *model = opt(&a, "--model");
    if (!strcmp(action, "models")) {
      out_json(&x, quadra_vectors_models(&x));
      return finish(app, &x, 0);
    }
    if (!model) {
      fputs("--model is required\n", stderr);
      return finish(app, &x, 2);
    }
    if (!strcmp(action, "drop")) {
      qj *o = qj_obj(&x.a);
      qj_set(o, "model", qj_str(&x.a, model));
      qj_set(o, "deleted", qj_int(&x.a, quadra_vectors_drop(&x, model, 0)));
      out_json(&x, o);
      return finish(app, &x, 0);
    }
    if (!strcmp(action, "load")) {
      const char *files[256];
      static const char *valued[] = {"--model", 0};
      int nf = positional(&a, files, 256, valued);
      jmp_buf lj;
      x.jb = &lj;
      if (setjmp(lj)) {
        qj *o = qj_obj(&x.a);
        qj_set(o, "error", qj_str(&x.a, x.err.msg));
        out_json(&x, o);
        return finish(app, &x, 3);
      }
      qj *tot = 0;
      for (int k = 1; k < nf; k++) {
        FILE *f = !strcmp(files[k], "-") ? stdin : fopen(files[k], "rb");
        if (!f) {
          fprintf(stderr, "cannot open %s\n", files[k]);
          return finish(app, &x, 1);
        }
        const char *base = strrchr(files[k], '/');
        qj *r = (flag(&a, "--chunks") ? quadra_chunks_load_lines : quadra_vectors_load_lines)(&x, model, "cli", base ? base + 1 : files[k], file_next, f);
        if (f != stdin) fclose(f);
        if (!tot) tot = r;
        else {
          static const char *ks[] = {"received", "inserted", "updated", "unchanged", "rejected", 0};
          for (int j = 0; ks[j]; j++) qj_set(tot, ks[j], qj_int(&x.a, qj_gi(tot, ks[j], 0) + qj_gi(r, ks[j], 0)));
          qj *er;
          QJ_EACH(j, er, qj_get(r, "errors")) qj_push(qj_get(tot, "errors"), er);
          if (!qj_is(qj_get(tot, "imports"), QJ_ARR)) {
            qj *im = qj_arr(&x.a);
            qj_push(im, qj_get(tot, "import"));
            qj_set(tot, "imports", im);
          }
          qj_push(qj_get(tot, "imports"), qj_get(r, "import"));
        }
      }
      if (!tot) return finish(app, &x, 2);
      out_json(&x, tot);
      return finish(app, &x, qj_gi(tot, "rejected", 0) ? 3 : 0);
    }
    fputs(USAGE, stderr);
    return finish(app, &x, 2);
  }
  fputs(USAGE, stderr);
  return finish(app, &x, 2);
}
