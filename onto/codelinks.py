import difflib
import fnmatch
import hashlib
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

import yaml

RDF_TYPE = "http://www.w3.org/1999/02/22-rdf-syntax-ns#type"
OWL_DEPRECATED = "http://www.w3.org/2002/07/owl#deprecated"
DCT_REPLACED = "http://purl.org/dc/terms/isReplacedBy"
FN_DEFAULT = r"^(?:static\s+|inline\s+)*[A-Za-z_][\w\s\*]*?\b([A-Za-z_]\w*)\s*\([^;]*\)\s*\{?\s*$"
NOT_FN = {"if", "for", "while", "switch", "return", "sizeof", "do", "else"}
RULES = {"untagged": "code-untagged", "dangling": "code-tag-dangling", "deprecated": "code-tag-deprecated", "renamed": "code-tag-renamed",
         "stale": "ship-range-stale", "gap": "ship-range-gap"}
HINTS = {"untagged": "Tag the statement with the term it implements; if it implements none, remove it.",
         "dangling": "Use a term from the new ontology version or remove the tag.",
         "deprecated": "Replace the tag with a live term or remove the statement.",
         "renamed": "Use the replacement term."}


class CodeLinkError(Exception):
    pass


def sha(lines):
    return hashlib.sha256("\n".join(lines).encode()).hexdigest()


def strip_comments(lines):
    out, inside = [], False
    for l in lines:
        s, i = "", 0
        while i < len(l):
            if inside:
                j = l.find("*/", i)
                inside, i = (True, len(l)) if j < 0 else (False, j + 2)
            elif l.startswith("/*", i):
                inside, i = True, i + 2
            elif l.startswith("//", i):
                break
            else:
                s += l[i]
                i += 1
        out.append(s.rstrip())
    return out


def fill(arg, **kw):
    return re.sub(r"\{(\w+)\}", lambda m: str(kw[m.group(1)]) if m.group(1) in kw else m.group(0), str(arg))


class Repo:
    def __init__(self, cfg, name, root=None, python=None):
        raw = cfg.raw if hasattr(cfg, "raw") else cfg
        c = raw.get("code_links") or {}
        repos = c.get("repos") or {}
        if name not in repos:
            raise CodeLinkError(f"no code_links repo {name!r} in the config; repos: {', '.join(sorted(repos)) or 'none'}")
        r = repos[name] or {}
        self.name, self.c, self.r = name, c, r
        self.label = r.get("label", name)
        self.tag = re.compile(r.get("tag") or c["tag"])
        self.prefixes = {**(c.get("tag_prefixes") or {}), **(r.get("tag_prefixes") or {})}
        self.fn = re.compile(r.get("function") or c.get("function") or FN_DEFAULT)
        self.glob = r.get("code", "*.c")
        self.exempt = [re.compile(x) for x in (r.get("exempt") if "exempt" in r else c.get("exempt") or [])]
        self.lines = r.get("lines")
        self.build = r.get("build") or []
        self.shipping = r.get("shipping") or {}
        self.ttl = r.get("ttl") or c.get("ttl") or "{work}/ontology.ttl"
        self.rules = {**RULES, **(c.get("rules") or {}), **(r.get("rules") or {})}
        self.hints = {**HINTS, **(c.get("hints") or {}), **(r.get("hints") or {})}
        self.extra = r.get("lint_extra") or []
        self.replaced_by = c.get("replaced_by") or [DCT_REPLACED]
        self.deprecated = c.get("deprecated") or [OWL_DEPRECATED]
        self.facts = {**(c.get("facts") or {}), **(r.get("facts") or {})}
        self.root = Path(os.path.expanduser(root or os.path.expandvars(r.get("root") or "."))).resolve()
        self.python = python or sys.executable

    def kw(self, work, code=None, ttl=None):
        work = Path(work).resolve()
        k = {"python": self.python, "work": work, "root": self.root, "code": "none" if str(code) == "none" else Path(code or work / "code").resolve()}
        k["ttl"] = Path(ttl).resolve() if ttl else Path(fill(self.ttl, **k))
        k["map"] = Path(fill(self.shipping.get("map", "{work}/shipmap.yaml"), **k)) if self.shipping else None
        return k

    def expand(self, curie):
        p, _, l = curie.partition(":")
        return self.prefixes[p] + l if p in self.prefixes else curie

    def compact(self, iri):
        best = max(((p, ns) for p, ns in self.prefixes.items() if iri.startswith(ns)), key=lambda x: len(x[1]), default=None)
        return f"{best[0]}:{iri[len(best[1]):]}" if best else iri

    def line_tags(self, line):
        return [(m.group(1), m.group(2).split(), m.span(2)) for m in self.tag.finditer(line)]

    def files(self, code):
        return sorted(p for p in Path(code).glob(self.glob) if p.is_file())

    def key_iri(self, key):
        return self.expand(key if ":" in key else self.shipping.get("key_prefix", "") + key)


class Onto:
    def __init__(self, repo, ttl):
        import rdflib
        self.repo = repo
        self.g = rdflib.Graph()
        if ttl and Path(ttl).exists():
            self.g.parse(str(ttl), format="turtle")
        self.subjects = {str(s) for s in self.g.subjects() if isinstance(s, rdflib.URIRef)}
        self.dep = {str(s) for p in repo.deprecated for s, o in self.g.subject_objects(rdflib.URIRef(p)) if str(o).lower() in ("true", "1")}
        self.replaced = {}
        for p in repo.replaced_by:
            for s, o in self.g.subject_objects(rdflib.URIRef(p)):
                self.replaced.setdefault(str(s), []).append(str(o))


def fn_ranges(repo, lines):
    code, out = strip_comments(lines), []
    i = 0
    while i < len(code):
        m = repo.fn.match(code[i])
        if m and m.group(1) not in NOT_FN and not code[i].rstrip().endswith(";"):
            j = i
            while j < len(code) and "{" not in code[j]:
                j += 1
            depth, k = 0, j
            while k < len(code):
                depth += code[k].count("{") - code[k].count("}")
                if depth <= 0 and "}" in code[k]:
                    break
                k += 1
            if j < len(code):
                out.append((i + 1, min(k, len(code) - 1) + 1, m.group(1)))
                i = k
        i += 1
    return out


def spans(repo, code):
    out = []
    for p in repo.files(code):
        lines = p.read_text().splitlines()
        fns, cur, mine = fn_ranges(repo, lines), {}, []
        for n, l in enumerate(lines, 1):
            for kind, curies, _ in repo.line_tags(l):
                for c in curies:
                    s = cur.get((c, kind))
                    if s and s["end"] == n - 1:
                        s["end"] = n
                    else:
                        s = cur[(c, kind)] = {"term": repo.expand(c), "curie": c, "kind": kind, "file": p.name, "start": n, "end": n}
                        mine.append(s)
        for s in mine:
            fn = next((x for x in fns if x[0] <= s["start"] <= x[1]), None)
            s["function"] = fn[2] if fn else None
            s["sha256"] = sha(lines[s["start"] - 1:s["end"]])
        out += mine
    return out


def facts_ttl(repo, sp):
    f = {"fulfilled_by": "https://example.org/lifecycle/fulfilledBy", "line_range": "https://example.org/lifecycle/lineRange",
         "value": "http://www.w3.org/ns/prov#value", "part_of": "https://example.org/lifecycle/sdlc/partOf", "code_class": "https://example.org/lifecycle/Code",
         "file_ns": "urn:code:file:", "span_ns": "urn:code:span:", **repo.facts}
    lines, seen = [], set()
    for s in sp:
        stem = re.sub(r"[^A-Za-z0-9_-]+", "-", Path(s["file"]).stem)
        iri = f"{f['span_ns']}{s['curie'].split(':', 1)[-1]}-{stem}-{s['start']}"
        if iri in seen:
            continue
        seen.add(iri)
        lines += [f"<{s['term']}> <{f['fulfilled_by']}> <{iri}> .", f"<{iri}> <{RDF_TYPE}> <{f['code_class']}> .",
                  f"<{iri}> <{f['line_range']}> \"{s['start']}-{s['end']}\" .", f"<{iri}> <{f['value']}> \"sha256:{s['sha256']}\" .",
                  f"<{iri}> <{f['part_of']}> <{f['file_ns']}{s['file']}> ."]
    return "\n".join(lines) + ("\n" if lines else "")


def run_cmd(repo, argv):
    r = subprocess.run(argv, cwd=repo.root, capture_output=True, text=True)
    name = Path(argv[1] if len(argv) > 1 else argv[0]).name
    return r, name


def changed_lines(base_lines, new_lines):
    ch = set()
    for op, a0, a1, b0, b1 in difflib.SequenceMatcher(None, base_lines, new_lines, autojunk=False).get_opcodes():
        if op != "equal":
            ch.update(range(b0 + 1, b1 + 1))
    return ch


def line_classes(repo, kw):
    if not repo.lines:
        return None
    p = Path(fill(repo.lines["file"], **kw))
    if not p.is_file():
        return None
    d = json.loads(p.read_text())
    for k in (repo.lines.get("key") or "").split("."):
        d = d.get(k, {}) if k else d
    return {Path(rel).name: {r["line"]: r for r in rows} for rel, rows in d.items()}


def needs_tag(repo, lines, n, code, cls):
    if cls is not None:
        r = cls.get(n)
        return bool(r) and r.get("class") in set(repo.lines.get("needs_tag") or [])
    c = code[n - 1].strip()
    if not c or repo.line_tags(lines[n - 1]) or any(x.search(c) for x in repo.exempt) or c in ("{", "}", "};") or c.startswith("#") or repo.fn.match(c):
        return False
    k = n - 1
    while k >= 1 and code[k - 1].strip() and not code[k - 1].rstrip().endswith((";", "{", "}")):
        if repo.line_tags(lines[k - 1]):
            return False
        k -= 1
    return True


def tree_reader(spec, root):
    spec = str(spec)
    if spec.startswith("git:"):
        repo_dir, _, rev = spec[4:].rpartition("@")
        repo_dir = str((root / os.path.expanduser(repo_dir)).resolve())

        def read(rel):
            r = subprocess.run(["git", "-C", repo_dir, "show", f"{rev}:{rel}"], capture_output=True, text=True)
            return r.stdout.splitlines() if r.returncode == 0 else None

        def hunks(rel, other_rev):
            r = subprocess.run(["git", "-C", repo_dir, "diff", "-U0", rev, other_rev, "--", rel], capture_output=True, text=True)
            return [tuple(int(x) for x in (m.group(1), m.group(2) if m.group(2) is not None else 1, m.group(3), m.group(4) if m.group(4) is not None else 1))
                    for m in re.finditer(r"^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@", r.stdout, re.M)]
        return read, hunks, ("git", repo_dir, rev)
    d = (root / os.path.expanduser(spec)).resolve()

    def read(rel):
        p = d / rel
        return p.read_text(errors="replace").splitlines() if p.is_file() else None
    return read, None, ("dir", str(d), None)


def diff_hunks(a, b):
    return [(a0 + 1, a1 - a0, b0 + 1, b1 - b0) for op, a0, a1, b0, b1 in difflib.SequenceMatcher(None, a, b, autojunk=False).get_opcodes() if op != "equal"]


def expand_alias(aliases, ref):
    for k, v in sorted((aliases or {}).items(), key=lambda x: -len(x[0])):
        if ref.startswith(k):
            return k, v + ref[len(k):]
    return "", ref


def find_block(lines, block, norm=False):
    f = (lambda x: re.sub(r"\s+", " ", x).strip()) if norm else (lambda x: x)
    want = [f(x) for x in block]
    n = len(want)
    return [i + 1 for i in range(len(lines) - n + 1) if [f(x) for x in lines[i:i + n]] == want]


def parse_ref(aliases, ref):
    m = re.fullmatch(r"(.+):(\d+)-(\d+)", ref)
    if not m:
        return None
    alias, rel = expand_alias(aliases, m.group(1))
    return alias, rel, int(m.group(2)), int(m.group(3))


def lock_path(map_file):
    return Path(map_file).with_suffix(".lock.json")


def ship_tree(repo, kw, which="tree"):
    t = repo.shipping.get(which)
    return fill(t, **kw) if t else None


def ship_link(repo, kw, onto, from_tree=None, to_tree=None, exempt=()):
    sh = repo.shipping
    src = Path(fill(sh.get("source", "{root}/shipmap.yaml"), **kw))
    out = kw["map"]
    sm = yaml.safe_load(src.read_text()) or {}
    rk, ak = sh.get("refs_key", "refs"), sh.get("aliases_key", "aliases")
    aliases = sm.get(ak) or {}
    res = {"ranges": 0, "kept": 0, "shifted": 0, "matched": 0, "gaps": [], "moves": [], "pruned": [], "exempted": []}
    if onto is not None and onto.subjects:
        for sec in sh.get("prune") or [rk]:
            d = sm.get(sec) or {}
            gone = [k for k in d if repo.key_iri(k) not in onto.subjects]
            res["pruned"] += [k for k in gone if k not in res["pruned"]]
            sm[sec] = {k: v for k, v in d.items() if k not in gone}
    ex = sh.get("exempt") or {}
    if exempt:
        kp = sh.get("key_prefix", "")
        loc = lambda c: c[len(kp):] if kp and c.startswith(kp) else c
        keys = {loc(repo.compact(repo.expand(x))): ex.get("reason", "added in the change set") for x in exempt}
        for sec in ex.get("sections") or ["none"]:
            sm[sec] = {**(sm.get(sec) or {}), **keys}
        for sec in ex.get("replace") or []:
            sm[sec] = dict(keys)
        res["exempted"] = sorted(keys)
    refs = sm.get(rk) or {}
    res["ranges"] = sum(len(v) for v in refs.values())
    from_tree = from_tree or ship_tree(repo, kw)
    to_tree = to_tree or from_tree
    new_read = tree_reader(to_tree, repo.root)[0] if to_tree else None
    if not from_tree or str(from_tree) == str(to_tree):
        res["kept"] = res["ranges"]
    else:
        old_read, old_hunks, old_id = tree_reader(from_tree, repo.root)
        _, _, new_id = tree_reader(to_tree, repo.root)
        cache, new_refs, gaps = {}, {}, {}
        for key, lst in refs.items():
            keep = []
            for ref in lst:
                pr = parse_ref(aliases, ref)
                if not pr:
                    keep.append(ref)
                    continue
                alias, rel, a, b = pr
                if rel not in cache:
                    o, n = old_read(rel), new_read(rel)
                    h = None
                    if o is not None and n is not None and o != n:
                        h = old_hunks(rel, new_id[2]) if old_hunks and old_id[0] == new_id[0] == "git" and old_id[1] == new_id[1] else diff_hunks(o, n)
                    cache[rel] = (o, n, h)
                o, n, h = cache[rel]
                short = lambda x, y: f"{alias + rel[len(aliases.get(alias, '')):] if alias else rel}:{x}-{y}"
                if o is None or n is None:
                    gaps.setdefault(key, []).append({"ref": ref, "why": "not in the old source tree" if o is None else "file removed in the new source tree"})
                    continue
                if not h:
                    keep.append(ref)
                    res["kept"] += 1
                    continue
                touched = any((ha <= b and ha + hl - 1 >= a) if hl else (a <= ha <= b) for ha, hl, _, _ in h)
                if not touched:
                    delta = sum(nl - hl for ha, hl, _, nl in h if (ha + hl - 1 if hl else ha) < a)
                    keep.append(short(a + delta, b + delta))
                    res["shifted" if delta else "kept"] += 1
                    if delta:
                        res["moves"].append({"key": key, "from": ref, "to": keep[-1], "how": "git diff"})
                    continue
                block = o[a - 1:b]
                hits = find_block(n, block) or find_block(n, block, norm=True)
                if len(hits) == 1:
                    keep.append(short(hits[0], hits[0] + len(block) - 1))
                    res["matched"] += 1
                    res["moves"].append({"key": key, "from": ref, "to": keep[-1], "how": "stored text", "sha256": sha(block)})
                else:
                    gaps.setdefault(key, []).append({"ref": ref, "sha256": sha(block), "why": "range edited; stored text not found" if not hits else f"range edited; stored text found {len(hits)} times"})
            if keep:
                new_refs[key] = keep
        sm[rk] = refs = new_refs
        res["gaps"] = [{"key": k, **g} for k, v in gaps.items() for g in v]
    gk = sh.get("gaps_key", "reanchor_gaps")
    sm.pop(gk, None)
    if res["gaps"]:
        sm[gk] = {}
        for g in res["gaps"]:
            sm[gk].setdefault(g["key"], []).append(g["ref"])
    lock = {}
    if new_read:
        cache = {}
        for key, lst in refs.items():
            for ref in lst:
                pr = parse_ref(aliases, ref)
                if pr:
                    lines = cache.setdefault(pr[1], new_read(pr[1]))
                    if lines is not None and pr[3] <= len(lines):
                        lock[ref] = sha(lines[pr[2] - 1:pr[3]])
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(yaml.safe_dump(sm, sort_keys=False))
    lock_path(out).write_text(json.dumps({"tree": str(to_tree or ""), "ranges": lock}, indent=1) + "\n")
    res["tree"] = str(to_tree or "")
    return res


def link(repo, work, code=None, ttl=None, renames=None, from_tree=None, to_tree=None, exempt=()):
    t0 = time.time()
    kw = repo.kw(work, code, ttl)
    code = kw["code"]
    new = Onto(repo, kw["ttl"])
    pairs = {}
    for old, ts in new.replaced.items():
        pairs[old] = sorted(set(ts))
    for old, t in (renames or {}).items():
        pairs[repo.expand(old)] = sorted({repo.expand(x) for x in ([t] if isinstance(t, str) else t)})
    into = {}
    for old, ts in pairs.items():
        for t in ts:
            into.setdefault(t, []).append(old)
    rmap = {o: ts[0] for o, ts in pairs.items() if len(ts) == 1 and len(into[ts[0]]) == 1}
    applied = []
    for p in repo.files(code) if rmap else []:
        src = p.read_text()
        lines = src.splitlines(keepends=True)
        for i, l in enumerate(lines):
            for kind, toks, (s, e) in reversed(repo.line_tags(l)):
                nt = [repo.compact(rmap[repo.expand(t)]) if repo.expand(t) in rmap else t for t in toks]
                if nt != toks:
                    applied += [{"file": p.name, "line": i + 1, "old": a, "new": b} for a, b in zip(toks, nt) if a != b]
                    seg = l[s:e]
                    l = l[:s] + " ".join(nt) + seg[len(seg.rstrip()):] + l[e:]
            lines[i] = l
        if "".join(lines) != src:
            p.write_text("".join(lines))
    res = {"repo": repo.name, "renames": applied, "rename_map": {repo.compact(k): repo.compact(v) for k, v in rmap.items()},
           "unmapped": {repo.compact(k): [repo.compact(x) for x in v] for k, v in pairs.items() if k not in rmap}}
    res["shipping"] = ship_link(repo, kw, new, from_tree, to_tree, exempt) if repo.shipping else None
    built = []
    for cmd in repo.build:
        r, name = run_cmd(repo, [fill(x, **kw) for x in cmd])
        if r.returncode:
            tail = [l for l in (r.stderr or r.stdout).strip().splitlines() if l.strip()]
            raise CodeLinkError(f"{name}: {(tail or ['failed'])[-1][:300]}")
        built.append(name)
    sp = spans(repo, code)
    if not repo.build:
        (kw["work"] / "links.ttl").write_text(facts_ttl(repo, sp))
    nfiles = len(repo.files(code))
    res.update({"built": built, "files": nfiles, "tags": len(sp), "terms": len({s["term"] for s in sp}), "spans": sp})
    sh = res["shipping"]
    parts = [f"{len(applied)} tag{'s' if len(applied) != 1 else ''} renamed" if applied else "no renames"]
    if res["unmapped"]:
        parts.append(f"{len(res['unmapped'])} split or merged terms left for the generator")
    if sh:
        parts.append(f"{sh['ranges']} shipping ranges: {sh['kept']} kept, {sh['shifted']} shifted, {sh['matched']} matched by stored text, {len(sh['gaps'])} gaps")
        if sh["pruned"]:
            parts.append(f"{len(sh['pruned'])} removed with their terms")
    parts.append(f"gutter map: {len(sp)} spans in {nfiles} files")
    res["summary"] = " · ".join(parts)
    res["secs"] = round(time.time() - t0, 2)
    (kw["work"] / "link.json").write_text(json.dumps({k: v for k, v in res.items() if k != "spans"}, indent=1, default=str) + "\n")
    return res


def fail(repo, kind, by, file, line, text, **kw):
    f = {"rule": repo.rules[kind], "by": by, "file": file, "line": line, "text": text, **kw}
    if repo.hints.get(kind):
        f["hint"] = repo.hints[kind]
    return f


def stale_ranges(repo, kw, tree=None):
    out = []
    mp = kw["map"]
    if not mp or not mp.is_file():
        return out
    sh = repo.shipping
    sm = yaml.safe_load(mp.read_text()) or {}
    aliases = sm.get(sh.get("aliases_key", "aliases")) or {}
    lk = lock_path(mp)
    lock = json.loads(lk.read_text()) if lk.is_file() else {}
    tree = tree or lock.get("tree") or ship_tree(repo, kw)
    read = tree_reader(tree, repo.root)[0] if tree else None
    cache = {}
    for key, lst in (sm.get(sh.get("refs_key", "refs")) or {}).items():
        for ref in lst:
            pr = parse_ref(aliases, ref)
            if not pr or not read:
                continue
            lines = cache.setdefault(pr[1], read(pr[1]))
            why = "file is not in the source tree" if lines is None else "range runs past the end of the file" if pr[3] > len(lines) or pr[2] > pr[3] else \
                "source text changed since link" if ref in lock.get("ranges", {}) and lock["ranges"][ref] != sha(lines[pr[2] - 1:pr[3]]) else None
            if why:
                out.append(fail(repo, "stale", "map", mp.name, 0, f"{key}: {ref}: {why}", key=key, ref=ref))
    for key, refs in (sm.get(sh.get("gaps_key", "reanchor_gaps")) or {}).items():
        for ref in refs:
            out.append(fail(repo, "gap", "map", mp.name, 0, f"{key}: {ref}: range edited in the new source; stored text not found", key=key, ref=ref))
    return out


def lint(repo, work, code=None, base=None, ttl=None, tree=None, extra=True):
    t0 = time.time()
    kw = repo.kw(work, code, ttl)
    code = kw["code"]
    onto = Onto(repo, kw["ttl"])
    cls_all = line_classes(repo, kw)
    out, changed = [], 0
    for p in repo.files(code) if code != "none" else []:
        lines = p.read_text().splitlines()
        b = Path(base) / p.name if base else None
        ch = changed_lines(b.read_text().splitlines(), lines) if b and b.is_file() else set(range(1, len(lines) + 1))
        changed += len(ch)
        stripped = strip_comments(lines)
        cls = cls_all.get(p.name, {}) if cls_all is not None else None
        for n in sorted(ch):
            if needs_tag(repo, lines, n, stripped, cls):
                out.append(fail(repo, "untagged", "code", p.name, n, f"{p.name}:{n}: code line has no @fact tag: {lines[n - 1].strip()}"))
        for n, l in enumerate(lines, 1):
            for _, curies, _ in repo.line_tags(l):
                for c in curies:
                    iri = repo.expand(c)
                    if iri in onto.replaced:
                        out.append(fail(repo, "renamed", "code", p.name, n, f"{p.name}:{n}: @fact tag {c} was replaced by {', '.join(repo.compact(x) for x in onto.replaced[iri])}", tag=c))
                    elif iri in onto.dep:
                        out.append(fail(repo, "deprecated", "code", p.name, n, f"{p.name}:{n}: @fact tag {c} is deprecated in the new version", tag=c))
                    elif iri not in onto.subjects:
                        out.append(fail(repo, "dangling", "code", p.name, n, f"{p.name}:{n}: @fact tag {c} is not a term in the new version", tag=c))
    if repo.shipping:
        out += stale_ranges(repo, kw, tree)
    ran = []
    for x in repo.extra if extra else []:
        r, name = run_cmd(repo, [fill(a, **kw) for a in x["cmd"]])
        ran.append(name)
        try:
            rows = json.loads(r.stdout.strip().splitlines()[-1])
        except (ValueError, IndexError):
            tail = [l for l in (r.stderr or r.stdout).strip().splitlines() if l.strip()]
            out.append({"rule": "lint-failed", "by": "spec", "file": name, "line": 0, "text": f"{name}: {(tail or ['did not run'])[-1][:300]}"})
            continue
        drop, code_rules = x.get("drop") or [], x.get("code_rules") or []
        for e in rows:
            rule = e.get("rule", "")
            if any(fnmatch.fnmatchcase(rule, d) for d in drop):
                continue
            out.append({"rule": rule, "by": "code" if any(fnmatch.fnmatchcase(rule, d) for d in code_rules) else "spec", "file": e.get("file", name),
                        "line": e.get("line", 0), "text": e.get("text") or e.get("msg") or rule})
    counts = {}
    for f in out:
        counts[f["rule"]] = counts.get(f["rule"], 0) + 1
    by = {k: sum(1 for f in out if f["by"] == k) for k in ("code", "map", "spec")}
    summ = ", ".join(f"{v} {k}" for k, v in by.items() if v)
    return {"repo": repo.name, "failures": out, "counts": counts, "by": by, "changed": changed, "extra": ran, "secs": round(time.time() - t0, 2),
            "summary": (f"{len(out)} failure{'s' if len(out) != 1 else ''} ({summ})" if out else "0 failures") + f" · {changed} changed lines checked"}
