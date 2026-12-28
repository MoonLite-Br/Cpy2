/* mod_ssl.c - the _ssl module: client-side TLS through the system's OpenSSL (1.1 or 3), loaded at run time so that
 * neither headers nor the library are needed to build Cpy2. lib/ssl.cpi is the interface. */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

#include "types.h"
#include "vm_internal.h"

/* The stable part of the OpenSSL ABI that is used here. */
#define SYMBOLS(X)                                                        \
  X(const void *, TLS_client_method, (void))                              \
  X(void *, SSL_CTX_new, (const void *))                                  \
  X(void, SSL_CTX_free, (void *))                                         \
  X(long, SSL_CTX_ctrl, (void *, int, long, void *))                      \
  X(int, SSL_CTX_set_default_verify_paths, (void *))                      \
  X(int, SSL_CTX_load_verify_locations, (void *, const char *, const char *)) \
  X(void, SSL_CTX_set_verify, (void *, int, void *))                      \
  X(void *, SSL_new, (void *))                                            \
  X(void, SSL_free, (void *))                                             \
  X(int, SSL_set_fd, (void *, int))                                       \
  X(long, SSL_ctrl, (void *, int, long, void *))                          \
  X(int, SSL_set1_host, (void *, const char *))                           \
  X(void *, SSL_get0_param, (void *))                                     \
  X(int, X509_VERIFY_PARAM_set1_ip_asc, (void *, const char *))           \
  X(int, SSL_connect, (void *))                                           \
  X(int, SSL_read, (void *, void *, int))                                 \
  X(int, SSL_write, (void *, const void *, int))                          \
  X(int, SSL_pending, (const void *))                                     \
  X(int, SSL_shutdown, (void *))                                          \
  X(int, SSL_get_error, (const void *, int))                              \
  X(long, SSL_get_verify_result, (const void *))                          \
  X(const char *, SSL_get_version, (const void *))                        \
  X(const char *, X509_verify_cert_error_string, (long))                  \
  X(unsigned long, ERR_get_error, (void))                                 \
  X(void, ERR_clear_error, (void))                                        \
  X(void, ERR_error_string_n, (unsigned long, char *, size_t))

#define DECLARE(ret, name, args) static ret(*p_##name) args;
SYMBOLS(DECLARE)

static bool load_library(void) {
  static int state;  /* 0 not tried, 1 loaded, -1 unavailable */
  if (state) return state > 0;
  state = -1;
  const char *const names[] = {"libssl.so.3", "libssl.so", "libssl.so.1.1"};
  void *lib = NULL;
  for (size_t i = 0; i < sizeof names / sizeof *names && !lib; i++) lib = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
  if (!lib) return false;
#define RESOLVE(ret, name, args)              \
  {                                           \
    void *sym = dlsym(lib, #name);            \
    if (!sym) return false;                   \
    memcpy(&p_##name, &sym, sizeof p_##name); \
  }
  SYMBOLS(RESOLVE)
  state = 1;
  return true;
}

/* One thread may wait in recv() while another sends, so no thread stays inside OpenSSL: the descriptor is non-blocking,
 * every call is made holding the GIL and returns at once, and lib/ssl.cpi does the waiting (which releases the GIL). */
typedef struct Conn {
  int64_t id;
  int fd;
  void *ctx, *ssl;
  struct Conn *next;
} Conn;

static Conn *conns;  /* guarded by the GIL */
static int64_t next_id = 1;

static void conn_destroy(Conn *c) {
  for (Conn **p = &conns; *p; p = &(*p)->next) {
    if (*p == c) {
      *p = c->next;
      break;
    }
  }
  if (c->ssl) p_SSL_free(c->ssl);
  if (c->ctx) p_SSL_CTX_free(c->ctx);
  free(c);
}

static Conn *conn_arg(VM *vm, const CallArgs *a) {
  if (a->npos >= 1 && a->pos[0].tag == V_INT) {
    for (Conn *c = conns; c; c = c->next) {
      if (c->id == a->pos[0].u.i) return c;
    }
  }
  vm_raise(vm, EXC_ValueError, "TLS connection is closed%s", "");
  return NULL;
}

/* (kind, message): how lib/ssl.cpi learns which exception to raise */
static Value failure(const char *kind, const char *message) {
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = str_from_cstr(kind);
  as_tuple(t)->items[1] = str_from_cstr(message);
  return t;
}

/* The result of a failed call: -1 wants to read, -2 wants to write, None the peer closed, else a failure tuple. */
static Value explain(Conn *c, int ret, int err) {
  int why = p_SSL_get_error(c->ssl, ret);
  if (why == 2) return val_int(-1);
  if (why == 3) return val_int(-2);
  if (why == 6) return VAL_NONE;
  long verify = p_SSL_get_verify_result(c->ssl);
  if (verify != 0) return failure("verify", p_X509_verify_cert_error_string(verify));
  unsigned long code = p_ERR_get_error();
  if (why == 5 && !code) return err ? failure("os", strerror(err)) : VAL_NONE;
  if ((code & 0xFFF) == 294) return VAL_NONE;  /* unexpected EOF: closed without close_notify */
  char text[256] = "TLS failure";
  if (code) p_ERR_error_string_n(code, text, sizeof text);
  return failure("tls", text);
}

typedef enum { OP_HANDSHAKE, OP_READ, OP_WRITE } TlsOp;

/* A write to a closed peer raises SIGPIPE: hold it back and discard it, as sockets use MSG_NOSIGNAL. */
static void hold_sigpipe(sigset_t *old) {
  sigset_t pipe_set;
  sigemptyset(&pipe_set);
  sigaddset(&pipe_set, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &pipe_set, old);
}

static void release_sigpipe(const sigset_t *old) {
  sigset_t pipe_set, pending;
  sigemptyset(&pipe_set);
  sigaddset(&pipe_set, SIGPIPE);
  if (!sigismember(old, SIGPIPE) && sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE)) {
    int sig;
    sigwait(&pipe_set, &sig);
  }
  pthread_sigmask(SIG_SETMASK, old, NULL);
}

/* One OpenSSL call that does not block. settimeout() may have made the descriptor blocking again, so that is undone. */
static int run(Conn *c, TlsOp op, void *buf, int n, int *err) {
  int flags = fcntl(c->fd, F_GETFL);
  if (flags >= 0 && !(flags & O_NONBLOCK)) fcntl(c->fd, F_SETFL, flags | O_NONBLOCK);
  sigset_t old;
  hold_sigpipe(&old);
  p_ERR_clear_error();
  errno = 0;
  int r = op == OP_HANDSHAKE ? p_SSL_connect(c->ssl) : op == OP_READ ? p_SSL_read(c->ssl, buf, n) : p_SSL_write(c->ssl, buf, n);
  *err = errno;
  release_sigpipe(&old);
  return r;
}

static Value t_available(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "available", 0, 0) < 0) return VAL_ERR;
  return val_bool(load_library());
}

/* new(fd, server_hostname or None, verify, check_hostname, cafile or None, capath or None) -> handle or failure */
static Value t_new(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "new", 6, 6) < 0) return VAL_ERR;
  if (!load_library()) return vm_raise(vm, EXC_RuntimeError, "OpenSSL is not available%s", "");
  const char *text[3] = {NULL, NULL, NULL};  /* host, cafile, capath */
  const size_t at[3] = {1, 4, 5};
  for (int i = 0; i < 3; i++) {
    Value v = a->pos[at[i]];
    if (v.tag == V_NONE) continue;
    if (!val_is_str(v) || strlen(as_str(v)->data) != as_str(v)->len) return vm_raise(vm, EXC_TypeError, "expected a str without NUL%s", "");
    text[i] = as_str(v)->data;
  }
  if (a->pos[0].tag != V_INT) return vm_raise(vm, EXC_TypeError, "expected a file descriptor%s", "");
  int verify = val_truthy(vm, a->pos[2]), check_host = val_truthy(vm, a->pos[3]);
  if (verify < 0 || check_host < 0) return VAL_ERR;
  Conn *c = xcalloc(sizeof *c);
  c->id = next_id++;
  c->fd = (int)a->pos[0].u.i;
  c->next = conns;
  conns = c;
  c->ctx = p_SSL_CTX_new(p_TLS_client_method());
  if (!c->ctx) goto failed;
  p_SSL_CTX_ctrl(c->ctx, 123 /* set minimum version */, 0x0303 /* TLS 1.2 */, NULL);
  p_SSL_CTX_ctrl(c->ctx, 33 /* set mode */, 1 /* partial writes */ | 2 /* the retry may pass another buffer */, NULL);
  if (verify) {
    p_SSL_CTX_set_verify(c->ctx, 1 /* SSL_VERIFY_PEER */, NULL);
    if (text[1] || text[2]) {
      if (p_SSL_CTX_load_verify_locations(c->ctx, text[1], text[2]) != 1) {
        conn_destroy(c);
        return failure("tls", "cannot load the CA certificates");
      }
    } else {
      p_SSL_CTX_set_default_verify_paths(c->ctx);
    }
  }
  c->ssl = p_SSL_new(c->ctx);
  if (!c->ssl || p_SSL_set_fd(c->ssl, (int)a->pos[0].u.i) != 1) goto failed;
  if (text[0]) {
    char *host = (char *)(uintptr_t)text[0];
    bool is_ip = strchr(host, ':') || strspn(host, "0123456789.") == strlen(host);
    if (!is_ip && p_SSL_ctrl(c->ssl, 55 /* server name indication */, 0, host) != 1) goto failed;
    if (verify && check_host) {
      int ok = is_ip ? p_X509_VERIFY_PARAM_set1_ip_asc(p_SSL_get0_param(c->ssl), host) : p_SSL_set1_host(c->ssl, host);
      if (ok != 1) goto failed;
    }
  }
  return val_int(c->id);
failed:
  conn_destroy(c);
  return failure("tls", "cannot set up the TLS connection");
}

/* handshake(h) -> True, -1, -2 or a failure */
static Value t_handshake(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "handshake", 1, 1) < 0) return VAL_ERR;
  Conn *c = conn_arg(vm, a);
  if (!c) return VAL_ERR;
  int err;
  int r = run(c, OP_HANDSHAKE, NULL, 0, &err);
  Value out = r == 1 ? val_bool(true) : explain(c, r, err);
  if (out.tag == V_NONE) out = failure("tls", "connection closed during the handshake");
  return out;
}

/* read(h, n) -> bytes, -1, -2 or a failure */
static Value t_read(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "read", 2, 2) < 0) return VAL_ERR;
  int64_t n;
  if (val_as_index(vm, a->pos[1], &n) < 0) return VAL_ERR;
  if (n < 0) return vm_raise(vm, EXC_ValueError, "negative buffer size in recv%s", "");
  Conn *c = conn_arg(vm, a);
  if (!c) return VAL_ERR;
  if (n == 0) return bytes_new(NULL, 0, false);
  if (n > 1 << 16) n = 1 << 16;
  unsigned char *buf = xmalloc((size_t)n);
  int err;
  int r = run(c, OP_READ, buf, (int)n, &err);
  Value out = r > 0 ? bytes_new(buf, (size_t)r, false) : explain(c, r, err);
  free(buf);
  if (out.tag == V_NONE) out = bytes_new(NULL, 0, false);
  return out;
}

/* write(h, data) -> (count,), -1, -2 or a failure */
static Value t_write(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "write", 2, 2) < 0) return VAL_ERR;
  if (!val_is_bytes_like(a->pos[1])) return vm_raise(vm, EXC_TypeError, "a bytes-like object is required, not '%s'", val_type_name(vm, a->pos[1]));
  Conn *c = conn_arg(vm, a);
  if (!c) return VAL_ERR;
  const Bytes *b = as_bytes(a->pos[1]);
  int n = b->len > 1 << 16 ? 1 << 16 : (int)b->len;
  if (n == 0) return val_int(0);
  unsigned char *copy = xmalloc((size_t)n);  /* a bytearray may change while the GIL is free */
  memcpy(copy, b->data, (size_t)n);
  int err;
  int r = run(c, OP_WRITE, copy, n, &err);
  Value out = r > 0 ? val_int(r) : explain(c, r, err);
  free(copy);
  if (out.tag == V_NONE) out = failure("eof", "the connection was closed");
  return out;
}

static Value t_info(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "info", 1, 1) < 0) return VAL_ERR;
  Conn *c = conn_arg(vm, a);
  if (!c) return VAL_ERR;
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = str_from_cstr(p_SSL_get_version(c->ssl));
  as_tuple(t)->items[1] = val_int(p_SSL_pending(c->ssl));
  return t;
}

/* close(h): safe to call twice */
static Value t_close(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "close", 1, 1) < 0) return VAL_ERR;
  for (Conn *c = conns; c && a->pos[0].tag == V_INT; c = c->next) {
    if (c->id != a->pos[0].u.i) continue;
    sigset_t old;
    hold_sigpipe(&old);
    p_ERR_clear_error();
    p_SSL_shutdown(c->ssl);  /* send close_notify; no wait for the reply */
    release_sigpipe(&old);
    conn_destroy(c);
    break;
  }
  return VAL_NONE;
}

Value mod_ssl_init(VM *vm) {
  Value m = mod_create(vm, "_ssl");
  mod_def(vm, m, "available", t_available);
  mod_def(vm, m, "new", t_new);
  mod_def(vm, m, "handshake", t_handshake);
  mod_def(vm, m, "read", t_read);
  mod_def(vm, m, "write", t_write);
  mod_def(vm, m, "info", t_info);
  mod_def(vm, m, "close", t_close);
  return m;
}
