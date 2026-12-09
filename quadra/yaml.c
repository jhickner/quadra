#include "yaml.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  const char *s;
  size_t n;
  int ind;
} line;

typedef struct {
  quadra_arena *a;
  line *L;
  int nl, i;
  const char *err;
  int errline;
} Y;

static int blank(const line *l) {
  for (size_t i = (size_t)l->ind; i < l->n; i++) {
    if (l->s[i] == '#') return 1;
    if (l->s[i] != ' ' && l->s[i] != '\t' && l->s[i] != '\r') return 0;
  }
  return 1;
}

static size_t content_len(const char *s, size_t n) {
  char q = 0;
  int depth = 0;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (q) {
      if (q == '"' && c == '\\') i++;
      else if (c == q) {
        if (q == '\'' && i + 1 < n && s[i + 1] == '\'') i++;
        else q = 0;
      }
      continue;
    }
    if ((c == '"' || c == '\'') && (i == 0 || strchr(" \t[{,:", s[i - 1]))) q = c;
    else if (c == '[' || c == '{') depth++;
    else if (c == ']' || c == '}') depth--;
    else if (c == '#' && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t')) n = i;
  }
  while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) n--;
  (void)depth;
  return n;
}

static qj *scalar(quadra_arena *a, const char *s, size_t n) {
  while (n && (*s == ' ' || *s == '\t')) s++, n--;
  while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) n--;
  if (!n) return qj_null(a);
  char *t = quadra_strndup(a, s, n);
  if (!strcmp(t, "~") || !strcmp(t, "null") || !strcmp(t, "Null") || !strcmp(t, "NULL")) return qj_null(a);
  static const char *T[] = {"true", "True", "TRUE", "yes", "Yes", "YES", "on", "On", "ON", 0};
  static const char *F[] = {"false", "False", "FALSE", "no", "No", "NO", "off", "Off", "OFF", 0};
  for (int i = 0; T[i]; i++)
    if (!strcmp(t, T[i])) return qj_bool(a, 1);
  for (int i = 0; F[i]; i++)
    if (!strcmp(t, F[i])) return qj_bool(a, 0);
  const char *p = t;
  if (*p == '-' || *p == '+') p++;
  if (*p && isdigit((unsigned char)*p)) {
    char *end;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
      long long v = strtoll(t, &end, 16);
      if (!*end) return qj_int(a, v);
    }
    int allnum = 1, dot = 0, e = 0;
    for (const char *q = p; *q; q++) {
      if (*q == '.') dot++;
      else if (*q == 'e' || *q == 'E') {
        e++;
        if (q[1] == '-' || q[1] == '+') q++;
      } else if (!isdigit((unsigned char)*q) && *q != '_') allnum = 0;
    }
    if (allnum && !dot && !e) return qj_int(a, strtoll(t, 0, 10));
    if (allnum && dot <= 1 && e <= 1) {
      double d = strtod(t, &end);
      if (!*end) return qj_num(a, d);
    }
  }
  return qj_strn(a, t, n);
}

static qj *quoted(Y *y, const char **ps, const char *e) {
  const char *s = *ps;
  char q = *s++;
  quadra_buf b = {0};
  while (s < e) {
    if (q == '\'' && *s == '\'') {
      if (s + 1 < e && s[1] == '\'') {
        quadra_buf_putc(&b, '\'');
        s += 2;
        continue;
      }
      break;
    }
    if (q == '"' && *s == '"') break;
    if (q == '"' && *s == '\\' && s + 1 < e) {
      s++;
      char c = *s++;
      switch (c) {
        case 'n': quadra_buf_putc(&b, '\n'); break;
        case 't': quadra_buf_putc(&b, '\t'); break;
        case 'r': quadra_buf_putc(&b, '\r'); break;
        case '0': quadra_buf_putc(&b, 0); break;
        case 'x':
        case 'u': {
          int w = c == 'x' ? 2 : 4;
          unsigned cp = 0;
          for (int i = 0; i < w && s < e; i++, s++) cp = cp * 16 + (unsigned)(isdigit((unsigned char)*s) ? *s - '0' : (tolower((unsigned char)*s) - 'a' + 10));
          char t[4];
          if (cp < 0x80) quadra_buf_putc(&b, (char)cp);
          else if (cp < 0x800) {
            t[0] = (char)(0xC0 | cp >> 6);
            t[1] = (char)(0x80 | (cp & 63));
            quadra_buf_putn(&b, t, 2);
          } else {
            t[0] = (char)(0xE0 | cp >> 12);
            t[1] = (char)(0x80 | (cp >> 6 & 63));
            t[2] = (char)(0x80 | (cp & 63));
            quadra_buf_putn(&b, t, 3);
          }
          break;
        }
        case '\n': break;
        default: quadra_buf_putc(&b, c);
      }
      continue;
    }
    if (*s == '\n') {
      while (b.n && b.p[b.n - 1] == ' ') b.n--;
      quadra_buf_putc(&b, ' ');
      s++;
      while (s < e && (*s == ' ' || *s == '\t')) s++;
      continue;
    }
    quadra_buf_putc(&b, *s++);
  }
  if (s >= e) {
    y->err = "unterminated quoted string";
    quadra_buf_free(&b);
    return 0;
  }
  *ps = s + 1;
  qj *v = qj_strn(y->a, b.p ? b.p : "", b.n);
  quadra_buf_free(&b);
  return v;
}

static void fws(const char **s, const char *e) {
  while (*s < e && (**s == ' ' || **s == '\t' || **s == '\n' || **s == '\r')) (*s)++;
}

static qj *flow(Y *y, const char **ps, const char *e, int depth);

static qj *flow_item(Y *y, const char **ps, const char *e, int depth, const char *stops) {
  fws(ps, e);
  const char *s = *ps;
  if (s < e && (*s == '[' || *s == '{')) return flow(y, ps, e, depth + 1);
  if (s < e && (*s == '"' || *s == '\'')) return quoted(y, ps, e);
  const char *st = s;
  while (s < e && !strchr(stops, *s)) {
    if (*s == ':' && strchr(stops, '}') && (s + 1 >= e || s[1] == ' ' || s[1] == ',' || s[1] == '}')) break;
    s++;
  }
  *ps = s;
  return scalar(y->a, st, (size_t)(s - st));
}

static qj *flow(Y *y, const char **ps, const char *e, int depth) {
  if (depth > 100) {
    y->err = "flow nested too deeply";
    return 0;
  }
  const char *s = *ps;
  char open = *s++;
  char close = open == '[' ? ']' : '}';
  qj *out = open == '[' ? qj_arr(y->a) : qj_obj(y->a);
  for (;;) {
    fws(&s, e);
    if (s >= e) {
      y->err = "unterminated flow collection";
      return 0;
    }
    if (*s == close) {
      s++;
      break;
    }
    if (open == '[') {
      qj *v = flow_item(y, &s, e, depth, ",]");
      if (!v) return 0;
      qj_push(out, v);
    } else {
      qj *k = flow_item(y, &s, e, depth, ",:}");
      if (!k) return 0;
      fws(&s, e);
      qj *v = qj_null(y->a);
      if (s < e && *s == ':') {
        s++;
        v = flow_item(y, &s, e, depth, ",}");
        if (!v) return 0;
      }
      const char *ks = qj_s(k);
      char tmp[32];
      if (!ks) ks = k->t == QJ_INT ? (snprintf(tmp, sizeof tmp, "%lld", k->i), tmp) : k->t == QJ_BOOL ? (k->b ? "true" : "false") : "";
      qj_set(out, ks, v);
    }
    fws(&s, e);
    if (s < e && *s == ',') s++;
    else if (s < e && *s != close) {
      y->err = "unexpected character in flow collection";
      return 0;
    }
  }
  *ps = s;
  return out;
}

static qj *block(Y *y, int ind);

static int next_content(Y *y) {
  while (y->i < y->nl && blank(&y->L[y->i])) y->i++;
  return y->i < y->nl;
}

static qj *block_scalar(Y *y, const char *hdr, int parent) {
  int keep = strchr(hdr, '+') != 0, strip = strchr(hdr, '-') != 0, fold = hdr[0] == '>';
  int ind = -1;
  quadra_buf b = {0};
  int pending = 0;
  while (y->i < y->nl) {
    line *l = &y->L[y->i];
    int isblank = 1;
    for (size_t k = 0; k < l->n; k++)
      if (l->s[k] != ' ' && l->s[k] != '\r') {
        isblank = 0;
        break;
      }
    if (isblank) {
      pending++;
      y->i++;
      continue;
    }
    if (ind < 0) ind = l->ind;
    if (l->ind < ind || l->ind <= parent) break;
    for (int k = 0; k < pending; k++) quadra_buf_putc(&b, '\n');
    if (b.n && !pending) quadra_buf_putc(&b, fold ? ' ' : '\n');
    else if (pending && fold && b.n) {
    } else if (pending && b.n) quadra_buf_putc(&b, '\n');
    pending = 0;
    size_t n = l->n;
    while (n && l->s[n - 1] == '\r') n--;
    quadra_buf_putn(&b, l->s + ind, n - (size_t)ind);
    y->i++;
  }
  if (b.n && !strip) quadra_buf_putc(&b, '\n');
  if (keep)
    for (int k = 0; k < pending; k++) quadra_buf_putc(&b, '\n');
  qj *v = qj_strn(y->a, b.p ? b.p : "", b.n);
  quadra_buf_free(&b);
  return v;
}

static int closed(const char *s, size_t n) {
  int depth = 0;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (c == '"') {
      for (i++; i < n && s[i] != '"'; i++)
        if (s[i] == '\\') i++;
      if (i >= n) return 0;
    } else if (c == '\'') {
      for (i++; i < n; i++)
        if (s[i] == '\'') {
          if (i + 1 < n && s[i + 1] == '\'') i++;
          else break;
        }
      if (i >= n) return 0;
    } else if (c == '[' || c == '{') depth++;
    else if (c == ']' || c == '}') depth--;
    if (depth <= 0 && (c == '"' || c == '\'' || c == ']' || c == '}')) return 1;
  }
  return 0;
}

static qj *inline_value(Y *y, const char *s, size_t n, int ind) {
  while (n && (*s == ' ' || *s == '\t')) s++, n--;
  if (!n) {
    if (!next_content(y)) return qj_null(y->a);
    line *l = &y->L[y->i];
    if (l->ind > ind || (l->ind == ind && l->s[l->ind] == '-' && (l->n == (size_t)l->ind + 1 || l->s[l->ind + 1] == ' ')))
      return block(y, l->ind);
    return qj_null(y->a);
  }
  if (*s == '|' || *s == '>') return block_scalar(y, quadra_strndup(y->a, s, n), ind);
  if (*s == '[' || *s == '{' || *s == '"' || *s == '\'') {
    quadra_buf b = {0};
    quadra_buf_putn(&b, s, n);
    while (!closed(b.p, b.n) && y->i < y->nl) {
      line *l = &y->L[y->i++];
      quadra_buf_putc(&b, '\n');
      quadra_buf_putn(&b, l->s, content_len(l->s, l->n));
    }
    const char *p = b.p, *e = b.p + b.n;
    qj *v = (*s == '"' || *s == '\'') ? quoted(y, &p, e) : flow(y, &p, e, 0);
    if (v) {
      fws(&p, e);
      if (p < e && (*s == '"' || *s == '\'')) v = scalar(y->a, s, n);
    }
    quadra_buf_free(&b);
    return v;
  }
  return scalar(y->a, s, n);
}

static int key_split(const char *s, size_t n, size_t *klen, size_t *vstart) {
  char q = 0;
  if (n && (s[0] == '"' || s[0] == '\'')) {
    q = s[0];
    size_t i = 1;
    while (i < n && s[i] != q) i += s[i] == '\\' && q == '"' ? 2 : 1;
    if (i >= n) return 0;
    size_t j = i + 1;
    while (j < n && s[j] == ' ') j++;
    if (j < n && s[j] == ':' && (j + 1 == n || s[j + 1] == ' ')) {
      *klen = i + 1;
      *vstart = j + 1;
      return 1;
    }
    return 0;
  }
  for (size_t i = 0; i < n; i++) {
    if (s[i] == ':' && (i + 1 == n || s[i + 1] == ' ' || s[i + 1] == '\t')) {
      *klen = i;
      *vstart = i + 1;
      return 1;
    }
    if (i == 0 && (s[i] == '[' || s[i] == '{')) return 0;
  }
  return 0;
}

static qj *block(Y *y, int ind) {
  if (!next_content(y)) return qj_null(y->a);
  line *first = &y->L[y->i];
  int isseq = first->s[first->ind] == '-' && (first->n == (size_t)first->ind + 1 || first->s[first->ind + 1] == ' ');
  qj *out = isseq ? qj_arr(y->a) : qj_obj(y->a);
  while (next_content(y)) {
    line *l = &y->L[y->i];
    if (l->ind < ind) break;
    if (l->ind > ind) {
      y->err = "bad indentation";
      y->errline = y->i + 1;
      return 0;
    }
    const char *s = l->s + l->ind;
    size_t n = content_len(s, l->n - (size_t)l->ind);
    if (isseq) {
      if (!(s[0] == '-' && (n == 1 || s[1] == ' '))) break;
      size_t k = 1;
      while (k < n && s[k] == ' ') k++;
      if (k >= n) {
        y->i++;
        qj *v = inline_value(y, "", 0, ind);
        if (!v) return 0;
        qj_push(out, v);
        continue;
      }
      size_t kl, vs;
      if (key_split(s + k, n - k, &kl, &vs) && s[k] != '[' && s[k] != '{') {
        char *dup = quadra_strndup(y->a, l->s, l->n);
        memset(dup + l->ind, ' ', k);
        l->s = dup;
        l->ind = ind + (int)k;
        qj *v = block(y, l->ind);
        if (!v) return 0;
        qj_push(out, v);
      } else {
        y->i++;
        qj *v = inline_value(y, s + k, n - k, ind);
        if (!v) return 0;
        qj_push(out, v);
      }
    } else {
      size_t kl, vs;
      if (!key_split(s, n, &kl, &vs)) {
        y->err = "expected key: value";
        y->errline = y->i + 1;
        return 0;
      }
      const char *ks = s;
      qj *kq = 0;
      if (s[0] == '"' || s[0] == '\'') {
        const char *p = s;
        kq = quoted(y, &p, s + kl);
        if (!kq) return 0;
      }
      char *key = kq ? (char *)qj_s(kq) : quadra_strndup(y->a, ks, kl);
      if (!kq) {
        size_t m = strlen(key);
        while (m && key[m - 1] == ' ') key[--m] = 0;
      }
      y->i++;
      qj *v = inline_value(y, s + vs, n - vs, ind);
      if (!v) return 0;
      qj_set(out, key, v);
    }
  }
  return out;
}

qj *quadra_yaml_parse(quadra_arena *a, const char *text, size_t n, quadra_err *e) {
  Y y = {a, 0, 0, 0, 0, 0};
  int cap = 64;
  y.L = quadra_alloc(a, sizeof *y.L * (size_t)cap);
  size_t i = 0;
  if (n >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3)) i = 3;
  while (i < n) {
    size_t j = i;
    while (j < n && text[j] != '\n') j++;
    if (y.nl == cap) {
      line *L = quadra_alloc(a, sizeof *L * (size_t)cap * 2);
      memcpy(L, y.L, sizeof *L * (size_t)cap);
      y.L = L;
      cap *= 2;
    }
    line *l = &y.L[y.nl++];
    l->s = text + i;
    l->n = j - i;
    l->ind = 0;
    while ((size_t)l->ind < l->n && l->s[l->ind] == ' ') l->ind++;
    if (l->n >= 3 && !memcmp(l->s, "---", 3) && (l->n == 3 || l->s[3] == ' ')) l->n = 0, l->ind = 0;
    i = j + 1;
  }
  if (!next_content(&y)) return qj_null(a);
  int ind = y.L[y.i].ind;
  const char *s = y.L[y.i].s + ind;
  size_t cl = content_len(s, y.L[y.i].n - (size_t)ind);
  size_t kl, vs;
  qj *v;
  if (!(s[0] == '-' && (cl == 1 || s[1] == ' ')) && !key_split(s, cl, &kl, &vs)) {
    y.i++;
    v = inline_value(&y, s, cl, -1);
  } else v = block(&y, ind);
  if (v && next_content(&y) && !y.err) {
    y.err = "unexpected content";
    y.errline = y.i + 1;
  }
  if (!v || y.err) {
    quadra_fail(e, 400, "YAML: %s%s", y.err ? y.err : "parse error", y.errline ? quadra_printf(a, " at line %d", y.errline) : "");
    return 0;
  }
  return v;
}

char *quadra_env_expand(quadra_arena *a, const char *text) {
  quadra_buf b = {0};
  const char *s = text;
  while (*s) {
    if (s[0] == '$' && s[1] == '{') {
      const char *p = s + 2, *st = p;
      while (*p && (isalnum((unsigned char)*p) || *p == '_')) p++;
      if (p > st && (*p == '}' || (p[0] == ':' && p[1] == '-'))) {
        char *name = quadra_strndup(a, st, (size_t)(p - st));
        const char *def = "";
        size_t dl = 0;
        if (*p == ':') {
          p += 2;
          const char *ds = p;
          while (*p && *p != '}') p++;
          if (!*p) goto plain;
          def = ds;
          dl = (size_t)(p - ds);
        }
        const char *v = getenv(name);
        if (v && *v) quadra_buf_put(&b, v);
        else quadra_buf_putn(&b, def, dl);
        s = p + 1;
        continue;
      }
    }
  plain:
    quadra_buf_putc(&b, *s++);
  }
  return quadra_buf_take(&b, a);
}

static int needs_quote(const char *s) {
  if (!*s) return 1;
  if (strchr("-?:,[]{}#&*!|>'\"%@` ", s[0])) return 1;
  for (const char *p = s; *p; p++)
    if (*p == '\n' || (*p == ':' && (p[1] == ' ' || !p[1])) || (*p == '#' && p > s && p[-1] == ' ')) return 1;
  if (s[strlen(s) - 1] == ' ') return 1;
  quadra_arena tmp = {0};
  qj *v = scalar(&tmp, s, strlen(s));
  int q = v->t != QJ_STR;
  quadra_arena_reset(&tmp);
  return q;
}

static void emit_scalar(quadra_buf *b, const qj *v) {
  char t[40];
  switch (v ? v->t : QJ_NULL) {
    case QJ_NULL: quadra_buf_put(b, "null"); break;
    case QJ_BOOL: quadra_buf_put(b, v->b ? "true" : "false"); break;
    case QJ_INT: quadra_buf_printf(b, "%lld", v->i); break;
    case QJ_NUM: quadra_buf_put(b, qj_num_text(t, v->d)); break;
    case QJ_STR:
      if (needs_quote(v->str.s)) qj_emit_str(b, v->str.s, v->str.len);
      else quadra_buf_put(b, v->str.s);
      break;
    default: qj_emit(b, v);
  }
}

void quadra_yaml_emit(quadra_buf *b, const qj *v, int indent) {
  if (v && v->t == QJ_OBJ) {
    if (!v->n) {
      quadra_buf_put(b, "{}\n");
      return;
    }
    for (int i = 0; i < v->n; i++) {
      quadra_buf_printf(b, "%*s", indent, "");
      qj tmpk = {.t = QJ_STR};
      tmpk.str.s = v->k[i];
      tmpk.str.len = strlen(v->k[i]);
      emit_scalar(b, &tmpk);
      qj *x = v->v[i];
      if ((x->t == QJ_OBJ || x->t == QJ_ARR) && x->n) {
        quadra_buf_put(b, ":\n");
        quadra_yaml_emit(b, x, indent + 2);
      } else {
        quadra_buf_put(b, ": ");
        if (x->t == QJ_ARR) quadra_buf_put(b, "[]");
        else if (x->t == QJ_OBJ) quadra_buf_put(b, "{}");
        else emit_scalar(b, x);
        quadra_buf_putc(b, '\n');
      }
    }
  } else if (v && v->t == QJ_ARR) {
    if (!v->n) {
      quadra_buf_put(b, "[]\n");
      return;
    }
    for (int i = 0; i < v->n; i++) {
      qj *x = v->v[i];
      quadra_buf_printf(b, "%*s- ", indent, "");
      if (x->t == QJ_OBJ && x->n) {
        quadra_buf view = {0};
        quadra_yaml_emit(&view, x, indent + 2);
        quadra_buf_put(b, view.p + indent + 2);
        quadra_buf_free(&view);
      } else if (x->t == QJ_ARR && x->n) {
        quadra_buf_putc(b, '\n');
        quadra_yaml_emit(b, x, indent + 2);
      } else {
        emit_scalar(b, x);
        quadra_buf_putc(b, '\n');
      }
    }
  } else {
    emit_scalar(b, v);
    quadra_buf_putc(b, '\n');
  }
}
