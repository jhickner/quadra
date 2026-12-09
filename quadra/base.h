#ifndef QUADRA_BASE_H
#define QUADRA_BASE_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

typedef struct quadra_arena_chunk quadra_arena_chunk;
typedef struct {
  quadra_arena_chunk *head;
  size_t total;
} quadra_arena;

void *quadra_alloc(quadra_arena *a, size_t n);
void *quadra_zalloc(quadra_arena *a, size_t n);
char *quadra_strdup(quadra_arena *a, const char *s);
char *quadra_strndup(quadra_arena *a, const char *s, size_t n);
char *quadra_printf(quadra_arena *a, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
char *quadra_vprintf(quadra_arena *a, const char *fmt, va_list ap);
void quadra_arena_reset(quadra_arena *a);
void *quadra_arena_alloc_cb(void *arena, size_t n);

typedef struct qj qj;

typedef struct {
  int status;
  char msg[512];
  qj *extra;
} quadra_err;

int quadra_fail(quadra_err *e, int status, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void quadra_err_clear(quadra_err *e);

enum { QUADRA_DEBUG, QUADRA_INFO, QUADRA_WARN, QUADRA_ERROR };
void quadra_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

typedef struct {
  char *p;
  size_t n, cap;
} quadra_buf;

void quadra_buf_putn(quadra_buf *b, const char *s, size_t n);
void quadra_buf_put(quadra_buf *b, const char *s);
void quadra_buf_putc(quadra_buf *b, char c);
void quadra_buf_printf(quadra_buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void quadra_buf_vprintf(quadra_buf *b, const char *fmt, va_list ap);
void quadra_buf_free(quadra_buf *b);
void quadra_buf_sqlstr(quadra_buf *b, const char *s);
char *quadra_buf_take(quadra_buf *b, quadra_arena *a);

typedef struct {
  uint32_t h[8];
  uint64_t len;
  unsigned char b[64];
  size_t n;
} quadra_sha256;

void quadra_sha256_init(quadra_sha256 *s);
void quadra_sha256_add(quadra_sha256 *s, const void *d, size_t n);
void quadra_sha256_end(quadra_sha256 *s, unsigned char out[32]);
void quadra_sha256_hex(const void *d, size_t n, char out[65]);
void quadra_hex(const unsigned char *d, size_t n, char *out);

char *quadra_b64url_enc(quadra_arena *a, const char *s, size_t n);
char *quadra_b64url_dec(quadra_arena *a, const char *s, size_t *n);
char *quadra_urldec(quadra_arena *a, const char *s, size_t n);
char *quadra_urlenc(quadra_arena *a, const char *s);

double quadra_now_ms(void);
long long quadra_wall_us(void);
char *quadra_iso_us(quadra_arena *a, long long us);
int quadra_parse_iso(const char *s, long long *us);

char *quadra_read_file(quadra_arena *a, const char *path, size_t *n);
int quadra_write_file(const char *path, const void *d, size_t n);
int quadra_is_dir(const char *p);
int quadra_is_file(const char *p);
int quadra_mkdirs(const char *p);

int quadra_starts(const char *s, const char *pre);
int quadra_ends(const char *s, const char *suf);
int quadra_fnmatch(const char *pat, const char *s);
char *quadra_replace(quadra_arena *a, const char *s, const char *from, const char *to);
char *quadra_lower(quadra_arena *a, const char *s);
char *quadra_trim(quadra_arena *a, const char *s);
int quadra_is_int(const char *s);
const char *quadra_local_name(quadra_arena *a, const char *iri);
char *quadra_realpath(quadra_arena *a, const char *p);
int quadra_path_abs(const char *p);
char *quadra_path_resolve(quadra_arena *a, const char *base, const char *p);
int quadra_ncpu(void);
const char *quadra_strcasestr(const char *h, const char *n);
int quadra_run(quadra_arena *a, const char *const *argv, const char *cwd, const char *const *env, char **out, size_t *outn, char **err);

#endif
