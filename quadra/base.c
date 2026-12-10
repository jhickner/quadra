#include "base.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#if defined(__MINGW32__) && !defined(_UCRT)
#error "quadra links the UCRT C runtime: build in the MSYS2 UCRT64 environment or with zig cc -target x86_64-windows-gnu"
#endif
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <poll.h>
#include <sys/wait.h>
#endif
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>

struct quadra_arena_chunk {
  quadra_arena_chunk *next;
  size_t used, cap;
  _Alignas(16) unsigned char d[];
};

void *quadra_alloc(quadra_arena *a, size_t n) {
  n = (n + 15) & ~(size_t)15;
  quadra_arena_chunk *c = a->head;
  if (!c || c->used + n > c->cap) {
    size_t cap = n > 32768 ? n : (a->total > (1 << 20) ? 1 << 20 : 32768);
    c = malloc(sizeof *c + cap);
    if (!c) abort();
    c->used = 0;
    c->cap = cap;
    c->next = a->head;
    a->head = c;
    a->total += cap;
  }
  void *p = c->d + c->used;
  c->used += n;
  return p;
}

void *quadra_zalloc(quadra_arena *a, size_t n) {
  void *p = quadra_alloc(a, n);
  memset(p, 0, n);
  return p;
}

void *quadra_arena_alloc_cb(void *arena, size_t n) { return quadra_alloc(arena, n); }

char *quadra_strndup(quadra_arena *a, const char *s, size_t n) {
  char *p = quadra_alloc(a, n + 1);
  memcpy(p, s, n);
  p[n] = 0;
  return p;
}

char *quadra_strdup(quadra_arena *a, const char *s) { return s ? quadra_strndup(a, s, strlen(s)) : 0; }

char *quadra_vprintf(quadra_arena *a, const char *fmt, va_list ap) {
  va_list a2;
  va_copy(a2, ap);
  int n = vsnprintf(0, 0, fmt, a2);
  va_end(a2);
  char *p = quadra_alloc(a, (size_t)n + 1);
  vsnprintf(p, (size_t)n + 1, fmt, ap);
  return p;
}

char *quadra_printf(quadra_arena *a, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  char *p = quadra_vprintf(a, fmt, ap);
  va_end(ap);
  return p;
}

void quadra_arena_reset(quadra_arena *a) {
  quadra_arena_chunk *c = a->head;
  while (c) {
    quadra_arena_chunk *n = c->next;
    free(c);
    c = n;
  }
  a->head = 0;
  a->total = 0;
}

int quadra_fail(quadra_err *e, int status, const char *fmt, ...) {
  if (!e) return -1;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(e->msg, sizeof e->msg, fmt, ap);
  va_end(ap);
  size_t n = strlen(e->msg);
  while (n && (e->msg[n - 1] == '\n' || e->msg[n - 1] == ' ')) e->msg[--n] = 0;
  e->status = status;
  return -1;
}

void quadra_err_clear(quadra_err *e) {
  e->status = 0;
  e->msg[0] = 0;
  e->extra = 0;
}

static pthread_mutex_t log_mu = PTHREAD_MUTEX_INITIALIZER;

void quadra_log(int level, const char *fmt, ...) {
  if (level == QUADRA_DEBUG && !getenv("QUADRA_DEBUG")) return;
  static const char *names[] = {"debug", "info", "warn", "error"};
  va_list ap;
  va_start(ap, fmt);
  pthread_mutex_lock(&log_mu);
  fprintf(stderr, "quadra %s: ", names[level]);
  vfprintf(stderr, fmt, ap);
  fputc('\n', stderr);
  pthread_mutex_unlock(&log_mu);
  va_end(ap);
}

void quadra_buf_putn(quadra_buf *b, const char *s, size_t n) {
  if (b->n + n + 1 > b->cap) {
    size_t c = b->cap ? b->cap : 256;
    while (c < b->n + n + 1) c *= 2;
    char *q = realloc(b->p, c);
    if (!q) abort();
    b->p = q;
    b->cap = c;
  }
  memcpy(b->p + b->n, s, n);
  b->n += n;
  b->p[b->n] = 0;
}

void quadra_buf_put(quadra_buf *b, const char *s) { quadra_buf_putn(b, s, strlen(s)); }
void quadra_buf_putc(quadra_buf *b, char c) { quadra_buf_putn(b, &c, 1); }

void quadra_buf_vprintf(quadra_buf *b, const char *fmt, va_list ap) {
  char tmp[512];
  va_list a2;
  va_copy(a2, ap);
  int n = vsnprintf(tmp, sizeof tmp, fmt, a2);
  va_end(a2);
  if ((size_t)n < sizeof tmp) {
    quadra_buf_putn(b, tmp, (size_t)n);
    return;
  }
  char *t = malloc((size_t)n + 1);
  if (!t) abort();
  vsnprintf(t, (size_t)n + 1, fmt, ap);
  quadra_buf_putn(b, t, (size_t)n);
  free(t);
}

void quadra_buf_printf(quadra_buf *b, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  quadra_buf_vprintf(b, fmt, ap);
  va_end(ap);
}

void quadra_buf_free(quadra_buf *b) {
  free(b->p);
  memset(b, 0, sizeof *b);
}

void quadra_buf_sqlstr(quadra_buf *b, const char *s) {
  quadra_buf_putc(b, '\'');
  for (; *s; s++) {
    if (*s == '\'') quadra_buf_putc(b, '\'');
    quadra_buf_putc(b, *s);
  }
  quadra_buf_putc(b, '\'');
}

char *quadra_buf_take(quadra_buf *b, quadra_arena *a) {
  char *s = quadra_strndup(a, b->p ? b->p : "", b->n);
  quadra_buf_free(b);
  return s;
}

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
    0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
    0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
    0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
    0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#define ROR(x, k) (((x) >> (k)) | ((x) << (32 - (k))))

static void sha_block(quadra_sha256 *s, const unsigned char *p) {
  uint32_t w[64];
  for (int i = 0; i < 16; i++)
    w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | (uint32_t)p[4 * i + 3];
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
  for (int i = 0; i < 64; i++) {
    uint32_t t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
    uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
    h = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }
  s->h[0] += a;
  s->h[1] += b;
  s->h[2] += c;
  s->h[3] += d;
  s->h[4] += e;
  s->h[5] += f;
  s->h[6] += g;
  s->h[7] += h;
}

void quadra_sha256_init(quadra_sha256 *s) {
  static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  memcpy(s->h, iv, sizeof iv);
  s->len = 0;
  s->n = 0;
}

void quadra_sha256_add(quadra_sha256 *s, const void *d, size_t n) {
  const unsigned char *p = d;
  s->len += n;
  while (n) {
    size_t k = 64 - s->n;
    if (k > n) k = n;
    memcpy(s->b + s->n, p, k);
    s->n += k;
    p += k;
    n -= k;
    if (s->n == 64) {
      sha_block(s, s->b);
      s->n = 0;
    }
  }
}

void quadra_sha256_end(quadra_sha256 *s, unsigned char out[32]) {
  uint64_t bits = s->len * 8;
  unsigned char pad[72] = {0x80};
  size_t padn = s->n < 56 ? 56 - s->n : 120 - s->n;
  quadra_sha256_add(s, pad, padn);
  unsigned char L[8];
  for (int i = 0; i < 8; i++) L[i] = (unsigned char)(bits >> (56 - 8 * i));
  quadra_sha256_add(s, L, 8);
  for (int i = 0; i < 8; i++) {
    out[4 * i] = (unsigned char)(s->h[i] >> 24);
    out[4 * i + 1] = (unsigned char)(s->h[i] >> 16);
    out[4 * i + 2] = (unsigned char)(s->h[i] >> 8);
    out[4 * i + 3] = (unsigned char)s->h[i];
  }
}

void quadra_hex(const unsigned char *d, size_t n, char *out) {
  static const char *x = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) {
    out[2 * i] = x[d[i] >> 4];
    out[2 * i + 1] = x[d[i] & 15];
  }
  out[2 * n] = 0;
}

void quadra_sha256_hex(const void *d, size_t n, char out[65]) {
  quadra_sha256 s;
  unsigned char h[32];
  quadra_sha256_init(&s);
  quadra_sha256_add(&s, d, n);
  quadra_sha256_end(&s, h);
  quadra_hex(h, 32, out);
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

char *quadra_b64url_enc(quadra_arena *a, const char *s, size_t n) {
  char *o = quadra_alloc(a, n * 4 / 3 + 4);
  size_t j = 0;
  const unsigned char *u = (const unsigned char *)s;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = (uint32_t)u[i] << 16 | (i + 1 < n ? (uint32_t)u[i + 1] << 8 : 0) | (i + 2 < n ? u[i + 2] : 0);
    o[j++] = B64[v >> 18 & 63];
    o[j++] = B64[v >> 12 & 63];
    if (i + 1 < n) o[j++] = B64[v >> 6 & 63];
    if (i + 2 < n) o[j++] = B64[v & 63];
  }
  o[j] = 0;
  return o;
}

char *quadra_b64url_dec(quadra_arena *a, const char *s, size_t *n) {
  size_t len = strlen(s);
  char *o = quadra_alloc(a, len + 1);
  uint32_t v = 0;
  int bits = 0;
  size_t j = 0;
  for (size_t i = 0; i < len; i++) {
    char c = s[i] == '+' ? '-' : s[i] == '/' ? '_' : s[i];
    if (c == '=') break;
    const char *p = strchr(B64, c);
    if (!p || !c) return 0;
    v = v << 6 | (uint32_t)(p - B64);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      o[j++] = (char)(v >> bits & 255);
    }
  }
  o[j] = 0;
  if (n) *n = j;
  return o;
}

static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

char *quadra_urldec(quadra_arena *a, const char *s, size_t n) {
  char *o = quadra_alloc(a, n + 1);
  size_t j = 0;
  for (size_t i = 0; i < n; i++) {
    if (s[i] == '+') o[j++] = ' ';
    else if (s[i] == '%' && i + 2 < n + 0 && hexv(s[i + 1]) >= 0 && hexv(s[i + 2]) >= 0) {
      o[j++] = (char)(hexv(s[i + 1]) * 16 + hexv(s[i + 2]));
      i += 2;
    } else o[j++] = s[i];
  }
  o[j] = 0;
  return o;
}

char *quadra_urlenc(quadra_arena *a, const char *s) {
  quadra_buf b = {0};
  for (; *s; s++) {
    unsigned char c = (unsigned char)*s;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("-_.~", c)) quadra_buf_putc(&b, (char)c);
    else quadra_buf_printf(&b, "%%%02X", c);
  }
  return quadra_buf_take(&b, a);
}

double quadra_now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}

long long quadra_wall_us(void) {
  struct timeval t;
  gettimeofday(&t, 0);
  return (long long)t.tv_sec * 1000000LL + t.tv_usec;
}

static long long days_from_civil(long long y, unsigned m, unsigned d) {
  y -= m <= 2;
  long long era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = (unsigned)(y - era * 400);
  unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (long long)doe - 719468;
}

char *quadra_iso_us(quadra_arena *a, long long us) {
  long long s = us >= 0 ? us / 1000000 : (us - 999999) / 1000000;
  long long frac = us - s * 1000000;
  time_t t = (time_t)s;
  struct tm tm;
#ifdef _WIN32
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  if (frac) return quadra_printf(a, "%04d-%02d-%02dT%02d:%02d:%02d.%06lld+00:00", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, frac);
  return quadra_printf(a, "%04d-%02d-%02dT%02d:%02d:%02d+00:00", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
}

int quadra_parse_iso(const char *s, long long *us) {
  int y, mo, d, h = 0, mi = 0, se = 0, n = 0;
  if (sscanf(s, "%4d-%2d-%2d%n", &y, &mo, &d, &n) != 3) return -1;
  const char *p = s + n;
  long long frac = 0;
  if (*p == 'T' || *p == ' ') {
    p++;
    int k = 0;
    if (sscanf(p, "%2d:%2d%n", &h, &mi, &k) != 2) return -1;
    p += k;
    if (*p == ':') {
      if (sscanf(p + 1, "%2d%n", &se, &k) != 1) return -1;
      p += 1 + k;
      if (*p == '.' || *p == ',') {
        p++;
        long long scale = 100000;
        while (*p >= '0' && *p <= '9') {
          frac += (*p - '0') * scale;
          scale /= 10;
          p++;
        }
      }
    }
  } else if (*p) return -1;
  long long off = 0;
  if (*p == 'Z' || *p == 'z') p++;
  else if (*p == '+' || *p == '-') {
    int oh = 0, om = 0, sign = *p == '-' ? -1 : 1;
    p++;
    if (sscanf(p, "%2d", &oh) != 1) return -1;
    p += 2;
    if (*p == ':') p++;
    if (*p >= '0' && *p <= '9') {
      sscanf(p, "%2d", &om);
      p += 2;
    }
    off = sign * (oh * 3600LL + om * 60LL);
  }
  if (*p) return -1;
  if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || se > 60) return -1;
  long long days = days_from_civil(y, (unsigned)mo, (unsigned)d);
  *us = ((days * 86400LL + h * 3600LL + mi * 60LL + se) - off) * 1000000LL + frac;
  return 0;
}

char *quadra_read_file(quadra_arena *a, const char *path, size_t *n) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  quadra_buf b = {0};
  char tmp[65536];
  size_t k;
  while ((k = fread(tmp, 1, sizeof tmp, f)) > 0) quadra_buf_putn(&b, tmp, k);
  fclose(f);
  if (n) *n = b.n;
  return quadra_buf_take(&b, a);
}

int quadra_write_file(const char *path, const void *d, size_t n) {
  FILE *f = fopen(path, "wb");
  if (!f) return -1;
  int ok = fwrite(d, 1, n, f) == n;
  return fclose(f) == 0 && ok ? 0 : -1;
}

int quadra_is_dir(const char *p) {
  struct stat st;
  return p && stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

int quadra_is_file(const char *p) {
  struct stat st;
  return p && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

int quadra_mkdirs(const char *p) {
  char tmp[4096];
  snprintf(tmp, sizeof tmp, "%s", p);
  for (char *s = tmp + 1; *s; s++)
    if (*s == '/') {
      *s = 0;
#ifdef _WIN32
      _mkdir(tmp);
#else
      mkdir(tmp, 0755);
#endif
      *s = '/';
    }
#ifdef _WIN32
  return _mkdir(tmp) == 0 || errno == EEXIST ? 0 : -1;
#else
  return mkdir(tmp, 0755) == 0 || errno == EEXIST ? 0 : -1;
#endif
}

int quadra_starts(const char *s, const char *pre) { return s && pre && !strncmp(s, pre, strlen(pre)); }

int quadra_ends(const char *s, const char *suf) {
  size_t a = strlen(s), b = strlen(suf);
  return a >= b && !strcmp(s + a - b, suf);
}

int quadra_fnmatch(const char *p, const char *s) {
  const char *star = 0, *ss = 0;
  while (*s) {
    if (*p == '[') {
      const char *q = p + 1;
      int neg = *q == '!' || *q == '^';
      if (neg) q++;
      int hit = 0, first = 1;
      while (*q && (*q != ']' || first)) {
        first = 0;
        if (q[1] == '-' && q[2] && q[2] != ']') {
          if ((unsigned char)*s >= (unsigned char)q[0] && (unsigned char)*s <= (unsigned char)q[2]) hit = 1;
          q += 3;
        } else {
          if (*q == *s) hit = 1;
          q++;
        }
      }
      if (*q == ']' && hit != neg) {
        p = q + 1;
        s++;
        continue;
      }
      if (*q != ']' && *s == '[') {
        p++;
        s++;
        continue;
      }
    } else if (*p == '?' || (*p && *p != '*' && *p == *s)) {
      p++;
      s++;
      continue;
    } else if (*p == '*') {
      star = p++;
      ss = s;
      continue;
    }
    if (!star) return 0;
    p = star + 1;
    s = ++ss;
  }
  while (*p == '*') p++;
  return !*p;
}

const char *quadra_strcasestr(const char *h, const char *n) {
  size_t k = strlen(n);
  for (; h && *h; h++)
    if (!strncasecmp(h, n, k)) return h;
  return k ? 0 : h;
}

char *quadra_realpath(quadra_arena *a, const char *p) {
#ifdef _WIN32
  char buf[4096];
  return _fullpath(buf, p, sizeof buf) ? quadra_replace(a, buf, "\\", "/") : 0;
#else
  char buf[4096];
  return realpath(p, buf) ? quadra_strdup(a, buf) : 0;
#endif
}

int quadra_path_abs(const char *p) {
  return p[0] == '/' || p[0] == '\\' || (isalpha((unsigned char)p[0]) && p[1] == ':' && (p[2] == '/' || p[2] == '\\'));
}

char *quadra_path_resolve(quadra_arena *a, const char *base, const char *p) {
  if (!quadra_path_abs(p)) {
    if (base && *base) p = quadra_printf(a, "%s/%s", base, p);
    char cwd[4096];
    if (!quadra_path_abs(p)) p = quadra_printf(a, "%s/%s", getcwd(cwd, sizeof cwd) ? cwd : ".", p);
  }
  char *d = quadra_replace(a, p, "\\", "/"), *parts[512], *save = 0;
  quadra_buf b = {0};
  if (isalpha((unsigned char)d[0]) && d[1] == ':') {
    quadra_buf_putn(&b, d, 2);
    d += 2;
  }
  size_t head = b.n;
  int n = 0;
  for (char *t = strtok_r(d, "/", &save); t && n < 512; t = strtok_r(0, "/", &save)) {
    if (!strcmp(t, ".")) continue;
    if (!strcmp(t, "..")) {
      if (n) n--;
      continue;
    }
    parts[n++] = t;
  }
  for (int i = 0; i < n; i++) quadra_buf_printf(&b, "/%s", parts[i]);
  if (b.n == head) quadra_buf_put(&b, "/");
  return quadra_buf_take(&b, a);
}

int quadra_ncpu(void) {
#ifdef _WIN32
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  return (int)si.dwNumberOfProcessors;
#else
  return (int)sysconf(_SC_NPROCESSORS_ONLN);
#endif
}

char *quadra_replace(quadra_arena *a, const char *s, const char *from, const char *to) {
  quadra_buf b = {0};
  size_t fl = strlen(from);
  const char *p;
  while (fl && (p = strstr(s, from))) {
    quadra_buf_putn(&b, s, (size_t)(p - s));
    quadra_buf_put(&b, to);
    s = p + fl;
  }
  quadra_buf_put(&b, s);
  return quadra_buf_take(&b, a);
}

char *quadra_lower(quadra_arena *a, const char *s) {
  char *o = quadra_strdup(a, s ? s : "");
  for (char *p = o; *p; p++)
    if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
  return o;
}

char *quadra_trim(quadra_arena *a, const char *s) {
  if (!s) return quadra_strdup(a, "");
  while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
  size_t n = strlen(s);
  while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\n' || s[n - 1] == '\r')) n--;
  return quadra_strndup(a, s, n);
}

int quadra_is_int(const char *s) {
  if (!s || !*s) return 0;
  if (*s == '-' || *s == '+') s++;
  if (!*s) return 0;
  for (; *s; s++)
    if (*s < '0' || *s > '9') return 0;
  return 1;
}

const char *quadra_local_name(quadra_arena *a, const char *iri) {
  size_t n = strlen(iri);
  if (!n || strchr("#/:", iri[n - 1])) return iri;
  for (size_t i = n; i-- > 0;)
    if (strchr("#/:", iri[i])) return quadra_strdup(a, iri + i + 1);
  return iri;
}

#ifdef _WIN32
static DWORD WINAPI drain(LPVOID arg) {
  void **v = arg;
  HANDLE h = v[0];
  quadra_buf *b = v[1];
  char tmp[65536];
  DWORD k;
  while (ReadFile(h, tmp, sizeof tmp, &k, 0) && k) quadra_buf_putn(b, tmp, k);
  return 0;
}

int quadra_run(quadra_arena *a, const char *const *argv, const char *cwd, const char *const *env, char **out, size_t *outn, char **err) {
  quadra_buf cmd = {0}, envb = {0}, ob = {0}, eb = {0};
  for (int i = 0; argv[i]; i++) {
    if (i) quadra_buf_putc(&cmd, ' ');
    quadra_buf_putc(&cmd, '"');
    for (const char *p = argv[i]; *p; p++) {
      if (*p == '"') quadra_buf_putc(&cmd, '\\');
      quadra_buf_putc(&cmd, *p);
    }
    quadra_buf_putc(&cmd, '"');
  }
  if (env) {
    for (int i = 0; env[i]; i++) quadra_buf_putn(&envb, env[i], strlen(env[i]) + 1);
    quadra_buf_putc(&envb, 0);
  }
  SECURITY_ATTRIBUTES sa = {sizeof sa, 0, TRUE};
  HANDLE orr, ow, er, ew;
  if (!CreatePipe(&orr, &ow, &sa, 0) || !CreatePipe(&er, &ew, &sa, 0)) return -1;
  SetHandleInformation(orr, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(er, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOA si;
  PROCESS_INFORMATION pi;
  memset(&si, 0, sizeof si);
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = ow;
  si.hStdError = ew;
  BOOL ok = CreateProcessA(0, cmd.p, 0, 0, TRUE, CREATE_NO_WINDOW, env ? envb.p : 0, cwd, &si, &pi);
  CloseHandle(ow);
  CloseHandle(ew);
  quadra_buf_free(&cmd);
  quadra_buf_free(&envb);
  if (!ok) {
    CloseHandle(orr);
    CloseHandle(er);
    return -1;
  }
  void *ea[2] = {er, &eb};
  HANDLE th = CreateThread(0, 0, drain, ea, 0, 0);
  void *oa[2] = {orr, &ob};
  drain(oa);
  WaitForSingleObject(th, INFINITE);
  CloseHandle(th);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  CloseHandle(orr);
  CloseHandle(er);
  if (outn) *outn = ob.n;
  if (out) *out = quadra_buf_take(&ob, a);
  else quadra_buf_free(&ob);
  if (err) *err = quadra_buf_take(&eb, a);
  else quadra_buf_free(&eb);
  return (int)code;
}
#else
static const char *quadra_which(const char *name, const char *const *env, char *which_buf, size_t cap) {
  const char *path = 0;
  for (int i = 0; env[i]; i++)
    if (!strncmp(env[i], "PATH=", 5)) path = env[i] + 5;
  if (!path) path = getenv("PATH");
  if (!path) return name;
  const char *p = path;
  while (*p) {
    const char *e = strchr(p, ':');
    size_t n = e ? (size_t)(e - p) : strlen(p);
    snprintf(which_buf, cap, "%.*s/%s", (int)n, p, name);
    if (!access(which_buf, X_OK)) return which_buf;
    p += n + (e ? 1 : 0);
    if (!e) break;
  }
  return name;
}

int quadra_run(quadra_arena *a, const char *const *argv, const char *cwd, const char *const *env, char **out, size_t *outn, char **err) {
  int po[2], pe[2];
  if (pipe(po)) return -1;
  if (pipe(pe)) {
    close(po[0]);
    close(po[1]);
    return -1;
  }
  pid_t pid = fork();
  if (pid == 0) {
    int dn = open("/dev/null", O_RDONLY);
    if (dn >= 0) dup2(dn, 0);
    dup2(po[1], 1);
    dup2(pe[1], 2);
    close(po[0]);
    close(pe[0]);
    if (po[1] > 2) close(po[1]);
    if (pe[1] > 2) close(pe[1]);
    if (cwd && chdir(cwd)) _exit(127);
    char wb[4096];
    if (env) execve(argv[0][0] == '/' ? argv[0] : quadra_which(argv[0], env, wb, sizeof wb), (char *const *)argv, (char *const *)env);
    else execvp(argv[0], (char *const *)argv);
    _exit(127);
  }
  close(po[1]);
  close(pe[1]);
  if (pid < 0) {
    close(po[0]);
    close(pe[0]);
    return -1;
  }
  quadra_buf ob = {0}, eb = {0};
  struct pollfd pf[2] = {{po[0], POLLIN, 0}, {pe[0], POLLIN, 0}};
  int open_n = 2;
  while (open_n) {
    if (poll(pf, 2, -1) < 0) break;
    for (int i = 0; i < 2; i++) {
      if (pf[i].fd < 0 || !pf[i].revents) continue;
      char tmp[65536];
      ssize_t k = read(pf[i].fd, tmp, sizeof tmp);
      if (k <= 0) {
        close(pf[i].fd);
        pf[i].fd = -1;
        open_n--;
      } else quadra_buf_putn(i ? &eb : &ob, tmp, (size_t)k);
    }
  }
  int st = 0;
  waitpid(pid, &st, 0);
  if (outn) *outn = ob.n;
  if (out) *out = quadra_buf_take(&ob, a);
  else quadra_buf_free(&ob);
  if (err) *err = quadra_buf_take(&eb, a);
  else quadra_buf_free(&eb);
  return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}
#endif
