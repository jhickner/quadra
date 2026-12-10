#ifndef QUADRA_HTTP_H
#define QUADRA_HTTP_H

#include "app.h"

typedef struct quadra_conn_io quadra_conn_io;

typedef struct {
  const char *method, *target, *path, *query;
  qj *headers, *params;
  quadra_conn_io *io;
  long long content_length;
  int chunked_in, body_read;
  char *body;
  size_t body_len;
  int started, chunked_out, head_only, status, keep_alive, gone;
  long long out_bytes;
  const char *extra_headers;
  quadra_buf *capture;
  const char *capture_ctype;
} quadra_req;

typedef void (*quadra_handler)(void *ctx, quadra_ctx *x, quadra_req *r);

typedef struct {
  const char *host;
  int port, workers;
  quadra_handler handler;
  void *ctx;
  quadra_app *app;
  void (*warm)(quadra_ctx *x);
} quadra_server_opts;

int quadra_wake_pair(int fd[2]);
int quadra_wake_send(int fd);
void quadra_wake_close(int fd[2]);
int quadra_wait_read(int fd, int wake, int ms, int *woke);

int quadra_serve(const quadra_server_opts *o, quadra_err *e);
void quadra_server_stop(void);

const char *quadra_req_header(const quadra_req *r, const char *name);
const char *quadra_req_peer(const quadra_req *r);
const char *quadra_req_param(const quadra_req *r, const char *name);
qj *quadra_req_params(const quadra_req *r, const char *name);
int quadra_req_body(quadra_req *r, quadra_arena *a, quadra_err *e);
long quadra_req_read(quadra_req *r, char *buf, size_t n);
qj *quadra_parse_query(quadra_arena *a, const char *q, size_t n);
int quadra_req_parse(quadra_req *r, quadra_arena *a, const char *p, size_t n);

void quadra_resp_start(quadra_req *r, int status, const char *ctype, const char *headers, long long length);
int quadra_resp_write(quadra_req *r, const void *d, size_t n);
void quadra_resp_end(quadra_req *r);
void quadra_resp_send(quadra_req *r, int status, const char *ctype, const char *headers, const void *d, size_t n);
void quadra_resp_json(quadra_req *r, int status, const qj *v, const char *headers);

typedef struct {
  int status;
  char *body;
  size_t len;
  char *ctype;
} quadra_http_resp;

int quadra_http_request(quadra_arena *a, const char *method, const char *url, const qj *headers, const char *body, size_t blen, const char *ctype, int timeout_ms,
                        quadra_http_resp *out, quadra_err *e);
qj *quadra_http_json(quadra_arena *a, const char *method, const char *url, const qj *headers, const qj *body, int timeout_ms, quadra_err *e);

#endif
