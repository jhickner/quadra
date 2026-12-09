#include "terms.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const quadra_std_prefixes[][2] = {{"rdf", Q_RDF}, {"rdfs", Q_RDFS}, {"owl", Q_OWL}, {"xsd", Q_XSD}, {"skos", Q_SKOS}, {"prov", Q_PROV},
                                              {"dcterms", Q_DCT}, {"vs", Q_VS}, {"sh", Q_SH}, {"oboInOwl", Q_OBO}, {0, 0}};

static int cmp_len(const void *x, const void *y) {
  const quadra_prefix *a = x, *b = y;
  return a->len < b->len ? 1 : a->len > b->len ? -1 : 0;
}

quadra_prefixes quadra_prefixes_make(quadra_arena *a, const quadra_prefix *pairs, int n) {
  quadra_prefixes p;
  p.v = quadra_alloc(a, sizeof *p.v * (size_t)(n ? n : 1));
  p.n = 0;
  for (int i = 0; i < n; i++) {
    p.v[p.n] = pairs[i];
    p.v[p.n].len = strlen(pairs[i].iri);
    p.n++;
  }
  for (int i = 1; i < p.n; i++) {
    quadra_prefix t = p.v[i];
    int j = i - 1;
    while (j >= 0 && cmp_len(&p.v[j], &t) > 0) {
      p.v[j + 1] = p.v[j];
      j--;
    }
    p.v[j + 1] = t;
  }
  return p;
}

static int local_ok(const char *l) {
  if (!*l) return 0;
  char c = *l;
  if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return 0;
  for (const char *p = l; *p; p++) {
    c = *p;
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || strchr("_.-/:", c))) return 0;
  }
  return l[strlen(l) - 1] != '.';
}

const char *quadra_qname(quadra_arena *a, const quadra_prefixes *p, const char *iri) {
  if (!iri) return 0;
  for (int i = 0; i < p->n; i++) {
    if (!strncmp(iri, p->v[i].iri, p->v[i].len) && strlen(iri) > p->v[i].len) {
      const char *local = iri + p->v[i].len;
      if (local_ok(local)) return quadra_printf(a, "%s:%s", p->v[i].name, local);
    }
  }
  return 0;
}

const char *quadra_prefix_of(const quadra_prefixes *p, const char *iri) {
  for (int i = 0; i < p->n; i++)
    if (!strncmp(iri, p->v[i].iri, p->v[i].len)) return p->v[i].name;
  return 0;
}

const char *quadra_prefix_iri(const quadra_prefixes *p, const char *name) {
  for (int i = p->n; i-- > 0;)
    if (!strcmp(p->v[i].name, name)) return p->v[i].iri;
  return 0;
}

const char *quadra_expand(quadra_arena *a, const quadra_prefixes *p, const char *q) {
  const char *c = strchr(q, ':');
  if (!c) return q;
  char *n = quadra_strndup(a, q, (size_t)(c - q));
  for (int i = 0; i < p->n; i++)
    if (!strcmp(p->v[i].name, n)) return quadra_printf(a, "%s%s", p->v[i].iri, c + 1);
  return q;
}

char *quadra_iri_of(quadra_arena *a, const char *nt) {
  size_t n = nt ? strlen(nt) : 0;
  if (n >= 2 && nt[0] == '<' && nt[n - 1] == '>') return quadra_strndup(a, nt + 1, n - 2);
  return 0;
}

const char *quadra_short(quadra_arena *a, const quadra_prefixes *p, const char *nt) {
  if (!nt) return 0;
  if (nt[0] == '<') {
    const char *q = quadra_qname(a, p, quadra_iri_of(a, nt));
    return q ? q : nt;
  }
  if (nt[0] == '"') {
    qj *t = quadra_term_parse(a, nt);
    const char *dt = qj_gs(t, "datatype");
    if (dt && (!strcmp(dt, Q_XSD "integer") || !strcmp(dt, Q_XSD "decimal") || !strcmp(dt, Q_XSD "boolean") || !strcmp(dt, Q_XSD "double")))
      return qj_gs(t, "value");
    if (dt) {
      const char *q = quadra_qname(a, p, dt);
      return quadra_printf(a, "\"%s\"^^%s", quadra_nt_esc(a, qj_gs(t, "value")), q ? q : quadra_nt_iri(a, dt));
    }
  }
  return nt;
}

char *quadra_nt_esc(quadra_arena *a, const char *s) {
  quadra_buf b = {0};
  for (; *s; s++) {
    switch (*s) {
      case '\\': quadra_buf_put(&b, "\\\\"); break;
      case '"': quadra_buf_put(&b, "\\\""); break;
      case '\n': quadra_buf_put(&b, "\\n"); break;
      case '\r': quadra_buf_put(&b, "\\r"); break;
      case '\t': quadra_buf_put(&b, "\\t"); break;
      default: quadra_buf_putc(&b, *s);
    }
  }
  return quadra_buf_take(&b, a);
}

static void put_utf8(quadra_buf *b, unsigned long cp) {
  char t[4];
  if (cp < 0x80) quadra_buf_putc(b, (char)cp);
  else if (cp < 0x800) {
    t[0] = (char)(0xC0 | cp >> 6);
    t[1] = (char)(0x80 | (cp & 63));
    quadra_buf_putn(b, t, 2);
  } else if (cp < 0x10000) {
    t[0] = (char)(0xE0 | cp >> 12);
    t[1] = (char)(0x80 | (cp >> 6 & 63));
    t[2] = (char)(0x80 | (cp & 63));
    quadra_buf_putn(b, t, 3);
  } else {
    t[0] = (char)(0xF0 | cp >> 18);
    t[1] = (char)(0x80 | (cp >> 12 & 63));
    t[2] = (char)(0x80 | (cp >> 6 & 63));
    t[3] = (char)(0x80 | (cp & 63));
    quadra_buf_putn(b, t, 4);
  }
}

char *quadra_nt_unesc(quadra_arena *a, const char *s, size_t n) {
  if (!memchr(s, '\\', n)) return quadra_strndup(a, s, n);
  quadra_buf b = {0};
  for (size_t i = 0; i < n; i++) {
    if (s[i] == '\\' && i + 1 < n) {
      char c = s[i + 1];
      if (c == 'u' || c == 'U') {
        size_t w = c == 'u' ? 4 : 8;
        if (i + 2 + w <= n) {
          char h[9];
          memcpy(h, s + i + 2, w);
          h[w] = 0;
          put_utf8(&b, strtoul(h, 0, 16));
          i += 1 + w;
          continue;
        }
      }
      quadra_buf_putc(&b, c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c);
      i++;
      continue;
    }
    quadra_buf_putc(&b, s[i]);
  }
  return quadra_buf_take(&b, a);
}

qj *quadra_term_parse(quadra_arena *a, const char *nt) {
  if (!nt || !*nt) return 0;
  qj *t = qj_obj(a);
  size_t n = strlen(nt);
  if (nt[0] == '<') {
    qj_set(t, "type", qj_str(a, "uri"));
    qj_set(t, "value", qj_strn(a, nt + 1, n >= 2 ? n - 2 : 0));
    return t;
  }
  if (nt[0] == '_' && nt[1] == ':') {
    qj_set(t, "type", qj_str(a, "bnode"));
    qj_set(t, "value", qj_str(a, nt + 2));
    return t;
  }
  const char *j = strrchr(nt, '"');
  if (!j || j == nt) j = nt + n;
  qj_set(t, "type", qj_str(a, "literal"));
  qj_set(t, "value", qj_str(a, quadra_nt_unesc(a, nt + 1, (size_t)(j - nt - 1 > 0 ? j - nt - 1 : 0))));
  const char *rest = *j ? j + 1 : j;
  if (rest[0] == '@') qj_set(t, "xml:lang", qj_str(a, rest + 1));
  else if (!strncmp(rest, "^^<", 3)) qj_set(t, "datatype", qj_strn(a, rest + 3, strlen(rest + 3) ? strlen(rest + 3) - 1 : 0));
  return t;
}

const char *quadra_term_value(quadra_arena *a, const char *nt) { return qj_gs(quadra_term_parse(a, nt), "value"); }

char *quadra_nt_iri(quadra_arena *a, const char *iri) { return quadra_printf(a, "<%s>", iri); }

char *quadra_nt_lit(quadra_arena *a, const char *v, const char *dt, const char *lang) {
  char *s = quadra_printf(a, "\"%s\"", quadra_nt_esc(a, v));
  if (lang && *lang) return quadra_printf(a, "%s@%s", s, lang);
  if (dt && *dt && strcmp(dt, Q_XSD "string")) return quadra_printf(a, "%s^^<%s>", s, dt);
  return s;
}

char *quadra_term_from_json(quadra_arena *a, const qj *t) {
  const char *ty = qj_gs(t, "type"), *v = qj_gs(t, "value");
  if (!v) v = "";
  if (ty && !strcmp(ty, "uri")) return quadra_nt_iri(a, v);
  if (ty && !strcmp(ty, "bnode")) return quadra_printf(a, "_:%s", v);
  return quadra_nt_lit(a, v, qj_gs(t, "datatype"), qj_gs(t, "xml:lang"));
}

int quadra_is_iri(const char *s) {
  if (!s || !((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z'))) return 0;
  const char *p = s + 1;
  while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '+' || *p == '.' || *p == '-') p++;
  if (*p != ':') return 0;
  for (p++; *p; p++)
    if ((unsigned char)*p <= ' ' || strchr("<>\"{}|^`\\", *p)) return 0;
  return 1;
}

static int re_int(const char *s) {
  if (*s == '-') s++;
  if (!*s) return 0;
  for (; *s; s++)
    if (*s < '0' || *s > '9') return 0;
  return 1;
}

static int re_dec(const char *s) {
  if (*s == '-') s++;
  const char *d = strchr(s, '.');
  if (!d || d == s || !d[1]) return 0;
  for (const char *p = s; *p; p++)
    if (p != d && (*p < '0' || *p > '9')) return 0;
  return 1;
}

char *quadra_coerce(quadra_arena *a, const qj *v, const char *kind, quadra_err *e) {
  if (v && v->t == QJ_OBJ) return quadra_term_from_json(a, v);
  const char *s;
  char tmp[64];
  if (!v || v->t == QJ_NULL) s = "None";
  else if (v->t == QJ_STR) s = v->str.s;
  else if (v->t == QJ_BOOL) s = v->b ? "True" : "False";
  else if (v->t == QJ_INT) s = (snprintf(tmp, sizeof tmp, "%lld", v->i), tmp);
  else if (v->t == QJ_NUM) s = qj_num_text(tmp, v->d);
  else s = qj_text(a, v);
  s = quadra_strdup(a, s);
  if (!strcmp(kind, "iri")) {
    size_t n = strlen(s);
    if (n >= 2 && s[0] == '<' && s[n - 1] == '>') s = quadra_strndup(a, s + 1, n - 2);
    if (!quadra_is_iri(s)) {
      quadra_fail(e, 400, "not an IRI: %s", s);
      return 0;
    }
    return quadra_nt_iri(a, s);
  }
  if (!strcmp(kind, "integer")) {
    char *end;
    long long n = strtoll(s, &end, 10);
    if (end == s || *end) {
      quadra_fail(e, 400, "invalid literal for int() with base 10: '%s'", s);
      return 0;
    }
    return quadra_nt_lit(a, quadra_printf(a, "%lld", n), Q_XSD "integer", 0);
  }
  if (!strcmp(kind, "boolean"))
    return quadra_nt_lit(a, !strcmp(s, "true") || !strcmp(s, "1") || !strcmp(s, "True") ? "true" : "false", Q_XSD "boolean", 0);
  if (!strcmp(kind, "literal")) {
    if (s[0] == '"' || s[0] == '<') return (char *)s;
    if (re_int(s)) return quadra_nt_lit(a, s, Q_XSD "integer", 0);
    if (re_dec(s)) return quadra_nt_lit(a, s, Q_XSD "decimal", 0);
    if (!strcmp(s, "true") || !strcmp(s, "false")) return quadra_nt_lit(a, s, Q_XSD "boolean", 0);
    if (quadra_is_iri(s) && !strchr(s, ' ') && (quadra_starts(s, "urn:") || quadra_starts(s, "http:") || quadra_starts(s, "https:"))) return quadra_nt_iri(a, s);
    return quadra_nt_lit(a, s, 0, 0);
  }
  return quadra_nt_lit(a, s, 0, 0);
}
