import re

import httpx

from . import terms

IRI_RE = re.compile(r'<[^<>"{}|^`\\\s]*>')
PNAME_RE = re.compile(r"([A-Za-z][\w.-]*)?:[\w.:%-]*")
PROLOGUE_RE = re.compile(r"(?:\s+|#[^\n]*\n|PREFIX\s+[\w.-]*:\s*<[^>]*>|BASE\s*<[^>]*>)*", re.I)
MAX_ROWS = 10000


class FederationError(Exception):
    pass


def _skip(text, i):
    c = text[i]
    if c == "#":
        j = text.find("\n", i)
        return len(text) if j < 0 else j + 1
    if c in "\"'":
        q3 = text[i:i + 3]
        if q3 in ('"""', "'''"):
            j = text.find(q3, i + 3)
            return len(text) if j < 0 else j + 3
        j = i + 1
        while j < len(text) and text[j] != c:
            j += 2 if text[j] == "\\" else 1
        return j + 1
    if c == "<":
        m = IRI_RE.match(text, i)
        if m:
            return m.end()
    return None


def find_services(text):
    out = []
    i, n = 0, len(text)
    while i < n:
        j = _skip(text, i)
        if j is not None:
            i = j
            continue
        if text[i:i + 7].upper() == "SERVICE" and (i == 0 or not re.match(r"[\w:?$]", text[i - 1])) and not re.match(r"[\w:]", text[i + 7:i + 8] or " "):
            k = i + 7
            m = re.compile(r"\s*(SILENT\b)?\s*", re.I).match(text, k)
            silent = bool(m.group(1))
            k = m.end()
            if text.startswith("<", k):
                e = IRI_RE.match(text, k)
                if not e:
                    raise FederationError("SERVICE needs an endpoint IRI")
                ep, k = e.group(0)[1:-1], e.end()
            else:
                e = PNAME_RE.match(text, k)
                if not e or text.startswith("?", k) or text.startswith("$", k):
                    raise FederationError("SERVICE endpoint must be an IRI")
                ep, k = ("pname", e.group(0)), e.end()
            k = re.compile(r"\s*").match(text, k).end()
            if not text.startswith("{", k):
                raise FederationError("SERVICE needs a group pattern")
            depth, b = 0, k
            while k < n:
                j = _skip(text, k)
                if j is not None:
                    k = j
                    continue
                if text[k] == "{":
                    depth += 1
                elif text[k] == "}":
                    depth -= 1
                    if depth == 0:
                        break
                k += 1
            if depth:
                raise FederationError("SERVICE group pattern is not closed")
            out.append({"start": i, "end": k + 1, "endpoint": ep, "silent": silent, "body": text[b + 1:k]})
            i = k + 1
            continue
        i += 1
    return out


def prologue(text):
    m = PROLOGUE_RE.match(text)
    return text[:m.end()] if m else ""


def expand_pname(pro, pn):
    for m in re.finditer(r"PREFIX\s+([\w.-]*):\s*<([^>]*)>", pro, re.I):
        if pn.startswith(m.group(1) + ":"):
            return m.group(2) + pn[len(m.group(1)) + 1:]
    raise FederationError(f"unknown prefix in SERVICE {pn}")


def values_block(head, rows):
    if not rows:
        return "FILTER(false)"
    if not head:
        return "{}"
    lines = []
    for b in rows[:MAX_ROWS]:
        cells = []
        for v in head:
            t = b.get(v)
            cells.append("UNDEF" if not t or t["type"] == "bnode" else terms.from_json(t))
        lines.append("(" + " ".join(cells) + ")")
    return "VALUES (" + " ".join("?" + v for v in head) + ") { " + " ".join(lines) + " }"


async def rewrite(text, allowed, token, timeout=30):
    svcs = find_services(text)
    if not svcs:
        return text, []
    pro = prologue(text)
    parts, last, used = [], 0, []
    async with httpx.AsyncClient(timeout=timeout) as c:
        for s in svcs:
            ep = s["endpoint"]
            if isinstance(ep, tuple):
                ep = expand_pname(pro, ep[1])
            parts.append(text[last:s["start"]])
            last = s["end"]
            if ep not in allowed:
                if s["silent"]:
                    parts.append("{}")
                    continue
                raise FederationError(f"SERVICE <{ep}> is not a catalog endpoint")
            q = pro + "SELECT * WHERE {" + s["body"] + "}"
            try:
                r = await c.post(ep, data={"query": q}, headers={"Accept": "application/sparql-results+json",
                                                                 **({"Authorization": f"Bearer {token}"} if token else {})})
                if r.status_code >= 400:
                    try:
                        msg = r.json().get("error", r.text)
                    except Exception:
                        msg = r.text
                    raise FederationError(f"SERVICE <{ep}>: {msg[:300]}")
                js = r.json()
            except FederationError:
                if s["silent"]:
                    parts.append("{}")
                    continue
                raise
            except Exception as e:
                if s["silent"]:
                    parts.append("{}")
                    continue
                raise FederationError(f"SERVICE <{ep}>: {type(e).__name__}: {e}")
            head = js.get("head", {}).get("vars", [])
            rows = js.get("results", {}).get("bindings", [])
            used.append({"endpoint": ep, "rows": len(rows)})
            parts.append("{ " + values_block(head, rows) + " }")
    parts.append(text[last:])
    return "".join(parts), used
