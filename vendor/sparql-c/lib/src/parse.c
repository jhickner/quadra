#include "internal.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

enum { C_INTEGER, C_DECIMAL, C_DOUBLE, C_BOOLEAN, C_TYPE, C_FIRST, C_REST, C_NIL, C_N };

static const char *const cst_text[C_N] = {XSD "integer", XSD "decimal", XSD "double", XSD "boolean",
                                          RDFNS "type",      RDFNS "first",     RDFNS "rest",      RDFNS "nil"};

#define CTL(X)                                                                                                         \
  X(BASE) X(PREFIX) X(SELECT) X(DISTINCT) X(REDUCED) X(AS) X(CONSTRUCT) X(WHERE) X(DESCRIBE) X(ASK) X(FROM) X(NAMED)   \
  X(GROUP) X(BY) X(HAVING) X(ORDER) X(ASC) X(DESC) X(LIMIT) X(OFFSET) X(VALUES) X(GRAPH) X(SILENT) X(OPTIONAL)         \
  X(SERVICE) X(BIND) X(UNDEF) X(MINUS) X(UNION) X(FILTER) X(NOT) X(IN) X(EXISTS) X(SEPARATOR) X(TRUE) X(FALSE)         \
  X(LOAD) X(CLEAR) X(DROP) X(CREATE) X(ADD) X(MOVE) X(COPY) X(INSERT) X(DELETE) X(WITH)         \
  X(DATA) X(INTO) X(TO) X(USING) X(DEFAULT) X(ALL)

#define BUILTINS(X)                                                                                                    \
  X(STR, 1, 1) X(LANG, 1, 1) X(LANGMATCHES, 2, 2) X(DATATYPE, 1, 1) X(BOUND, 1, 1) X(IRI, 1, 1) X(URI, 1, 1)          \
  X(BNODE, 0, 1) X(RAND, 0, 0) X(ABS, 1, 1) X(CEIL, 1, 1) X(FLOOR, 1, 1) X(ROUND, 1, 1) X(CONCAT, 0, INT_MAX)         \
  X(STRLEN, 1, 1) X(UCASE, 1, 1) X(LCASE, 1, 1) X(ENCODE_FOR_URI, 1, 1) X(CONTAINS, 2, 2) X(STRSTARTS, 2, 2)         \
  X(STRENDS, 2, 2) X(STRBEFORE, 2, 2) X(STRAFTER, 2, 2) X(YEAR, 1, 1) X(MONTH, 1, 1) X(DAY, 1, 1) X(HOURS, 1, 1)      \
  X(MINUTES, 1, 1) X(SECONDS, 1, 1) X(TIMEZONE, 1, 1) X(TZ, 1, 1) X(NOW, 0, 0) X(UUID, 0, 0) X(STRUUID, 0, 0)         \
  X(MD5, 1, 1) X(SHA1, 1, 1) X(SHA256, 1, 1) X(SHA384, 1, 1) X(SHA512, 1, 1) X(COALESCE, 0, INT_MAX) X(IF, 3, 3)     \
  X(STRLANG, 2, 2) X(STRDT, 2, 2) X(SAMETERM, 2, 2) X(ISIRI, 1, 1) X(ISURI, 1, 1) X(ISBLANK, 1, 1)                   \
  X(ISLITERAL, 1, 1) X(ISNUMERIC, 1, 1) X(REGEX, 2, 3) X(SUBSTR, 2, 3) X(REPLACE, 3, 4)

#define AGGS(X) X(COUNT) X(SUM) X(MIN) X(MAX) X(AVG) X(SAMPLE) X(GROUP_CONCAT)

enum {
  K_NONE,
#define X(n) K_##n,
  CTL(X)
#undef X
#define X(n, lo, hi) K_##n,
  BUILTINS(X)
#undef X
#define X(n) K_##n,
  AGGS(X)
#undef X
  K_A,
  K_N
};

static const char *const kwname[K_N] = {
    "",
#define X(n) #n,
    CTL(X)
#undef X
#define X(n, lo, hi) #n,
    BUILTINS(X)
#undef X
#define X(n) #n,
    AGGS(X)
#undef X
    "a"};

typedef struct {
  int kw, op, min, max;
} bidef;

static const bidef builtins[] = {
#define X(n, lo, hi) {K_##n, SP_F_##n, lo, hi},
    BUILTINS(X)
#undef X
};

enum { T_EOF, T_IRI, T_PN, T_BN, T_VAR, T_LANG, T_INT, T_DEC, T_DBL, T_STR, T_KW, T_P };
enum { P_OR = 0x100, P_AND, P_NE, P_LE, P_GE, P_DT };

typedef struct {
  int kind, code, signd, line, col, off, end;
  char *s, *s2;
  int sn, s2n;
} tok;

typedef struct {
  const char **a;
  int *val, *tab;
  int n, cap, tcap;
} vset;

typedef struct {
  const char *q;
  int qn;
  tok *t;
  int nt, ct, i;
  int rc;
  int eline, ecol;
  char emsg[512];
  sp_arena *ar;
  int accept;
  sp_prefix *px;
  int npx, cpx;
  const char *base;
  const char *cst[C_N];
  vset bn[2];
  int bndom, block, nblock, ngen, opidx;
  int aggok, hasagg, innest, depth;
  int lpos, lline, lcol;
} ps;

static void perr(ps *p, int line, int col, const char *fmt, ...) {
  if (p->rc != SP_OK) return;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(p->emsg, sizeof p->emsg, fmt, ap);
  va_end(ap);
  p->eline = line;
  p->ecol = col;
  p->rc = SP_ERROR;
}

static void oom(ps *p) {
  if (p->rc == SP_OK) p->rc = SP_NOMEM;
}

static void *ar_alloc(ps *p, size_t n) {
  void *r = sp_ar_alloc(p->ar, n);
  if (!r) oom(p);
  return r;
}

static char *ar_dup(ps *p, const char *s, int n) {
  char *d = ar_alloc(p, (size_t)n + 1);
  if (d && n > 0) memcpy(d, s, (size_t)n);
  return d;
}

static const char *cst(ps *p, int id) {
  if (!p->cst[id]) p->cst[id] = ar_dup(p, cst_text[id], (int)strlen(cst_text[id]));
  return p->cst[id];
}

static void locate(ps *p, int pos, int *line, int *col) {
  while (p->lpos < pos) {
    unsigned char b = (unsigned char)p->q[p->lpos++];
    if (b == '\n') p->lline++, p->lcol = 1;
    else if ((b & 0xC0) != 0x80) p->lcol++;
  }
  *line = p->lline;
  *col = p->lcol;
}

static void lerr(ps *p, int pos, const char *fmt, ...) {
  if (p->rc != SP_OK) return;
  int line, col;
  locate(p, pos, &line, &col);
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(p->emsg, sizeof p->emsg, fmt, ap);
  va_end(ap);
  p->eline = line;
  p->ecol = col;
  p->rc = SP_ERROR;
}

static int is_digit(uint32_t c) { return c >= '0' && c <= '9'; }

static int hexval(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static int is_base(uint32_t c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0xC0 && c <= 0xD6) || (c >= 0xD8 && c <= 0xF6) ||
         (c >= 0xF8 && c <= 0x2FF) || (c >= 0x370 && c <= 0x37D) || (c >= 0x37F && c <= 0x1FFF) ||
         (c >= 0x200C && c <= 0x200D) || (c >= 0x2070 && c <= 0x218F) || (c >= 0x2C00 && c <= 0x2FEF) ||
         (c >= 0x3001 && c <= 0xD7FF) || (c >= 0xF900 && c <= 0xFDCF) || (c >= 0xFDF0 && c <= 0xFFFD) ||
         (c >= 0x10000 && c <= 0xEFFFF);
}

static int is_u(uint32_t c) { return is_base(c) || c == '_'; }

static int is_vc(uint32_t c) {
  return is_u(c) || is_digit(c) || c == 0xB7 || (c >= 0x300 && c <= 0x36F) || (c >= 0x203F && c <= 0x2040);
}

static int is_pc(uint32_t c) { return is_vc(c) || c == '-'; }

static int dec(const char *s, int n, int i, uint32_t *c) {
  if (i >= n) return 0;
  return sp_utf8_decode((const unsigned char *)s + i, n - i, c);
}

static tok *newtok(ps *p) {
  if (p->nt == p->ct) {
    int cap = p->ct ? p->ct * 2 : 256;
    tok *t = p->ar->al->realloc(p->t, (size_t)cap * sizeof *t);
    if (!t) {
      oom(p);
      return 0;
    }
    p->t = t;
    p->ct = cap;
  }
  tok *t = &p->t[p->nt++];
  memset(t, 0, sizeof *t);
  return t;
}

static int esc_cp(ps *p, int j, int *adv, uint32_t *cp) {
  int cnt = p->q[j + 1] == 'u' ? 4 : 8;
  uint32_t v = 0;
  for (int k = 0; k < cnt; k++) {
    int h = j + 2 + k < p->qn ? hexval(p->q[j + 2 + k]) : -1;
    if (h < 0) {
      lerr(p, j, "incomplete \\%c escape", p->q[j + 1]);
      return 0;
    }
    v = (v << 4) | (uint32_t)h;
  }
  if (v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) {
    lerr(p, j, "escape denotes an invalid code point");
    return 0;
  }
  *cp = v;
  *adv = 2 + cnt;
  return 1;
}

static int lex_iri(ps *p, tok *t, int i) {
  const char *s = p->q;
  int n = p->qn, j = i + 1;
  while (j < n && s[j] != '>') {
    unsigned char c = (unsigned char)s[j];
    if (c <= 0x20 || strchr("<\"{}|^`", c)) return 0;
    j++;
  }
  if (j >= n) return 0;
  char *buf = ar_alloc(p, (size_t)(j - i));
  if (!buf) return -1;
  int o = 0;
  for (int k = i + 1; k < j;) {
    if (s[k] != '\\') {
      buf[o++] = s[k++];
      continue;
    }
    uint32_t cp;
    int a;
    if (k + 1 >= j || (s[k + 1] != 'u' && s[k + 1] != 'U')) {
      lerr(p, k, "invalid escape in IRI");
      return -1;
    }
    if (!esc_cp(p, k, &a, &cp)) return -1;
    if (cp <= 0x20 || (cp < 0x80 && strchr("<>\"{}|^`\\", (int)cp))) {
      lerr(p, k, "character not allowed in IRI");
      return -1;
    }
    o += sp_utf8_encode(cp, buf + o);
    k += a;
  }
  t->kind = T_IRI;
  t->s = buf;
  t->sn = o;
  return j + 1;
}

static int lex_str(ps *p, tok *t, int i) {
  const char *s = p->q;
  int n = p->qn;
  char q = s[i];
  int lng = i + 2 < n && s[i + 1] == q && s[i + 2] == q;
  int cs = i + (lng ? 3 : 1), j = cs;
  for (;;) {
    if (j >= n) {
      lerr(p, i, "unterminated string literal");
      return -1;
    }
    char c = s[j];
    if (c == q && (!lng || (j + 2 < n && s[j + 1] == q && s[j + 2] == q))) break;
    if (!lng && (c == '\n' || c == '\r')) {
      lerr(p, i, "newline in string literal");
      return -1;
    }
    if (c == '\\') {
      if (j + 1 >= n) {
        lerr(p, i, "unterminated string literal");
        return -1;
      }
      j++;
    }
    j++;
  }
  char *buf = ar_alloc(p, (size_t)(j - cs) + 1);
  if (!buf) return -1;
  int o = 0;
  for (int k = cs; k < j;) {
    if (s[k] != '\\') {
      buf[o++] = s[k++];
      continue;
    }
    char e = s[k + 1];
    const char *m = strchr("tbnrf\"'\\", e);
    if (e && m) {
      buf[o++] = "\t\b\n\r\f\"'\\"[m - "tbnrf\"'\\"];
      k += 2;
    } else if (e == 'u' || e == 'U') {
      uint32_t cp;
      int a;
      if (!esc_cp(p, k, &a, &cp)) return -1;
      o += sp_utf8_encode(cp, buf + o);
      k += a;
    } else {
      lerr(p, k, "invalid escape in string literal");
      return -1;
    }
  }
  t->kind = T_STR;
  t->s = buf;
  t->sn = o;
  return j + (lng ? 3 : 1);
}

static int digits(const char *s, int n, int i) {
  int k = i;
  while (k < n && s[k] >= '0' && s[k] <= '9') k++;
  return k - i;
}

static int lex_num(ps *p, tok *t, int i) {
  const char *s = p->q;
  int n = p->qn, j = i, sg = 0;
  if (s[j] == '+' || s[j] == '-') j++, sg = 1;
  int m1 = digits(s, n, j), k = j + m1, m2 = 0, dot = 0;
  if (k < n && s[k] == '.') {
    m2 = digits(s, n, k + 1);
    if (m2 > 0 || m1 > 0) dot = 1, k += 1 + m2;
  }
  if (!m1 && !(dot && m2)) return 0;
  int kind = dot && m2 ? T_DEC : T_INT, end = k;
  if (k < n && (s[k] == 'e' || s[k] == 'E')) {
    int e = k + 1;
    if (e < n && (s[e] == '+' || s[e] == '-')) e++;
    int m3 = digits(s, n, e);
    if (m3) kind = T_DBL, end = e + m3;
  }
  if (kind == T_INT && dot) end = j + m1;
  if (kind == T_DEC && m1 == 0 && !m2) return 0;
  t->kind = kind;
  t->signd = sg;
  t->s = ar_dup(p, s + i, end - i);
  t->sn = end - i;
  return t->s ? end : -1;
}

static int is_esc(int c) { return c > 0 && strchr("_~.-!$&'()*+,;=/?#@%", c) != 0; }

static int lex_local(ps *p, tok *t, int k) {
  const char *s = p->q;
  int n = p->qn, j = k, good = k, first = 1;
  for (;;) {
    uint32_t c;
    int l = dec(s, n, j, &c), st = 0, a = l;
    if (!l) break;
    if (c == '%') {
      if (j + 2 < n && hexval(s[j + 1]) >= 0 && hexval(s[j + 2]) >= 0) st = 1, a = 3;
    } else if (c == '\\') {
      if (j + 1 < n && is_esc((unsigned char)s[j + 1])) st = 1, a = 2;
    } else if (c == ':' || is_u(c) || is_digit(c)) {
      st = 1;
    } else if (!first && c == '.') {
      st = 2;
    } else if (!first && is_pc(c)) {
      st = 1;
    }
    if (!st) break;
    j += a;
    if (st == 1) good = j;
    first = 0;
  }
  char *buf = ar_alloc(p, (size_t)(good - k) + 1);
  if (!buf) return -1;
  int o = 0;
  for (int x = k; x < good;) {
    if (s[x] == '\\') x++;
    else if (s[x] == '%') {
      memcpy(buf + o, s + x, 3);
      o += 3;
      x += 3;
      continue;
    }
    buf[o++] = s[x++];
  }
  t->s2 = buf;
  t->s2n = o;
  return good;
}

static int lex_word(ps *p, tok *t, int i) {
  const char *s = p->q;
  int n = p->qn;
  uint32_t c;
  int pe = i, j = i, l = dec(s, n, i, &c);
  if (s[i] == '_') {
    if (i + 1 >= n || s[i + 1] != ':') {
      lerr(p, i, "unexpected '_'");
      return -1;
    }
    j = i + 2;
    int good = j, first = 1;
    for (;;) {
      l = dec(s, n, j, &c);
      if (!l) break;
      if (first ? !(is_u(c) || is_digit(c)) : !(is_pc(c) || c == '.')) break;
      j += l;
      if (c != '.') good = j;
      first = 0;
    }
    if (good == i + 2) {
      lerr(p, i, "empty blank node label");
      return -1;
    }
    t->kind = T_BN;
    t->s = ar_dup(p, s + i + 2, good - i - 2);
    return t->s ? good : -1;
  }
  if (s[i] != ':') {
    if (!l || !is_base(c)) return 0;
    j = pe = i + l;
    for (;;) {
      l = dec(s, n, j, &c);
      if (!l) break;
      if (is_pc(c)) j += l, pe = j;
      else if (c == '.') j += l;
      else break;
    }
  }
  if (pe < n && s[pe] == ':') {
    t->kind = T_PN;
    t->s = ar_dup(p, s + i, pe - i);
    if (!t->s) return -1;
    return lex_local(p, t, pe + 1);
  }
  int e = i;
  while (e < n && ((s[e] >= 'A' && s[e] <= 'Z') || (s[e] >= 'a' && s[e] <= 'z') || (s[e] >= '0' && s[e] <= '9') ||
                   s[e] == '_'))
    e++;
  if (e == i || !((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z'))) return 0;
  t->kind = T_KW;
  if (e - i == 1 && s[i] == 'a') {
    t->code = K_A;
    return e;
  }
  for (int k = 1; k < K_A; k++) {
    const char *w = kwname[k];
    int wl = (int)strlen(w), x = 0;
    if (wl != e - i) continue;
    while (x < wl && (s[i + x] | 0x20) == (w[x] | 0x20)) x++;
    if (x == wl) {
      t->code = k;
      return e;
    }
  }
  lerr(p, i, "unknown keyword '%.*s'", e - i, s + i);
  return -1;
}

static int lex_var(ps *p, tok *t, int i) {
  const char *s = p->q;
  int n = p->qn, j = i + 1;
  uint32_t c;
  int l = dec(s, n, j, &c);
  if (!l || !is_vc(c)) return 0;
  while (l && is_vc(c)) {
    j += l;
    l = dec(s, n, j, &c);
  }
  t->kind = T_VAR;
  t->s = ar_dup(p, s + i + 1, j - i - 1);
  return t->s ? j : -1;
}

static int lex_lang(ps *p, tok *t, int i) {
  const char *s = p->q;
  int n = p->qn, j = i + 1;
  int a = 0;
  while (j < n && ((s[j] | 0x20) >= 'a' && (s[j] | 0x20) <= 'z')) j++, a++;
  if (!a) return 0;
  for (;;) {
    int k = j + 1, m = 0;
    if (j >= n || s[j] != '-') break;
    while (k < n && (((s[k] | 0x20) >= 'a' && (s[k] | 0x20) <= 'z') || is_digit((unsigned char)s[k]))) k++, m++;
    if (!m) break;
    j = k;
  }
  t->kind = T_LANG;
  t->s = ar_dup(p, s + i + 1, j - i - 1);
  return t->s ? j : -1;
}

static int lex_punct(tok *t, const char *s, int n, int i) {
  int c = (unsigned char)s[i], d = i + 1 < n ? (unsigned char)s[i + 1] : 0, code = c, len = 1;
  if (c == '|' && d == '|') code = P_OR, len = 2;
  else if (c == '&' && d == '&') code = P_AND, len = 2;
  else if (c == '!' && d == '=') code = P_NE, len = 2;
  else if (c == '<' && d == '=') code = P_LE, len = 2;
  else if (c == '>' && d == '=') code = P_GE, len = 2;
  else if (c == '^' && d == '^') code = P_DT, len = 2;
  else if (!strchr("{}()[].,;*/+-?|^!=<>", c)) return 0;
  t->kind = T_P;
  t->code = code;
  return i + len;
}

static int lex(ps *p) {
  const char *s = p->q;
  int n = p->qn, i = 0;
  for (int k = 0; k < n;) {
    uint32_t c;
    int l = dec(s, n, k, &c);
    if (!l) {
      lerr(p, k, "invalid UTF-8");
      return p->rc;
    }
    k += l;
  }
  for (;;) {
    while (i < n) {
      char c = s[i];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') i++;
      else if (c == '#')
        while (i < n && s[i] != '\n' && s[i] != '\r') i++;
      else break;
    }
    tok *t = newtok(p);
    if (!t) return p->rc;
    t->off = i;
    locate(p, i, &t->line, &t->col);
    if (i >= n) {
      t->kind = T_EOF;
      t->end = i;
      return SP_OK;
    }
    int e = 0;
    unsigned char c = (unsigned char)s[i];
    if (c == '<') e = lex_iri(p, t, i);
    else if (c == '"' || c == '\'') e = lex_str(p, t, i);
    else if (c == '?' || c == '$') e = lex_var(p, t, i);
    else if (c == '@') e = lex_lang(p, t, i);
    else if (c == '.' || (c >= '0' && c <= '9')) e = lex_num(p, t, i);
    else if (c == '+' || c == '-') e = lex_num(p, t, i);
    else e = lex_word(p, t, i);
    if (e == 0) e = lex_punct(t, s, n, i);
    if (e < 0 || p->rc != SP_OK) return p->rc ? p->rc : SP_NOMEM;
    if (e == 0) {
      lerr(p, i, "unexpected character");
      return p->rc;
    }
    t->end = e;
    i = e;
  }
}

static tok *cur(ps *p) { return &p->t[p->i]; }

static tok *at1(ps *p) { return p->t[p->i].kind == T_EOF ? &p->t[p->i] : &p->t[p->i + 1]; }

static void adv(ps *p) {
  if (p->t[p->i].kind != T_EOF) p->i++;
}

static int isp(const tok *t, int c) { return t->kind == T_P && t->code == c; }

static int iskw(const tok *t, int k) { return t->kind == T_KW && t->code == k; }

static void unexpected(ps *p, const char *what) {
  const tok *t = cur(p);
  if (t->kind == T_EOF) {
    perr(p, t->line, t->col, "expected %s, found end of query", what);
    return;
  }
  int l = t->end - t->off;
  if (l > 32) {
    l = 32;
    while (l > 0 && (p->q[t->off + l] & 0xC0) == 0x80) l--;
  }
  perr(p, t->line, t->col, "expected %s, found '%.*s'", what, l, p->q + t->off);
}

static int acc_p(ps *p, int c) {
  if (!isp(cur(p), c)) return 0;
  adv(p);
  return 1;
}

static int acc_kw(ps *p, int k) {
  if (!iskw(cur(p), k)) return 0;
  adv(p);
  return 1;
}

static int exp_p(ps *p, int c) {
  if (acc_p(p, c)) return 1;
  char w[4] = {'\'', (char)c, '\'', 0};
  unexpected(p, w);
  return 0;
}

static int exp_kw(ps *p, int k) {
  if (acc_kw(p, k)) return 1;
  unexpected(p, kwname[k]);
  return 0;
}

static sp_node *mkat(ps *p, int type, int line, int col) {
  sp_node *n = sp_ar_node(p->ar, type, line, col);
  if (!n) oom(p);
  return n;
}

static sp_node *mk(ps *p, int type, const tok *t) { return mkat(p, type, t->line, t->col); }

static int add(ps *p, sp_node *parent, sp_node *kid) {
  if (!parent || !kid) return 0;
  int n = parent->nkids;
  if (n == 0 || (n >= 4 && (n & (n - 1)) == 0)) {
    int cap = n == 0 ? 4 : 2 * n;
    sp_node **k = ar_alloc(p, sizeof *k * (size_t)cap);
    if (!k) return 0;
    if (n) memcpy(k, parent->kids, sizeof *k * (size_t)n);
    parent->kids = k;
  }
  parent->kids[parent->nkids++] = kid;
  return 1;
}

static sp_node *clone(ps *p, const sp_node *n) {
  sp_node *c = ar_alloc(p, sizeof *c);
  if (!c) return 0;
  *c = *n;
  c->kids = 0;
  c->nkids = 0;
  for (int i = 0; i < n->nkids; i++)
    if (!add(p, c, clone(p, n->kids[i]))) return 0;
  return c;
}

static sp_node *mk_iri(ps *p, const tok *t, const char *s) {
  if (!s) return 0;
  sp_node *n = mk(p, SP_N_IRI, t);
  if (!n) return 0;
  n->s = (char *)s;
  n->sn = (int)strlen(s);
  return n;
}

static sp_node *mk_list(ps *p, const tok *t) { return mk(p, SP_N_LIST, t); }

static sp_node *bin(ps *p, int type, const tok *t, sp_node *l, sp_node *r) {
  if (!l || !r) return 0;
  sp_node *n = mk(p, type, t);
  if (!add(p, n, l) || !add(p, n, r)) return 0;
  return n;
}

static char *resolve(ps *p, const tok *t) {
  if (sp_iri_check(t->s, t->sn, 1)) return ar_dup(p, t->s, t->sn);
  if (!p->base) {
    perr(p, t->line, t->col, "relative IRI <%s> and no base IRI is set", t->s);
    return 0;
  }
  int on = 0;
  char *o = sp_iri_resolve(p->ar->al, p->base, (int)strlen(p->base), t->s, t->sn, &on);
  if (!o) {
    if (on < 0) oom(p);
    else perr(p, t->line, t->col, "invalid IRI <%s>", t->s);
    return 0;
  }
  char *d = ar_dup(p, o, on);
  p->ar->al->free(o);
  return d;
}

static char *expand(ps *p, const tok *t) {
  const char *ns = 0;
  int i = p->npx - 1;
  while (i >= 0 && strcmp(p->px[i].name, t->s)) i--;
  if (i >= 0 && !(ns = p->px[i].iri)) {
    perr(p, t->line, t->col, "prefix '%s:' is not predefined: %s", t->s, p->px[i].note ? p->px[i].note : "it is reserved");
    return 0;
  }
  if (!ns) {
    perr(p, t->line, t->col, "undeclared prefix '%s:'", t->s);
    return 0;
  }
  int nl = (int)strlen(ns);
  char *d = ar_alloc(p, (size_t)nl + (size_t)t->s2n + 1);
  if (!d) return 0;
  memcpy(d, ns, (size_t)nl);
  memcpy(d + nl, t->s2, (size_t)t->s2n);
  if (!sp_iri_check(d, nl + t->s2n, 1)) {
    perr(p, t->line, t->col, "prefixed name expands to an invalid IRI <%s>", d);
    return 0;
  }
  return d;
}

static char *iri_str(ps *p) {
  tok *t = cur(p);
  char *s = 0;
  if (t->kind == T_IRI) s = resolve(p, t);
  else if (t->kind == T_PN) s = expand(p, t);
  else unexpected(p, "IRI");
  if (s) adv(p);
  return s;
}

static sp_node *parse_iri(ps *p) {
  tok *t = cur(p);
  return mk_iri(p, t, iri_str(p));
}

static sp_node *parse_var(ps *p) {
  tok *t = cur(p);
  if (t->kind != T_VAR) {
    unexpected(p, "variable");
    return 0;
  }
  sp_node *n = mk(p, SP_N_VAR, t);
  if (!n) return 0;
  n->s = t->s;
  n->sn = (int)strlen(t->s);
  adv(p);
  return n;
}

static sp_node *parse_varoriri(ps *p) {
  if (cur(p)->kind == T_VAR) return parse_var(p);
  if (cur(p)->kind == T_IRI || cur(p)->kind == T_PN) return parse_iri(p);
  unexpected(p, "variable or IRI");
  return 0;
}

static sp_node *parse_numeric(ps *p) {
  tok *t = cur(p);
  sp_node *n = mk(p, SP_N_LIT, t);
  if (!n) return 0;
  n->s = t->s;
  n->sn = t->sn;
  n->dt = (char *)cst(p, t->kind == T_INT ? C_INTEGER : t->kind == T_DEC ? C_DECIMAL : C_DOUBLE);
  if (!n->dt) return 0;
  adv(p);
  return n;
}

static sp_node *parse_boolean(ps *p) {
  tok *t = cur(p);
  sp_node *n = mk(p, SP_N_LIT, t);
  if (!n) return 0;
  int v = t->code == K_TRUE;
  n->s = ar_dup(p, v ? "true" : "false", v ? 4 : 5);
  n->sn = v ? 4 : 5;
  n->dt = (char *)cst(p, C_BOOLEAN);
  if (!n->s || !n->dt) return 0;
  adv(p);
  return n;
}

static sp_node *parse_rdfliteral(ps *p) {
  tok *t = cur(p);
  sp_node *n = mk(p, SP_N_LIT, t);
  if (!n) return 0;
  n->s = t->s;
  n->sn = t->sn;
  adv(p);
  if (cur(p)->kind == T_LANG) {
    n->lang = cur(p)->s;
    adv(p);
  } else if (isp(cur(p), P_DT)) {
    adv(p);
    n->dt = iri_str(p);
    if (!n->dt) return 0;
  }
  return n;
}

static sp_node *gen_bnode(ps *p, const tok *t) {
  char b[32];
  snprintf(b, sizeof b, "!%d", ++p->ngen);
  sp_node *n = mk(p, SP_N_BNODE, t);
  if (!n) return 0;
  n->s = ar_dup(p, b, (int)strlen(b));
  if (!n->s) return 0;
  n->sn = (int)strlen(n->s);
  n->flags = SP_NF_GENERATED;
  return n;
}

static int vs_find(const vset *s, const char *n);
static int vs_put(ps *p, vset *s, const char *n, int val);

static int bn_use(ps *p, const tok *t) {
  if (p->bndom == 2) return 1;
  int dom = p->bndom, blk = dom ? p->opidx : p->block;
  int i = vs_find(&p->bn[dom], t->s);
  if (i < 0) return vs_put(p, &p->bn[dom], t->s, blk);
  if (p->bn[dom].val[i] == blk) return 1;
  perr(p, t->line, t->col, "blank node label _:%s is used in more than one %s", t->s,
       dom ? "update operation" : "basic graph pattern");
  return 0;
}

static sp_node *parse_term(ps *p) {
  tok *t = cur(p);
  switch (t->kind) {
  case T_VAR: return parse_var(p);
  case T_IRI:
  case T_PN: return parse_iri(p);
  case T_STR: return parse_rdfliteral(p);
  case T_INT:
  case T_DEC:
  case T_DBL: return parse_numeric(p);
  case T_BN: {
    if (!bn_use(p, t)) return 0;
    sp_node *n = mk(p, SP_N_BNODE, t);
    if (!n) return 0;
    n->s = t->s;
    n->sn = (int)strlen(t->s);
    adv(p);
    return n;
  }
  case T_KW:
    if (t->code == K_TRUE || t->code == K_FALSE) return parse_boolean(p);
    break;
  case T_P:
    if (isp(t, '[') && isp(at1(p), ']')) {
      sp_node *n = gen_bnode(p, t);
      adv(p);
      adv(p);
      return n;
    }
    if (isp(t, '(') && isp(at1(p), ')')) {
      sp_node *n = mk_iri(p, t, cst(p, C_NIL));
      adv(p);
      adv(p);
      return n;
    }
    break;
  default: break;
  }
  unexpected(p, "RDF term or variable");
  return 0;
}

static sp_node *parse_expr_(ps *p);
static sp_node *parse_unary_(ps *p);
static sp_node *parse_group_(ps *p);
static sp_node *parse_path_(ps *p);
static int object_(ps *p, sp_node *blk, sp_node *s, sp_node *pr, int pth);

static int enter(ps *p) {
  if (++p->depth <= 256) return 1;
  perr(p, cur(p)->line, cur(p)->col, "nesting is too deep");
  return 0;
}

static sp_node *parse_expr(ps *p) {
  sp_node *n = enter(p) ? parse_expr_(p) : 0;
  p->depth--;
  return n;
}

static sp_node *parse_unary(ps *p) {
  sp_node *n = enter(p) ? parse_unary_(p) : 0;
  p->depth--;
  return n;
}

static sp_node *parse_group(ps *p) {
  sp_node *n = enter(p) ? parse_group_(p) : 0;
  p->depth--;
  return n;
}

static sp_node *parse_path(ps *p) {
  sp_node *n = enter(p) ? parse_path_(p) : 0;
  p->depth--;
  return n;
}

static int object(ps *p, sp_node *blk, sp_node *s, sp_node *pr, int pth) {
  int r = enter(p) && object_(p, blk, s, pr, pth);
  p->depth--;
  return r;
}

static int starts_triples(const tok *t) {
  switch (t->kind) {
  case T_VAR:
  case T_IRI:
  case T_PN:
  case T_BN:
  case T_STR:
  case T_INT:
  case T_DEC:
  case T_DBL: return 1;
  case T_KW: return t->code == K_TRUE || t->code == K_FALSE;
  case T_P: return t->code == '[' || t->code == '(';
  default: return 0;
  }
}

static int starts_verb(const tok *t, int pth) {
  if (t->kind == T_VAR || t->kind == T_IRI || t->kind == T_PN || iskw(t, K_A)) return 1;
  return pth && (isp(t, '^') || isp(t, '!') || isp(t, '('));
}

static sp_node *parse_path(ps *p);

static sp_node *path_iri_or_a(ps *p) {
  tok *t = cur(p);
  if (iskw(t, K_A)) {
    adv(p);
    return mk_iri(p, t, cst(p, C_TYPE));
  }
  return parse_iri(p);
}

static sp_node *path_one(ps *p) {
  tok *t = cur(p);
  if (acc_p(p, '^')) {
    sp_node *n = mk(p, SP_N_PATH_INV, t);
    return add(p, n, path_iri_or_a(p)) ? n : 0;
  }
  return path_iri_or_a(p);
}

static sp_node *path_primary(ps *p) {
  tok *t = cur(p);
  if (t->kind == T_IRI || t->kind == T_PN || iskw(t, K_A)) return path_iri_or_a(p);
  if (acc_p(p, '!')) {
    sp_node *n = mk(p, SP_N_PATH_NPS, t);
    if (!n) return 0;
    if (acc_p(p, '(')) {
      if (!isp(cur(p), ')')) {
        do {
          if (!add(p, n, path_one(p))) return 0;
        } while (acc_p(p, '|'));
      }
      return exp_p(p, ')') ? n : 0;
    }
    return add(p, n, path_one(p)) ? n : 0;
  }
  if (acc_p(p, '(')) {
    sp_node *n = parse_path(p);
    return n && exp_p(p, ')') ? n : 0;
  }
  unexpected(p, "property path");
  return 0;
}

static sp_node *path_elt(ps *p) {
  sp_node *e = path_primary(p);
  tok *t = cur(p);
  int ty = isp(t, '*') ? SP_N_PATH_ZOM : isp(t, '+') ? SP_N_PATH_OOM : isp(t, '?') ? SP_N_PATH_ZOO : 0;
  if (!e || !ty) return e;
  adv(p);
  sp_node *n = mk(p, ty, t);
  return add(p, n, e) ? n : 0;
}

static sp_node *path_eltinv(ps *p) {
  tok *t = cur(p);
  if (acc_p(p, '^')) {
    sp_node *n = mk(p, SP_N_PATH_INV, t);
    return add(p, n, path_elt(p)) ? n : 0;
  }
  return path_elt(p);
}

static sp_node *path_seq(ps *p) {
  tok *t = cur(p);
  sp_node *f = path_eltinv(p);
  if (!f || !isp(cur(p), '/')) return f;
  sp_node *n = mk(p, SP_N_PATH_SEQ, t);
  if (!add(p, n, f)) return 0;
  while (acc_p(p, '/'))
    if (!add(p, n, path_eltinv(p))) return 0;
  return n;
}

static sp_node *parse_path_(ps *p) {
  tok *t = cur(p);
  sp_node *f = path_seq(p);
  if (!f || !isp(cur(p), '|')) return f;
  sp_node *n = mk(p, SP_N_PATH_ALT, t);
  if (!add(p, n, f)) return 0;
  while (acc_p(p, '|'))
    if (!add(p, n, path_seq(p))) return 0;
  return n;
}

static int emit(ps *p, sp_node *blk, sp_node *s, sp_node *pr, sp_node *o) {
  if (!s || !pr || !o) return 0;
  sp_node *t = mkat(p, SP_N_TRIPLE, s->line, s->col);
  if (!t || !add(p, t, clone(p, s)) || !add(p, t, clone(p, pr)) || !add(p, t, o)) return 0;
  return add(p, blk, t);
}

static int pl(ps *p, sp_node *blk, sp_node *s, int pth);

static int collection(ps *p, sp_node *blk, sp_node *head, int pth);

static int object_(ps *p, sp_node *blk, sp_node *s, sp_node *pr, int pth) {
  tok *t = cur(p);
  sp_node *o;
  if (isp(t, '[') && !isp(at1(p), ']')) {
    o = gen_bnode(p, t);
    adv(p);
    return emit(p, blk, s, pr, o) && pl(p, blk, o, pth) && exp_p(p, ']');
  }
  if (isp(t, '(') && !isp(at1(p), ')')) {
    o = gen_bnode(p, t);
    return emit(p, blk, s, pr, o) && collection(p, blk, o, pth);
  }
  return emit(p, blk, s, pr, parse_term(p));
}

static int collection(ps *p, sp_node *blk, sp_node *head, int pth) {
  tok *open = cur(p);
  adv(p);
  sp_node *cell = head;
  for (;;) {
    if (!object(p, blk, cell, mk_iri(p, open, cst(p, C_FIRST)), pth)) return 0;
    if (acc_p(p, ')')) return emit(p, blk, cell, mk_iri(p, open, cst(p, C_REST)), mk_iri(p, open, cst(p, C_NIL)));
    sp_node *nx = gen_bnode(p, open);
    if (!emit(p, blk, cell, mk_iri(p, open, cst(p, C_REST)), nx)) return 0;
    cell = nx;
  }
}

static sp_node *parse_verb(ps *p, int pth) {
  tok *t = cur(p);
  if (t->kind == T_VAR) return parse_var(p);
  if (pth) return parse_path(p);
  if (iskw(t, K_A)) {
    adv(p);
    return mk_iri(p, t, cst(p, C_TYPE));
  }
  return parse_iri(p);
}

static int verb_objects(ps *p, sp_node *blk, sp_node *s, int pth) {
  sp_node *pr = parse_verb(p, pth);
  if (!pr) return 0;
  do {
    if (!object(p, blk, s, pr, pth)) return 0;
  } while (acc_p(p, ','));
  return 1;
}

static int pl(ps *p, sp_node *blk, sp_node *s, int pth) {
  if (!verb_objects(p, blk, s, pth)) return 0;
  while (acc_p(p, ';'))
    if (starts_verb(cur(p), pth) && !verb_objects(p, blk, s, pth)) return 0;
  return 1;
}

static int parse_tss(ps *p, sp_node *blk, int pth) {
  tok *t = cur(p);
  sp_node *s;
  if (isp(t, '[') && !isp(at1(p), ']')) {
    s = gen_bnode(p, t);
    adv(p);
    if (!s || !pl(p, blk, s, pth) || !exp_p(p, ']')) return 0;
    return starts_verb(cur(p), pth) ? pl(p, blk, s, pth) : 1;
  }
  if (isp(t, '(') && !isp(at1(p), ')')) {
    s = gen_bnode(p, t);
    if (!s || !collection(p, blk, s, pth)) return 0;
    return starts_verb(cur(p), pth) ? pl(p, blk, s, pth) : 1;
  }
  s = parse_term(p);
  return s && pl(p, blk, s, pth);
}

static int parse_tblock(ps *p, sp_node *blk, int pth) {
  for (;;) {
    if (!parse_tss(p, blk, pth)) return 0;
    if (!acc_p(p, '.')) {
      if (starts_triples(cur(p))) {
        unexpected(p, "'.'");
        return 0;
      }
      return 1;
    }
    if (!starts_triples(cur(p))) return 1;
  }
}

static unsigned vs_hash(const char *s) {
  unsigned h = 2166136261u;
  while (*s) h = (h ^ (unsigned char)*s++) * 16777619u;
  return h;
}

static int vs_find(const vset *s, const char *n) {
  if (!s->tcap) return -1;
  unsigned m = (unsigned)s->tcap - 1;
  for (unsigned h = vs_hash(n) & m; s->tab[h]; h = (h + 1) & m)
    if (!strcmp(s->a[s->tab[h] - 1], n)) return s->tab[h] - 1;
  return -1;
}

static int vs_has(const vset *s, const char *n) { return vs_find(s, n) >= 0; }

static int vs_put(ps *p, vset *s, const char *n, int val) {
  if (vs_find(s, n) >= 0) return 1;
  if (s->n == s->cap) {
    int cap = s->cap ? s->cap * 2 : 16;
    const char **a = ar_alloc(p, sizeof *a * (size_t)cap);
    int *v = ar_alloc(p, sizeof *v * (size_t)cap);
    if (!a || !v) return 0;
    if (s->n) {
      memcpy(a, s->a, sizeof *a * (size_t)s->n);
      memcpy(v, s->val, sizeof *v * (size_t)s->n);
    }
    s->a = a;
    s->val = v;
    s->cap = cap;
  }
  if ((s->n + 1) * 2 > s->tcap) {
    int tcap = s->tcap ? s->tcap * 2 : 32;
    int *tab = ar_alloc(p, sizeof *tab * (size_t)tcap);
    if (!tab) return 0;
    s->tab = tab;
    s->tcap = tcap;
    for (int i = 0; i < s->n; i++) {
      unsigned h = vs_hash(s->a[i]) & (unsigned)(tcap - 1);
      while (tab[h]) h = (h + 1) & (unsigned)(tcap - 1);
      tab[h] = i + 1;
    }
  }
  s->a[s->n] = n;
  s->val[s->n] = val;
  s->n++;
  unsigned m = (unsigned)s->tcap - 1, h = vs_hash(n) & m;
  while (s->tab[h]) h = (h + 1) & m;
  s->tab[h] = s->n;
  return 1;
}

static int vs_add(ps *p, vset *s, const char *n) { return vs_put(p, s, n, 0); }

static int scope_node(ps *p, vset *s, const sp_node *n) {
  switch (n->type) {
  case SP_N_VAR: return vs_add(p, s, n->s);
  case SP_N_BIND: return scope_node(p, s, n->kids[1]);
  case SP_N_SUBSELECT: {
    const sp_query *q = n->sub;
    if (q->star) return scope_node(p, s, q->where);
    for (int i = 0; i < q->proj->nkids; i++) {
      const sp_node *k = q->proj->kids[i];
      if (!scope_node(p, s, k->type == SP_N_AS ? k->kids[1] : k)) return 0;
    }
    return 1;
  }
  case SP_N_FILTER:
  case SP_N_MINUS: return 1;
  case SP_N_VALUES: return scope_node(p, s, n->kids[0]);
  case SP_N_TRIPLE:
  case SP_N_LIST:
  case SP_N_GROUP:
  case SP_N_OPTIONAL:
  case SP_N_UNION:
  case SP_N_GRAPH:
  case SP_N_SERVICE:
    for (int i = 0; i < n->nkids; i++)
      if (!scope_node(p, s, n->kids[i])) return 0;
    return 1;
  default: return 1;
  }
}

static sp_node *parse_expr(ps *p);
static sp_node *parse_group(ps *p);
static sp_node *parse_unary(ps *p);

static sp_node *parse_bracketed(ps *p) {
  if (!exp_p(p, '(')) return 0;
  sp_node *e = parse_expr(p);
  return e && exp_p(p, ')') ? e : 0;
}

static int is_agg(const tok *t) { return t->kind == T_KW && t->code >= K_COUNT && t->code <= K_GROUP_CONCAT; }

static int is_builtin(const tok *t) { return t->kind == T_KW && t->code >= K_STR && t->code <= K_REPLACE; }

static int is_builtin_start(const tok *t) {
  return is_agg(t) || is_builtin(t) || iskw(t, K_EXISTS) || iskw(t, K_NOT);
}

static sp_node *parse_agg(ps *p) {
  tok *t = cur(p);
  if (!p->aggok) {
    perr(p, t->line, t->col, p->innest ? "nested aggregate %s is not allowed" : "aggregate %s is not allowed here",
         kwname[t->code]);
    return 0;
  }
  adv(p);
  sp_node *n = mk(p, SP_N_AGG, t);
  if (!n) return 0;
  n->op = t->code - K_COUNT + SP_AGG_COUNT;
  p->hasagg = 1;
  p->aggok = 0;
  p->innest = 1;
  if (!exp_p(p, '(')) return 0;
  if (acc_kw(p, K_DISTINCT)) n->flags |= SP_NF_DISTINCT;
  if (t->code == K_COUNT && isp(cur(p), '*')) {
    adv(p);
    n->flags |= SP_NF_STAR;
  } else if (!add(p, n, parse_expr(p))) {
    return 0;
  }
  if (t->code == K_GROUP_CONCAT && acc_p(p, ';')) {
    if (!exp_kw(p, K_SEPARATOR) || !exp_p(p, '=')) return 0;
    if (cur(p)->kind != T_STR) {
      unexpected(p, "string");
      return 0;
    }
    n->s = cur(p)->s;
    n->sn = cur(p)->sn;
    adv(p);
  }
  if (!exp_p(p, ')')) return 0;
  p->aggok = 1;
  p->innest = 0;
  return n;
}

static int parse_args(ps *p, sp_node *n, int allow_distinct) {
  if (!exp_p(p, '(')) return 0;
  if (acc_p(p, ')')) return 1;
  if (allow_distinct && acc_kw(p, K_DISTINCT)) n->flags |= SP_NF_DISTINCT;
  do {
    if (!add(p, n, parse_expr(p))) return 0;
  } while (acc_p(p, ','));
  return exp_p(p, ')');
}

static sp_node *parse_builtin(ps *p) {
  tok *t = cur(p);
  if (is_agg(t)) return parse_agg(p);
  if (iskw(t, K_EXISTS) || iskw(t, K_NOT)) {
    adv(p);
    if (t->code == K_NOT && !exp_kw(p, K_EXISTS)) return 0;
    sp_node *n = mk(p, t->code == K_NOT ? SP_N_NOTEXISTS : SP_N_EXISTS, t);
    return add(p, n, parse_group(p)) ? n : 0;
  }
  const bidef *d = 0;
  for (size_t i = 0; i < sizeof builtins / sizeof *builtins; i++)
    if (builtins[i].kw == t->code) d = &builtins[i];
  adv(p);
  sp_node *n = mk(p, SP_N_CALL, t);
  if (!n) return 0;
  n->op = d->op;
  if (t->code == K_BOUND) {
    if (!exp_p(p, '(') || !add(p, n, parse_var(p))) return 0;
    return exp_p(p, ')') ? n : 0;
  }
  if (!parse_args(p, n, 0)) return 0;
  if (n->nkids < d->min || n->nkids > d->max) {
    perr(p, t->line, t->col, "wrong number of arguments for %s", kwname[t->code]);
    return 0;
  }
  return n;
}

static sp_node *parse_iri_or_func(ps *p, int need_call) {
  tok *t = cur(p);
  char *s = iri_str(p);
  if (!s) return 0;
  if (!isp(cur(p), '(')) {
    if (need_call) {
      unexpected(p, "'('");
      return 0;
    }
    return mk_iri(p, t, s);
  }
  sp_node *n = mk(p, SP_N_FUNC, t);
  if (!n) return 0;
  n->s = s;
  n->sn = (int)strlen(s);
  return parse_args(p, n, 1) ? n : 0;
}

static sp_node *parse_primary(ps *p) {
  tok *t = cur(p);
  switch (t->kind) {
  case T_VAR: return parse_var(p);
  case T_IRI:
  case T_PN: return parse_iri_or_func(p, 0);
  case T_STR: return parse_rdfliteral(p);
  case T_INT:
  case T_DEC:
  case T_DBL: return parse_numeric(p);
  case T_KW:
    if (t->code == K_TRUE || t->code == K_FALSE) return parse_boolean(p);
    if (is_builtin_start(t)) return parse_builtin(p);
    break;
  case T_P:
    if (t->code == '(') return parse_bracketed(p);
    break;
  default: break;
  }
  unexpected(p, "expression");
  return 0;
}

static sp_node *parse_unary_(ps *p) {
  tok *t = cur(p);
  int ty = isp(t, '!') ? SP_N_NOT : isp(t, '-') ? SP_N_NEG : isp(t, '+') ? SP_N_POS : 0;
  if (!ty) return parse_primary(p);
  adv(p);
  sp_node *n = mk(p, ty, t);
  return add(p, n, ty == SP_N_NOT ? parse_unary(p) : parse_primary(p)) ? n : 0;
}

static sp_node *parse_mul(ps *p) {
  sp_node *l = parse_unary(p);
  while (l && (isp(cur(p), '*') || isp(cur(p), '/'))) {
    tok *t = cur(p);
    adv(p);
    l = bin(p, t->code == '*' ? SP_N_MUL : SP_N_DIV, t, l, parse_unary(p));
  }
  return l;
}

static sp_node *parse_add(ps *p) {
  sp_node *l = parse_mul(p);
  while (l) {
    tok *t = cur(p);
    if (isp(t, '+') || isp(t, '-')) {
      adv(p);
      l = bin(p, t->code == '+' ? SP_N_ADD : SP_N_SUB, t, l, parse_mul(p));
    } else if ((t->kind == T_INT || t->kind == T_DEC || t->kind == T_DBL) && t->signd) {
      sp_node *r = parse_numeric(p);
      while (r && (isp(cur(p), '*') || isp(cur(p), '/'))) {
        tok *o = cur(p);
        adv(p);
        r = bin(p, o->code == '*' ? SP_N_MUL : SP_N_DIV, o, r, parse_unary(p));
      }
      l = bin(p, SP_N_ADD, t, l, r);
    } else {
      break;
    }
  }
  return l;
}

static sp_node *parse_rel(ps *p) {
  sp_node *l = parse_add(p);
  if (!l) return 0;
  tok *t = cur(p);
  int ty = 0;
  if (t->kind == T_P) {
    switch (t->code) {
    case '=': ty = SP_N_EQ; break;
    case P_NE: ty = SP_N_NE; break;
    case '<': ty = SP_N_LT; break;
    case '>': ty = SP_N_GT; break;
    case P_LE: ty = SP_N_LE; break;
    case P_GE: ty = SP_N_GE; break;
    default: break;
    }
    if (ty) {
      adv(p);
      return bin(p, ty, t, l, parse_add(p));
    }
  }
  int notin = iskw(t, K_NOT) && iskw(at1(p), K_IN);
  if (!iskw(t, K_IN) && !notin) return l;
  adv(p);
  if (notin) adv(p);
  sp_node *n = mk(p, notin ? SP_N_NOTIN : SP_N_IN, t);
  if (!add(p, n, l) || !parse_args(p, n, 0)) return 0;
  return n;
}

static sp_node *parse_and(ps *p) {
  sp_node *l = parse_rel(p);
  while (l && isp(cur(p), P_AND)) {
    tok *t = cur(p);
    adv(p);
    l = bin(p, SP_N_AND, t, l, parse_rel(p));
  }
  return l;
}

static sp_node *parse_expr_(ps *p) {
  sp_node *l = parse_and(p);
  while (l && isp(cur(p), P_OR)) {
    tok *t = cur(p);
    adv(p);
    l = bin(p, SP_N_OR, t, l, parse_and(p));
  }
  return l;
}

static sp_node *parse_constraint(ps *p) {
  tok *t = cur(p);
  if (isp(t, '(')) return parse_bracketed(p);
  if (is_builtin_start(t)) return parse_builtin(p);
  if (t->kind == T_IRI || t->kind == T_PN) return parse_iri_or_func(p, 1);
  unexpected(p, "constraint");
  return 0;
}

static sp_node *parse_dbvalue(ps *p) {
  tok *t = cur(p);
  if (t->kind == T_IRI || t->kind == T_PN) return parse_iri(p);
  if (t->kind == T_STR) return parse_rdfliteral(p);
  if (t->kind == T_INT || t->kind == T_DEC || t->kind == T_DBL) return parse_numeric(p);
  if (iskw(t, K_TRUE) || iskw(t, K_FALSE)) return parse_boolean(p);
  if (iskw(t, K_UNDEF)) {
    adv(p);
    return mk(p, SP_N_UNDEF, t);
  }
  unexpected(p, "IRI, literal or UNDEF");
  return 0;
}

static sp_node *parse_values(ps *p) {
  tok *t = cur(p);
  adv(p);
  sp_node *v = mk(p, SP_N_VALUES, t), *vars = mk_list(p, t);
  if (!add(p, v, vars)) return 0;
  if (cur(p)->kind == T_VAR) {
    if (!add(p, vars, parse_var(p)) || !exp_p(p, '{')) return 0;
    while (!isp(cur(p), '}')) {
      sp_node *row = mk_list(p, cur(p));
      if (!add(p, row, parse_dbvalue(p)) || !add(p, v, row)) return 0;
    }
    adv(p);
    return v;
  }
  if (!exp_p(p, '(')) return 0;
  while (cur(p)->kind == T_VAR)
    if (!add(p, vars, parse_var(p))) return 0;
  if (!exp_p(p, ')') || !exp_p(p, '{')) return 0;
  while (!isp(cur(p), '}')) {
    tok *o = cur(p);
    if (!isp(o, '(')) {
      unexpected(p, "'(' or '}'");
      return 0;
    }
    adv(p);
    sp_node *row = mk_list(p, o);
    while (!isp(cur(p), ')'))
      if (!add(p, row, parse_dbvalue(p))) return 0;
    adv(p);
    if (row->nkids != vars->nkids) {
      perr(p, o->line, o->col, "VALUES row has %d values but %d variables are declared", row->nkids, vars->nkids);
      return 0;
    }
    if (!add(p, v, row)) return 0;
  }
  adv(p);
  return v;
}

static sp_query *new_query(ps *p) {
  sp_query *q = ar_alloc(p, sizeof *q);
  if (q) q->limit = q->offset = -1;
  return q;
}

static int parse_select(ps *p, sp_query *q, int sub);

static sp_node *parse_group_(ps *p) {
  tok *open = cur(p);
  if (!exp_p(p, '{')) return 0;
  sp_node *g = mk(p, SP_N_GROUP, open);
  if (!g) return 0;
  int sa = p->aggok, sn = p->innest;
  p->aggok = 0;
  vset sc = {0};
  sp_node *mlist = 0;
  int mblock = 0;
  if (iskw(cur(p), K_SELECT)) {
    sp_node *n = mk(p, SP_N_SUBSELECT, cur(p));
    sp_query *sq = new_query(p);
    if (!n || !sq || !parse_select(p, sq, 1)) return 0;
    n->sub = sq;
    if (!add(p, g, n)) return 0;
  } else {
    for (;;) {
      tok *t = cur(p);
      sp_node *e = 0;
      int triples = 0;
      if (isp(t, '}')) break;
      if (starts_triples(t)) {
        triples = 1;
        if (mlist) {
          int from = mlist->nkids;
          p->block = mblock;
          if (!parse_tblock(p, mlist, 1)) return 0;
          for (int k = from; k < mlist->nkids; k++)
            if (!scope_node(p, &sc, mlist->kids[k])) return 0;
          continue;
        }
        e = mk_list(p, t);
        p->block = mblock = ++p->nblock;
        if (!e || !parse_tblock(p, e, 1)) return 0;
        mlist = e;
      } else if (iskw(t, K_OPTIONAL) || iskw(t, K_MINUS)) {
        adv(p);
        e = mk(p, t->code == K_OPTIONAL ? SP_N_OPTIONAL : SP_N_MINUS, t);
        if (!add(p, e, parse_group(p))) return 0;
      } else if (iskw(t, K_GRAPH)) {
        adv(p);
        e = mk(p, SP_N_GRAPH, t);
        if (!add(p, e, parse_varoriri(p)) || !add(p, e, parse_group(p))) return 0;
      } else if (iskw(t, K_SERVICE)) {
        adv(p);
        e = mk(p, SP_N_SERVICE, t);
        if (e && acc_kw(p, K_SILENT)) e->flags |= SP_NF_SILENT;
        if (!add(p, e, parse_varoriri(p)) || !add(p, e, parse_group(p))) return 0;
      } else if (iskw(t, K_FILTER)) {
        adv(p);
        e = mk(p, SP_N_FILTER, t);
        if (!add(p, e, parse_constraint(p))) return 0;
      } else if (iskw(t, K_BIND)) {
        adv(p);
        e = mk(p, SP_N_BIND, t);
        if (!exp_p(p, '(') || !add(p, e, parse_expr(p)) || !exp_kw(p, K_AS)) return 0;
        if (!add(p, e, parse_var(p)) || !exp_p(p, ')')) return 0;
        sp_node *v = e->kids[1];
        if (vs_has(&sc, v->s)) {
          perr(p, v->line, v->col, "variable ?%s is already in scope and cannot be assigned by BIND", v->s);
          return 0;
        }
      } else if (iskw(t, K_VALUES)) {
        e = parse_values(p);
      } else if (isp(t, '{')) {
        e = parse_group(p);
        if (e && iskw(cur(p), K_UNION)) {
          sp_node *u = mk(p, SP_N_UNION, t);
          if (!add(p, u, e)) return 0;
          while (acc_kw(p, K_UNION))
            if (!add(p, u, parse_group(p))) return 0;
          e = u;
        }
      } else {
        unexpected(p, "graph pattern or '}'");
        return 0;
      }
      if (!e || !scope_node(p, &sc, e) || !add(p, g, e)) return 0;
      if (!triples) {
        acc_p(p, '.');
        if (e->type != SP_N_FILTER) mlist = 0;
      }
    }
  }
  if (!exp_p(p, '}')) return 0;
  p->aggok = sa;
  p->innest = sn;
  return g;
}

static int parse_datasets(ps *p, sp_query *q) {
  while (iskw(cur(p), K_FROM)) {
    tok *t = cur(p);
    adv(p);
    int named = acc_kw(p, K_NAMED);
    sp_node **l = named ? &q->from_named : &q->from;
    if (!*l && !(*l = mk_list(p, t))) return 0;
    if (!add(p, *l, parse_iri(p))) return 0;
  }
  return 1;
}

static sp_node *parse_where(ps *p) {
  acc_kw(p, K_WHERE);
  return parse_group(p);
}

static int parse_limit(ps *p, long long *out) {
  tok *t = cur(p);
  adv(p);
  tok *v = cur(p);
  if (v->kind != T_INT || v->signd) {
    unexpected(p, "integer");
    return 0;
  }
  long long x = 0;
  for (int i = 0; i < v->sn; i++) {
    int d = v->s[i] - '0';
    if (x > (INT64_MAX - d) / 10) {
      perr(p, v->line, v->col, "%s value does not fit in 64 bits", kwname[t->code]);
      return 0;
    }
    x = x * 10 + d;
  }
  *out = x;
  adv(p);
  return 1;
}

static int parse_modifiers(ps *p, sp_query *q) {
  tok *t = cur(p);
  if (iskw(t, K_GROUP)) {
    adv(p);
    if (!exp_kw(p, K_BY) || !(q->group_by = mk_list(p, t))) return 0;
    for (;;) {
      tok *c = cur(p);
      sp_node *e;
      if (c->kind == T_VAR) e = parse_var(p);
      else if (isp(c, '(')) {
        adv(p);
        e = parse_expr(p);
        if (e && iskw(cur(p), K_AS)) {
          adv(p);
          sp_node *as = mk(p, SP_N_AS, c);
          if (!add(p, as, e) || !add(p, as, parse_var(p))) return 0;
          e = as;
        }
        if (!e || !exp_p(p, ')')) return 0;
      } else if (is_builtin_start(c) || c->kind == T_IRI || c->kind == T_PN) e = parse_constraint(p);
      else break;
      if (!add(p, q->group_by, e)) return 0;
    }
    if (!q->group_by->nkids) {
      unexpected(p, "group condition");
      return 0;
    }
  }
  p->aggok = 1;
  t = cur(p);
  if (iskw(t, K_HAVING)) {
    adv(p);
    if (!(q->having = mk_list(p, t))) return 0;
    while (isp(cur(p), '(') || is_builtin_start(cur(p)) || cur(p)->kind == T_IRI || cur(p)->kind == T_PN)
      if (!add(p, q->having, parse_constraint(p))) return 0;
    if (!q->having->nkids) {
      unexpected(p, "constraint");
      return 0;
    }
  }
  t = cur(p);
  if (iskw(t, K_ORDER)) {
    adv(p);
    if (!exp_kw(p, K_BY) || !(q->order_by = mk_list(p, t))) return 0;
    for (;;) {
      tok *c = cur(p);
      sp_node *o;
      if (iskw(c, K_ASC) || iskw(c, K_DESC)) {
        adv(p);
        o = mk(p, c->code == K_ASC ? SP_N_ASC : SP_N_DESC, c);
        if (!add(p, o, parse_bracketed(p))) return 0;
      } else if (c->kind == T_VAR || isp(c, '(') || is_builtin_start(c) || c->kind == T_IRI || c->kind == T_PN) {
        o = mk(p, SP_N_ASC, c);
        if (!add(p, o, c->kind == T_VAR ? parse_var(p) : parse_constraint(p))) return 0;
      } else {
        break;
      }
      if (!add(p, q->order_by, o)) return 0;
    }
    if (!q->order_by->nkids) {
      unexpected(p, "order condition");
      return 0;
    }
  }
  p->aggok = 0;
  if (iskw(cur(p), K_LIMIT)) {
    if (!parse_limit(p, &q->limit)) return 0;
    if (iskw(cur(p), K_OFFSET) && !parse_limit(p, &q->offset)) return 0;
  } else if (iskw(cur(p), K_OFFSET)) {
    if (!parse_limit(p, &q->offset)) return 0;
    if (iskw(cur(p), K_LIMIT) && !parse_limit(p, &q->limit)) return 0;
  }
  return 1;
}

static int check_free(ps *p, const sp_node *n, const vset *ok) {
  if (n->type == SP_N_AGG || n->type == SP_N_EXISTS || n->type == SP_N_NOTEXISTS) return 1;
  if (n->type == SP_N_VAR) {
    if (vs_has(ok, n->s)) return 1;
    perr(p, n->line, n->col, "variable ?%s is neither a GROUP BY key nor inside an aggregate", n->s);
    return 0;
  }
  for (int i = 0; i < n->nkids; i++)
    if (!check_free(p, n->kids[i], ok)) return 0;
  return 1;
}

static int check_select(ps *p, sp_query *q, const tok *st) {
  vset seen = {0};
  if (!q->star) {
    vset wsc = {0};
    if (!scope_node(p, &wsc, q->where) || (q->values && !scope_node(p, &wsc, q->values))) return 0;
    for (int i = 0; i < q->proj->nkids; i++) {
      const sp_node *k = q->proj->kids[i];
      if (k->type == SP_N_VAR) {
        if (!vs_add(p, &seen, k->s)) return 0;
        continue;
      }
      const sp_node *v = k->kids[1];
      if (vs_has(&wsc, v->s) || vs_has(&seen, v->s)) {
        perr(p, v->line, v->col, "variable ?%s in SELECT expression is already in scope", v->s);
        return 0;
      }
      if (!vs_add(p, &seen, v->s)) return 0;
    }
  }
  if (!q->group_by && !p->hasagg) return 1;
  if (q->star) {
    perr(p, st->line, st->col, "SELECT * is not allowed with GROUP BY or aggregates");
    return 0;
  }
  vset ok = {0};
  if (q->values && !scope_node(p, &ok, q->values)) return 0;
  for (int i = 0; q->group_by && i < q->group_by->nkids; i++) {
    const sp_node *k = q->group_by->kids[i];
    if (k->type == SP_N_VAR && !vs_add(p, &ok, k->s)) return 0;
    if (k->type == SP_N_AS && !vs_add(p, &ok, k->kids[1]->s)) return 0;
  }
  for (int i = 0; i < q->proj->nkids; i++) {
    const sp_node *k = q->proj->kids[i];
    if (k->type == SP_N_VAR) {
      if (!check_free(p, k, &ok)) return 0;
    } else if (!check_free(p, k->kids[0], &ok)) {
      return 0;
    }
  }
  return 1;
}

static int parse_select(ps *p, sp_query *q, int sub) {
  tok *st = cur(p);
  int sa = p->aggok, sh = p->hasagg, si = p->innest;
  p->hasagg = 0;
  p->innest = 0;
  q->form = SP_Q_SELECT;
  adv(p);
  if (acc_kw(p, K_DISTINCT)) q->distinct = 1;
  else if (acc_kw(p, K_REDUCED)) q->distinct = 2;
  if (acc_p(p, '*')) {
    q->star = 1;
  } else {
    if (!(q->proj = mk_list(p, st))) return 0;
    p->aggok = 1;
    while (cur(p)->kind == T_VAR || isp(cur(p), '(')) {
      tok *c = cur(p);
      sp_node *e;
      if (c->kind == T_VAR) {
        e = parse_var(p);
      } else {
        adv(p);
        e = mk(p, SP_N_AS, c);
        if (!add(p, e, parse_expr(p)) || !exp_kw(p, K_AS) || !add(p, e, parse_var(p)) || !exp_p(p, ')')) return 0;
      }
      if (!add(p, q->proj, e)) return 0;
    }
    p->aggok = 0;
    if (!q->proj->nkids) {
      unexpected(p, "variable, '(' or '*'");
      return 0;
    }
  }
  if (!sub && !parse_datasets(p, q)) return 0;
  if (!(q->where = parse_where(p)) || !parse_modifiers(p, q)) return 0;
  if (iskw(cur(p), K_VALUES) && !(q->values = parse_values(p))) return 0;
  if (!check_select(p, q, st)) return 0;
  p->aggok = sa;
  p->hasagg = sh;
  p->innest = si;
  return 1;
}

static int parse_construct(ps *p, sp_query *q) {
  tok *t = cur(p);
  adv(p);
  q->form = SP_Q_CONSTRUCT;
  if (isp(cur(p), '{')) {
    adv(p);
    if (!(q->construct = mk_list(p, t))) return 0;
    p->bndom = 1;
    if (starts_triples(cur(p)) && !parse_tblock(p, q->construct, 0)) return 0;
    p->bndom = 0;
    if (!exp_p(p, '}') || !parse_datasets(p, q)) return 0;
    if (!(q->where = parse_where(p))) return 0;
  } else {
    if (!parse_datasets(p, q) || !exp_kw(p, K_WHERE)) return 0;
    tok *o = cur(p);
    if (!exp_p(p, '{')) return 0;
    sp_node *blk = mk_list(p, o);
    p->block = ++p->nblock;
    if (!blk || (starts_triples(cur(p)) && !parse_tblock(p, blk, 0)) || !exp_p(p, '}')) return 0;
    q->where = mk(p, SP_N_GROUP, o);
    q->construct = clone(p, blk);
    if (!q->where || !q->construct || (blk->nkids && !add(p, q->where, blk))) return 0;
  }
  return parse_modifiers(p, q);
}

static int parse_describe(ps *p, sp_query *q) {
  tok *t = cur(p);
  adv(p);
  q->form = SP_Q_DESCRIBE;
  if (acc_p(p, '*')) {
    q->star = 1;
  } else {
    if (!(q->describe = mk_list(p, t))) return 0;
    while (cur(p)->kind == T_VAR || cur(p)->kind == T_IRI || cur(p)->kind == T_PN)
      if (!add(p, q->describe, parse_varoriri(p))) return 0;
    if (!q->describe->nkids) {
      unexpected(p, "variable, IRI or '*'");
      return 0;
    }
  }
  if (!parse_datasets(p, q)) return 0;
  if ((iskw(cur(p), K_WHERE) || isp(cur(p), '{')) && !(q->where = parse_where(p))) return 0;
  return parse_modifiers(p, q);
}

static int add_prefix(ps *p, const char *name, const char *iri) {
  if (p->npx == p->cpx) {
    int cap = p->cpx ? p->cpx * 2 : 16;
    sp_prefix *x = ar_alloc(p, sizeof *x * (size_t)cap);
    if (!x) return 0;
    if (p->npx) memcpy(x, p->px, sizeof *x * (size_t)p->npx);
    p->px = x;
    p->cpx = cap;
  }
  p->px[p->npx++] = (sp_prefix){name, iri, 0};
  return 1;
}

static int is_update(const tok *t) {
  return t->kind == T_KW && (t->code == K_LOAD || t->code == K_CLEAR || t->code == K_DROP || t->code == K_CREATE ||
                             t->code == K_ADD || t->code == K_MOVE || t->code == K_COPY || t->code == K_INSERT ||
                             t->code == K_DELETE || t->code == K_WITH);
}

static int parse_prologue(ps *p, sp_node *prefixes) {
  for (;;) {
    tok *t = cur(p);
    if (iskw(t, K_BASE)) {
      adv(p);
      if (cur(p)->kind != T_IRI) {
        unexpected(p, "IRI");
        return 0;
      }
      if (!(p->base = resolve(p, cur(p)))) return 0;
      adv(p);
    } else if (iskw(t, K_PREFIX)) {
      adv(p);
      tok *n = cur(p);
      if (n->kind != T_PN || n->s2n) {
        unexpected(p, "prefix name ending in ':'");
        return 0;
      }
      adv(p);
      if (cur(p)->kind != T_IRI) {
        unexpected(p, "IRI");
        return 0;
      }
      char *ns = resolve(p, cur(p));
      adv(p);
      sp_node *d = mk_iri(p, n, ns);
      if (!d) return 0;
      d->lang = n->s;
      if (!add_prefix(p, n->s, ns) || (prefixes && !add(p, prefixes, d))) return 0;
    } else {
      return 1;
    }
  }
}

enum { Q_NOVARS = 1, Q_NOBNODES = 2 };

static int check_quads(ps *p, const sp_node *n, int mode, const char *what) {
  if (n->type == SP_N_VAR && (mode & Q_NOVARS)) {
    perr(p, n->line, n->col, "variable ?%s is not allowed in %s", n->s, what);
    return 0;
  }
  if (n->type == SP_N_BNODE && (mode & Q_NOBNODES)) {
    perr(p, n->line, n->col, "blank nodes are not allowed in %s", what);
    return 0;
  }
  for (int i = 0; i < n->nkids; i++)
    if (!check_quads(p, n->kids[i], mode, what)) return 0;
  return 1;
}

static sp_node *parse_quads(ps *p, int mode, const char *what) {
  tok *open = cur(p);
  if (!exp_p(p, '{')) return 0;
  sp_node *q = mk(p, SP_N_QUADS, open);
  if (!q) return 0;
  int dom = p->bndom;
  p->bndom = (mode & Q_NOVARS) ? 1 : 2;
  for (;;) {
    tok *t = cur(p);
    if (isp(t, '}')) break;
    if (iskw(t, K_GRAPH)) {
      adv(p);
      sp_node *g = mk(p, SP_N_GRAPH, t), *inner = mk(p, SP_N_QUADS, cur(p));
      if (!add(p, g, parse_varoriri(p)) || !exp_p(p, '{')) return 0;
      if (starts_triples(cur(p)) && !parse_tblock(p, inner, 0)) return 0;
      if (!exp_p(p, '}') || !add(p, g, inner) || !add(p, q, g)) return 0;
      acc_p(p, '.');
    } else if (starts_triples(t)) {
      if (!parse_tblock(p, q, 0)) return 0;
    } else {
      unexpected(p, "triple, GRAPH or '}'");
      return 0;
    }
  }
  adv(p);
  p->bndom = dom;
  return check_quads(p, q, mode, what) ? q : 0;
}

static sp_node *quads_pattern(ps *p, const sp_node *q, int line, int col) {
  sp_node *g = mkat(p, SP_N_GROUP, line, col), *blk = 0;
  if (!g) return 0;
  for (int i = 0; i < q->nkids; i++) {
    const sp_node *k = q->kids[i];
    if (k->type == SP_N_TRIPLE) {
      if (!blk && (!(blk = mkat(p, SP_N_LIST, k->line, k->col)) || !add(p, g, blk))) return 0;
      if (!add(p, blk, clone(p, k))) return 0;
    } else {
      sp_node *gr = mkat(p, SP_N_GRAPH, k->line, k->col);
      sp_node *in = quads_pattern(p, k->kids[1], k->line, k->col);
      if (!add(p, gr, clone(p, k->kids[0])) || !add(p, gr, in) || !add(p, g, gr)) return 0;
      blk = 0;
    }
  }
  return g;
}

static int bnodes_to_vars(ps *p, sp_node *n) {
  if (n->type == SP_N_BNODE) {
    n->type = SP_N_VAR;
    int l = n->sn + 2;
    char *s = ar_alloc(p, (size_t)l + 1);
    if (!s) return 0;
    s[0] = '.';
    s[1] = '_';
    memcpy(s + 2, n->s, (size_t)n->sn);
    n->s = s;
    n->sn = l;
    n->flags |= SP_NF_HIDDEN;
  }
  for (int i = 0; i < n->nkids; i++)
    if (!bnodes_to_vars(p, n->kids[i])) return 0;
  return 1;
}

static int graph_ref(ps *p, sp_graphref *g, int all, int dflt) {
  tok *t = cur(p);
  if (iskw(t, K_GRAPH)) {
    adv(p);
    g->kind = SP_G_IRI;
    return (g->iri = iri_str(p)) != 0;
  }
  if (all && (iskw(t, K_NAMED) || iskw(t, K_ALL))) {
    adv(p);
    g->kind = t->code == K_NAMED ? SP_G_NAMED : SP_G_ALL;
    return 1;
  }
  if ((all || dflt) && iskw(t, K_DEFAULT)) {
    adv(p);
    g->kind = SP_G_DEFAULT;
    return 1;
  }
  if (dflt && (t->kind == T_IRI || t->kind == T_PN)) {
    g->kind = SP_G_IRI;
    return (g->iri = iri_str(p)) != 0;
  }
  unexpected(p, all ? "GRAPH, DEFAULT, NAMED or ALL" : dflt ? "DEFAULT, GRAPH or IRI" : "GRAPH");
  return 0;
}

static int parse_using(ps *p, sp_op *op) {
  while (iskw(cur(p), K_USING)) {
    tok *t = cur(p);
    adv(p);
    int named = acc_kw(p, K_NAMED);
    sp_node **l = named ? &op->using_named : &op->using_default;
    if (!*l && !(*l = mk_list(p, t))) return 0;
    if (!add(p, *l, parse_iri(p))) return 0;
  }
  return 1;
}

static int parse_update1(ps *p, sp_op *op) {
  tok *t = cur(p);
  op->line = t->line;
  op->col = t->col;
  op->base = (char *)p->base;
  adv(p);
  switch (t->code) {
  case K_LOAD:
    op->kind = SP_U_LOAD;
    op->silent = acc_kw(p, K_SILENT);
    if (!(op->iri = iri_str(p))) return 0;
    if (acc_kw(p, K_INTO)) {
      if (!iskw(cur(p), K_GRAPH)) {
        unexpected(p, "GRAPH");
        return 0;
      }
      return graph_ref(p, &op->target, 0, 0);
    }
    return 1;
  case K_CLEAR:
  case K_DROP:
    op->kind = t->code == K_CLEAR ? SP_U_CLEAR : SP_U_DROP;
    op->silent = acc_kw(p, K_SILENT);
    return graph_ref(p, &op->target, 1, 0);
  case K_CREATE:
    op->kind = SP_U_CREATE;
    op->silent = acc_kw(p, K_SILENT);
    if (!iskw(cur(p), K_GRAPH)) {
      unexpected(p, "GRAPH");
      return 0;
    }
    return graph_ref(p, &op->target, 0, 0);
  case K_ADD:
  case K_MOVE:
  case K_COPY:
    op->kind = t->code == K_ADD ? SP_U_ADD : t->code == K_MOVE ? SP_U_MOVE : SP_U_COPY;
    op->silent = acc_kw(p, K_SILENT);
    return graph_ref(p, &op->source, 0, 1) && exp_kw(p, K_TO) && graph_ref(p, &op->target, 0, 1);
  case K_INSERT:
    if (acc_kw(p, K_DATA)) {
      op->kind = SP_U_INSERT_DATA;
      return (op->ins = parse_quads(p, Q_NOVARS, "INSERT DATA")) != 0;
    }
    break;
  case K_DELETE:
    if (acc_kw(p, K_DATA)) {
      op->kind = SP_U_DELETE_DATA;
      return (op->del = parse_quads(p, Q_NOVARS | Q_NOBNODES, "DELETE DATA")) != 0;
    }
    if (iskw(cur(p), K_WHERE)) {
      tok *w = cur(p);
      adv(p);
      op->kind = SP_U_DELETE_WHERE;
      if (!(op->del = parse_quads(p, Q_NOBNODES, "DELETE WHERE"))) return 0;
      return (op->where = quads_pattern(p, op->del, w->line, w->col)) != 0;
    }
    break;
  case K_WITH:
    if (!(op->with = iri_str(p))) return 0;
    t = cur(p);
    if (!iskw(t, K_DELETE) && !iskw(t, K_INSERT)) {
      unexpected(p, "DELETE or INSERT");
      return 0;
    }
    adv(p);
    break;
  default: break;
  }
  op->kind = SP_U_MODIFY;
  if (t->code == K_DELETE) {
    if (!(op->del = parse_quads(p, Q_NOBNODES, "DELETE"))) return 0;
    if (acc_kw(p, K_INSERT) && !(op->ins = parse_quads(p, 0, "INSERT"))) return 0;
  } else if (!(op->ins = parse_quads(p, 0, "INSERT"))) {
    return 0;
  }
  if (!parse_using(p, op) || !exp_kw(p, K_WHERE)) return 0;
  return (op->where = parse_group(p)) != 0;
}

static int parse_update(ps *p, sp_request *r) {
  int cap = 0;
  for (;;) {
    if (!parse_prologue(p, 0)) return 0;
    if (cur(p)->kind == T_EOF) return 1;
    if (!is_update(cur(p))) {
      unexpected(p, "update operation");
      return 0;
    }
    if (r->nops == cap) {
      cap = cap ? cap * 2 : 4;
      sp_op *o = ar_alloc(p, sizeof *o * (size_t)cap);
      if (!o) return 0;
      if (r->nops) memcpy(o, r->ops, sizeof *o * (size_t)r->nops);
      r->ops = o;
    }
    sp_op *op = &r->ops[r->nops++];
    p->opidx = r->nops;
    if (!parse_update1(p, op)) return 0;
    if (!acc_p(p, ';')) break;
  }
  if (cur(p)->kind != T_EOF) {
    unexpected(p, "';' or end of update");
    return 0;
  }
  return 1;
}

static sp_request *parse_top(ps *p) {
  sp_request *r = ar_alloc(p, sizeof *r);
  sp_query *q = new_query(p);
  if (!r || !q || !(q->prefixes = mk_list(p, cur(p)))) return 0;
  if (!parse_prologue(p, q->prefixes)) return 0;
  q->base = (char *)p->base;
  tok *t = cur(p);
  int upd = is_update(t) || (t->kind == T_EOF && (p->accept & SP_ACCEPT_UPDATE));
  if (upd && !(p->accept & SP_ACCEPT_UPDATE)) {
    perr(p, t->line, t->col, "SPARQL Update is not accepted here");
    return 0;
  }
  if (!upd && !(p->accept & SP_ACCEPT_QUERY)) {
    unexpected(p, "update operation");
    return 0;
  }
  if (upd) {
    r->kind = SP_REQ_UPDATE;
    if (!parse_update(p, r)) return 0;
    for (int i = 0; i < r->nops; i++)
      if (r->ops[i].where) {
        if (r->ops[i].kind == SP_U_DELETE_WHERE && !bnodes_to_vars(p, r->ops[i].where)) return 0;
        if (!sp_algebra_op(p->ar, &r->ops[i])) {
          oom(p);
          return 0;
        }
      }
    return r;
  }
  int ok;
  if (iskw(t, K_SELECT)) ok = parse_select(p, q, 0);
  else if (iskw(t, K_CONSTRUCT)) ok = parse_construct(p, q);
  else if (iskw(t, K_DESCRIBE)) ok = parse_describe(p, q);
  else if (iskw(t, K_ASK)) {
    adv(p);
    q->form = SP_Q_ASK;
    ok = parse_datasets(p, q) && (q->where = parse_where(p)) && parse_modifiers(p, q);
  } else {
    unexpected(p, "SELECT, CONSTRUCT, DESCRIBE or ASK");
    return 0;
  }
  if (!ok) return 0;
  if (iskw(cur(p), K_VALUES) && !(q->values = parse_values(p))) return 0;
  if (cur(p)->kind != T_EOF) {
    unexpected(p, "end of query");
    return 0;
  }
  r->kind = SP_REQ_QUERY;
  r->query = q;
  if (!sp_algebra_query(p->ar, q)) {
    oom(p);
    return 0;
  }
  return r;
}

static int offset_of(const char *q, int qn, int line, int col) {
  int i = 0, l = 1, c = 1;
  while (i < qn && (l < line || (l == line && c < col))) {
    unsigned char b = (unsigned char)q[i++];
    if (b == '\n') l++, c = 1;
    else if ((b & 0xC0) != 0x80) c++;
  }
  while (i < qn && ((unsigned char)q[i] & 0xC0) == 0x80) i++;
  return i;
}

SP_PUBLIC int sp_parse(const char *q, int qn, const sp_options *opt, sp_request **out, sp_error *err) {
  static const sp_options dflt = {0};
  if (!opt) opt = &dflt;
  const sp_alloc *al = opt->alloc ? opt->alloc : &sp_default_alloc;
  *out = 0;
  if (err) memset(err, 0, sizeof *err);
  ps p;
  memset(&p, 0, sizeof p);
  sp_request *r = 0;
  if (!(p.ar = al->malloc(sizeof *p.ar))) {
    if (err) err->code = SP_NOMEM;
    return SP_NOMEM;
  }
  memset(p.ar, 0, sizeof *p.ar);
  p.ar->al = al;
  p.q = q;
  p.qn = qn < 0 ? (int)strlen(q) : qn;
  p.lline = p.lcol = 1;
  p.accept = opt->accept ? opt->accept : SP_ACCEPT_ANY;
  if (opt->base && !(p.base = ar_dup(&p, opt->base, (int)strlen(opt->base)))) goto done;
  for (int i = 0; i < opt->nprefixes; i++)
    if (!add_prefix(&p, opt->prefixes[i].name, opt->prefixes[i].iri)) goto done;
    else p.px[p.npx - 1].note = opt->prefixes[i].note;
  if (lex(&p) != SP_OK) goto done;
  r = parse_top(&p);
done:
  al->free(p.t);
  if (p.ar->oom && p.rc == SP_OK) p.rc = SP_NOMEM;
  if (p.rc == SP_OK && r) {
    r->arena = p.ar;
    if (r->query) r->query->arena = p.ar;
    *out = r;
    return SP_OK;
  }
  sp_arena_free(p.ar);
  if (p.rc == SP_OK) p.rc = SP_NOMEM;
  if (err) {
    err->code = p.rc;
    if (p.rc == SP_ERROR) {
      err->line = p.eline;
      err->col = p.ecol;
      err->offset = offset_of(p.q, p.qn, p.eline, p.ecol);
      memcpy(err->msg, p.emsg, sizeof err->msg);
    } else {
      snprintf(err->msg, sizeof err->msg, "out of memory");
    }
  }
  return p.rc;
}

SP_PUBLIC void sp_request_free(sp_request *r) {
  if (r) sp_arena_free(r->arena);
}

SP_PUBLIC int sp_parse_query(const char *q, int qn, const sp_options *opt, sp_query **out, sp_error *err) {
  sp_options o = opt ? *opt : (sp_options){0};
  o.accept = SP_ACCEPT_QUERY;
  sp_request *r = 0;
  *out = 0;
  int rc = sp_parse(q, qn, &o, &r, err);
  if (rc == SP_OK) *out = r->query;
  return rc;
}

SP_PUBLIC void sp_query_free(sp_query *q) {
  if (q) sp_arena_free(q->arena);
}
