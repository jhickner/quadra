#include "gz.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define WSIZE 32768
#define WMASK (WSIZE - 1)
#define HBITS 15
#define BLOCK 65535

typedef struct {
  unsigned char *p;
  size_t n, cap;
  uint64_t bb;
  int nb;
} bw;

static void put_byte(bw *w, unsigned char c) {
  if (w->n == w->cap) {
    w->cap = w->cap ? w->cap * 2 : 4096;
    w->p = realloc(w->p, w->cap);
    if (!w->p) abort();
  }
  w->p[w->n++] = c;
}

static void put_bits(bw *w, unsigned v, int n) {
  w->bb |= (uint64_t)v << w->nb;
  w->nb += n;
  while (w->nb >= 8) {
    put_byte(w, (unsigned char)w->bb);
    w->bb >>= 8;
    w->nb -= 8;
  }
}

static void put_u32(bw *w, uint32_t v) {
  for (int i = 0; i < 4; i++) put_byte(w, (unsigned char)(v >> (8 * i)));
}

static const unsigned short LBASE[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const unsigned char LEXT[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const unsigned short DBASE[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                         193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const unsigned char DEXT[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
static const unsigned char ORD[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

static int lcode(int len) {
  int c = 0;
  while (c < 28 && LBASE[c + 1] <= len) c++;
  return c;
}

static int dcode(int d) {
  int c = 0;
  while (c < 29 && DBASE[c + 1] <= d) c++;
  return c;
}

static void hlens(const unsigned *freq, int n, int maxb, unsigned char *len) {
  unsigned f[288], w[576];
  int sym[288], par[576], dep[576];
  for (int i = 0; i < n; i++) f[i] = freq[i];
  for (;;) {
    int m = 0;
    for (int i = 0; i < n; i++)
      if (f[i]) sym[m++] = i;
    memset(len, 0, (size_t)n);
    if (!m) return;
    if (m == 1) {
      len[sym[0]] = 1;
      return;
    }
    for (int i = 1; i < m; i++) {
      int s = sym[i], j = i;
      while (j > 0 && f[sym[j - 1]] > f[s]) {
        sym[j] = sym[j - 1];
        j--;
      }
      sym[j] = s;
    }
    for (int i = 0; i < m; i++) w[i] = f[sym[i]];
    int li = 0, ii = m, ni = m;
    while (ni < 2 * m - 1) {
      int ab[2];
      for (int k = 0; k < 2; k++) ab[k] = li < m && (ii >= ni || w[li] <= w[ii]) ? li++ : ii++;
      w[ni] = w[ab[0]] + w[ab[1]];
      par[ab[0]] = par[ab[1]] = ni;
      ni++;
    }
    dep[2 * m - 2] = 0;
    for (int i = 2 * m - 3; i >= 0; i--) dep[i] = dep[par[i]] + 1;
    int maxd = 0;
    for (int i = 0; i < m; i++) {
      len[sym[i]] = (unsigned char)dep[i];
      if (dep[i] > maxd) maxd = dep[i];
    }
    if (maxd <= maxb) return;
    for (int i = 0; i < n; i++)
      if (f[i]) f[i] = (f[i] >> 1) | 1;
  }
}

static void hcodes(const unsigned char *len, int n, unsigned short *code) {
  int bl[16] = {0}, next[16] = {0};
  for (int i = 0; i < n; i++) bl[len[i]]++;
  bl[0] = 0;
  int c = 0;
  for (int b = 1; b < 16; b++) {
    c = (c + bl[b - 1]) << 1;
    next[b] = c;
  }
  for (int i = 0; i < n; i++) {
    if (!len[i]) continue;
    unsigned v = (unsigned)next[len[i]]++, r = 0;
    for (int k = 0; k < len[i]; k++) r |= ((v >> k) & 1u) << (len[i] - 1 - k);
    code[i] = (unsigned short)r;
  }
}

static void at_least_two(unsigned *f, int n) {
  int c = 0;
  for (int i = 0; i < n; i++) c += f[i] != 0;
  for (int i = 0; c < 2 && i < n; i++)
    if (!f[i]) {
      f[i] = 1;
      c++;
    }
}

typedef struct {
  unsigned short ll, d;
} sym_t;

static void emit_block(bw *w, const sym_t *s, int ns, int last) {
  unsigned lf[286] = {0}, df[30] = {0}, cf[19] = {0};
  for (int i = 0; i < ns; i++) {
    if (!s[i].d) lf[s[i].ll]++;
    else {
      lf[257 + lcode(s[i].ll)]++;
      df[dcode(s[i].d)]++;
    }
  }
  lf[256] = 1;
  at_least_two(lf, 286);
  at_least_two(df, 30);
  unsigned char ll[286], dl[30], cl[19], all[316], tc[316], tx[316];
  unsigned short lc[286] = {0}, dc[30] = {0}, cc[19] = {0};
  hlens(lf, 286, 15, ll);
  hlens(df, 30, 15, dl);
  hcodes(ll, 286, lc);
  hcodes(dl, 30, dc);
  int hlit = 286, hdist = 30;
  while (hlit > 257 && !ll[hlit - 1]) hlit--;
  while (hdist > 1 && !dl[hdist - 1]) hdist--;
  memcpy(all, ll, (size_t)hlit);
  memcpy(all + hlit, dl, (size_t)hdist);
  int na = hlit + hdist, nt = 0;
  for (int i = 0; i < na;) {
    int v = all[i], r = 1;
    while (i + r < na && all[i + r] == v) r++;
    if (!v && r >= 3) {
      int k = r > 138 ? 138 : r;
      tc[nt] = k >= 11 ? 18 : 17;
      tx[nt++] = (unsigned char)(k >= 11 ? k - 11 : k - 3);
      i += k;
    } else if (v && r >= 4) {
      tc[nt] = (unsigned char)v;
      tx[nt++] = 0;
      i++;
      r--;
      while (r >= 3) {
        int k = r > 6 ? 6 : r;
        tc[nt] = 16;
        tx[nt++] = (unsigned char)(k - 3);
        i += k;
        r -= k;
      }
    } else {
      tc[nt] = (unsigned char)v;
      tx[nt++] = 0;
      i++;
    }
  }
  for (int i = 0; i < nt; i++) cf[tc[i]]++;
  at_least_two(cf, 19);
  hlens(cf, 19, 7, cl);
  hcodes(cl, 19, cc);
  int hclen = 19;
  while (hclen > 4 && !cl[ORD[hclen - 1]]) hclen--;
  put_bits(w, (unsigned)last, 1);
  put_bits(w, 2, 2);
  put_bits(w, (unsigned)(hlit - 257), 5);
  put_bits(w, (unsigned)(hdist - 1), 5);
  put_bits(w, (unsigned)(hclen - 4), 4);
  for (int i = 0; i < hclen; i++) put_bits(w, cl[ORD[i]], 3);
  for (int i = 0; i < nt; i++) {
    put_bits(w, cc[tc[i]], cl[tc[i]]);
    if (tc[i] == 16) put_bits(w, tx[i], 2);
    else if (tc[i] == 17) put_bits(w, tx[i], 3);
    else if (tc[i] == 18) put_bits(w, tx[i], 7);
  }
  for (int i = 0; i < ns; i++) {
    if (!s[i].d) {
      put_bits(w, lc[s[i].ll], ll[s[i].ll]);
      continue;
    }
    int c = lcode(s[i].ll), d = dcode(s[i].d);
    put_bits(w, lc[257 + c], ll[257 + c]);
    if (LEXT[c]) put_bits(w, (unsigned)(s[i].ll - LBASE[c]), LEXT[c]);
    put_bits(w, dc[d], dl[d]);
    if (DEXT[d]) put_bits(w, (unsigned)(s[i].d - DBASE[d]), DEXT[d]);
  }
  put_bits(w, lc[256], ll[256]);
}

static uint32_t hash3(const unsigned char *p) { return (((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2]) * 2654435761u >> (32 - HBITS); }

typedef struct {
  const unsigned char *in;
  size_t n;
  int64_t *head, *prev;
  int chain, nice;
} lz;

static void lz_insert(lz *z, size_t i) {
  if (i + 3 > z->n) return;
  uint32_t h = hash3(z->in + i);
  z->prev[i & WMASK] = z->head[h];
  z->head[h] = (int64_t)i;
}

static int lz_match(lz *z, size_t i, int *dist) {
  if (i + 3 > z->n) return 0;
  const unsigned char *in = z->in;
  size_t maxl = z->n - i < 258 ? z->n - i : 258;
  size_t best = 2;
  int chain = z->chain;
  for (int64_t j = z->head[hash3(in + i)]; j >= 0 && chain-- > 0; j = z->prev[j & WMASK]) {
    size_t d = i - (size_t)j;
    if (d > WSIZE) break;
    const unsigned char *a = in + j, *b = in + i;
    if (a[best] != b[best] || a[0] != b[0] || a[1] != b[1]) continue;
    size_t l = 2;
    while (l < maxl && a[l] == b[l]) l++;
    if (l > best) {
      best = l;
      *dist = (int)d;
      if (l >= (size_t)z->nice || l == maxl) break;
    }
  }
  return best >= 3 ? (int)best : 0;
}

static uint32_t crc32_of(const unsigned char *p, size_t n) {
  uint32_t t[256];
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t c = i;
    for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    t[i] = c;
  }
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) c = t[(c ^ p[i]) & 0xFF] ^ (c >> 8);
  return c ^ 0xFFFFFFFFu;
}

unsigned char *quadra_gzip(const unsigned char *in, size_t n, int level, size_t *out_n) {
  bw w = {0};
  static const unsigned char hdr[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 0xff};
  for (int i = 0; i < 10; i++) put_byte(&w, hdr[i]);
  lz z = {in, n, malloc(sizeof(int64_t) << HBITS), malloc(sizeof(int64_t) * WSIZE), level >= 9 ? 1024 : level >= 6 ? 128 : 16, level >= 9 ? 258 : level >= 6 ? 128 : 32};
  sym_t *s = malloc(sizeof *s * BLOCK);
  if (!z.head || !z.prev || !s) abort();
  for (size_t k = 0; k < ((size_t)1 << HBITS); k++) z.head[k] = -1;
  int ns = 0;
  size_t i = 0;
  while (i < n) {
    int d1 = 0, l1 = lz_match(&z, i, &d1);
    if (l1 && l1 < z.nice && i + 1 < n) {
      lz_insert(&z, i);
      int d2 = 0, l2 = lz_match(&z, i + 1, &d2);
      if (l2 > l1) {
        s[ns++] = (sym_t){in[i], 0};
        i++;
      } else {
        s[ns++] = (sym_t){(unsigned short)l1, (unsigned short)d1};
        for (int k = 1; k < l1; k++) lz_insert(&z, i + (size_t)k);
        i += (size_t)l1;
      }
    } else if (l1) {
      for (int k = 0; k < l1; k++) lz_insert(&z, i + (size_t)k);
      s[ns++] = (sym_t){(unsigned short)l1, (unsigned short)d1};
      i += (size_t)l1;
    } else {
      lz_insert(&z, i);
      s[ns++] = (sym_t){in[i], 0};
      i++;
    }
    if (ns == BLOCK && i < n) {
      emit_block(&w, s, ns, 0);
      ns = 0;
    }
  }
  emit_block(&w, s, ns, 1);
  if (w.nb) put_bits(&w, 0, 8 - w.nb);
  put_u32(&w, crc32_of(in, n));
  put_u32(&w, (uint32_t)n);
  free(z.head);
  free(z.prev);
  free(s);
  *out_n = w.n;
  return w.p;
}

int quadra_gzip_ok(const char *ae) {
  if (!ae) return 0;
  for (const char *p = ae; (p = strstr(p, "gzip")); p += 4) {
    const char *q = p + 4;
    while (*q == ' ') q++;
    if (*q != ';') return 1;
    q++;
    while (*q == ' ') q++;
    if (q[0] != 'q' || q[1] != '=') return 1;
    return strtod(q + 2, 0) > 0;
  }
  return 0;
}
