import fnmatch

INTERNAL_CHECKS = ("shacl", "rules")


def rref(i):
    return f"R-{i:03d}"


def seed_rules(cfg):
    out = []

    def add(name, pattern, **kw):
        r = {"name": name, "pattern": pattern, "change_class": "all", "writer_kinds": [], "writers": [], "review_required": True,
             "approver_group": None, "quorum": 1, "checks": list(INTERNAL_CHECKS), "predicates": [], "object_namespaces": [], "retire_share": None, "agent_approvers": []}
        r.update(kw)
        out.append(r)

    add(cfg.default_rule_name, "*", approver_group=cfg.board)
    for m, mc in cfg.modules.items():
        mc = mc or {}
        label = mc.get("label", m)
        steward = mc.get("steward", cfg.board)
        aa = list(mc.get("agent_approvers") or [])
        if m in cfg.graphs and (steward != cfg.board or aa):
            add(label, m, approver_group=steward, agent_approvers=aa)
        elif mc.get("multiple") and (steward != cfg.board or aa):
            add(label, m + "/*", approver_group=steward, agent_approvers=aa)
        for g, gc in (mc.get("graphs") or {}).items():
            gc = gc or {}
            gs = gc.get("steward") or steward
            ga = list(gc.get("agent_approvers") or aa)
            if gs != cfg.board or ga:
                add(gc.get("label") or f"{label} · {g}", f"{m}/{g}", approver_group=gs, agent_approvers=ga)
    for t, tc in cfg.teams.items():
        add(f"Team namespace {t}", f"team/{t}", approver_group=tc.get("owner"), agent_approvers=list(tc.get("agent_approvers") or []))
    for r in cfg.approval_rules:
        pat = r.get("graph") or (r.get("module") if r.get("module") != "*" else "*")
        if pat and "/" not in pat and pat != "*" and (cfg.modules.get(pat) or {}).get("graphs"):
            pat += "/*"
        cls = r.get("class", "all")
        for grp in r.get("approvers", []) or [cfg.board]:
            add(r.get("name") or f"{pat} · {cls.replace('_', ' ')}", pat, change_class=cls, approver_group=grp, quorum=int(r.get("quorum", 1)),
                agent_approvers=list(r.get("agent_approvers") or []))
    for p in cfg.policies:
        add(p.get("name") or f"{p['graph']} · no review", p["graph"], review_required=bool(p.get("review_required", True)),
            approver_group=p.get("approver_group"), writers=p.get("writers", []), writer_kinds=p.get("writer_kinds", []),
            change_class=p.get("change_class", "additive"), agent_approvers=list(p.get("agent_approvers") or []))
    for name, s in cfg.standing_rules.items():
        for g in s.get("graphs", []):
            add(s.get("name") or name, g, review_required=False, writers=[s["author"]] if s.get("author") else [],
                predicates=s.get("predicates", []), object_namespaces=s.get("object_namespaces", []), retire_share=s.get("retire_share_needs_person"),
                change_class="all")
    for rc in cfg.required_checks:
        if rc.get("origins"):
            continue
        for r in out:
            if any(pattern_match(r["pattern"], g) for g in rc.get("graphs", [])) and r["change_class"] == "all":
                r["checks"] = r["checks"] + [rc["name"]]
    return out


def origin_checks(cfg, graphs, origin):
    app = (origin or {}).get("app")
    return sorted({rc["name"] for rc in cfg.required_checks if app and app in (rc.get("origins") or [])
                   and any(pattern_match(p, g) for p in rc.get("graphs", []) for g in graphs)})


def pattern_match(pattern, gk):
    if pattern == "*":
        return True
    if pattern.endswith("/*") and gk == pattern[:-2]:
        return True
    return fnmatch.fnmatchcase(gk, pattern)


def specificity(r):
    p = r["pattern"]
    return (len(p.replace("*", "")), 0 if "*" in p else 1, 1 if (r["writers"] or r["writer_kinds"] or r["predicates"]) else 0,
            1 if r["change_class"] != "all" else 0)


def roles_of(p):
    if p.get("roles") is not None:
        return list(p["roles"])
    return [p["role"]] if p.get("role") else []


def writer_ok(r, person, kind):
    if r["writer_kinds"] and kind not in r["writer_kinds"]:
        return False
    if r["writers"] and person["id"] not in r["writers"] and not any(x in r["writers"] for x in roles_of(person)):
        return False
    return True


def agent_may_decide(r, person):
    al = r.get("agent_approvers") or []
    return person["id"] in al or any(x in al for x in roles_of(person)) or "*" in al


def class_ok(r, cls):
    if r["change_class"] == "all":
        return True
    if r["change_class"] == cls:
        return True
    return r["change_class"] == "breaking" and cls == "clear_or_drop"


def edits_ok(r, edits):
    preds = set(r["predicates"] or [])
    ons = r["object_namespaces"] or []
    rets = 0
    for op, g, s, p, o in edits:
        if preds and p[1:-1] not in preds:
            return False
        if ons and o.startswith("<") and not any(o[1:-1].startswith(x) for x in ons):
            return False
        if op == "-":
            rets += 1
    if r["retire_share"] is not None and edits and rets / len(edits) > r["retire_share"]:
        return False
    return True


def decide(cfg, rules, graphs, cls, person, edits):
    kind = cfg.kind_of(person)
    req = {}
    used = []
    free = []
    checks = set()
    by_graph = {}
    for e in edits:
        gi = cfg.graph_by_iri.get(e[1][1:-1]) if e[1] else None
        by_graph.setdefault(gi["key"] if gi else "default", []).append(e)

    def add(group, quorum, rule):
        r = req.setdefault(group, {"group": group, "label": cfg.group_label(group), "quorum": 1, "rules": []})
        r["quorum"] = max(r["quorum"], quorum)
        if rule and rule not in r["rules"]:
            r["rules"].append(rule)

    for gk in graphs:
        ge = by_graph.get(gk, [])
        cands = [r for r in rules if r["active"] and pattern_match(r["pattern"], gk) and class_ok(r, cls) and writer_ok(r, person, kind)
                 and (r["review_required"] or edits_ok(r, ge))]
        base = [r for r in cands if r["change_class"] == "all" or not r["review_required"]]
        extra = [r for r in cands if r["change_class"] != "all" and r["review_required"]]
        best = max(base, key=specificity) if base else None
        if best is None and not extra:
            g = cfg.graphs.get(gk)
            add((g or {}).get("steward") or cfg.board, 1, None)
            checks.update(INTERNAL_CHECKS)
            continue
        if best is not None:
            used.append(best)
            checks.update(best["checks"])
            if best["review_required"]:
                add(best["approver_group"] or cfg.board, best["quorum"], rref(best["id"]))
            else:
                free.append(rref(best["id"]))
        for r in extra:
            used.append(r)
            checks.update(r["checks"])
            add(r["approver_group"] or cfg.board, r["quorum"], rref(r["id"]))
    external = sorted(c for c in checks if c not in INTERNAL_CHECKS)
    gating = sorted(c for c in checks if c in INTERNAL_CHECKS)
    auto = free[0] if free and not req else None
    return list(req.values()), auto, external, gating, sorted({rref(r["id"]) for r in used})


def view(cfg, r, matched=None, applied=None, pending=None):
    return {"id": r["id"], "ref": rref(r["id"]), "name": r["name"], "pattern": r["pattern"], "change_class": r["change_class"],
            "writer_kinds": list(r["writer_kinds"] or []), "writers": list(r["writers"] or []), "review_required": r["review_required"],
            "approver_group": r["approver_group"], "approver_label": cfg.group_label(r["approver_group"]) if r["approver_group"] else None,
            "quorum": r["quorum"], "checks": list(r["checks"] or []), "predicates": list(r["predicates"] or []),
            "object_namespaces": list(r["object_namespaces"] or []), "agent_approvers": list(r.get("agent_approvers") or []), "retire_share": r["retire_share"], "active": r["active"],
            "created": r["created"].isoformat() if hasattr(r["created"], "isoformat") else r["created"], "created_by": r["created_by"],
            "created_by_name": (cfg.people.get(r["created_by"]) or {}).get("name", r["created_by"]),
            "graphs": matched if matched is not None else [g for g in cfg.listed_graphs() if pattern_match(r["pattern"], g)],
            "applied": applied, "pending": pending}
