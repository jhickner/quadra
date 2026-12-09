#include "internal.h"

#include <limits.h>
#include <string.h>

enum { UCS = 1, PRIV = 2 };

static int lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int is_alpha(int c) { return lc(c) >= 'a' && lc(c) <= 'z'; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_alnum(int c) { return is_alpha(c) || is_digit(c); }
static int is_hex(int c) { return is_digit(c) || (lc(c) >= 'a' && lc(c) <= 'f'); }
static int in(int c, const char *set) { return c > 0 && c < 0x80 && strchr(set, c); }
static int is_unreserved(int c) { return is_alnum(c) || in(c, "-._~"); }
static int is_subdelim(int c) { return in(c, "!$&'()*+,;="); }

static int is_ucschar(uint32_t c) {
  if (c < 0x10000) return (c >= 0xA0 && c <= 0xD7FF) || (c >= 0xF900 && c <= 0xFDCF) || (c >= 0xFDF0 && c <= 0xFFEF);
  if ((c & 0xFFFF) > 0xFFFD) return 0;
  return c < 0xE0000 || (c >= 0xE1000 && c <= 0xEFFFD);
}

static int is_iprivate(uint32_t c) {
  return (c >= 0xE000 && c <= 0xF8FF) || (c >= 0xF0000 && c <= 0xFFFFD) || (c >= 0x100000 && c <= 0x10FFFD);
}

static int run(const char *s, int n, const char *extra, int flags) {
  for (int i = 0; i < n;) {
    unsigned char c = (unsigned char)s[i];
    if (c == '%') {
      if (i + 2 >= n || !is_hex(s[i + 1]) || !is_hex(s[i + 2])) return 0;
      i += 3;
    } else if (c < 0x80) {
      if (!is_unreserved(c) && !is_subdelim(c) && !in(c, extra)) return 0;
      i++;
    } else {
      uint32_t cp;
      int l = sp_utf8_decode((const unsigned char *)s + i, n - i, &cp);
      if (!l) return 0;
      if (!((flags & UCS) && is_ucschar(cp)) && !((flags & PRIV) && is_iprivate(cp))) return 0;
      i += l;
    }
  }
  return 1;
}

static int find(const char *s, int n, const char *set) {
  int i = 0;
  while (i < n && !in(s[i], set)) i++;
  return i;
}

static int dec_octet(const char *s, int n) {
  if (n < 1 || n > 3 || (n > 1 && s[0] == '0')) return 0;
  int v = 0;
  for (int i = 0; i < n; i++) {
    if (!is_digit(s[i])) return 0;
    v = v * 10 + s[i] - '0';
  }
  return v <= 255;
}

static int ipv4(const char *s, int n) {
  for (int k = 0; k < 4; k++) {
    int e = find(s, n, ".");
    if (!dec_octet(s, e) || (k < 3) != (e < n)) return 0;
    if (k < 3) s += e + 1, n -= e + 1;
  }
  return 1;
}

static int ipv6(const char *s, int n) {
  int i = 0, pieces = 0, dbl = 0;
  if (n >= 2 && s[0] == ':' && s[1] == ':') {
    dbl = 1, i = 2;
    if (i == n) return 1;
  }
  for (;;) {
    int e = i + find(s + i, n - i, ":");
    if (memchr(s + i, '.', (size_t)(e - i))) {
      if (e != n || !ipv4(s + i, e - i)) return 0;
      pieces += 2;
      break;
    }
    if (e - i < 1 || e - i > 4) return 0;
    for (int k = i; k < e; k++)
      if (!is_hex(s[k])) return 0;
    pieces++;
    if (e == n) break;
    i = e + 1;
    if (i < n && s[i] == ':') {
      if (dbl) return 0;
      dbl = 1;
      if (++i == n) break;
    } else if (i == n) return 0;
  }
  return dbl ? pieces <= 7 : pieces == 8;
}

static int ip_literal(const char *s, int n) {
  if (n > 0 && lc(s[0]) == 'v') {
    int i = 1;
    while (i < n && is_hex(s[i])) i++;
    if (i == 1 || i >= n - 1 || s[i] != '.') return 0;
    for (i++; i < n; i++)
      if (!is_unreserved(s[i]) && !is_subdelim(s[i]) && s[i] != ':') return 0;
    return 1;
  }
  return ipv6(s, n);
}

static int port(const char *s, int n) {
  for (int i = 0; i < n; i++)
    if (!is_digit(s[i])) return 0;
  return 1;
}

static int authority(const char *s, int n) {
  int at = find(s, n, "@");
  if (at < n) {
    if (!run(s, at, ":", UCS)) return 0;
    s += at + 1, n -= at + 1;
  }
  if (n > 0 && s[0] == '[') {
    int e = find(s, n, "]");
    if (e == n || !ip_literal(s + 1, e - 1)) return 0;
    if (e + 1 == n) return 1;
    return s[e + 1] == ':' && port(s + e + 2, n - e - 2);
  }
  int c = find(s, n, ":");
  return run(s, c, "", UCS) && (c == n || port(s + c + 1, n - c - 1));
}

static int hier(const char *s, int n, int scheme) {
  if (n >= 2 && s[0] == '/' && s[1] == '/') {
    int e = 2 + find(s + 2, n - 2, "/");
    return authority(s + 2, e - 2) && run(s + e, n - e, ":@/", UCS);
  }
  if (!scheme && n > 0 && s[0] != '/') {
    int e = find(s, n, "/");
    return run(s, e, "@", UCS) && run(s + e, n - e, ":@/", UCS);
  }
  return run(s, n, ":@/", UCS);
}

static int scheme_len(const char *s, int n) {
  int i = find(s, n, ":/?#");
  if (i == n || s[i] != ':' || i == 0 || !is_alpha(s[0])) return -1;
  for (int k = 1; k < i; k++)
    if (!is_alnum(s[k]) && !in(s[k], "+-.")) return -1;
  return i;
}

int sp_iri_check(const char *s, int n, int absolute) {
  int sl = scheme_len(s, n);
  if (absolute && sl < 0) return 0;
  int p = sl < 0 ? 0 : sl + 1;
  int e = p + find(s + p, n - p, "?#");
  if (!hier(s + p, e - p, sl >= 0)) return 0;
  if (e < n && s[e] == '?') {
    int q = e + 1;
    e = q + find(s + q, n - q, "#");
    if (!run(s + q, e - q, ":@/?", UCS | PRIV)) return 0;
  }
  return e == n || run(s + e + 1, n - e - 1, ":@/?", UCS);
}

typedef struct {
  const char *s;
  int n, def;
} comp;

typedef struct {
  comp scheme, auth, path, query, frag;
} parts;

static void split(const char *s, int n, parts *r) {
  memset(r, 0, sizeof *r);
  int i = scheme_len(s, n);
  if (i >= 0) r->scheme = (comp){s, i, 1}, s += i + 1, n -= i + 1;
  if (n >= 2 && s[0] == '/' && s[1] == '/') {
    i = 2 + find(s + 2, n - 2, "/?#");
    r->auth = (comp){s + 2, i - 2, 1}, s += i, n -= i;
  }
  i = find(s, n, "?#");
  r->path = (comp){s, i, 1}, s += i, n -= i;
  if (n > 0 && s[0] == '?') {
    i = find(s, n, "#");
    r->query = (comp){s + 1, i - 1, 1}, s += i, n -= i;
  }
  if (n > 0) r->frag = (comp){s + 1, n - 1, 1};
}

static int remove_dots(char *in, int n, char *out) {
  int i = 0, o = 0;
  while (i < n) {
    char *p = in + i;
    int r = n - i;
    if (r >= 3 && !memcmp(p, "../", 3)) i += 3;
    else if (r >= 2 && !memcmp(p, "./", 2)) i += 2;
    else if (r >= 3 && !memcmp(p, "/./", 3)) i += 2;
    else if (r == 2 && !memcmp(p, "/.", 2)) in[++i] = '/';
    else if ((r >= 4 && !memcmp(p, "/../", 4)) || (r == 3 && !memcmp(p, "/..", 3))) {
      if (r >= 4) i += 3;
      else in[i += 2] = '/';
      while (o > 0 && out[--o] != '/') continue;
    } else if ((r == 1 && p[0] == '.') || (r == 2 && !memcmp(p, "..", 2))) {
      i = n;
    } else {
      do out[o++] = in[i++];
      while (i < n && in[i] != '/');
    }
  }
  return o;
}

static int put(char *o, int at, const char *pre, const comp *c) {
  if (!c->def) return at;
  int pl = (int)strlen(pre);
  memcpy(o + at, pre, (size_t)pl);
  memcpy(o + at + pl, c->s, (size_t)c->n);
  return at + pl + c->n;
}

char *sp_iri_resolve(const sp_alloc *al, const char *base, int bn, const char *ref, int rn, int *outn) {
  if (!sp_iri_check(base, bn, 1) || !sp_iri_check(ref, rn, 0)) return 0;
  if ((long long)bn + rn > INT_MAX / 2 - 16) {
    *outn = -1;
    return 0;
  }
  parts B, R, T = {0};
  split(base, bn, &B);
  split(ref, rn, &R);
  int cap = bn + rn + 8;
  char *o = al->malloc((size_t)cap * 2);
  if (!o) {
    *outn = -1;
    return 0;
  }
  char *tmp = o + cap;
  int tn = -1;
  T.frag = R.frag;
  if (R.scheme.def || R.auth.def) {
    T.scheme = R.scheme.def ? R.scheme : B.scheme;
    T.auth = R.auth, T.query = R.query;
    memcpy(tmp, R.path.s, (size_t)(tn = R.path.n));
  } else {
    T.scheme = B.scheme, T.auth = B.auth;
    if (!R.path.n) {
      T.path = B.path;
      T.query = R.query.def ? R.query : B.query;
    } else {
      T.query = R.query;
      if (R.path.s[0] == '/') {
        memcpy(tmp, R.path.s, (size_t)(tn = R.path.n));
      } else {
        if (B.auth.def && !B.path.n) tmp[0] = '/', tn = 1;
        else {
          tn = B.path.n;
          while (tn > 0 && B.path.s[tn - 1] != '/') tn--;
          memcpy(tmp, B.path.s, (size_t)tn);
        }
        memcpy(tmp + tn, R.path.s, (size_t)R.path.n);
        tn += R.path.n;
      }
    }
  }
  int at = put(o, 0, "", &T.scheme);
  o[at++] = ':';
  at = put(o, at, "//", &T.auth);
  if (tn >= 0) at += remove_dots(tmp, tn, o + at);
  else at = put(o, at, "", &T.path);
  at = put(o, at, "?", &T.query);
  at = put(o, at, "#", &T.frag);
  o[at] = 0;
  *outn = at;
  return o;
}


int sp_utf8_decode(const unsigned char *s, int n, uint32_t *cp) {
  if (n <= 0) return 0;
  unsigned c = s[0];
  if (c < 0x80) {
    *cp = c;
    return 1;
  }
  int len;
  uint32_t v, min;
  if ((c & 0xE0) == 0xC0) len = 2, v = c & 0x1F, min = 0x80;
  else if ((c & 0xF0) == 0xE0) len = 3, v = c & 0x0F, min = 0x800;
  else if ((c & 0xF8) == 0xF0) len = 4, v = c & 0x07, min = 0x10000;
  else return 0;
  if (n < len) return 0;
  for (int i = 1; i < len; i++) {
    if ((s[i] & 0xC0) != 0x80) return 0;
    v = (v << 6) | (s[i] & 0x3F);
  }
  if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return 0;
  *cp = v;
  return len;
}
int sp_utf8_encode(uint32_t cp, char *out) {
  if (cp < 0x80) {
    out[0] = (char)cp;
    return 1;
  }
  if (cp < 0x800) {
    out[0] = (char)(0xC0 | (cp >> 6));
    out[1] = (char)(0x80 | (cp & 0x3F));
    return 2;
  }
  if (cp < 0x10000) {
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
  }
  out[0] = (char)(0xF0 | (cp >> 18));
  out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
  out[3] = (char)(0x80 | (cp & 0x3F));
  return 4;
}
