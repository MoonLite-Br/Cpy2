/* mod_socket.c - _socket: thin wrappers over the BSD socket calls, working on plain file descriptors.
 * Timeouts, address resolution and the socket class live in lib/socket.cpi. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "types.h"
#include "vm_internal.h"
#include "thread.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define RETRY_ON_EINTR(vm, call, rc)                                       \
  do {                                                                     \
    thread_allow_begin(vm);                                                \
    rc = (call);                                                           \
    thread_allow_end(vm);                                                  \
    if (rc >= 0 || errno != EINTR) break;                                  \
    if (signal_pending_flag && signal_dispatch(vm) < 0) return VAL_ERR;    \
  } while (1)

static int arg_fd(VM *vm, const CallArgs *a, size_t i, int *fd) {
  int64_t v;
  if (val_as_index(vm, a->pos[i], &v) < 0) return -1;
  if (v < 0 || v > 0x7fffffff) {
    vm_raise(vm, EXC_OSError, "[Errno 9] Bad file descriptor%s", "");
    return -1;
  }
  *fd = (int)v;
  return 0;
}

static Value os_error(VM *vm) { return vm_raise_oserror(vm, errno, NULL); }

/* ---- addresses ---- */

static Value addr_to_py(const struct sockaddr_storage *ss, socklen_t len) {
  char buf[INET6_ADDRSTRLEN + 1];
  switch (ss->ss_family) {
    case AF_INET: {
      const struct sockaddr_in *s = (const struct sockaddr_in *)ss;
      inet_ntop(AF_INET, &s->sin_addr, buf, sizeof buf);
      Value t = tuple_new(2);
      as_tuple(t)->items[0] = str_from_cstr(buf);
      as_tuple(t)->items[1] = val_int(ntohs(s->sin_port));
      return t;
    }
    case AF_INET6: {
      const struct sockaddr_in6 *s = (const struct sockaddr_in6 *)ss;
      inet_ntop(AF_INET6, &s->sin6_addr, buf, sizeof buf);
      Value t = tuple_new(4);
      as_tuple(t)->items[0] = str_from_cstr(buf);
      as_tuple(t)->items[1] = val_int(ntohs(s->sin6_port));
      as_tuple(t)->items[2] = val_int(ntohl(s->sin6_flowinfo));
      as_tuple(t)->items[3] = val_int(s->sin6_scope_id);
      return t;
    }
    case AF_UNIX: {
      const struct sockaddr_un *s = (const struct sockaddr_un *)ss;
      size_t off = offsetof(struct sockaddr_un, sun_path);
      if (len <= off) return str_from_cstr("");
      size_t n = len - off;
      if (s->sun_path[0] == '\0') return bytes_new(s->sun_path, n, false);  /* abstract namespace */
      return str_from_cstr(s->sun_path);
    }
    default:
      return VAL_NONE;
  }
}

/* host must be numeric here ("" = any, "<broadcast>"); lib/socket.cpi resolves names first. */
static int addr_from_py(VM *vm, int family, Value addr, struct sockaddr_storage *ss, socklen_t *len) {
  memset(ss, 0, sizeof *ss);
  if (family == AF_UNIX) {
    const char *path;
    size_t n;
    if (val_is_obj(addr, K_STR)) {
      path = as_str(addr)->data;
      n = as_str(addr)->len;
    } else if (val_is_bytes_like(addr)) {
      path = (const char *)as_bytes(addr)->data;
      n = as_bytes(addr)->len;
    } else {
      vm_raise(vm, EXC_TypeError, "AF_UNIX address must be str or bytes, not %s", val_type_name(vm, addr));
      return -1;
    }
    struct sockaddr_un *s = (struct sockaddr_un *)ss;
    if (n >= sizeof s->sun_path) {
      vm_raise(vm, EXC_OSError, "AF_UNIX path too long%s", "");
      return -1;
    }
    s->sun_family = AF_UNIX;
    memcpy(s->sun_path, path, n);
    *len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + n + (n && path[0] != '\0' ? 1 : 0));
    return 0;
  }
  if ((family != AF_INET && family != AF_INET6) || !val_is_obj(addr, K_TUPLE)) {
    vm_raise(vm, EXC_TypeError, "address family %d needs a tuple address", family);
    return -1;
  }
  Tuple *t = as_tuple(addr);
  if (t->n < 2 || t->n > (family == AF_INET ? 2u : 4u) || !val_is_obj(t->items[0], K_STR)) {
    vm_raise(vm, EXC_TypeError, "%s address must be a tuple (host, port%s)", family == AF_INET ? "AF_INET" : "AF_INET6", family == AF_INET ? "" : "[, flowinfo, scope_id]");
    return -1;
  }
  int64_t port, flow = 0, scope = 0;
  if (val_as_index(vm, t->items[1], &port) < 0) return -1;
  if (port < 0 || port > 65535) {
    vm_raise(vm, EXC_OverflowError, "bind(): port must be 0-65535.%s", "");
    return -1;
  }
  if (t->n > 2 && val_as_index(vm, t->items[2], &flow) < 0) return -1;
  if (t->n > 3 && val_as_index(vm, t->items[3], &scope) < 0) return -1;
  const char *host = as_str(t->items[0])->data;
  if (family == AF_INET) {
    struct sockaddr_in *s = (struct sockaddr_in *)ss;
    s->sin_family = AF_INET;
    s->sin_port = htons((uint16_t)port);
    if (!*host) s->sin_addr.s_addr = htonl(INADDR_ANY);
    else if (!strcmp(host, "<broadcast>")) s->sin_addr.s_addr = htonl(INADDR_BROADCAST);
    else if (inet_pton(AF_INET, host, &s->sin_addr) != 1) {
      vm_raise(vm, EXC_OSError, "illegal IP address string passed to %s", "socket call");
      return -1;
    }
    *len = sizeof *s;
  } else {
    struct sockaddr_in6 *s = (struct sockaddr_in6 *)ss;
    s->sin6_family = AF_INET6;
    s->sin6_port = htons((uint16_t)port);
    s->sin6_flowinfo = htonl((uint32_t)flow);
    s->sin6_scope_id = (uint32_t)scope;
    if (!*host) s->sin6_addr = in6addr_any;
    else if (inet_pton(AF_INET6, host, &s->sin6_addr) != 1) {
      vm_raise(vm, EXC_OSError, "illegal IP address string passed to %s", "socket call");
      return -1;
    }
    *len = sizeof *s;
  }
  return 0;
}

static int arg_int(VM *vm, const CallArgs *a, size_t i, int *out) {
  int64_t v;
  if (val_as_index(vm, a->pos[i], &v) < 0) return -1;
  *out = (int)v;
  return 0;
}

/* ---- natives ---- */

static Value s_socket(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "socket", 3, 3) < 0) return VAL_ERR;
  int fam, type, proto;
  if (arg_int(vm, a, 0, &fam) < 0 || arg_int(vm, a, 1, &type) < 0 || arg_int(vm, a, 2, &proto) < 0) return VAL_ERR;
  int fd = socket(fam, type, proto);
  if (fd < 0) return os_error(vm);
  fcntl(fd, F_SETFD, FD_CLOEXEC);
  return val_int(fd);
}

static Value s_close(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "close", 1, 1) < 0) return VAL_ERR;
  int fd;
  if (arg_fd(vm, a, 0, &fd) < 0) return VAL_ERR;
  if (close(fd) < 0 && errno != EINTR) return os_error(vm);
  return VAL_NONE;
}

static Value s_dup(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "dup", 1, 1) < 0) return VAL_ERR;
  int fd;
  if (arg_fd(vm, a, 0, &fd) < 0) return VAL_ERR;
  int n = fcntl(fd, F_DUPFD_CLOEXEC, 0);
  return n < 0 ? os_error(vm) : val_int(n);
}

static Value s_shutdown(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "shutdown", 2, 2) < 0) return VAL_ERR;
  int fd, how;
  if (arg_fd(vm, a, 0, &fd) < 0 || arg_int(vm, a, 1, &how) < 0) return VAL_ERR;
  return shutdown(fd, how) < 0 ? os_error(vm) : VAL_NONE;
}

/* _connect(fd, family, addr) -> errno (0 when connected); the caller decides what an error means */
static Value s_connect(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_connect", 3, 3) < 0) return VAL_ERR;
  int fd, fam;
  struct sockaddr_storage ss;
  socklen_t len;
  if (arg_fd(vm, a, 0, &fd) < 0 || arg_int(vm, a, 1, &fam) < 0 || addr_from_py(vm, fam, a->pos[2], &ss, &len) < 0) return VAL_ERR;
  thread_allow_begin(vm);
  int rc = connect(fd, (struct sockaddr *)&ss, len);
  int err = errno;
  thread_allow_end(vm);
  return val_int(rc < 0 ? err : 0);
}

static Value s_bind(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "bind", 3, 3) < 0) return VAL_ERR;
  int fd, fam;
  struct sockaddr_storage ss;
  socklen_t len;
  if (arg_fd(vm, a, 0, &fd) < 0 || arg_int(vm, a, 1, &fam) < 0 || addr_from_py(vm, fam, a->pos[2], &ss, &len) < 0) return VAL_ERR;
  return bind(fd, (struct sockaddr *)&ss, len) < 0 ? os_error(vm) : VAL_NONE;
}

static Value s_listen(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "listen", 2, 2) < 0) return VAL_ERR;
  int fd, backlog;
  if (arg_fd(vm, a, 0, &fd) < 0 || arg_int(vm, a, 1, &backlog) < 0) return VAL_ERR;
  return listen(fd, backlog) < 0 ? os_error(vm) : VAL_NONE;
}

static Value s_accept(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_accept", 1, 1) < 0) return VAL_ERR;
  int fd;
  if (arg_fd(vm, a, 0, &fd) < 0) return VAL_ERR;
  struct sockaddr_storage ss;
  socklen_t len = sizeof ss;
  int n;
  RETRY_ON_EINTR(vm, accept(fd, (struct sockaddr *)&ss, &len), n);
  if (n < 0) return os_error(vm);
  fcntl(n, F_SETFD, FD_CLOEXEC);
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = val_int(n);
  as_tuple(t)->items[1] = addr_to_py(&ss, len);
  return t;
}

static Value s_send(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_send", 3, 3) < 0) return VAL_ERR;
  int fd, flags;
  if (arg_fd(vm, a, 0, &fd) < 0 || arg_int(vm, a, 2, &flags) < 0) return VAL_ERR;
  if (!val_is_bytes_like(a->pos[1])) return vm_raise(vm, EXC_TypeError, "a bytes-like object is required, not '%s'", val_type_name(vm, a->pos[1]));
  Value pin = bytes_new(as_bytes(a->pos[1])->data, as_bytes(a->pos[1])->len, false);
  Bytes *b = as_bytes(pin);
  ssize_t n;
  RETRY_ON_EINTR(vm, send(fd, b->data, b->len, flags | MSG_NOSIGNAL), n);
  Value out = n < 0 ? os_error(vm) : val_int((int64_t)n);
  val_decref(pin);
  return out;
}

static Value s_recv(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_recv", 3, 3) < 0) return VAL_ERR;
  int fd, flags;
  int64_t want;
  if (arg_fd(vm, a, 0, &fd) < 0 || val_as_index(vm, a->pos[1], &want) < 0 || arg_int(vm, a, 2, &flags) < 0) return VAL_ERR;
  if (want < 0) return vm_raise(vm, EXC_ValueError, "negative buffersize in recv%s", "");
  unsigned char *buf = xmalloc((size_t)want + 1);
  ssize_t n;
  for (;;) {
    thread_allow_begin(vm);
    n = recv(fd, buf, (size_t)want, flags);
    thread_allow_end(vm);
    if (n >= 0 || errno != EINTR) break;
    if (signal_pending_flag && signal_dispatch(vm) < 0) {
      free(buf);
      return VAL_ERR;
    }
  }
  if (n < 0) {
    free(buf);
    return os_error(vm);
  }
  Value out = bytes_new(buf, (size_t)n, false);
  free(buf);
  return out;
}

static Value s_sendto(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_sendto", 5, 5) < 0) return VAL_ERR;
  int fd, flags, fam;
  struct sockaddr_storage ss;
  socklen_t len;
  if (arg_fd(vm, a, 0, &fd) < 0 || arg_int(vm, a, 2, &flags) < 0 || arg_int(vm, a, 3, &fam) < 0 || addr_from_py(vm, fam, a->pos[4], &ss, &len) < 0) return VAL_ERR;
  if (!val_is_bytes_like(a->pos[1])) return vm_raise(vm, EXC_TypeError, "a bytes-like object is required, not '%s'", val_type_name(vm, a->pos[1]));
  Value pin = bytes_new(as_bytes(a->pos[1])->data, as_bytes(a->pos[1])->len, false);
  Bytes *b = as_bytes(pin);
  ssize_t n;
  RETRY_ON_EINTR(vm, sendto(fd, b->data, b->len, flags | MSG_NOSIGNAL, (struct sockaddr *)&ss, len), n);
  Value out = n < 0 ? os_error(vm) : val_int((int64_t)n);
  val_decref(pin);
  return out;
}

static Value s_recvfrom(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_recvfrom", 3, 3) < 0) return VAL_ERR;
  int fd, flags;
  int64_t want;
  if (arg_fd(vm, a, 0, &fd) < 0 || val_as_index(vm, a->pos[1], &want) < 0 || arg_int(vm, a, 2, &flags) < 0) return VAL_ERR;
  if (want < 0) return vm_raise(vm, EXC_ValueError, "negative buffersize in recvfrom%s", "");
  unsigned char *buf = xmalloc((size_t)want + 1);
  struct sockaddr_storage ss;
  socklen_t len;
  ssize_t n;
  for (;;) {
    len = sizeof ss;
    thread_allow_begin(vm);
    n = recvfrom(fd, buf, (size_t)want, flags, (struct sockaddr *)&ss, &len);
    thread_allow_end(vm);
    if (n >= 0 || errno != EINTR) break;
    if (signal_pending_flag && signal_dispatch(vm) < 0) {
      free(buf);
      return VAL_ERR;
    }
  }
  if (n < 0) {
    free(buf);
    return os_error(vm);
  }
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = bytes_new(buf, (size_t)n, false);
  as_tuple(t)->items[1] = len ? addr_to_py(&ss, len) : VAL_NONE;
  free(buf);
  return t;
}

static Value name_of(VM *vm, const CallArgs *a, const char *fname, int (*get)(int, struct sockaddr *, socklen_t *)) {
  if (args_count(vm, a, fname, 1, 1) < 0) return VAL_ERR;
  int fd;
  if (arg_fd(vm, a, 0, &fd) < 0) return VAL_ERR;
  struct sockaddr_storage ss;
  socklen_t len = sizeof ss;
  memset(&ss, 0, sizeof ss);
  if (get(fd, (struct sockaddr *)&ss, &len) < 0) return os_error(vm);
  return addr_to_py(&ss, len);
}

static Value s_getsockname(VM *vm, const CallArgs *a) { return name_of(vm, a, "getsockname", getsockname); }
static Value s_getpeername(VM *vm, const CallArgs *a) { return name_of(vm, a, "getpeername", getpeername); }

static Value s_setsockopt(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "setsockopt", 4, 4) < 0) return VAL_ERR;
  int fd, level, opt;
  if (arg_fd(vm, a, 0, &fd) < 0 || arg_int(vm, a, 1, &level) < 0 || arg_int(vm, a, 2, &opt) < 0) return VAL_ERR;
  int rc;
  if (val_is_bytes_like(a->pos[3])) {
    rc = setsockopt(fd, level, opt, as_bytes(a->pos[3])->data, (socklen_t)as_bytes(a->pos[3])->len);
  } else {
    int v;
    if (arg_int(vm, a, 3, &v) < 0) return VAL_ERR;
    rc = setsockopt(fd, level, opt, &v, sizeof v);
  }
  return rc < 0 ? os_error(vm) : VAL_NONE;
}

static Value s_getsockopt(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "getsockopt", 4, 4) < 0) return VAL_ERR;
  int fd, level, opt, buflen;
  if (arg_fd(vm, a, 0, &fd) < 0 || arg_int(vm, a, 1, &level) < 0 || arg_int(vm, a, 2, &opt) < 0 || arg_int(vm, a, 3, &buflen) < 0) return VAL_ERR;
  if (buflen == 0) {
    int v = 0;
    socklen_t len = sizeof v;
    if (getsockopt(fd, level, opt, &v, &len) < 0) return os_error(vm);
    return val_int(v);
  }
  if (buflen < 0 || buflen > 1024) return vm_raise(vm, EXC_OSError, "getsockopt buflen out of range%s", "");
  unsigned char buf[1024];
  socklen_t len = (socklen_t)buflen;
  if (getsockopt(fd, level, opt, buf, &len) < 0) return os_error(vm);
  return bytes_new(buf, len, false);
}

static Value s_setblocking(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "setblocking", 2, 2) < 0) return VAL_ERR;
  int fd;
  if (arg_fd(vm, a, 0, &fd) < 0) return VAL_ERR;
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0) return os_error(vm);
  int block = val_truthy(vm, a->pos[1]);
  if (block < 0) return VAL_ERR;
  flags = block ? (flags & ~O_NONBLOCK) : (flags | O_NONBLOCK);
  return fcntl(fd, F_SETFL, flags) < 0 ? os_error(vm) : VAL_NONE;
}

static Value s_socketpair(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "socketpair", 3, 3) < 0) return VAL_ERR;
  int fam, type, proto, fds[2];
  if (arg_int(vm, a, 0, &fam) < 0 || arg_int(vm, a, 1, &type) < 0 || arg_int(vm, a, 2, &proto) < 0) return VAL_ERR;
  if (socketpair(fam, type, proto, fds) < 0) return os_error(vm);
  fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  fcntl(fds[1], F_SETFD, FD_CLOEXEC);
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = val_int(fds[0]);
  as_tuple(t)->items[1] = val_int(fds[1]);
  return t;
}

static Value s_raise_errno(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "raise_errno", 1, 1) < 0) return VAL_ERR;
  int e;
  if (arg_int(vm, a, 0, &e) < 0) return VAL_ERR;
  return vm_raise_oserror(vm, e, NULL);
}

static Value s_gethostname(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "gethostname", 0, 0) < 0) return VAL_ERR;
  char buf[256];
  if (gethostname(buf, sizeof buf) < 0) return os_error(vm);
  buf[sizeof buf - 1] = '\0';
  return str_from_cstr(buf);
}

/* _getaddrinfo(host|None, port|None, family, type, proto, flags) -> (0, [(fam, type, proto, canon, sockaddr)...]) or (code, message) */
static Value s_getaddrinfo(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_getaddrinfo", 6, 6) < 0) return VAL_ERR;
  const char *host = a->pos[0].tag == V_NONE ? NULL : val_is_obj(a->pos[0], K_STR) ? as_str(a->pos[0])->data : NULL;
  if (a->pos[0].tag != V_NONE && !host) return vm_raise(vm, EXC_TypeError, "getaddrinfo() argument 1 must be string or None%s", "");
  char portbuf[16];
  const char *service = NULL;
  if (val_is_obj(a->pos[1], K_STR)) {
    service = as_str(a->pos[1])->data;
  } else if (a->pos[1].tag != V_NONE) {
    int64_t p;
    if (val_as_index(vm, a->pos[1], &p) < 0) return VAL_ERR;
    snprintf(portbuf, sizeof portbuf, "%lld", (long long)p);
    service = portbuf;
  }
  int fam, type, proto, flags;
  if (arg_int(vm, a, 2, &fam) < 0 || arg_int(vm, a, 3, &type) < 0 || arg_int(vm, a, 4, &proto) < 0 || arg_int(vm, a, 5, &flags) < 0) return VAL_ERR;
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = fam;
  hints.ai_socktype = type;
  hints.ai_protocol = proto;
  hints.ai_flags = flags;
  thread_allow_begin(vm);
  int rc = getaddrinfo(host, service, &hints, &res);
  thread_allow_end(vm);
  Value out = tuple_new(2);
  if (rc != 0) {
    as_tuple(out)->items[0] = val_int(rc);
    as_tuple(out)->items[1] = str_from_cstr(gai_strerror(rc));
    return out;
  }
  Value list = list_new(0);
  for (const struct addrinfo *p = res; p; p = p->ai_next) {
    Value e = tuple_new(5);
    Tuple *et = as_tuple(e);
    et->items[0] = val_int(p->ai_family);
    et->items[1] = val_int(p->ai_socktype);
    et->items[2] = val_int(p->ai_protocol);
    et->items[3] = str_from_cstr(p->ai_canonname ? p->ai_canonname : "");
    et->items[4] = addr_to_py((const struct sockaddr_storage *)p->ai_addr, p->ai_addrlen);
    list_append(as_list(list), e);
  }
  freeaddrinfo(res);
  as_tuple(out)->items[0] = val_int(0);
  as_tuple(out)->items[1] = list;
  return out;
}

static Value s_getservbyname(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_getservbyname", 2, 2) < 0) return VAL_ERR;
  if (!val_is_obj(a->pos[0], K_STR)) return vm_raise(vm, EXC_TypeError, "getservbyname() argument 1 must be str%s", "");
  const char *proto = val_is_obj(a->pos[1], K_STR) ? as_str(a->pos[1])->data : NULL;
  const struct servent *s = getservbyname(as_str(a->pos[0])->data, proto);
  return s ? val_int(ntohs((uint16_t)s->s_port)) : VAL_NONE;
}

static Value s_getservbyport(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_getservbyport", 2, 2) < 0) return VAL_ERR;
  int64_t port;
  if (val_as_index(vm, a->pos[0], &port) < 0) return VAL_ERR;
  const char *proto = val_is_obj(a->pos[1], K_STR) ? as_str(a->pos[1])->data : NULL;
  const struct servent *s = getservbyport(htons((uint16_t)port), proto);
  return s ? str_from_cstr(s->s_name) : VAL_NONE;
}

static Value s_inet_pton(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "inet_pton", 2, 2) < 0) return VAL_ERR;
  int fam;
  if (arg_int(vm, a, 0, &fam) < 0) return VAL_ERR;
  if (!val_is_obj(a->pos[1], K_STR)) return vm_raise(vm, EXC_TypeError, "inet_pton() argument 2 must be str%s", "");
  unsigned char buf[sizeof(struct in6_addr)];
  if (fam != AF_INET && fam != AF_INET6) return vm_raise(vm, EXC_OSError, "[Errno 97] Address family not supported by protocol%s", "");
  if (inet_pton(fam, as_str(a->pos[1])->data, buf) != 1) return vm_raise(vm, EXC_OSError, "illegal IP address string passed to inet_pton%s", "");
  return bytes_new(buf, fam == AF_INET ? 4 : 16, false);
}

static Value s_inet_ntop(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "inet_ntop", 2, 2) < 0) return VAL_ERR;
  int fam;
  if (arg_int(vm, a, 0, &fam) < 0) return VAL_ERR;
  if (!val_is_bytes_like(a->pos[1])) return vm_raise(vm, EXC_TypeError, "a bytes-like object is required, not '%s'", val_type_name(vm, a->pos[1]));
  Bytes *b = as_bytes(a->pos[1]);
  char buf[INET6_ADDRSTRLEN + 1];
  if (fam == AF_INET) {
    if (b->len != 4) return vm_raise(vm, EXC_ValueError, "invalid length of packed IP address string%s", "");
  } else if (fam == AF_INET6) {
    if (b->len != 16) return vm_raise(vm, EXC_ValueError, "invalid length of packed IP address string%s", "");
  } else {
    return vm_raise(vm, EXC_ValueError, "unknown address family %d", fam);
  }
  inet_ntop(fam, b->data, buf, sizeof buf);
  return str_from_cstr(buf);
}

#define SOCKET_CONSTANTS(X)                                                                                         \
  X(AF_UNSPEC) X(AF_INET) X(AF_INET6) X(AF_UNIX) X(SOCK_STREAM) X(SOCK_DGRAM) X(SOCK_RAW) X(SOCK_SEQPACKET)            \
  X(SOL_SOCKET) X(SOL_IP) X(SO_REUSEADDR) X(SO_KEEPALIVE) X(SO_BROADCAST) X(SO_LINGER)         \
  X(SO_RCVBUF) X(SO_SNDBUF) X(SO_RCVTIMEO) X(SO_SNDTIMEO) X(SO_ERROR) X(SO_TYPE) X(SO_ACCEPTCONN) X(SO_OOBINLINE)  \
  X(SO_DONTROUTE) X(IPPROTO_IP) X(IPPROTO_IPV6) X(IPPROTO_TCP) X(IPPROTO_UDP) X(IPPROTO_ICMP) X(IPPROTO_RAW)        \
  X(TCP_NODELAY) X(IPV6_V6ONLY) X(IP_TTL) X(IP_MULTICAST_TTL) X(IP_MULTICAST_LOOP) X(IP_ADD_MEMBERSHIP)             \
  X(MSG_PEEK) X(MSG_OOB) X(MSG_WAITALL) X(MSG_DONTWAIT) X(MSG_NOSIGNAL) X(SHUT_RD) X(SHUT_WR) X(SHUT_RDWR)          \
  X(AI_PASSIVE) X(AI_CANONNAME) X(AI_NUMERICHOST) X(AI_NUMERICSERV) X(AI_ADDRCONFIG) X(AI_V4MAPPED) X(AI_ALL)       \
  X(EAI_AGAIN) X(EAI_FAIL) X(EAI_FAMILY) X(EAI_MEMORY) X(EAI_NONAME) X(EAI_SERVICE) X(EAI_SOCKTYPE)                 \
  X(INADDR_ANY) X(INADDR_BROADCAST) X(INADDR_LOOPBACK) X(SOMAXCONN)

Value mod_socket_init(VM *vm) {
  Value m = mod_create(vm, "_socket");
  mod_def(vm, m, "socket", s_socket);
  mod_def(vm, m, "close", s_close);
  mod_def(vm, m, "dup", s_dup);
  mod_def(vm, m, "shutdown", s_shutdown);
  mod_def(vm, m, "_connect", s_connect);
  mod_def(vm, m, "bind", s_bind);
  mod_def(vm, m, "listen", s_listen);
  mod_def(vm, m, "_accept", s_accept);
  mod_def(vm, m, "_send", s_send);
  mod_def(vm, m, "_recv", s_recv);
  mod_def(vm, m, "_sendto", s_sendto);
  mod_def(vm, m, "_recvfrom", s_recvfrom);
  mod_def(vm, m, "getsockname", s_getsockname);
  mod_def(vm, m, "getpeername", s_getpeername);
  mod_def(vm, m, "setsockopt", s_setsockopt);
  mod_def(vm, m, "getsockopt", s_getsockopt);
  mod_def(vm, m, "setblocking", s_setblocking);
  mod_def(vm, m, "socketpair", s_socketpair);
  mod_def(vm, m, "raise_errno", s_raise_errno);
  mod_def(vm, m, "gethostname", s_gethostname);
  mod_def(vm, m, "_getaddrinfo", s_getaddrinfo);
  mod_def(vm, m, "_getservbyname", s_getservbyname);
  mod_def(vm, m, "_getservbyport", s_getservbyport);
  mod_def(vm, m, "inet_pton", s_inet_pton);
  mod_def(vm, m, "inet_ntop", s_inet_ntop);
#define X(name) mod_set(vm, m, #name, val_int((int64_t)(name)));
  SOCKET_CONSTANTS(X)
#undef X
  return m;
}
