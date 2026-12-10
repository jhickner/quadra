#include "tls.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#include <wincrypt.h>
#define poll WSAPoll
static int would_block(void) { return WSAGetLastError() == WSAEWOULDBLOCK; }
#else
#include <poll.h>
#include <sys/socket.h>
static int would_block(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

struct quadra_tls {
  int fd, timeout;
  mbedtls_ssl_context ssl;
  mbedtls_ssl_config conf;
  mbedtls_x509_crt ca;
  mbedtls_entropy_context ent;
  mbedtls_ctr_drbg_context drbg;
};

static int wait_io(int fd, short ev, int ms) {
  struct pollfd p;
  memset(&p, 0, sizeof p);
  p.fd = fd;
  p.events = ev;
  int r;
  do r = poll(&p, 1, ms);
  while (r < 0 && errno == EINTR);
  return r > 0 ? 0 : -1;
}

static int bio_send(void *ctx, const unsigned char *b, size_t n) {
  quadra_tls *t = ctx;
  if (wait_io(t->fd, POLLOUT, t->timeout)) return MBEDTLS_ERR_SSL_TIMEOUT;
  long k = (long)send(t->fd, (const char *)b, (int)n, MSG_NOSIGNAL);
  if (k >= 0) return (int)k;
  return would_block() ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
}

static int bio_recv(void *ctx, unsigned char *b, size_t n) {
  quadra_tls *t = ctx;
  if (wait_io(t->fd, POLLIN, t->timeout)) return MBEDTLS_ERR_SSL_TIMEOUT;
  long k = (long)recv(t->fd, (char *)b, (int)n, 0);
  if (k >= 0) return (int)k;
  return would_block() ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
}

static int load_ca(mbedtls_x509_crt *ca) {
  const char *f = getenv("SSL_CERT_FILE");
  if (f && *f) {
    mbedtls_x509_crt_parse_file(ca, f);
    return ca->version ? 0 : -1;
  }
#ifdef _WIN32
  HCERTSTORE st = CertOpenSystemStoreA(0, "ROOT");
  if (st) {
    for (PCCERT_CONTEXT c = CertEnumCertificatesInStore(st, 0); c; c = CertEnumCertificatesInStore(st, c))
      if (c->dwCertEncodingType & X509_ASN_ENCODING) mbedtls_x509_crt_parse_der(ca, c->pbCertEncoded, c->cbCertEncoded);
    CertCloseStore(st, 0);
  }
#else
  static const char *const paths[] = {"/etc/ssl/cert.pem", "/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                                      "/etc/ssl/ca-bundle.pem", "/opt/homebrew/etc/ca-certificates/cert.pem", 0};
  for (int i = 0; paths[i] && !ca->version; i++) mbedtls_x509_crt_parse_file(ca, paths[i]);
#endif
  return ca->version ? 0 : -1;
}

static void tls_free(quadra_tls *t) {
  mbedtls_ssl_free(&t->ssl);
  mbedtls_ssl_config_free(&t->conf);
  mbedtls_x509_crt_free(&t->ca);
  mbedtls_ctr_drbg_free(&t->drbg);
  mbedtls_entropy_free(&t->ent);
  free(t);
}

quadra_tls *quadra_tls_open(int fd, const char *host, int timeout_ms, quadra_err *e) {
  if (psa_crypto_init() != PSA_SUCCESS) {
    quadra_fail(e, 503, "TLSError: crypto init failed");
    return 0;
  }
  quadra_tls *t = calloc(1, sizeof *t);
  if (!t) abort();
  t->fd = fd;
  t->timeout = timeout_ms;
  mbedtls_ssl_init(&t->ssl);
  mbedtls_ssl_config_init(&t->conf);
  mbedtls_x509_crt_init(&t->ca);
  mbedtls_ctr_drbg_init(&t->drbg);
  mbedtls_entropy_init(&t->ent);
  int r;
  if ((r = mbedtls_ctr_drbg_seed(&t->drbg, mbedtls_entropy_func, &t->ent, (const unsigned char *)"quadra", 6))) goto bad;
  if (load_ca(&t->ca)) {
    quadra_fail(e, 503, "TLSError: no CA certificates for %s (set SSL_CERT_FILE)", host);
    tls_free(t);
    return 0;
  }
  if ((r = mbedtls_ssl_config_defaults(&t->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT))) goto bad;
  mbedtls_ssl_conf_authmode(&t->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
  mbedtls_ssl_conf_ca_chain(&t->conf, &t->ca, 0);
  mbedtls_ssl_conf_rng(&t->conf, mbedtls_ctr_drbg_random, &t->drbg);
  mbedtls_ssl_conf_min_tls_version(&t->conf, MBEDTLS_SSL_VERSION_TLS1_2);
  if ((r = mbedtls_ssl_setup(&t->ssl, &t->conf))) goto bad;
  if ((r = mbedtls_ssl_set_hostname(&t->ssl, host))) goto bad;
  mbedtls_ssl_set_bio(&t->ssl, t, bio_send, bio_recv, 0);
  while ((r = mbedtls_ssl_handshake(&t->ssl)))
    if (r != MBEDTLS_ERR_SSL_WANT_READ && r != MBEDTLS_ERR_SSL_WANT_WRITE) goto bad;
  return t;
bad:
  if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
    char vb[512];
    mbedtls_x509_crt_verify_info(vb, sizeof vb, "", mbedtls_ssl_get_verify_result(&t->ssl));
    size_t n = strlen(vb);
    while (n && (vb[n - 1] == '\n' || vb[n - 1] == ' ')) vb[--n] = 0;
    for (char *p = vb; *p; p++)
      if (*p == '\n') *p = ';';
    quadra_fail(e, 503, "TLSError: certificate verify failed for %s: %s", host, vb);
  } else if (r == MBEDTLS_ERR_SSL_TIMEOUT) {
    quadra_fail(e, 503, "ReadTimeout: TLS handshake with %s", host);
  } else {
    char eb[200];
    mbedtls_strerror(r, eb, sizeof eb);
    quadra_fail(e, 503, "TLSError: %s: %s", host, eb);
  }
  tls_free(t);
  return 0;
}

long quadra_tls_send(quadra_tls *t, const void *p, size_t n) {
  for (;;) {
    int r = mbedtls_ssl_write(&t->ssl, p, n);
    if (r >= 0) return r;
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
    return r == MBEDTLS_ERR_SSL_TIMEOUT ? -2 : -1;
  }
}

long quadra_tls_recv(quadra_tls *t, void *p, size_t n) {
  for (;;) {
    int r = mbedtls_ssl_read(&t->ssl, p, n);
    if (r >= 0) return r;
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
    if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == MBEDTLS_ERR_SSL_CONN_EOF) return 0;
    return r == MBEDTLS_ERR_SSL_TIMEOUT ? -2 : -1;
  }
}

void quadra_tls_set_timeout(quadra_tls *t, int timeout_ms) {
  if (t) t->timeout = timeout_ms;
}

void quadra_tls_close(quadra_tls *t) {
  if (!t) return;
  mbedtls_ssl_close_notify(&t->ssl);
  tls_free(t);
}
