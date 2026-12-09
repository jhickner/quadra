#include "re.h"

#include <string.h>

enum { R_CHAR, R_SET, R_BOL, R_EOL, R_WB, R_NWB, R_GROUP, R_ALT, R_REP };

typedef struct node node;
struct node {
  int t, grp, min, max, lazy, nbr;
  unsigned char set[32];
  node *next, *body, **br;
};

struct quadra_re {
  node *root;
  int ngroups;
};

typedef struct {
  const char *p;
  quadra_arena *a;
  int ngroups;
  const char *err;
} P;

static node *mk(P *p, int t) {
  node *n = quadra_zalloc(p->a, sizeof *n);
  n->t = t;
  return n;
}

static void set_add(unsigned char *s, int c) { s[(unsigned char)c >> 3] |= (unsigned char)(1 << (c & 7)); }
static int set_has(const unsigned char *s, int c) { return s[(unsigned char)c >> 3] & (1 << (c & 7)); }

static void set_class(unsigned char *s, char k) {
  for (int c = 0; c < 256; c++) {
    int w = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c >= 0x80;
    int d = c >= '0' && c <= '9';
    int sp = c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
    int hit = k == 'w' ? w : k == 'W' ? !w : k == 'd' ? d : k == 'D' ? !d : k == 's' ? sp : !sp;
    if (hit) set_add(s, c);
  }
}

static int esc_char(char c) { return c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'f' ? '\f' : c == 'v' ? '\v' : c; }

static node *parse_alt(P *p);

static node *parse_atom(P *p) {
  char c = *p->p;
  node *n;
  if (c == '(') {
    p->p++;
    int grp = -1;
    if (p->p[0] == '?' && p->p[1] == ':') p->p += 2;
    else if (p->p[0] == '?') {
      p->err = "unsupported group";
      return 0;
    } else grp = ++p->ngroups;
    n = mk(p, R_GROUP);
    n->grp = grp;
    n->body = parse_alt(p);
    if (p->err) return 0;
    if (*p->p != ')') {
      p->err = "missing )";
      return 0;
    }
    p->p++;
    return n;
  }
  if (c == '[') {
    p->p++;
    n = mk(p, R_SET);
    int neg = 0;
    if (*p->p == '^') {
      neg = 1;
      p->p++;
    }
    int first = 1;
    while (*p->p && (*p->p != ']' || first)) {
      first = 0;
      int lo;
      if (*p->p == '\\' && p->p[1]) {
        char e = p->p[1];
        p->p += 2;
        if (strchr("wWdDsS", e)) {
          set_class(n->set, e);
          continue;
        }
        lo = esc_char(e);
      } else lo = (unsigned char)*p->p++;
      if (*p->p == '-' && p->p[1] && p->p[1] != ']') {
        p->p++;
        int hi;
        if (*p->p == '\\' && p->p[1]) {
          hi = esc_char(p->p[1]);
          p->p += 2;
        } else hi = (unsigned char)*p->p++;
        for (int k = lo; k <= hi; k++) set_add(n->set, k);
      } else set_add(n->set, lo);
    }
    if (*p->p != ']') {
      p->err = "missing ]";
      return 0;
    }
    p->p++;
    if (neg)
      for (int k = 0; k < 32; k++) n->set[k] = (unsigned char)~n->set[k];
    return n;
  }
  if (c == '.') {
    p->p++;
    n = mk(p, R_SET);
    for (int k = 0; k < 256; k++)
      if (k != '\n') set_add(n->set, k);
    return n;
  }
  if (c == '^') {
    p->p++;
    return mk(p, R_BOL);
  }
  if (c == '$') {
    p->p++;
    return mk(p, R_EOL);
  }
  if (c == '\\' && p->p[1]) {
    char e = p->p[1];
    p->p += 2;
    if (e == 'b') return mk(p, R_WB);
    if (e == 'B') return mk(p, R_NWB);
    if (strchr("wWdDsS", e)) {
      n = mk(p, R_SET);
      set_class(n->set, e);
      return n;
    }
    n = mk(p, R_CHAR);
    n->min = esc_char(e);
    return n;
  }
  p->p++;
  n = mk(p, R_CHAR);
  n->min = (unsigned char)c;
  return n;
}

static node *parse_seq(P *p) {
  node *head = 0, *tail = 0;
  while (*p->p && *p->p != '|' && *p->p != ')') {
    node *a = parse_atom(p);
    if (!a) return 0;
    char q = *p->p;
    if (q == '*' || q == '+' || q == '?' || q == '{') {
      int mn = 0, mx = -1;
      if (q == '{') {
        const char *s = p->p + 1;
        if (*s < '0' || *s > '9') goto lit;
        mn = 0;
        while (*s >= '0' && *s <= '9') mn = mn * 10 + (*s++ - '0');
        mx = mn;
        if (*s == ',') {
          s++;
          mx = -1;
          if (*s >= '0' && *s <= '9') {
            mx = 0;
            while (*s >= '0' && *s <= '9') mx = mx * 10 + (*s++ - '0');
          }
        }
        if (*s != '}') goto lit;
        p->p = s + 1;
      } else {
        p->p++;
        mn = q == '+' ? 1 : 0;
        mx = q == '?' ? 1 : -1;
      }
      node *r = mk(p, R_REP);
      r->body = a;
      r->min = mn;
      r->max = mx;
      if (*p->p == '?') {
        r->lazy = 1;
        p->p++;
      }
      a = r;
    }
  lit:
    if (!head) head = a;
    else tail->next = a;
    tail = a;
  }
  return head;
}

static node *parse_alt(P *p) {
  node *first = parse_seq(p);
  if (p->err) return 0;
  if (*p->p != '|') return first;
  node *alt = mk(p, R_ALT);
  node *br[64];
  int n = 0;
  br[n++] = first;
  while (*p->p == '|') {
    p->p++;
    node *b = parse_seq(p);
    if (p->err) return 0;
    if (n < 64) br[n++] = b;
  }
  alt->br = quadra_alloc(p->a, sizeof *alt->br * (size_t)n);
  memcpy(alt->br, br, sizeof *br * (size_t)n);
  alt->nbr = n;
  return alt;
}

quadra_re *quadra_re_compile(quadra_arena *a, const char *pattern, quadra_err *e) {
  P p = {pattern, a, 0, 0};
  node *root = parse_alt(&p);
  if (!p.err && *p.p) p.err = "unbalanced )";
  if (p.err) {
    quadra_fail(e, 400, "regex %s: %s", pattern, p.err);
    return 0;
  }
  if (p.ngroups >= QUADRA_RE_GROUPS) {
    quadra_fail(e, 400, "regex %s: too many groups", pattern);
    return 0;
  }
  quadra_re *re = quadra_zalloc(a, sizeof *re);
  re->root = root;
  re->ngroups = p.ngroups;
  return re;
}

enum { K_REP, K_ALT, K_GEND };

typedef struct cont cont;
struct cont {
  int k, count;
  long start;
  const node *n;
  const cont *up;
};

typedef struct {
  const char *s;
  long n, end;
  quadra_match *m;
  long steps;
} M;

static int run(M *c, const node *n, long i, const cont *k);

static int word(M *c, long i) {
  if (i < 0 || i >= c->n) return 0;
  unsigned char ch = (unsigned char)c->s[i];
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch >= 0x80;
}

static int rep_try(M *c, const node *r, long i, int count, const cont *k) {
  cont me = {K_REP, count, i, r, k};
  int can_more = r->max < 0 || count < r->max;
  if (!r->lazy) {
    if (can_more && run(c, r->body, i, &me)) return 1;
    return count >= r->min && run(c, r->next, i, k);
  }
  if (count >= r->min && run(c, r->next, i, k)) return 1;
  return can_more && run(c, r->body, i, &me);
}

static int pop(M *c, long i, const cont *k) {
  if (!k) {
    c->end = i;
    return 1;
  }
  if (k->k == K_ALT) return run(c, k->n->next, i, k->up);
  if (k->k == K_GEND) {
    int g = k->n->grp;
    long os = c->m->start[g], oe = c->m->end[g];
    c->m->start[g] = k->start;
    c->m->end[g] = i;
    if (run(c, k->n->next, i, k->up)) return 1;
    c->m->start[g] = os;
    c->m->end[g] = oe;
    return 0;
  }
  if (i == k->start && k->count + 1 > k->n->min) return run(c, k->n->next, i, k->up);
  return rep_try(c, k->n, i, k->count + 1, k->up);
}

static int run(M *c, const node *n, long i, const cont *k) {
  if (++c->steps > 5000000) return 0;
  for (;;) {
    if (!n) return pop(c, i, k);
    switch (n->t) {
      case R_CHAR:
        if (i >= c->n || (unsigned char)c->s[i] != n->min) return 0;
        i++;
        n = n->next;
        continue;
      case R_SET:
        if (i >= c->n || !set_has(n->set, (unsigned char)c->s[i])) return 0;
        i++;
        n = n->next;
        continue;
      case R_BOL:
        if (i != 0) return 0;
        n = n->next;
        continue;
      case R_EOL:
        if (!(i == c->n || (i == c->n - 1 && c->s[i] == '\n'))) return 0;
        n = n->next;
        continue;
      case R_WB:
      case R_NWB: {
        int b = word(c, i - 1) != word(c, i);
        if ((n->t == R_WB) != b) return 0;
        n = n->next;
        continue;
      }
      case R_GROUP: {
        if (n->grp < 0) {
          cont j = {K_ALT, 0, i, n, k};
          return run(c, n->body, i, &j);
        }
        cont g = {K_GEND, 0, i, n, k};
        return run(c, n->body, i, &g);
      }
      case R_ALT: {
        cont j = {K_ALT, 0, i, n, k};
        for (int b = 0; b < n->nbr; b++)
          if (run(c, n->br[b], i, &j)) return 1;
        return 0;
      }
      case R_REP: return rep_try(c, n, i, 0, k);
    }
    return 0;
  }
}

static int at(const quadra_re *re, const char *s, size_t n, long i, quadra_match *m) {
  M c = {s, (long)n, -1, m, 0};
  for (int g = 0; g < QUADRA_RE_GROUPS; g++) m->start[g] = m->end[g] = -1;
  m->ngroups = re->ngroups;
  if (!run(&c, re->root, i, 0)) return 0;
  m->start[0] = i;
  m->end[0] = c.end;
  return 1;
}

int quadra_re_search(const quadra_re *re, const char *s, size_t n, size_t from, quadra_match *m) {
  for (size_t i = from; i <= n; i++)
    if (at(re, s, n, (long)i, m)) return 1;
  return 0;
}

int quadra_re_match(const quadra_re *re, const char *s, size_t n, quadra_match *m) { return at(re, s, n, 0, m); }

int quadra_re_fullmatch(const quadra_re *re, const char *s, size_t n, quadra_match *m) {
  node end = {R_EOL, 0, 0, 0, 0, 0, {0}, 0, 0, 0};
  (void)end;
  if (!at(re, s, n, 0, m)) return 0;
  return m->end[0] == (long)n;
}
