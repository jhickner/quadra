import re

XSD = "http://www.w3.org/2001/XMLSchema#"
RDF = "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
RDFS = "http://www.w3.org/2000/01/rdf-schema#"
OWL = "http://www.w3.org/2002/07/owl#"
SKOS = "http://www.w3.org/2004/02/skos/core#"
PROV = "http://www.w3.org/ns/prov#"
DCT = "http://purl.org/dc/terms/"
VS = "http://www.w3.org/2003/06/sw-vocab-status/ns#"
SH = "http://www.w3.org/ns/shacl#"
OBO = "http://www.geneontology.org/formats/oboInOwl#"

RDF_TYPE = RDF + "type"
STATUS = VS + "term_status"
DEPRECATED = OWL + "deprecated"
REPLACED_BY = DCT + "isReplacedBy"
CONSIDER = OBO + "consider"
DERIVED = PROV + "wasDerivedFrom"

STANDARD = {
    "rdf": RDF, "rdfs": RDFS, "owl": OWL, "xsd": XSD, "skos": SKOS, "prov": PROV,
    "dcterms": DCT, "vs": VS, "sh": SH, "oboInOwl": OBO,
}

_esc = {"\\": "\\\\", '"': '\\"', "\n": "\\n", "\r": "\\r", "\t": "\\t"}


def esc(s):
    return "".join(_esc.get(c, c) for c in s)


def unesc(s):
    out, i = [], 0
    while i < len(s):
        c = s[i]
        if c == "\\" and i + 1 < len(s):
            n = s[i + 1]
            if n in "uU":
                w = 4 if n == "u" else 8
                out.append(chr(int(s[i + 2:i + 2 + w], 16)))
                i += 2 + w
                continue
            out.append({"n": "\n", "r": "\r", "t": "\t"}.get(n, n))
            i += 2
            continue
        out.append(c)
        i += 1
    return "".join(out)


def parse(nt):
    if nt is None or nt == "":
        return None
    if nt[0] == "<":
        return {"type": "uri", "value": nt[1:-1]}
    if nt.startswith("_:"):
        return {"type": "bnode", "value": nt[2:]}
    j = nt.rfind('"')
    t = {"type": "literal", "value": unesc(nt[1:j])}
    rest = nt[j + 1:]
    if rest.startswith("@"):
        t["xml:lang"] = rest[1:]
    elif rest.startswith("^^<"):
        t["datatype"] = rest[3:-1]
    return t


def nt_iri(iri):
    return "<" + iri + ">"


def nt_lit(v, dt=None, lang=None):
    s = '"' + esc(str(v)) + '"'
    if lang:
        return s + "@" + lang
    if dt and dt != XSD + "string":
        return s + "^^<" + dt + ">"
    return s


def from_json(t):
    if t["type"] == "uri":
        return nt_iri(t["value"])
    if t["type"] == "bnode":
        return "_:" + t["value"]
    return nt_lit(t["value"], t.get("datatype"), t.get("xml:lang"))


IRI_RE = re.compile(r"^[a-zA-Z][a-zA-Z0-9+.-]*:[^\s<>\"{}|^`\\]*$")


def is_iri(s):
    return bool(IRI_RE.match(s or ""))


def coerce(v, kind):
    if isinstance(v, dict):
        return from_json(v)
    s = str(v)
    if kind == "iri":
        if s.startswith("<") and s.endswith(">"):
            s = s[1:-1]
        if not is_iri(s):
            raise ValueError(f"not an IRI: {s}")
        return nt_iri(s)
    if kind == "integer":
        return nt_lit(int(s), XSD + "integer")
    if kind == "boolean":
        return nt_lit("true" if s in ("true", "1", "True") else "false", XSD + "boolean")
    if kind == "literal":
        if s.startswith('"') or s.startswith("<"):
            return s
        if re.fullmatch(r"-?\d+", s):
            return nt_lit(s, XSD + "integer")
        if re.fullmatch(r"-?\d+\.\d+", s):
            return nt_lit(s, XSD + "decimal")
        if s in ("true", "false"):
            return nt_lit(s, XSD + "boolean")
        if is_iri(s) and ":" in s and " " not in s and s.split(":", 1)[0] in ("urn", "http", "https"):
            return nt_iri(s)
        return nt_lit(s)
    return nt_lit(s)


class Prefixes:
    def __init__(self, pairs):
        self.pairs = sorted(pairs, key=lambda p: -len(p[1]))
        self.by_name = {n: i for n, i in pairs}

    def qname(self, iri):
        for n, base in self.pairs:
            if iri.startswith(base) and len(iri) > len(base):
                local = iri[len(base):]
                if re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_.\-/:]*", local) and not local.endswith("."):
                    return n + ":" + local
        return None

    def prefix_of(self, iri):
        for n, base in self.pairs:
            if iri.startswith(base):
                return n
        return None

    def expand(self, q):
        if ":" in q:
            n, local = q.split(":", 1)
            if n in self.by_name:
                return self.by_name[n] + local
        return q

    def short(self, nt):
        if nt is None:
            return None
        if nt.startswith("<"):
            q = self.qname(nt[1:-1])
            return q or nt
        if nt.startswith('"'):
            t = parse(nt)
            dt = t.get("datatype")
            if dt in (XSD + "integer", XSD + "decimal", XSD + "boolean", XSD + "double"):
                return t["value"]
            if dt:
                return '"' + esc(t["value"]) + '"^^' + (self.qname(dt) or nt_iri(dt))
            return nt
        return nt


def local_name(iri):
    m = re.search(r"[#/:]([^#/:]+)$", iri)
    return m.group(1) if m else iri


STANDARD_PREFIXES = tuple(STANDARD.values())


def furl(path):
    return "file://" + str(path).replace("\\", "/")
