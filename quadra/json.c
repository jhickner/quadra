#include "json.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static qj *mk(quadra_arena *a, int t) {
  qj *v = quadra_zalloc(a, sizeof *v);
  v->t = t;
  v->a = a;
  return v;
}

qj *qj_null(quadra_arena *a) { return mk(a, QJ_NULL); }

qj *qj_bool(quadra_arena *a, int b) {
  qj *v = mk(a, QJ_BOOL);
  v->b = !!b;
  return v;
}

qj *qj_int(quadra_arena *a, long long i) {
  qj *v = mk(a, QJ_INT);
  v->i = i;
  return v;
}

qj *qj_num(quadra_arena *a, double d) {
  qj *v = mk(a, QJ_NUM);
  v->d = d;
  return v;
}

qj *qj_strn(quadra_arena *a, const char *s, size_t n) {
  qj *v = mk(a, QJ_STR);
  v->str.s = quadra_strndup(a, s, n);
  v->str.len = n;
  return v;
}

qj *qj_str(quadra_arena *a, const char *s) { return s ? qj_strn(a, s, strlen(s)) : qj_null(a); }
qj *qj_sorn(quadra_arena *a, const char *s) { return s && *s ? qj_str(a, s) : qj_null(a); }

qj *qj_strf(quadra_arena *a, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  char *s = quadra_vprintf(a, fmt, ap);
  va_end(ap);
  qj *v = mk(a, QJ_STR);
  v->str.s = s;
  v->str.len = strlen(s);
  return v;
}

qj *qj_arr(quadra_arena *a) { return mk(a, QJ_ARR); }
qj *qj_obj(quadra_arena *a) { return mk(a, QJ_OBJ); }

static void grow(qj *o) {
  if (o->n < o->cap) return;
  int c = o->cap ? o->cap * 2 : 8;
  qj **v = quadra_alloc(o->a, sizeof *v * (size_t)c);
  if (o->n) memcpy(v, o->v, sizeof *v * (size_t)o->n);
  o->v = v;
  if (o->t == QJ_OBJ) {
    const char **k = quadra_alloc(o->a, sizeof *k * (size_t)c);
    if (o->n) memcpy(k, o->k, sizeof *k * (size_t)o->n);
    o->k = k;
  }
  o->cap = c;
}

static unsigned hkey(const char *s) {
  unsigned h = 2166136261u;
  while (*s) h = (h ^ (unsigned char)*s++) * 16777619u;
  return h;
}

static void hx_put(qj *o, int i) {
  unsigned m = (unsigned)o->hcap - 1;
  for (unsigned h = hkey(o->k[i]) & m;; h = (h + 1) & m)
    if (!o->hx[h]) {
      o->hx[h] = i + 1;
      return;
    }
}

static void hx_build(qj *o) {
  int cap = 64;
  while (cap < o->n * 2 + 2) cap *= 2;
  o->hx = quadra_zalloc(o->a, sizeof *o->hx * (size_t)cap);
  o->hcap = cap;
  for (int i = 0; i < o->n; i++) hx_put(o, i);
}

static int find(const qj *o, const char *k) {
  if (o->hx) {
    unsigned m = (unsigned)o->hcap - 1;
    for (unsigned h = hkey(k) & m; o->hx[h]; h = (h + 1) & m)
      if (!strcmp(o->k[o->hx[h] - 1], k)) return o->hx[h] - 1;
    return -1;
  }
  for (int i = 0; i < o->n; i++)
    if (!strcmp(o->k[i], k)) return i;
  return -1;
}

qj *qj_set(qj *o, const char *k, qj *v) {
  if (!o || o->t != QJ_OBJ) return o;
  if (!v) v = qj_null(o->a);
  int i = find(o, k);
  if (i >= 0) {
    o->v[i] = v;
    return o;
  }
  grow(o);
  o->k[o->n] = quadra_strdup(o->a, k);
  o->v[o->n++] = v;
  if (o->n > 16) {
    if (!o->hx || o->n * 2 > o->hcap) hx_build(o);
    else hx_put(o, o->n - 1);
  }
  return o;
}

qj *qj_del(qj *o, const char *k) {
  if (!o || o->t != QJ_OBJ) return o;
  o->hx = 0;
  o->hcap = 0;
  for (int i = 0; i < o->n; i++)
    if (!strcmp(o->k[i], k)) {
      memmove(o->k + i, o->k + i + 1, sizeof *o->k * (size_t)(o->n - i - 1));
      memmove(o->v + i, o->v + i + 1, sizeof *o->v * (size_t)(o->n - i - 1));
      o->n--;
      break;
    }
  return o;
}

qj *qj_get(const qj *o, const char *k) {
  if (!o || o->t != QJ_OBJ || !k) return 0;
  int i = find(o, k);
  return i >= 0 ? o->v[i] : 0;
}

qj *qj_path(const qj *o, const char *dotted) {
  char part[256];
  const qj *cur = o;
  while (cur && *dotted) {
    const char *d = strchr(dotted, '.');
    size_t n = d ? (size_t)(d - dotted) : strlen(dotted);
    if (n >= sizeof part) return 0;
    memcpy(part, dotted, n);
    part[n] = 0;
    cur = qj_get(cur, part);
    dotted += n + (d ? 1 : 0);
  }
  return (qj *)cur;
}

const char *qj_s(const qj *v) { return v && v->t == QJ_STR ? v->str.s : 0; }

long long qj_i(const qj *v) {
  if (!v) return 0;
  if (v->t == QJ_INT) return v->i;
  if (v->t == QJ_NUM) return (long long)v->d;
  if (v->t == QJ_BOOL) return v->b;
  if (v->t == QJ_STR) return atoll(v->str.s);
  return 0;
}

double qj_d(const qj *v) {
  if (!v) return 0;
  if (v->t == QJ_INT) return (double)v->i;
  if (v->t == QJ_NUM) return v->d;
  if (v->t == QJ_STR) return atof(v->str.s);
  return 0;
}

const char *qj_gs(const qj *o, const char *k) { return qj_s(qj_get(o, k)); }

long long qj_gi(const qj *o, const char *k, long long def) {
  qj *v = qj_get(o, k);
  if (!v || v->t == QJ_NULL || (v->t == QJ_STR && !*v->str.s)) return def;
  return qj_i(v);
}

int qj_gb(const qj *o, const char *k) { return qj_truthy(qj_get(o, k)); }

qj *qj_push(qj *a, qj *v) {
  if (!a || a->t != QJ_ARR) return a;
  if (!v) v = qj_null(a->a);
  grow(a);
  a->v[a->n++] = v;
  return a;
}

qj *qj_at(const qj *a, int i) { return a && (a->t == QJ_ARR || a->t == QJ_OBJ) && i >= 0 && i < a->n ? a->v[i] : 0; }
int qj_len(const qj *a) { return a && (a->t == QJ_ARR || a->t == QJ_OBJ) ? a->n : 0; }
const char *qj_key(const qj *o, int i) { return o && o->t == QJ_OBJ && i < o->n ? o->k[i] : 0; }
int qj_is(const qj *v, int t) { return v && v->t == t; }

int qj_truthy(const qj *v) {
  if (!v) return 0;
  switch (v->t) {
    case QJ_BOOL: return v->b;
    case QJ_INT: return v->i != 0;
    case QJ_NUM: return v->d != 0;
    case QJ_STR: return v->str.len > 0;
    case QJ_ARR:
    case QJ_OBJ: return v->n > 0;
  }
  return 0;
}

int qj_eq(const qj *a, const qj *b) {
  if (!a || !b) return a == b;
  if ((a->t == QJ_INT || a->t == QJ_NUM) && (b->t == QJ_INT || b->t == QJ_NUM)) return qj_d(a) == qj_d(b) || (isnan(qj_d(a)) && isnan(qj_d(b)));
  if (a->t != b->t) return 0;
  switch (a->t) {
    case QJ_NULL: return 1;
    case QJ_BOOL: return a->b == b->b;
    case QJ_STR: return a->str.len == b->str.len && !memcmp(a->str.s, b->str.s, a->str.len);
    case QJ_ARR:
      if (a->n != b->n) return 0;
      for (int i = 0; i < a->n; i++)
        if (!qj_eq(a->v[i], b->v[i])) return 0;
      return 1;
    case QJ_OBJ:
      if (a->n != b->n) return 0;
      for (int i = 0; i < a->n; i++)
        if (!qj_eq(a->v[i], qj_get(b, a->k[i]))) return 0;
      return 1;
  }
  return 0;
}

int qj_has_str(const qj *arr, const char *s) {
  if (!arr || !s) return 0;
  for (int i = 0; i < arr->n && arr->t == QJ_ARR; i++)
    if (qj_s(arr->v[i]) && !strcmp(qj_s(arr->v[i]), s)) return 1;
  return 0;
}

qj *qj_copy(quadra_arena *a, const qj *v) {
  if (!v) return qj_null(a);
  switch (v->t) {
    case QJ_NULL: return qj_null(a);
    case QJ_BOOL: return qj_bool(a, v->b);
    case QJ_INT: return qj_int(a, v->i);
    case QJ_NUM: return qj_num(a, v->d);
    case QJ_STR: return qj_strn(a, v->str.s, v->str.len);
    case QJ_ARR: {
      qj *o = qj_arr(a);
      for (int i = 0; i < v->n; i++) qj_push(o, qj_copy(a, v->v[i]));
      return o;
    }
    default: {
      qj *o = qj_obj(a);
      for (int i = 0; i < v->n; i++) qj_set(o, v->k[i], qj_copy(a, v->v[i]));
      return o;
    }
  }
}

qj *qj_merge(qj *dst, const qj *src) {
  for (int i = 0; src && src->t == QJ_OBJ && i < src->n; i++) qj_set(dst, src->k[i], src->v[i]);
  return dst;
}

void qj_sort(qj *arr, int (*cmp)(const void *, const void *)) {
  if (arr && arr->t == QJ_ARR && arr->n > 1) qsort(arr->v, (size_t)arr->n, sizeof *arr->v, cmp);
}

int qj_cmp_str(const void *x, const void *y) {
  const char *a = qj_s(*(qj *const *)x), *b = qj_s(*(qj *const *)y);
  return strcmp(a ? a : "", b ? b : "");
}

qj *qj_slice(quadra_arena *a, const qj *arr, int from, int to) {
  qj *o = qj_arr(a);
  int n = qj_len(arr);
  if (from < 0) from = 0;
  if (to > n) to = n;
  for (int i = from; i < to; i++) qj_push(o, arr->v[i]);
  return o;
}

typedef struct {
  const char *s, *e;
  quadra_arena *a;
  const char *err;
} P;

static void ws(P *p) {
  while (p->s < p->e && (*p->s == ' ' || *p->s == '\t' || *p->s == '\n' || *p->s == '\r')) p->s++;
}

static void utf8(quadra_buf *b, unsigned cp) {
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

static int hex4(const char *s, unsigned *v) {
  *v = 0;
  for (int i = 0; i < 4; i++) {
    char c = s[i];
    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (d < 0) return -1;
    *v = *v * 16 + (unsigned)d;
  }
  return 0;
}

static qj *pstr(P *p) {
  p->s++;
  const char *st = p->s;
  while (p->s < p->e && *p->s != '"' && *p->s != '\\') p->s++;
  if (p->s < p->e && *p->s == '"') {
    qj *v = qj_strn(p->a, st, (size_t)(p->s - st));
    p->s++;
    return v;
  }
  quadra_buf b = {0};
  quadra_buf_putn(&b, st, (size_t)(p->s - st));
  while (p->s < p->e && *p->s != '"') {
    if (*p->s == '\\') {
      p->s++;
      if (p->s >= p->e) break;
      char c = *p->s++;
      switch (c) {
        case 'n': quadra_buf_putc(&b, '\n'); break;
        case 't': quadra_buf_putc(&b, '\t'); break;
        case 'r': quadra_buf_putc(&b, '\r'); break;
        case 'b': quadra_buf_putc(&b, '\b'); break;
        case 'f': quadra_buf_putc(&b, '\f'); break;
        case 'u': {
          unsigned cp;
          if (p->e - p->s < 4 || hex4(p->s, &cp)) {
            p->err = "bad \\u escape";
            quadra_buf_free(&b);
            return 0;
          }
          p->s += 4;
          if (cp >= 0xD800 && cp < 0xDC00 && p->e - p->s >= 6 && p->s[0] == '\\' && p->s[1] == 'u') {
            unsigned lo;
            if (!hex4(p->s + 2, &lo) && lo >= 0xDC00 && lo < 0xE000) {
              cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
              p->s += 6;
            }
          }
          utf8(&b, cp);
          break;
        }
        default: quadra_buf_putc(&b, c);
      }
    } else quadra_buf_putc(&b, *p->s++);
  }
  if (p->s >= p->e) {
    p->err = "unterminated string";
    quadra_buf_free(&b);
    return 0;
  }
  p->s++;
  qj *v = qj_strn(p->a, b.p ? b.p : "", b.n);
  quadra_buf_free(&b);
  return v;
}

static qj *pval(P *p, int depth) {
  ws(p);
  if (p->s >= p->e) {
    p->err = "unexpected end of JSON";
    return 0;
  }
  if (depth > 200) {
    p->err = "JSON nested too deeply";
    return 0;
  }
  char c = *p->s;
  if (c == '"') return pstr(p);
  if (c == '{') {
    p->s++;
    qj *o = qj_obj(p->a);
    ws(p);
    if (p->s < p->e && *p->s == '}') {
      p->s++;
      return o;
    }
    for (;;) {
      ws(p);
      if (p->s >= p->e || *p->s != '"') {
        p->err = "expected a key";
        return 0;
      }
      qj *k = pstr(p);
      if (!k) return 0;
      ws(p);
      if (p->s >= p->e || *p->s != ':') {
        p->err = "expected :";
        return 0;
      }
      p->s++;
      qj *v = pval(p, depth + 1);
      if (!v) return 0;
      qj_set(o, k->str.s, v);
      ws(p);
      if (p->s < p->e && *p->s == ',') {
        p->s++;
        continue;
      }
      if (p->s < p->e && *p->s == '}') {
        p->s++;
        return o;
      }
      p->err = "expected , or }";
      return 0;
    }
  }
  if (c == '[') {
    p->s++;
    qj *o = qj_arr(p->a);
    ws(p);
    if (p->s < p->e && *p->s == ']') {
      p->s++;
      return o;
    }
    for (;;) {
      qj *v = pval(p, depth + 1);
      if (!v) return 0;
      qj_push(o, v);
      ws(p);
      if (p->s < p->e && *p->s == ',') {
        p->s++;
        continue;
      }
      if (p->s < p->e && *p->s == ']') {
        p->s++;
        return o;
      }
      p->err = "expected , or ]";
      return 0;
    }
  }
  if (p->e - p->s >= 4 && !memcmp(p->s, "true", 4)) {
    p->s += 4;
    return qj_bool(p->a, 1);
  }
  if (p->e - p->s >= 5 && !memcmp(p->s, "false", 5)) {
    p->s += 5;
    return qj_bool(p->a, 0);
  }
  if (p->e - p->s >= 4 && !memcmp(p->s, "null", 4)) {
    p->s += 4;
    return qj_null(p->a);
  }
  if (p->e - p->s >= 3 && !memcmp(p->s, "NaN", 3)) {
    p->s += 3;
    return qj_num(p->a, NAN);
  }
  if (p->e - p->s >= 8 && !memcmp(p->s, "Infinity", 8)) {
    p->s += 8;
    return qj_num(p->a, INFINITY);
  }
  if (p->e - p->s >= 9 && !memcmp(p->s, "-Infinity", 9)) {
    p->s += 9;
    return qj_num(p->a, -INFINITY);
  }
  if (c == '-' || (c >= '0' && c <= '9')) {
    const char *st = p->s;
    int isf = 0;
    if (*p->s == '-') p->s++;
    while (p->s < p->e && ((*p->s >= '0' && *p->s <= '9') || *p->s == '.' || *p->s == 'e' || *p->s == 'E' || *p->s == '+' || *p->s == '-')) {
      if (*p->s == '.' || *p->s == 'e' || *p->s == 'E') isf = 1;
      p->s++;
    }
    char tmp[64];
    size_t n = (size_t)(p->s - st);
    if (n >= sizeof tmp) {
      p->err = "number too long";
      return 0;
    }
    memcpy(tmp, st, n);
    tmp[n] = 0;
    if (!isf && n < 19) return qj_int(p->a, atoll(tmp));
    return qj_num(p->a, strtod(tmp, 0));
  }
  p->err = "unexpected character in JSON";
  return 0;
}

qj *qj_parse(quadra_arena *a, const char *s, size_t n, quadra_err *e) {
  P p = {s, s + n, a, 0};
  qj *v = pval(&p, 0);
  if (v) {
    ws(&p);
    if (p.s < p.e) {
      v = 0;
      p.err = "trailing data after JSON";
    }
  }
  if (!v) quadra_fail(e, 400, "%s", p.err ? p.err : "bad JSON");
  return v;
}

void qj_emit_str(quadra_buf *b, const char *s, size_t n) {
  quadra_buf_putc(b, '"');
  size_t from = 0;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c >= 0x20 && c != '"' && c != '\\') continue;
    quadra_buf_putn(b, s + from, i - from);
    from = i + 1;
    if (c == '"') quadra_buf_put(b, "\\\"");
    else if (c == '\\') quadra_buf_put(b, "\\\\");
    else if (c == '\n') quadra_buf_put(b, "\\n");
    else if (c == '\r') quadra_buf_put(b, "\\r");
    else if (c == '\t') quadra_buf_put(b, "\\t");
    else quadra_buf_printf(b, "\\u%04x", c);
  }
  quadra_buf_putn(b, s + from, n - from);
  quadra_buf_putc(b, '"');
}

static int fmt_g(char *buf, int prec, double d) {
  if (prec < 1 || prec > 17) return 0;
  return snprintf(buf, 36, "%.*g", prec, d) < 36;
}

char *qj_num_text(char *buf, double d) {
  if (isnan(d)) {
    snprintf(buf, 40, "NaN");
    return buf;
  }
  if (isinf(d)) {
    snprintf(buf, 40, "%s", d > 0 ? "Infinity" : "-Infinity");
    return buf;
  }
  int lo = 1, hi = 17;
  while (lo < hi) {
    int mid = (lo + hi) / 2;
    if (fmt_g(buf, mid, d) && strtod(buf, 0) == d) hi = mid;
    else lo = mid + 1;
  }
  while (lo > 1) {
    if (!fmt_g(buf, lo - 1, d) || strtod(buf, 0) != d) break;
    lo--;
  }
  fmt_g(buf, lo, d);
  size_t n = strlen(buf);
  if (!strpbrk(buf, ".en") && n + 3 <= 40) snprintf(buf + n, 40 - n, ".0");
  return buf;
}

void qj_emit(quadra_buf *b, const qj *v) {
  char t[40];
  if (!v) {
    quadra_buf_put(b, "null");
    return;
  }
  switch (v->t) {
    case QJ_NULL: quadra_buf_put(b, "null"); break;
    case QJ_BOOL: quadra_buf_put(b, v->b ? "true" : "false"); break;
    case QJ_INT: quadra_buf_printf(b, "%lld", v->i); break;
    case QJ_NUM: quadra_buf_put(b, qj_num_text(t, v->d)); break;
    case QJ_STR: qj_emit_str(b, v->str.s, v->str.len); break;
    case QJ_ARR:
      quadra_buf_putc(b, '[');
      for (int i = 0; i < v->n; i++) {
        if (i) quadra_buf_putn(b, ", ", 2);
        qj_emit(b, v->v[i]);
      }
      quadra_buf_putc(b, ']');
      break;
    case QJ_OBJ:
      quadra_buf_putc(b, '{');
      for (int i = 0; i < v->n; i++) {
        if (i) quadra_buf_putn(b, ", ", 2);
        qj_emit_str(b, v->k[i], strlen(v->k[i]));
        quadra_buf_putn(b, ": ", 2);
        qj_emit(b, v->v[i]);
      }
      quadra_buf_putc(b, '}');
      break;
  }
}

char *qj_text(quadra_arena *a, const qj *v) {
  quadra_buf b = {0};
  qj_emit(&b, v);
  return quadra_buf_take(&b, a);
}
