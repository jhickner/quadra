import argparse
import json
import asyncio
import os
import shutil
import subprocess
import sys

from . import config as configmod
from .app import App, make
from .engine import default_path

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def port_free(port):
    if shutil.which("lsof"):
        r = subprocess.run(["lsof", "-nP", f"-iTCP:{port}", "-sTCP:LISTEN"], capture_output=True, text=True)
        return not r.stdout.strip()
    import socket
    with socket.socket() as s:
        return s.connect_ex(("127.0.0.1", port)) != 0


def db_cmd(a):
    data = os.path.join(ROOT, "var", "pg")
    if a.action == "start":
        if not os.path.exists(os.path.join(data, "PG_VERSION")):
            subprocess.run(["initdb", "-D", data, "-U", "onto", "--auth=trust", "-E", "UTF8"], check=True, capture_output=True)
        if not port_free(a.pg_port):
            print(f"port {a.pg_port} is in use", file=sys.stderr)
            return 1
        sock = "" if os.name == "nt" else " -k /tmp"
        subprocess.run(["pg_ctl", "-D", data, "-o", f"-p {a.pg_port}{sock} -c listen_addresses=127.0.0.1 -c max_connections=300", "-l",
                        os.path.join(ROOT, "var", "pg.log"), "-w", "start"], check=True)
        subprocess.run(["createdb", "-h", "127.0.0.1", "-p", str(a.pg_port), "-U", "onto", "onto"], capture_output=True)
    elif a.action == "stop":
        subprocess.run(["pg_ctl", "-D", data, "-w", "stop"], check=True)
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(prog="data-graph-server", description="Team data graph server: Git-pinned ontology, validated loads, change sets and approvals over Postgres, SPARQL 1.1 with SERVICE, quadra:similar() vector similarity and quadra:knn nearest-neighbour search on pgvector HNSW (PREFIX quadra: <urn:quadra:>; embeddings: in the config). Queries run as a read-only database role (ONTO_READ_PG_URL to supply your own).")
    ap.add_argument("--config", default=os.environ.get("ONTO_CONFIG") or None, help="instance config YAML (none: empty instance, no sign-in)")
    ap.add_argument("--db", default=os.environ.get("ONTO_PG_URL", "postgresql://onto@127.0.0.1:5498/onto"), help="Postgres URL")
    ap.add_argument("--schema", default=os.environ.get("ONTO_SCHEMA", "onto"), help="dataset schema")
    ap.add_argument("--engine", default=default_path(), help="onto-engine binary")
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("serve", help="run the HTTP API, SPARQL endpoint and web UI")
    s.add_argument("--host", default="127.0.0.1")
    s.add_argument("--port", type=int, default=7480)
    s.add_argument("--accept-breaking", action="store_true", help="move to the configured ontology pin even when existing data breaks under it")
    o = sub.add_parser("ontology", help="pinned ontology: show the pin, dry-run a tag against the data, or apply the configured pin")
    os_ = o.add_subparsers(dest="action", required=True)
    os_.add_parser("show", help="print the active pin, term counts and the last recheck")
    oc = os_.add_parser("check", help="recheck existing data against a tag (default: the configured tag); exit 3 on breakage")
    oc.add_argument("--tag", help="tag or commit of the configured ontology repo")
    oa = os_.add_parser("apply", help="load the configured pin; refuses when existing data breaks unless --accept-breaking")
    oa.add_argument("--accept-breaking", action="store_true", help="apply even when existing data breaks")
    ca = sub.add_parser("catalog", help="run the shared catalog that data graph servers register their graphs in")
    ca.add_argument("--host", default="127.0.0.1")
    ca.add_argument("--port", type=int, default=7490)
    ca.add_argument("--token", action="append", default=[], help="registration token (repeatable; default DGS_CATALOG_TOKEN)")
    ca.add_argument("--catalog-schema", default="catalog", help="Postgres schema for catalog entries")
    er = sub.add_parser("example-repos", help="build Git ontology repos from example folders: one repo per folder, one commit and tag per version subfolder")
    er.add_argument("--src", default=os.path.join(ROOT, "examples", "two-teams", "ontologies"), help="folder of ontology folders")
    er.add_argument("--out", default=os.path.join(ROOT, "var", "ontologies"), help="where the repos go")
    i = sub.add_parser("init", help="create the dataset schema; --example loads an example instance")
    i.add_argument("--example", help="example directory, e.g. examples/two-teams/firmware")
    i.add_argument("--reset", action="store_true", help="drop the dataset schema first")
    i.add_argument("--if-empty", action="store_true", help="seed the example only when the dataset holds no data versions")
    ld = sub.add_parser("load", help="bulk-load RDF files as one version: streamed through COPY, SHACL-checked in SQL, rolled back on violations")
    ld.add_argument("files", nargs="+", help="Turtle, N-Triples, N-Quads or TriG files")
    ld.add_argument("--graph", help="target graph key or IRI for triples (quads keep their own graph)")
    ld.add_argument("--replace", action="store_true", help="retire quads in the loaded graphs that the files leave out")
    ld.add_argument("--syntax", choices=["ttl", "nt", "nq", "trig"], help="syntax (default from the file extension)")
    ld.add_argument("--title", help="version title")
    sub.add_parser("embed", help="embed the label and definition of every term for quadra:similar() and quadra:knn; serve keeps them current")
    vc = sub.add_parser("vectors", help="vectors you computed elsewhere: load them for any node under a model ID, list models, drop a model")
    vs = vc.add_subparsers(dest="action", required=True)
    vl = vs.add_parser("load", help="load JSON lines {\"node\": IRI, \"hash\": content hash, \"vector\": [numbers]}; rows whose hash is unchanged are skipped")
    vl.add_argument("files", nargs="+", help="JSON-lines files ('-' reads stdin)")
    vl.add_argument("--model", required=True, help="model ID the vectors came from; quadra:knn and quadra:similar() take \"model=ID\"")
    vs.add_parser("models", help="list models with vector counts")
    vd = vs.add_parser("drop", help="delete the loaded vectors of a model")
    vd.add_argument("--model", required=True)
    us = sub.add_parser("user", help="user accounts: add one (the first admin too), reset a password, issue an API token, list them")
    uss = us.add_subparsers(dest="action", required=True)
    ua = uss.add_parser("add", help="add a user or service account")
    ua.add_argument("id")
    ua.add_argument("--name", default="")
    ua.add_argument("--title", default="")
    ua.add_argument("--kind", default="human", help="human, service or agent")
    ua.add_argument("--admin", action="store_true", help="give the admin role")
    ua.add_argument("--role", action="append", default=[], help="configured role (repeatable)")
    ua.add_argument("--group", action="append", default=[], help="owner group (repeatable)")
    ua.add_argument("--password-stdin", action="store_true", help="read the password from one line on stdin")
    up = uss.add_parser("passwd", help="set a user's password; signs out their sessions")
    up.add_argument("id")
    up.add_argument("--password-stdin", action="store_true", help="read the password from one line on stdin")
    ut = uss.add_parser("token", help="issue an API token; prints it once")
    ut.add_argument("id")
    ut.add_argument("--name", default="")
    ut.add_argument("--role", action="append", default=[], help="role the token carries (repeatable; default the account's roles except admin)")
    ut.add_argument("--days", type=int, help="expire after this many days")
    uss.add_parser("list", help="list accounts")
    d = sub.add_parser("db", help="start or stop the local Postgres cluster in var/pg")
    d.add_argument("action", choices=["start", "stop"])
    d.add_argument("--pg-port", type=int, default=5498)
    c = sub.add_parser("code", help="code link tools: lint tags and shipping ranges, link code to the ontology")
    cs = c.add_subparsers(dest="tool", required=True)
    for name, hlp in (("lint", "report untagged changed lines, unknown, renamed or deprecated tags and stale shipping ranges (read-only)"),
                      ("link", "apply renames, move shipping ranges across source commits, rebuild the gutter map from @fact tags")):
        t = cs.add_parser(name, help=hlp)
        t.add_argument("--repo", required=True, help="code_links repo name in the config")
        t.add_argument("--work", required=True, help="run folder")
        t.add_argument("--code", help="generated code folder (default WORK/code)")
        t.add_argument("--ttl", help="new ontology version as Turtle (default from the repo config)")
        t.add_argument("--root", help="repo root for relative paths and commands")
        t.add_argument("--python", help="python for configured commands")
        if name == "lint":
            t.add_argument("--base", help="code folder the generated code changed from; only changed lines need tags")
            t.add_argument("--tree", help="source tree the shipping ranges point into")
            t.add_argument("--no-extra", action="store_true", help="skip the repo's extra lint commands")
        else:
            t.add_argument("--renames", help="JSON file of old IRI or CURIE to new from the change set")
            t.add_argument("--from-tree", help="source tree or git:DIR@REV the shipping ranges were written against")
            t.add_argument("--to-tree", help="source tree or git:DIR@REV to move them to")
            t.add_argument("--exempt", action="append", default=[], help="term the change set adds without shipping code (repeatable)")
    a = ap.parse_args(argv)
    if a.cmd == "db":
        return db_cmd(a)
    if a.cmd == "example-repos":
        return example_repos(a.src, a.out)
    if a.cmd == "catalog":
        if not port_free(a.port):
            print(f"port {a.port} is in use", file=sys.stderr)
            return 1
        import uvicorn
        from .catalog import make_catalog_app
        toks = a.token or [t for t in [os.environ.get("DGS_CATALOG_TOKEN")] if t]
        uvicorn.run(make_catalog_app(a.db, a.catalog_schema, set(toks)), host=a.host, port=a.port, log_level="warning")
        return 0
    cfg = configmod.load(a.config)
    if a.cmd == "code":
        return code_cmd(cfg, a)
    if a.cmd == "init":
        return asyncio.run(init(cfg, a))
    if a.cmd == "embed":
        return asyncio.run(embed_cmd(cfg, a))
    if a.cmd == "load":
        return asyncio.run(load_cmd(cfg, a))
    if a.cmd == "ontology":
        return asyncio.run(ontology_cmd(cfg, a))
    if a.cmd == "vectors":
        return asyncio.run(vectors_cmd(cfg, a))
    if a.cmd == "user":
        return asyncio.run(user_cmd(cfg, a))
    if a.cmd == "serve":
        if not port_free(a.port):
            print(f"port {a.port} is in use", file=sys.stderr)
            return 1
        import uvicorn
        app = App(cfg, a.db, a.schema, a.engine, force_pin=a.accept_breaking, ix_bg=True)
        app.listen = {"host": a.host, "port": a.port}
        uvicorn.run(make(app), host=a.host, port=a.port, log_level="warning", lifespan="on")
    return 0


def example_repos(src, out):
    os.makedirs(out, exist_ok=True)
    env = dict(os.environ, GIT_AUTHOR_NAME="example", GIT_AUTHOR_EMAIL="example@example.org", GIT_COMMITTER_NAME="example",
               GIT_COMMITTER_EMAIL="example@example.org", GIT_AUTHOR_DATE="2026-01-01T00:00:00Z", GIT_COMMITTER_DATE="2026-01-01T00:00:00Z")
    for name in sorted(os.listdir(src)):
        d = os.path.join(src, name)
        if not os.path.isdir(d):
            continue
        repo = os.path.join(out, name)
        if os.path.isdir(os.path.join(repo, ".git")):
            have = subprocess.run(["git", "tag"], cwd=repo, capture_output=True, text=True).stdout.split()
        else:
            os.makedirs(repo, exist_ok=True)
            subprocess.run(["git", "init", "-q", "-b", "main"], cwd=repo, check=True)
            have = []
        for tag in sorted(os.listdir(d), key=lambda t: [int(x) if x.isdigit() else x for x in t.lstrip("v").split(".")]):
            if tag in have or not os.path.isdir(os.path.join(d, tag)):
                continue
            for f in os.listdir(repo):
                if f != ".git":
                    os.remove(os.path.join(repo, f))
            for f in os.listdir(os.path.join(d, tag)):
                shutil.copy(os.path.join(d, tag, f), os.path.join(repo, f))
            subprocess.run(["git", "add", "-A"], cwd=repo, check=True)
            subprocess.run(["git", "commit", "-q", "-m", f"{name} {tag}"], cwd=repo, check=True, env=env)
            subprocess.run(["git", "tag", tag], cwd=repo, check=True)
        print(repo, " ".join(sorted(subprocess.run(["git", "tag"], cwd=repo, capture_output=True, text=True).stdout.split())))
    return 0


async def ontology_cmd(cfg, a):
    from .ontology import OntologyError
    if not cfg.ontology:
        print("the config pins no ontology", file=sys.stderr)
        return 2
    app = App(cfg, a.db, a.schema, a.engine, pin_sync=False, register=False)
    try:
        await app.start()
        on = app.ontologies
        if a.action == "show":
            print(json.dumps(await on.view(), default=str, indent=1))
            return 0
        if a.action == "check":
            r = await on.recheck(on.resolve(a.tag))
            print(json.dumps(r, indent=1))
            return 0 if r["ok"] else 3
        want = on.resolve()
        if on.active and on.active.key() == want.key():
            print(json.dumps({"applied": False, "pinned": want.view()}, default=str))
            return 0
        r = await on.recheck(want) if on.active else {"ok": True, "undefined": [], "shacl": []}
        if not r["ok"] and not a.accept_breaking:
            print(json.dumps(r, indent=1))
            return 3
        v = await on.apply(want, r)
        print(json.dumps({"applied": True, "version": v, "report": r}, default=str))
        return 0
    except OntologyError as e:
        print(str(e), file=sys.stderr)
        return 1
    finally:
        await app.stop()


def code_cmd(cfg, a):
    from . import codelinks as CL
    try:
        repo = CL.Repo(cfg, a.repo, a.root, a.python)
        if a.tool == "lint":
            r = CL.lint(repo, a.work, a.code, a.base, a.ttl, a.tree, not a.no_extra)
        else:
            ren = json.loads(open(a.renames).read()) if a.renames else None
            r = CL.link(repo, a.work, a.code, a.ttl, ren, a.from_tree, a.to_tree, a.exempt)
    except CL.CodeLinkError as e:
        print(json.dumps({"error": str(e)}))
        return 1
    print(json.dumps(r, default=str))
    return 3 if a.tool == "lint" and r["failures"] else 0


async def load_cmd(cfg, a):
    from .changes import Rejected
    app = App(cfg, a.db, a.schema, a.engine, register=False, pin_sync=False)
    await app.start()
    try:
        who = {"id": "cli", "_system": True, "groups": [cfg.board]}
        res = await app.changes.bulk_load([os.path.abspath(f) for f in a.files], who, graph=a.graph, replace=a.replace, syntax=a.syntax, title=a.title,
                                          params={"filename": " ".join(os.path.basename(f) for f in a.files)})
        print(json.dumps(res, default=str))
        return 0
    except Rejected as e:
        print(json.dumps(dict({"error": str(e)}, **(e.extra or {})), default=str))
        return 3
    finally:
        await app.stop()


async def vectors_cmd(cfg, a):
    app = App(cfg, a.db, a.schema, a.engine, register=False, pin_sync=False)
    await app.start()
    try:
        if not app.vectors.on:
            print("embeddings are off in the config", file=sys.stderr)
            return 1
        if a.action == "models":
            print(json.dumps(await app.vectors.models(), default=str))
            return 0
        if a.action == "drop":
            print(json.dumps({"model": a.model, "deleted": await app.vectors.drop(a.model)}))
            return 0

        async def lines(f):
            with (sys.stdin if f == "-" else open(f)) as fh:
                for line in fh:
                    yield line

        res = None
        try:
            for f in a.files:
                r = await app.vectors.load(a.model, lines(f), "cli", os.path.basename(f))
                if res is None:
                    res = r
                    continue
                for k in ("received", "inserted", "updated", "unchanged", "rejected"):
                    res[k] += r[k]
                res["errors"] += r["errors"]
                res.setdefault("imports", [res["import"]]).append(r["import"])
        except ValueError as e:
            print(json.dumps({"error": str(e)}))
            return 3
        print(json.dumps(res, default=str))
        return 3 if res["rejected"] else 0
    finally:
        await app.stop()


def read_password(a):
    import getpass
    if a.password_stdin:
        line = sys.stdin.readline()
        if not line:
            raise ValueError("a password is required: use --password-stdin or run in a terminal")
        return line.rstrip("\n").rstrip("\r")
    if sys.stdin.isatty():
        pw = getpass.getpass("Password: ")
        if pw != getpass.getpass("Repeat password: "):
            raise ValueError("passwords do not match")
        return pw
    raise ValueError("a password is required: use --password-stdin or run in a terminal")


async def user_cmd(cfg, a):
    from . import auth as authmod
    from .changes import Rejected
    app = App(cfg, a.db, a.schema, a.engine, register=False, pin_sync=False)
    await app.start()
    try:
        au = app.auth
        if a.action == "list":
            rows = await app.store.q("select * from auth_user order by id")
            print(json.dumps([authmod.user_view(u) for u in rows]))
            return 0
        uid = a.id.lower()
        if a.action == "add":
            roles = list(a.role)
            if a.admin and authmod.ADMIN not in roles:
                roles.append(authmod.ADMIN)
            b = {"id": uid, "kind": a.kind, "name": a.name, "title": a.title, "roles": roles, "groups": a.group}
            if a.kind == "human":
                b["password"] = read_password(a)
            print(json.dumps(authmod.user_view(await au.create(b, "cli"))))
            return 0
        if a.action == "passwd":
            await au.set_password(uid, read_password(a))
            print(json.dumps({"ok": True}))
            return 0
        if a.action == "token":
            u = await au.get(uid)
            roles = list(a.role) or [r for r in u["roles"] if r != authmod.ADMIN]
            for r in roles:
                if r not in u["roles"]:
                    raise Rejected(f"role {r} is not held by {u['id']}", 400)
            t, tok = await au.issue_token(u["id"], a.name, list(dict.fromkeys(roles)), a.days, "cli")
            print(json.dumps(dict(authmod.token_view(t), token=tok)))
            return 0
    except (Rejected, ValueError) as e:
        print(str(e), file=sys.stderr)
        return 1
    finally:
        await app.stop()
    return 0


async def embed_cmd(cfg, a):
    app = App(cfg, a.db, a.schema, a.engine, register=False)
    await app.start()
    try:
        if not app.vectors.on:
            print("embeddings are off in the config", file=sys.stderr)
            return 1
        st = await app.vectors.sync()
        print(json.dumps(st))
        return 1 if st.get("error") else 0
    finally:
        await app.stop()


async def init(cfg, a):
    app = App(cfg, a.db, a.schema, a.engine, register=False)
    if a.reset:
        await app.engine.start()
        await app.engine.call("init", schema=a.schema, reset="1", closures=" ".join(cfg.transitive))
        await app.engine.stop()
    await app.start()
    try:
        if a.example and a.if_empty and await app.store.q1("select 1 as x from vmeta where kind <> 'ontology' limit 1"):
            print("dataset already holds data; seed skipped")
        elif a.example:
            from .seed import seed
            out = await seed(app, os.path.abspath(a.example))
            await app.mark("seed")
            sets = [str(x.get("changeset") if isinstance(x, dict) else x) for x in out if not isinstance(x, dict) or x.get("changeset")]
            print("seeded", await app.store.head(), "versions;", " ".join(sets) if sets else "no change sets")
        else:
            await app.store.rebuild()
    finally:
        await app.stop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
