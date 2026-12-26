/* mod_select.c - _select: poll(2) for lib/select.cpi (select.select and select.poll are built on it). */
#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <time.h>

#include "types.h"
#include "vm_internal.h"
#include "thread.h"

/* _poll([(fd, events), ...], timeout_ms or -1) -> [(fd, revents), ...] for the ready descriptors. A signal that
 * arrives meanwhile runs its Python handler, then the wait resumes with the time that is left. */
static Value sel_poll(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_poll", 2, 2) < 0) return VAL_ERR;
  if (!val_is_obj(a->pos[0], K_LIST) || a->pos[1].tag != V_INT) return vm_raise(vm, EXC_TypeError, "bad arguments%s", "");
  List *l = as_list(a->pos[0]);
  size_t n = l->n;
  struct pollfd *fds = xcalloc((n ? n : 1) * sizeof *fds);
  for (size_t i = 0; i < n; i++) {
    Value e = l->items[i];
    if (!val_is_obj(e, K_TUPLE) || as_tuple(e)->n != 2 || as_tuple(e)->items[0].tag != V_INT ||
        as_tuple(e)->items[1].tag != V_INT) {
      free(fds);
      return vm_raise(vm, EXC_TypeError, "expected (fd, events) pairs%s", "");
    }
    fds[i].fd = (int)as_tuple(e)->items[0].u.i;
    fds[i].events = (short)as_tuple(e)->items[1].u.i;
  }
  int64_t timeout = a->pos[1].u.i;
  struct timespec start;
  clock_gettime(CLOCK_MONOTONIC, &start);
  fflush(stdout);
  int rc;
  for (;;) {
    int64_t left = timeout;
    if (timeout >= 0) {
      struct timespec now;
      clock_gettime(CLOCK_MONOTONIC, &now);
      int64_t spent = (int64_t)(now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000;
      left = timeout > spent ? timeout - spent : 0;
    }
    thread_allow_begin(vm);
    rc = poll(fds, (nfds_t)n, (int)left);
    thread_allow_end(vm);
    if (rc >= 0 || errno != EINTR) break;
    if (signal_pending_flag && signal_dispatch(vm) < 0) {
      free(fds);
      return VAL_ERR;
    }
  }
  if (rc < 0) {
    int e = errno;
    free(fds);
    return vm_raise_oserror(vm, e, NULL);
  }
  Value r = list_new(0);
  for (size_t i = 0; i < n; i++) {
    if (!fds[i].revents) continue;
    Value t = tuple_new(2);
    as_tuple(t)->items[0] = val_int(fds[i].fd);
    as_tuple(t)->items[1] = val_int(fds[i].revents);
    list_append(as_list(r), t);
  }
  free(fds);
  return r;
}

Value mod_select_init(VM *vm) {
  Value m = mod_create(vm, "_select");
  mod_def(vm, m, "_poll", sel_poll);
  static const struct { const char *name; int v; } consts[] = {
      {"POLLIN", POLLIN}, {"POLLPRI", POLLPRI}, {"POLLOUT", POLLOUT}, {"POLLERR", POLLERR}, {"POLLHUP", POLLHUP},
      {"POLLNVAL", POLLNVAL}, {"POLLRDNORM", POLLRDNORM}, {"POLLRDBAND", POLLRDBAND}, {"POLLWRNORM", POLLWRNORM},
      {"POLLWRBAND", POLLWRBAND}};
  for (size_t i = 0; i < sizeof consts / sizeof consts[0]; i++) mod_set(vm, m, consts[i].name, val_int(consts[i].v));
  return m;
}
