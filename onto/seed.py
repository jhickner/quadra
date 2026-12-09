import os

import yaml

from .changes import Rejected


async def seed(app, example_dir):
    with open(os.path.join(example_dir, "seed.yaml")) as f:
        plan = yaml.safe_load(f)
    ch = app.changes
    people = app.cfg.people

    def art(name):
        with open(os.path.join(example_dir, "data", name), "rb") as fh:
            return ch.put_artifact(fh.read())

    def P(pid):
        return dict(people[pid])

    clock = app.clock
    if plan.get("start"):
        clock.set(plan["start"])
    out = []
    for step in plan.get("steps", []):
        if step.get("advance_ms"):
            clock.advance(step["advance_ms"])
        kind = step.get("do")
        if kind == "files":
            d = os.path.join(example_dir, step["dir"])
            for n in sorted(os.listdir(d)):
                with open(os.path.join(d, n), "rb") as fh:
                    if ch.put_artifact(fh.read()) != n:
                        raise SystemExit(f"seed step failed: {n} does not hash to its name")
        elif kind in ("migrate", "base"):
            items = []
            for it in step["items"]:
                it = dict(it)
                it["artifacts"] = [art(n) for n in it.pop("files")]
                items.append(it)
            out += await ch.migrate(items, P(step["as"]), record=kind == "migrate")
        elif kind == "import":
            v = await ch.propose("importRdf", {"artifact": art(step["file"]), "filename": step["file"], "derived": step.get("derived", "exclude"),
                                               "title": step.get("title")}, P(step["as"]), title=step.get("title"))
            out.append(v["ref"])
        elif kind == "release":
            v = step.get("version") or await app.store.head()
            await app.store.x("insert into release (name, version, by, at) values (%s, %s, %s, %s)", (step["name"], v, step["as"], clock.now()))
        elif kind == "propose":
            try:
                v = await ch.propose(step["action"], step.get("params", {}), P(step["as"]), step.get("title"), step.get("note", ""), step.get("origin"),
                                     meta=step.get("meta"))
            except Rejected as e:
                raise SystemExit(f"seed step failed: {step}: {e}")
            out.append(v["ref"])
            for c in step.get("comments", []):
                clock.advance(c.get("advance_ms", 0))
                await ch.comment(f"cs:{v['id']}", P(c["as"]), c["body"])
            for d in step.get("decisions", []):
                await ch.decide(v["id"], P(d["as"]), d["decision"], d.get("note", ""))
            for k in step.get("checks", []):
                await ch.post_check(v["id"], P(k["as"]), k["name"], k["state"], k.get("summary", ""), k.get("details_url", ""))
        elif kind == "query":
            await app.store.x("insert into saved_query (name, body, owner, owner_kind, scope, created) values (%s, %s, %s, %s, %s, %s)",
                              (step["name"], step["body"], step["as"], app.cfg.kind_of(people[step["as"]]), step.get("scope", ""), clock.now()))
        elif kind == "watch":
            await app.store.x("insert into watch values (%s, %s) on conflict do nothing", (step["as"], step["target"]))
    if not plan.get("keep_clock"):
        clock.set(None)
    return out
