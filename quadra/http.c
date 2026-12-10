#include "http.h"
#include "gz.h"
#include "tls.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include <unistd.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#define poll WSAPoll
typedef ULONG nfds_t;
#define sock_close closesocket
#define SOCKET_T SOCKET
#define SOCKOPT(v) ((const char *)(v))
#define SOCK_INPROGRESS (WSAGetLastError() == WSAEWOULDBLOCK)
static void set_nb(int fd, int on) {
  u_long m = (u_long)on;
  ioctlsocket((SOCKET)fd, FIONBIO, &m);
}
static void net_init(void) {
  WSADATA w;
  WSAStartup(MAKEWORD(2, 2), &w);
}
static int wake_pair(int fd[2]) {
  int ls = (int)socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int len = sizeof a;
  if (bind((SOCKET)ls, (struct sockaddr *)&a, sizeof a) || listen((SOCKET)ls, 1) || getsockname((SOCKET)ls, (struct sockaddr *)&a, &len)) return -1;
  fd[1] = (int)socket(AF_INET, SOCK_STREAM, 0);
  if (connect((SOCKET)fd[1], (struct sockaddr *)&a, sizeof a)) return -1;
  fd[0] = (int)accept((SOCKET)ls, 0, 0);
  closesocket((SOCKET)ls);
  return fd[0] < 0 ? -1 : 0;
}
#define wake_read(fd, b, n) recv((SOCKET)(fd), (b), (int)(n), 0)
#define wake_write(fd, b, n) send((SOCKET)(fd), (b), (int)(n), 0)
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#define sock_close close
#define SOCKET_T int
#define SOCKOPT(v) (v)
#define SOCK_INPROGRESS (errno == EINPROGRESS)
static void set_nb(int fd, int on) { fcntl(fd, F_SETFL, on ? (fcntl(fd, F_GETFL) | O_NONBLOCK) : (fcntl(fd, F_GETFL) & ~O_NONBLOCK)); }
static void net_init(void) {}
static int wake_pair(int fd[2]) { return pipe(fd); }
#define wake_read(fd, b, n) read((fd), (b), (n))
#define wake_write(fd, b, n) write((fd), (b), (n))
#endif
#ifndef MSG_DONTWAIT
#define MSG_DONTWAIT 0
#endif

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define HDR_MAX (64 * 1024)

int quadra_wake_pair(int fd[2]) {
  net_init();
  return wake_pair(fd);
}

int quadra_wake_send(int fd) {
  char c = 1;
  return wake_write(fd, &c, 1) < 0 ? -1 : 0;
}

void quadra_wake_close(int fd[2]) {
  sock_close(fd[0]);
  sock_close(fd[1]);
}

int quadra_wait_read(int fd, int wake, int ms, int *woke) {
  struct pollfd pf[2] = {{(SOCKET_T)fd, POLLIN, 0}, {(SOCKET_T)wake, POLLIN, 0}};
  int n = poll(pf, 2, ms);
  *woke = n > 0 && pf[1].revents;
  return n < 0 && errno == EINTR ? 0 : n;
}

struct quadra_conn_io {
  int fd;
  char peer[64];
  char *in;
  size_t in_n, in_cap;
  double last;
  int busy;
  quadra_conn_io *next;
};

static void peer_name(int fd, char *out, size_t n) {
  struct sockaddr_storage ss;
  socklen_t len = sizeof ss;
  out[0] = 0;
  if (getpeername((SOCKET_T)fd, (struct sockaddr *)&ss, &len)) return;
  if (ss.ss_family == AF_INET) inet_ntop(AF_INET, &((struct sockaddr_in *)&ss)->sin_addr, out, (socklen_t)n);
  else if (ss.ss_family == AF_INET6) inet_ntop(AF_INET6, &((struct sockaddr_in6 *)&ss)->sin6_addr, out, (socklen_t)n);
}

const char *quadra_req_peer(const quadra_req *r) { return r->io ? r->io->peer : ""; }

static volatile sig_atomic_t stop_flag;
void quadra_server_stop(void) { stop_flag = 1; }

static int send_all(int fd, const char *p, size_t n) {
  while (n) {
    ssize_t k = send(fd, p, n, MSG_NOSIGNAL);
    if (k < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    p += k;
    n -= (size_t)k;
  }
  return 0;
}

static const char *reason(int s) {
  switch (s) {
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 207: return "Multi-Status";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 422: return "Unprocessable Entity";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
  }
  return "Status";
}

void quadra_resp_start(quadra_req *r, int status, const char *ctype, const char *headers, long long length) {
  if (r->started) return;
  r->started = 1;
  r->status = status;
  if (r->capture) {
    r->capture_ctype = ctype;
    return;
  }
  char h[2048];
  int n = snprintf(h, sizeof h, "HTTP/1.1 %d %s\r\n", status, reason(status));
  if (ctype) n += snprintf(h + n, sizeof h - (size_t)n, "Content-Type: %s\r\n", ctype);
  if (status == 304 || status == 204) {
  } else if (length >= 0) n += snprintf(h + n, sizeof h - (size_t)n, "Content-Length: %lld\r\n", length);
  else {
    n += snprintf(h + n, sizeof h - (size_t)n, "Transfer-Encoding: chunked\r\n");
    r->chunked_out = 1;
  }
  if (!r->keep_alive) n += snprintf(h + n, sizeof h - (size_t)n, "Connection: close\r\n");
  if (n >= (int)sizeof h) n = (int)sizeof h - 1;
  quadra_buf b = {0};
  quadra_buf_putn(&b, h, (size_t)n);
  if (r->extra_headers) quadra_buf_put(&b, r->extra_headers);
  if (headers) quadra_buf_put(&b, headers);
  quadra_buf_put(&b, "\r\n");
  if (send_all(r->io->fd, b.p, b.n)) r->gone = 1;
  quadra_buf_free(&b);
}

int quadra_resp_write(quadra_req *r, const void *d, size_t n) {
  if (r->gone) return -1;
  if (!n || r->head_only) return 0;
  if (r->capture) {
    quadra_buf_putn(r->capture, d, n);
    return 0;
  }
  if (r->chunked_out) {
    char h[32];
    int k = snprintf(h, sizeof h, "%zx\r\n", n);
    if (send_all(r->io->fd, h, (size_t)k) || send_all(r->io->fd, d, n) || send_all(r->io->fd, "\r\n", 2)) r->gone = 1;
  } else if (send_all(r->io->fd, d, n)) r->gone = 1;
  r->out_bytes += (long long)n;
  return r->gone ? -1 : 0;
}

void quadra_resp_end(quadra_req *r) {
  if (r->capture) return;
  if (r->chunked_out && !r->gone && !r->head_only && send_all(r->io->fd, "0\r\n\r\n", 5)) r->gone = 1;
  r->chunked_out = 0;
}

static int compressible(const char *ct) {
  if (!ct) return 0;
  return quadra_starts(ct, "text/") || quadra_starts(ct, "application/json") || quadra_starts(ct, "application/sparql-results") || quadra_starts(ct, "application/ld+json") ||
         quadra_starts(ct, "application/n-") || quadra_starts(ct, "application/trig") || quadra_starts(ct, "application/xml") || quadra_starts(ct, "application/yaml") ||
         quadra_starts(ct, "image/svg");
}

void quadra_resp_send(quadra_req *r, int status, const char *ctype, const char *headers, const void *d, size_t n) {
  if (n >= 1400 && !r->capture && !r->head_only && r->io && compressible(ctype) && !(headers && quadra_strcasestr(headers, "content-encoding")) &&
      quadra_gzip_ok(quadra_req_header(r, "accept-encoding"))) {
    size_t zn = 0;
    unsigned char *z = quadra_gzip(d, n, 1, &zn);
    quadra_buf h = {0};
    if (headers) quadra_buf_put(&h, headers);
    quadra_buf_put(&h, "Content-Encoding: gzip\r\nVary: Accept-Encoding\r\n");
    quadra_buf_putc(&h, 0);
    quadra_resp_start(r, status, ctype, h.p, (long long)zn);
    quadra_resp_write(r, z, zn);
    quadra_buf_free(&h);
    free(z);
    return;
  }
  quadra_resp_start(r, status, ctype, headers, (long long)n);
  quadra_resp_write(r, d, n);
}

void quadra_resp_json(quadra_req *r, int status, const qj *v, const char *headers) {
  quadra_buf b = {0};
  qj_emit(&b, v);
  quadra_resp_send(r, status, "application/json", headers, b.p, b.n);
  quadra_buf_free(&b);
}

const char *quadra_req_header(const quadra_req *r, const char *name) { return qj_gs(r->headers, name); }

qj *quadra_req_params(const quadra_req *r, const char *name) {
  qj *v = qj_get(r->params, name);
  return v ? v : 0;
}

const char *quadra_req_param(const quadra_req *r, const char *name) {
  qj *v = qj_get(r->params, name);
  return v && v->n ? qj_s(v->v[0]) : 0;
}

qj *quadra_parse_query(quadra_arena *a, const char *q, size_t n) {
  qj *o = qj_obj(a);
  size_t i = 0;
  while (i < n) {
    size_t j = i;
    while (j < n && q[j] != '&') j++;
    if (j > i) {
      size_t eq = i;
      while (eq < j && q[eq] != '=') eq++;
      char *k = quadra_urldec(a, q + i, eq - i);
      char *v = eq < j ? quadra_urldec(a, q + eq + 1, j - eq - 1) : quadra_strdup(a, "");
      qj *arr = qj_get(o, k);
      if (!arr) {
        arr = qj_arr(a);
        qj_set(o, k, arr);
      }
      qj_push(arr, qj_str(a, v));
    }
    i = j + 1;
  }
  return o;
}

static long raw_read(quadra_conn_io *io, char *buf, size_t n) {
  if (io->in_n) {
    size_t k = io->in_n < n ? io->in_n : n;
    memcpy(buf, io->in, k);
    memmove(io->in, io->in + k, io->in_n - k);
    io->in_n -= k;
    return (long)k;
  }
  for (;;) {
    ssize_t k = recv(io->fd, buf, n, 0);
    if (k < 0 && errno == EINTR) continue;
    return (long)k;
  }
}

static int read_line(quadra_conn_io *io, char *line, size_t cap) {
  size_t n = 0;
  char c;
  while (raw_read(io, &c, 1) == 1) {
    if (c == '\n') {
      if (n && line[n - 1] == '\r') n--;
      line[n] = 0;
      return 0;
    }
    if (n + 1 < cap) line[n++] = c;
  }
  return -1;
}

long quadra_req_read(quadra_req *r, char *buf, size_t n) {
  if (r->body_read) return 0;
  if (!r->io) {
    size_t k = r->body_len - (size_t)r->out_bytes < n ? r->body_len - (size_t)r->out_bytes : n;
    if (k) memcpy(buf, r->body + r->out_bytes, k);
    r->out_bytes += (long long)k;
    if (!k) r->body_read = 1;
    return (long)k;
  }
  if (r->chunked_in) {
    if (r->content_length <= 0) {
      char line[64];
      if (read_line(r->io, line, sizeof line)) return -1;
      r->content_length = strtoll(line, 0, 16);
      if (r->content_length == 0) {
        while (!read_line(r->io, line, sizeof line) && line[0]) {
        }
        r->body_read = 1;
        return 0;
      }
    }
    size_t want = (size_t)r->content_length < n ? (size_t)r->content_length : n;
    long k = raw_read(r->io, buf, want);
    if (k <= 0) return -1;
    r->content_length -= k;
    if (r->content_length == 0) {
      char crlf[8];
      read_line(r->io, crlf, sizeof crlf);
    }
    return k;
  }
  if (r->content_length <= 0) {
    r->body_read = 1;
    return 0;
  }
  size_t want = (size_t)r->content_length < n ? (size_t)r->content_length : n;
  long k = raw_read(r->io, buf, want);
  if (k <= 0) return -1;
  r->content_length -= k;
  if (!r->content_length) r->body_read = 1;
  return k;
}

int quadra_req_body(quadra_req *r, quadra_arena *a, quadra_err *e) {
  if (r->body || !r->io) return 0;
  quadra_buf b = {0};
  char tmp[65536];
  long k;
  while ((k = quadra_req_read(r, tmp, sizeof tmp)) > 0) {
    quadra_buf_putn(&b, tmp, (size_t)k);
    if (b.n > (size_t)512 << 20) {
      quadra_buf_free(&b);
      return quadra_fail(e, 413, "request body too large");
    }
  }
  if (k < 0) {
    quadra_buf_free(&b);
    r->gone = 1;
    return quadra_fail(e, 400, "request body cut short");
  }
  r->body_len = b.n;
  r->body = quadra_buf_take(&b, a);
  return 0;
}

static int header_end(const char *p, size_t n) {
  for (size_t i = 3; i < n; i++)
    if (p[i - 3] == '\r' && p[i - 2] == '\n' && p[i - 1] == '\r' && p[i] == '\n') return (int)i + 1;
  for (size_t i = 1; i < n; i++)
    if (p[i - 1] == '\n' && p[i] == '\n') return (int)i + 1;
  return -1;
}

static int parse_head(quadra_req *r, quadra_arena *a, const char *p, size_t n) {
  char *h = quadra_strndup(a, p, n);
  char *save = 0;
  char *line = strtok_r(h, "\n", &save);
  if (!line) return -1;
  size_t ll = strlen(line);
  if (ll && line[ll - 1] == '\r') line[--ll] = 0;
  char *sp1 = strchr(line, ' ');
  if (!sp1) return -1;
  *sp1 = 0;
  char *sp2 = strchr(sp1 + 1, ' ');
  if (!sp2) return -1;
  *sp2 = 0;
  r->method = line;
  r->target = sp1 + 1;
  int http10 = !strcmp(sp2 + 1, "HTTP/1.0");
  r->headers = qj_obj(a);
  for (char *l = strtok_r(0, "\n", &save); l; l = strtok_r(0, "\n", &save)) {
    size_t m = strlen(l);
    if (m && l[m - 1] == '\r') l[--m] = 0;
    if (!m) break;
    char *c = strchr(l, ':');
    if (!c) continue;
    *c = 0;
    for (char *q = l; *q; q++)
      if (*q >= 'A' && *q <= 'Z') *q = (char)(*q + 32);
    char *v = c + 1;
    while (*v == ' ' || *v == '\t') v++;
    const char *old = qj_gs(r->headers, l);
    qj_set(r->headers, l, qj_str(a, old ? quadra_printf(a, "%s, %s", old, v) : v));
  }
  const char *qm = strchr(r->target, '?');
  r->path = qm ? quadra_strndup(a, r->target, (size_t)(qm - r->target)) : r->target;
  r->path = quadra_urldec(a, r->path, strlen(r->path));
  r->query = qm ? qm + 1 : "";
  r->params = quadra_parse_query(a, r->query, strlen(r->query));
  const char *cl = qj_gs(r->headers, "content-length"), *te = qj_gs(r->headers, "transfer-encoding"), *cn = qj_gs(r->headers, "connection");
  r->content_length = cl ? atoll(cl) : 0;
  if (r->content_length < 0) return -1;
  r->chunked_in = te && quadra_strcasestr(te, "chunked");
  if (r->chunked_in) r->content_length = 0;
  r->keep_alive = http10 ? (cn && !strcasecmp(cn, "keep-alive")) : !(cn && quadra_strcasestr(cn, "close"));
  r->head_only = !strcmp(r->method, "HEAD");
  return 0;
}

int quadra_req_parse(quadra_req *r, quadra_arena *a, const char *p, size_t n) {
  memset(r, 0, sizeof *r);
  int he = header_end(p, n);
  if (he < 0) return -1;
  return parse_head(r, a, p, (size_t)he);
}

typedef struct {
  pthread_mutex_t mu;
  pthread_cond_t cv;
  quadra_conn_io *head, *tail;
  int wake[2];
  quadra_conn_io *back;
  const quadra_server_opts *o;
} pool;

static void wake(pool *p) { quadra_wake_send(p->wake[1]); }

static void serve_one(pool *p, quadra_ctx *x, quadra_conn_io *io) {
  int keep = 0;
  for (;;) {
    int he = header_end(io->in, io->in_n);
    if (he < 0) break;
    quadra_req r;
    memset(&r, 0, sizeof r);
    r.io = io;
    if (parse_head(&r, &x->a, io->in, (size_t)he)) {
      memmove(io->in, io->in + he, io->in_n - (size_t)he);
      io->in_n -= (size_t)he;
      r.keep_alive = 0;
      quadra_resp_send(&r, 400, "text/plain", 0, "bad request\n", 12);
      keep = 0;
      break;
    }
    memmove(io->in, io->in + he, io->in_n - (size_t)he);
    io->in_n -= (size_t)he;
    const char *ex = qj_gs(r.headers, "expect");
    if (ex && !strcasecmp(ex, "100-continue")) send_all(io->fd, "HTTP/1.1 100 Continue\r\n\r\n", 25);
    double t0 = quadra_now_ms();
    p->o->handler(p->o->ctx, x, &r);
    if (!r.started) quadra_resp_send(&r, 500, "application/json", 0, "{\"error\":\"no response\"}", 23);
    quadra_resp_end(&r);
    if (r.path && (!strncmp(r.path, "/api/", 5) || !strncmp(r.path, "/sparql", 7)))
      quadra_log(QUADRA_INFO, "api %s %s %d %.0fms", r.method, r.path, r.status, quadra_now_ms() - t0);
    if (!r.body_read && !r.gone) {
      char tmp[65536];
      long k;
      while ((k = quadra_req_read(&r, tmp, sizeof tmp)) > 0) {
      }
      if (k < 0) r.gone = 1;
    }
    keep = r.keep_alive && !r.gone;
    quadra_ctx_reset(x);
    if (!keep) break;
    if (header_end(io->in, io->in_n) < 0) break;
  }
  if (!keep) {
    sock_close(io->fd);
    io->fd = -1;
  }
  io->last = quadra_now_ms();
  pthread_mutex_lock(&p->mu);
  io->busy = 0;
  io->next = p->back;
  p->back = io;
  pthread_mutex_unlock(&p->mu);
  wake(p);
}

static void *worker(void *arg) {
  pool *p = arg;
  quadra_ctx x;
  quadra_ctx_init(&x, p->o->app);
  if (p->o->warm) p->o->warm(&x);
  for (;;) {
    pthread_mutex_lock(&p->mu);
    while (!p->head && !stop_flag) pthread_cond_wait(&p->cv, &p->mu);
    if (!p->head) {
      pthread_mutex_unlock(&p->mu);
      break;
    }
    quadra_conn_io *io = p->head;
    p->head = io->next;
    if (!p->head) p->tail = 0;
    pthread_mutex_unlock(&p->mu);
    serve_one(p, &x, io);
  }
  quadra_ctx_free(&x);
  return 0;
}

static void on_stop(int s) {
  (void)s;
  stop_flag = 1;
}

int quadra_serve(const quadra_server_opts *o, quadra_err *e) {
  net_init();
#ifdef _WIN32
  signal(SIGTERM, on_stop);
  signal(SIGINT, on_stop);
#else
  signal(SIGPIPE, SIG_IGN);
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_stop;
  sigaction(SIGTERM, &sa, 0);
  sigaction(SIGINT, &sa, 0);
#endif
  struct addrinfo hints = {0}, *ai = 0;
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;
  char port[16];
  snprintf(port, sizeof port, "%d", o->port);
  if (getaddrinfo(o->host, port, &hints, &ai)) return quadra_fail(e, 500, "cannot resolve %s", o->host);
  int ls = (int)socket(ai->ai_family, SOCK_STREAM, 0);
  int one = 1;
  setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, SOCKOPT(&one), sizeof one);
  if (ls < 0 || bind(ls, ai->ai_addr, ai->ai_addrlen) || listen(ls, 512)) {
    freeaddrinfo(ai);
    if (ls >= 0) sock_close(ls);
    return quadra_fail(e, 500, "cannot listen on %s:%d: %s", o->host, o->port, strerror(errno));
  }
  freeaddrinfo(ai);
  set_nb(ls, 1);
  pool p;
  memset(&p, 0, sizeof p);
  p.o = o;
  pthread_mutex_init(&p.mu, 0);
  pthread_cond_init(&p.cv, 0);
  if (wake_pair(p.wake)) return quadra_fail(e, 500, "wake pipe: %s", strerror(errno));
  set_nb(p.wake[0], 1);
  int nw = o->workers > 0 ? o->workers : 16;
  pthread_t *th = calloc((size_t)nw, sizeof *th);
  if (!th) abort();
  for (int i = 0; i < nw; i++) pthread_create(&th[i], 0, worker, &p);
  quadra_conn_io *idle = 0;
  int nfd = 0, cap = 64;
  struct pollfd *pf = calloc((size_t)cap, sizeof *pf);
  quadra_conn_io **map = calloc((size_t)cap, sizeof *map);
  if (!pf || !map) abort();
  while (!stop_flag) {
    pthread_mutex_lock(&p.mu);
    while (p.back) {
      quadra_conn_io *io = p.back;
      p.back = io->next;
      if (io->fd < 0) {
        free(io->in);
        free(io);
        continue;
      }
      io->next = idle;
      idle = io;
    }
    pthread_mutex_unlock(&p.mu);
    nfd = 0;
    int n = 2;
    for (quadra_conn_io *c = idle; c; c = c->next) n++;
    if (n > cap) {
      cap = n * 2;
      pf = realloc(pf, sizeof *pf * (size_t)cap);
      map = realloc(map, sizeof *map * (size_t)cap);
      if (!pf || !map) abort();
    }
    pf[nfd] = (struct pollfd){ls, POLLIN, 0};
    map[nfd++] = 0;
    pf[nfd] = (struct pollfd){p.wake[0], POLLIN, 0};
    map[nfd++] = 0;
    for (quadra_conn_io *c = idle; c; c = c->next) {
      pf[nfd] = (struct pollfd){c->fd, POLLIN, 0};
      map[nfd++] = c;
    }
    int rc = poll(pf, (nfds_t)nfd, 1000);
    if (rc < 0 && errno != EINTR) break;
    if (pf[1].revents) {
      char buf[256];
      while (wake_read(p.wake[0], buf, sizeof buf) > 0) {
      }
    }
    if (pf[0].revents & POLLIN) {
      for (;;) {
        int fd = (int)accept(ls, 0, 0);
        if (fd < 0) break;
        set_nb(fd, 0);
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, SOCKOPT(&one), sizeof one);
#ifdef SO_NOSIGPIPE
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
        quadra_conn_io *io = calloc(1, sizeof *io);
        if (!io) abort();
        io->fd = fd;
        peer_name(fd, io->peer, sizeof io->peer);
        io->last = quadra_now_ms();
        io->next = idle;
        idle = io;
      }
    }
    double now = quadra_now_ms();
    quadra_conn_io **pp = &idle;
    for (int i = 2; i < nfd; i++) {
      quadra_conn_io *c = map[i];
      int drop = 0, ready = 0;
      if (pf[i].revents & (POLLIN | POLLHUP | POLLERR)) {
        if (c->in_cap - c->in_n < 8192) {
          c->in_cap = c->in_cap ? c->in_cap * 2 : 16384;
          c->in = realloc(c->in, c->in_cap);
          if (!c->in) abort();
        }
        ssize_t k = recv(c->fd, c->in + c->in_n, c->in_cap - c->in_n, MSG_DONTWAIT);
        if (k <= 0 && !(k < 0 && (errno == EAGAIN || errno == EINTR))) drop = 1;
        else if (k > 0) {
          c->in_n += (size_t)k;
          c->last = now;
          if (header_end(c->in, c->in_n) >= 0) ready = 1;
          else if (c->in_n > HDR_MAX) drop = 1;
        }
      } else if (now - c->last > 60000) drop = 1;
      if (drop || ready) {
        while (*pp && *pp != c) pp = &(*pp)->next;
        if (*pp) *pp = c->next;
        if (drop) {
          sock_close(c->fd);
          free(c->in);
          free(c);
        } else {
          c->busy = 1;
          c->next = 0;
          pthread_mutex_lock(&p.mu);
          if (p.tail) p.tail->next = c;
          else p.head = c;
          p.tail = c;
          pthread_cond_signal(&p.cv);
          pthread_mutex_unlock(&p.mu);
        }
        pp = &idle;
      }
    }
  }
  pthread_mutex_lock(&p.mu);
  stop_flag = 1;
  pthread_cond_broadcast(&p.cv);
  pthread_mutex_unlock(&p.mu);
  pthread_mutex_lock(&o->app->mu);
  o->app->stopping = 1;
  pthread_cond_broadcast(&o->app->cv);
  pthread_mutex_unlock(&o->app->mu);
  sock_close(ls);
  for (quadra_conn_io *c = idle; c;) {
    quadra_conn_io *n = c->next;
    sock_close(c->fd);
    free(c->in);
    free(c);
    c = n;
  }
  for (int i = 0; i < nw; i++) pthread_join(th[i], 0);
  while (p.back) {
    quadra_conn_io *io = p.back;
    p.back = io->next;
    if (io->fd >= 0) sock_close(io->fd);
    free(io->in);
    free(io);
  }
  free(th);
  free(pf);
  free(map);
  quadra_wake_close(p.wake);
  return 0;
}

static int parse_url(quadra_arena *a, const char *url, char **host, char **port, char **path, int *tls) {
  *tls = quadra_starts(url, "https://");
  if (!*tls && !quadra_starts(url, "http://")) return -1;
  const char *h = url + (*tls ? 8 : 7);
  const char *sl = strchr(h, '/');
  char *hp = sl ? quadra_strndup(a, h, (size_t)(sl - h)) : quadra_strdup(a, h);
  *path = quadra_strdup(a, sl ? sl : "/");
  char *at = strrchr(hp, '@');
  if (at) hp = at + 1;
  char *col = hp[0] == '[' ? strstr(hp, "]:") : strrchr(hp, ':');
  if (col && hp[0] == '[') col++;
  if (col) {
    *col = 0;
    *port = col + 1;
  } else *port = *tls ? "443" : "80";
  if (hp[0] == '[') {
    hp++;
    char *rb = strchr(hp, ']');
    if (rb) *rb = 0;
  }
  *host = hp;
  return 0;
}

static int wait_fd(int fd, int events, int ms) {
  struct pollfd p = {fd, (short)events, 0};
  int r;
  do r = poll(&p, 1, ms);
  while (r < 0 && errno == EINTR);
  return r > 0 ? 0 : -1;
}

typedef struct kconn {
  char key[300];
  int fd;
  quadra_tls *t;
  double last;
  struct kconn *next;
} kconn;

static pthread_mutex_t kmu = PTHREAD_MUTEX_INITIALIZER;
static kconn *kpool;
static int nkpool;

static kconn *kc_take(const char *key) {
  kconn *got = 0, *dead = 0;
  double now = quadra_now_ms();
  pthread_mutex_lock(&kmu);
  for (kconn **pp = &kpool; *pp;) {
    kconn *k = *pp;
    if (now - k->last > 20000) {
      *pp = k->next;
      nkpool--;
      k->next = dead;
      dead = k;
      continue;
    }
    if (!got && !strcmp(k->key, key)) {
      *pp = k->next;
      nkpool--;
      got = k;
      continue;
    }
    pp = &k->next;
  }
  pthread_mutex_unlock(&kmu);
  while (dead) {
    kconn *n = dead->next;
    quadra_tls_close(dead->t);
    sock_close(dead->fd);
    free(dead);
    dead = n;
  }
  if (got) {
    struct pollfd p = {got->fd, POLLIN, 0};
    char c;
    int bad = poll(&p, 1, 0) > 0 && (!got->t || (p.revents & (POLLHUP | POLLERR)) || recv(got->fd, &c, 1, MSG_PEEK | MSG_DONTWAIT) <= 0);
    if (bad) {
      quadra_tls_close(got->t);
      sock_close(got->fd);
      free(got);
      got = 0;
    }
  }
  return got;
}

static void kc_give(const char *key, int fd, quadra_tls *t) {
  kconn *k = calloc(1, sizeof *k);
  int kept = 0;
  if (k) {
    snprintf(k->key, sizeof k->key, "%s", key);
    k->fd = fd;
    k->t = t;
    k->last = quadra_now_ms();
    pthread_mutex_lock(&kmu);
    if (nkpool < 64) {
      k->next = kpool;
      kpool = k;
      nkpool++;
      kept = 1;
    }
    pthread_mutex_unlock(&kmu);
  }
  if (kept) return;
  free(k);
  quadra_tls_close(t);
  sock_close(fd);
}

static int open_conn(const char *host, const char *port, int tls, int timeout_ms, int *fdp, quadra_tls **tp, quadra_err *e) {
  struct addrinfo hints = {0}, *ai = 0;
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  net_init();
  if (getaddrinfo(host, port, &hints, &ai)) return quadra_fail(e, 503, "ConnectError: cannot resolve %s", host);
  int fd = -1;
  for (struct addrinfo *p = ai; p; p = p->ai_next) {
    fd = (int)socket(p->ai_family, SOCK_STREAM, 0);
    if (fd < 0) continue;
    set_nb(fd, 1);
    int r = connect(fd, p->ai_addr, (int)p->ai_addrlen);
    if (r && SOCK_INPROGRESS && !wait_fd(fd, POLLOUT, timeout_ms)) {
      int err = 0;
      socklen_t l = sizeof err;
      getsockopt(fd, SOL_SOCKET, SO_ERROR, (void *)&err, &l);
      r = err ? -1 : 0;
    }
    if (!r) break;
    sock_close(fd);
    fd = -1;
  }
  freeaddrinfo(ai);
  if (fd < 0) return quadra_fail(e, 503, "ConnectError: cannot connect to %s:%s", host, port);
#ifdef SO_NOSIGPIPE
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
  int nd = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, SOCKOPT(&nd), sizeof nd);
  quadra_tls *t = 0;
  if (tls && !(t = quadra_tls_open(fd, host, timeout_ms, e))) {
    sock_close(fd);
    return -1;
  }
  *fdp = fd;
  *tp = t;
  return 0;
}

static int chunked_end(const char *b, size_t n, size_t *end) {
  size_t i = 0;
  for (;;) {
    const char *nl = memchr(b + i, '\n', n - i);
    if (!nl) return 0;
    char *x;
    long long sz = strtoll(b + i, &x, 16);
    i = (size_t)(nl - b) + 1;
    if (sz <= 0) {
      for (;;) {
        const char *l = memchr(b + i, '\n', n - i);
        if (!l) return 0;
        size_t len = (size_t)(l - (b + i));
        i = (size_t)(l - b) + 1;
        if (len == 0 || (len == 1 && b[i - 2] == '\r')) {
          *end = i;
          return 1;
        }
      }
    }
    if (i + (size_t)sz + 2 > n) return 0;
    i += (size_t)sz + 2;
  }
}

static int frame_of(const char *hd, size_t hn, const char *method, long long *clen, int *chunked, int *keep) {
  int st = 0, minor = 0;
  sscanf(hd, "HTTP/1.%d %d", &minor, &st);
  *clen = -1;
  *chunked = 0;
  *keep = minor >= 1;
  for (const char *l = hd; l && l < hd + hn;) {
    const char *nl = memchr(l, '\n', (size_t)(hd + hn - l));
    size_t len = nl ? (size_t)(nl - l) : (size_t)(hd + hn - l);
    if (len > 15 && !strncasecmp(l, "content-length:", 15)) *clen = atoll(l + 15);
    else if (len > 18 && !strncasecmp(l, "transfer-encoding:", 18)) {
      char tmp[128];
      snprintf(tmp, sizeof tmp, "%.*s", (int)(len - 18 < 127 ? len - 18 : 127), l + 18);
      if (quadra_strcasestr(tmp, "chunked")) *chunked = 1;
    } else if (len > 11 && !strncasecmp(l, "connection:", 11)) {
      char tmp[128];
      snprintf(tmp, sizeof tmp, "%.*s", (int)(len - 11 < 127 ? len - 11 : 127), l + 11);
      if (quadra_strcasestr(tmp, "close")) *keep = 0;
      else if (quadra_strcasestr(tmp, "keep-alive")) *keep = 1;
    }
    l = nl ? nl + 1 : 0;
  }
  if (!strcmp(method, "HEAD") || st == 204 || st == 304 || (st >= 100 && st < 200)) {
    *clen = 0;
    *chunked = 0;
  }
  if (!*chunked && *clen < 0) *keep = 0;
  return st;
}

static int exchange(int fd, quadra_tls *t, const quadra_buf *req, const char *method, int timeout_ms, quadra_buf *resp, size_t *hlen, size_t *blen, int *keep, int *got) {
  size_t off = 0;
  *got = 0;
  while (off < req->n) {
    if (t) {
      long k = quadra_tls_send(t, req->p + off, req->n - off);
      if (k < 0) return k == -2 ? 2 : 1;
      off += (size_t)k;
      continue;
    }
    if (wait_fd(fd, POLLOUT, timeout_ms)) return 1;
    ssize_t k = send(fd, req->p + off, req->n - off, MSG_NOSIGNAL);
    if (k < 0 && errno != EAGAIN && errno != EINTR) return 1;
    if (k > 0) off += (size_t)k;
  }
  int he = -1, chunked = 0;
  long long clen = -1;
  for (;;) {
    if (he < 0 && resp->n && (he = header_end(resp->p, resp->n)) >= 0) {
      frame_of(resp->p, (size_t)he, method, &clen, &chunked, keep);
      *hlen = (size_t)he;
    }
    if (he >= 0) {
      size_t have = resp->n - (size_t)he, end;
      if (chunked && chunked_end(resp->p + he, have, &end)) {
        *blen = end;
        return 0;
      }
      if (!chunked && clen >= 0 && have >= (size_t)clen) {
        *blen = (size_t)clen;
        return 0;
      }
    }
    char tmp[65536];
    long k;
    if (t) {
      k = quadra_tls_recv(t, tmp, sizeof tmp);
      if (k < 0) return k == -2 ? 2 : 1;
    } else {
      if (wait_fd(fd, POLLIN, timeout_ms)) return 2;
      k = (long)recv(fd, tmp, sizeof tmp, 0);
      if (k < 0) {
        if (errno == EAGAIN || errno == EINTR) continue;
        return 1;
      }
    }
    if (k == 0) {
      *keep = 0;
      if (he < 0) return 1;
      *blen = resp->n - (size_t)he;
      if (!chunked && clen >= 0 && *blen > (size_t)clen) *blen = (size_t)clen;
      return 0;
    }
    *got = 1;
    quadra_buf_putn(resp, tmp, (size_t)k);
  }
}

int quadra_http_request(quadra_arena *a, const char *method, const char *url, const qj *headers, const char *body, size_t blen, const char *ctype, int timeout_ms,
                        quadra_http_resp *out, quadra_err *e) {
  memset(out, 0, sizeof *out);
  char *host, *port, *path;
  int tls;
  if (parse_url(a, url, &host, &port, &path, &tls)) return quadra_fail(e, 400, "unsupported URL %s (http:// or https:// only)", url);
  char key[300];
  snprintf(key, sizeof key, "%d|%s|%s", tls, host, port);
  quadra_buf req = {0};
  quadra_buf_printf(&req, "%s %s HTTP/1.1\r\nHost: %s:%s\r\nAccept-Encoding: identity\r\n", method, path, host, port);
  for (int i = 0; headers && i < headers->n; i++)
    if (qj_s(headers->v[i])) quadra_buf_printf(&req, "%s: %s\r\n", headers->k[i], qj_s(headers->v[i]));
  if (body) {
    if (ctype) quadra_buf_printf(&req, "Content-Type: %s\r\n", ctype);
    quadra_buf_printf(&req, "Content-Length: %llu\r\n", (unsigned long long)blen);
  }
  quadra_buf_put(&req, "\r\n");
  if (body) quadra_buf_putn(&req, body, blen);
  quadra_buf resp = {0};
  size_t hl = 0, bl = 0;
  int bad = 0, keep = 0;
  for (int attempt = 0; attempt < 2; attempt++) {
    int fd = -1, got = 0;
    quadra_tls *t = 0;
    kconn *k = attempt ? 0 : kc_take(key);
    if (k) {
      fd = k->fd;
      t = k->t;
      free(k);
      quadra_tls_set_timeout(t, timeout_ms);
    } else if (open_conn(host, port, tls, timeout_ms, &fd, &t, e)) {
      quadra_buf_free(&req);
      return -1;
    }
    resp.n = 0;
    bad = exchange(fd, t, &req, method, timeout_ms, &resp, &hl, &bl, &keep, &got);
    if (!bad && keep) kc_give(key, fd, t);
    else {
      quadra_tls_close(t);
      sock_close(fd);
    }
    if (bad != 1 || !k || got) break;
  }
  quadra_buf_free(&req);
  if (bad) {
    quadra_buf_free(&resp);
    return quadra_fail(e, 503, bad == 2 ? "ReadTimeout: %s" : "ConnectError: %s", url);
  }
  char *hd = quadra_strndup(a, resp.p, hl);
  int st = 0;
  sscanf(hd, "HTTP/%*s %d", &st);
  out->status = st;
  int chunked = 0;
  char *save = 0;
  for (char *l = strtok_r(hd, "\n", &save); l; l = strtok_r(0, "\n", &save)) {
    if (!strncasecmp(l, "content-type:", 13)) {
      char *v = l + 13;
      while (*v == ' ') v++;
      out->ctype = quadra_trim(a, v);
    }
    if (!strncasecmp(l, "transfer-encoding:", 18) && quadra_strcasestr(l, "chunked")) chunked = 1;
  }
  const char *b = resp.p + hl;
  size_t bn = bl;
  if (chunked) {
    quadra_buf d = {0};
    size_t i = 0;
    while (i < bn) {
      char *end;
      long long sz = strtoll(b + i, &end, 16);
      const char *nl = memchr(b + i, '\n', bn - i);
      if (!nl || sz <= 0) break;
      i = (size_t)(nl - b) + 1;
      if (i + (size_t)sz > bn) sz = (long long)(bn - i);
      quadra_buf_putn(&d, b + i, (size_t)sz);
      i += (size_t)sz + 2;
    }
    out->len = d.n;
    out->body = quadra_buf_take(&d, a);
  } else {
    out->len = bn;
    out->body = quadra_strndup(a, b, bn);
  }
  quadra_buf_free(&resp);
  return 0;
}

qj *quadra_http_json(quadra_arena *a, const char *method, const char *url, const qj *headers, const qj *body, int timeout_ms, quadra_err *e) {
  quadra_http_resp r;
  const char *b = body ? qj_text(a, body) : 0;
  if (quadra_http_request(a, method, url, headers, b, b ? strlen(b) : 0, "application/json", timeout_ms, &r, e)) return 0;
  qj *v = qj_parse(a, r.body, r.len, e);
  if (r.status >= 400) {
    quadra_fail(e, r.status, "HTTPStatusError: %d %s", r.status, v && qj_gs(v, "error") ? qj_gs(v, "error") : "");
    return 0;
  }
  return v;
}
