#include "federate.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http.h"
#include "terms.h"

static size_t iri_end(const char *t, size_t i, size_t n) {
  if (t[i] != '<') return 0;
  for (size_t j = i + 1; j < n; j++) {
    char c = t[j];
    if (c == '>') return j + 1;
    if (c == '<' || c == '"' || c == '{' || c == '}' || c == '|' || c == '^' || c == '`' || c == '\\' || isspace((unsigned char)c)) return 0;
  }
  return 0;
}

static size_t skip(const char *t, size_t i, size_t n) {
  char c = t[i];
  if (c == '#') {
    const char *nl = memchr(t + i, '\n', n - i);
    return nl ? (size_t)(nl - t) + 1 : n;
  }
  if (c == '"' || c == '\'') {
    if (i + 2 < n && t[i + 1] == c && t[i + 2] == c) {
      for (size_t j = i + 3; j + 2 < n; j++)
        if (t[j] == c && t[j + 1] == c && t[j + 2] == c) return j + 3;
      return n;
    }
    size_t j = i + 1;
    while (j < n && t[j] != c) j += t[j] == '\\' ? 2 : 1;
    return j + 1 > n ? n : j + 1;
  }
  if (c == '<') return iri_end(t, i, n);
  return 0;
}

static int wordc(char c) { return isalnum((unsigned char)c) || c == '_'; }

typedef struct {
  size_t start, end;
  const char *ep;
  int pname, silent;
  const char *body;
} svc;

static int find_services(quadra_arena *a, const char *t, svc *out, int max, quadra_err *e) {
  size_t n = strlen(t), i = 0;
  int k = 0;
  while (i < n) {
    size_t j = skip(t, i, n);
    if (j) {
      i = j;
      continue;
    }
    if (n - i >= 7 && !strncasecmp(t + i, "SERVICE", 7) && (i == 0 || !(wordc(t[i - 1]) || t[i - 1] == ':' || t[i - 1] == '?' || t[i - 1] == '$')) &&
        !(i + 7 < n && (wordc(t[i + 7]) || t[i + 7] == ':'))) {
      size_t p = i + 7;
      while (p < n && isspace((unsigned char)t[p])) p++;
      int silent = 0;
      if (n - p >= 6 && !strncasecmp(t + p, "SILENT", 6) && !(p + 6 < n && wordc(t[p + 6]))) {
        silent = 1;
        p += 6;
        while (p < n && isspace((unsigned char)t[p])) p++;
      }
      svc s = {i, 0, 0, 0, silent, 0};
      if (t[p] == '<') {
        size_t q = iri_end(t, p, n);
        if (!q) return quadra_fail(e, 400, "SERVICE needs an endpoint IRI");
        s.ep = quadra_strndup(a, t + p + 1, q - p - 2);
        p = q;
      } else {
        size_t q = p;
        if (t[q] == '?' || t[q] == '$') return quadra_fail(e, 400, "SERVICE endpoint must be an IRI");
        while (q < n && (wordc(t[q]) || t[q] == '.' || t[q] == '-')) q++;
        if (q >= n || t[q] != ':') return quadra_fail(e, 400, "SERVICE endpoint must be an IRI");
        q++;
        while (q < n && (wordc(t[q]) || strchr(".:%-", t[q]))) q++;
        s.ep = quadra_strndup(a, t + p, q - p);
        s.pname = 1;
        p = q;
      }
      while (p < n && isspace((unsigned char)t[p])) p++;
      if (p >= n || t[p] != '{') return quadra_fail(e, 400, "SERVICE needs a group pattern");
      int depth = 0;
      size_t b = p;
      while (p < n) {
        size_t q = skip(t, p, n);
        if (q) {
          p = q;
          continue;
        }
        if (t[p] == '{') depth++;
        else if (t[p] == '}' && --depth == 0) break;
        p++;
      }
      if (depth) return quadra_fail(e, 400, "SERVICE group pattern is not closed");
      s.end = p + 1;
      s.body = quadra_strndup(a, t + b + 1, p - b - 1);
      if (k < max) out[k++] = s;
      i = p + 1;
      continue;
    }
    i++;
  }
  return k;
}

static size_t prologue_end(const char *t) {
  size_t i = 0, n = strlen(t);
  for (;;) {
    size_t s = i;
    while (i < n && isspace((unsigned char)t[i])) i++;
    if (t[i] == '#') {
      while (i < n && t[i] != '\n') i++;
      if (i < n) i++;
      continue;
    }
    if (!strncasecmp(t + i, "PREFIX", 6)) {
      size_t j = i + 6;
      while (j < n && isspace((unsigned char)t[j])) j++;
      while (j < n && (wordc(t[j]) || t[j] == '.' || t[j] == '-')) j++;
      if (t[j] != ':') return s;
      j++;
      while (j < n && isspace((unsigned char)t[j])) j++;
      if (t[j] != '<') return s;
      const char *gt = strchr(t + j, '>');
      if (!gt) return s;
      i = (size_t)(gt - t) + 1;
      continue;
    }
    if (!strncasecmp(t + i, "BASE", 4)) {
      size_t j = i + 4;
      while (j < n && isspace((unsigned char)t[j])) j++;
      if (t[j] != '<') return s;
      const char *gt = strchr(t + j, '>');
      if (!gt) return s;
      i = (size_t)(gt - t) + 1;
      continue;
    }
    return i > s ? i : s;
  }
}

static const char *expand_pname(quadra_arena *a, const char *pro, const char *pn, quadra_err *e) {
  const char *p = pro;
  while ((p = quadra_strcasestr(p, "PREFIX"))) {
    const char *q = p + 6;
    while (isspace((unsigned char)*q)) q++;
    const char *ns = q;
    while (*q && *q != ':') q++;
    size_t nl = (size_t)(q - ns);
    const char *lt = strchr(q, '<'), *gt = lt ? strchr(lt, '>') : 0;
    if (!lt || !gt) break;
    if (!strncmp(pn, ns, nl) && pn[nl] == ':') return quadra_printf(a, "%.*s%s", (int)(gt - lt - 1), lt + 1, pn + nl + 1);
    p = gt;
  }
  quadra_fail(e, 400, "unknown prefix in SERVICE %s", pn);
  return 0;
}

static const char *values_block(quadra_arena *a, qj *head, qj *rows) {
  if (!qj_len(rows)) return "FILTER(false)";
  if (!qj_len(head)) return "{}";
  quadra_buf b = {0};
  quadra_buf_put(&b, "VALUES (");
  qj *v, *r;
  QJ_EACH(i, v, head) quadra_buf_printf(&b, "%s?%s", i ? " " : "", qj_s(v));
  quadra_buf_put(&b, ") { ");
  QJ_EACH(i, r, rows) {
    if (i >= 10000) break;
    quadra_buf_putc(&b, '(');
    QJ_EACH(k, v, head) {
      qj *t = qj_get(r, qj_s(v));
      const char *ty = qj_gs(t, "type");
      quadra_buf_put(&b, k ? " " : "");
      if (!t || !ty || !strcmp(ty, "bnode")) quadra_buf_put(&b, "UNDEF");
      else quadra_buf_put(&b, quadra_term_from_json(a, t));
    }
    quadra_buf_put(&b, ") ");
  }
  quadra_buf_put(&b, "}");
  return quadra_buf_take(&b, a);
}

typedef struct {
  const char *ep, *query, *token;
  int timeout_ms;
  char *block, *fail;
  long long rows;
} call;

static void *run_call(void *arg) {
  call *c = arg;
  quadra_arena a = {0};
  const char *form = quadra_printf(&a, "query=%s", quadra_urlenc(&a, c->query));
  qj *h = qj_obj(&a);
  qj_set(h, "Accept", qj_str(&a, "application/sparql-results+json"));
  if (c->token && *c->token) qj_set(h, "Authorization", qj_strf(&a, "Bearer %s", c->token));
  quadra_http_resp r;
  quadra_err he = {0};
  const char *fail = 0;
  qj *js = 0;
  if (quadra_http_request(&a, "POST", c->ep, h, form, strlen(form), "application/x-www-form-urlencoded", c->timeout_ms, &r, &he)) fail = quadra_printf(&a, "SERVICE <%s>: %s", c->ep, he.msg);
  else if (r.status >= 400) {
    qj *ej = qj_parse(&a, r.body, r.len, &he);
    const char *m = qj_gs(ej, "error") ? qj_gs(ej, "error") : r.body;
    fail = quadra_printf(&a, "SERVICE <%s>: %.300s", c->ep, m ? m : "");
  } else if (!(js = qj_parse(&a, r.body, r.len, &he))) fail = quadra_printf(&a, "SERVICE <%s>: JSONDecodeError: %s", c->ep, he.msg);
  if (fail) c->fail = strdup(fail);
  else {
    qj *head = qj_path(js, "head.vars"), *rows = qj_path(js, "results.bindings");
    c->rows = qj_len(rows);
    c->block = strdup(values_block(&a, head, rows));
  }
  if ((fail && !c->fail) || (!fail && !c->block)) abort();
  quadra_arena_reset(&a);
  return 0;
}

const char *quadra_federate(quadra_arena *a, const char *text, const qj *allowed, const char *token, int timeout_ms, qj **used, quadra_err *e) {
  svc s[64];
  int n = find_services(a, text, s, 64, e);
  if (n < 0) return 0;
  *used = qj_arr(a);
  if (!n) return text;
  size_t pe = prologue_end(text);
  const char *pro = quadra_strndup(a, text, pe);
  call *c = quadra_zalloc(a, sizeof *c * (size_t)n);
  const char *stop = 0;
  int at = n, ncall = 0;
  for (int i = 0; i < n && at == n; i++) {
    const char *ep = s[i].ep;
    quadra_err pe2 = {0};
    if (s[i].pname && !(ep = expand_pname(a, pro, ep, &pe2))) stop = quadra_strdup(a, pe2.msg), at = i;
    else if (!qj_get(allowed, ep)) {
      if (!s[i].silent) stop = quadra_printf(a, "SERVICE <%s> is not a catalog endpoint", ep), at = i;
    } else {
      c[i] = (call){ep, quadra_printf(a, "%sSELECT * WHERE {%s}", pro, s[i].body), token, timeout_ms, 0, 0, 0};
      ncall++;
    }
  }
  pthread_t th[64];
  int started[64] = {0};
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, 4 << 20);
  for (int i = 0, k = 0; i < n; i++) {
    if (!c[i].ep) continue;
    if (++k < ncall && !pthread_create(&th[i], &attr, run_call, &c[i])) started[i] = 1;
    else run_call(&c[i]);
  }
  pthread_attr_destroy(&attr);
  for (int i = 0; i < n; i++)
    if (started[i]) pthread_join(th[i], 0);
  quadra_buf out = {0};
  size_t last = 0;
  const char *fail = 0;
  for (int i = 0; i < n && !fail; i++) {
    if (i == at) {
      fail = stop;
      break;
    }
    quadra_buf_putn(&out, text + last, s[i].start - last);
    last = s[i].end;
    if (!c[i].ep || c[i].fail) {
      if (c[i].fail && !s[i].silent) fail = quadra_strdup(a, c[i].fail);
      else quadra_buf_put(&out, "{}");
      continue;
    }
    qj *u = qj_obj(a);
    qj_set(u, "endpoint", qj_str(a, c[i].ep));
    qj_set(u, "rows", qj_int(a, c[i].rows));
    qj_push(*used, u);
    quadra_buf_printf(&out, "{ %s }", c[i].block);
  }
  for (int i = 0; i < n; i++) {
    free(c[i].block);
    free(c[i].fail);
  }
  if (fail) {
    quadra_buf_free(&out);
    quadra_fail(e, 400, "%s", fail);
    return 0;
  }
  quadra_buf_put(&out, text + last);
  return quadra_buf_take(&out, a);
}
