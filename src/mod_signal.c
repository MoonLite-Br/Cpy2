/* mod_signal.c - _signal: handlers, alarms, timers and the pending-signal check run by the interpreter loop.
 *
 * The C handler only records the signal; Python handlers run later, between instructions, via signal_dispatch
 * (called from the evaluation loop and after an interrupted blocking call). */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "types.h"
#include "thread.h"
#include "vm_internal.h"

#define NSIG_MAX 65

volatile sig_atomic_t signal_pending_flag;
static volatile sig_atomic_t pending[NSIG_MAX];
static Value handlers[NSIG_MAX];  /* VAL_NONE = never set, int 0/1 = SIG_DFL/SIG_IGN, else a callable */
static bool handlers_ready;
static volatile sig_atomic_t wakeup_fd = -1;

static void on_signal(int sig) {
  int saved = errno;
  if (sig > 0 && sig < NSIG_MAX) pending[sig] = 1;
  signal_pending_flag = 1;
  if (wakeup_fd >= 0) {
    unsigned char b = (unsigned char)sig;
    ssize_t r = write(wakeup_fd, &b, 1);
    (void)r;
  }
  errno = saved;
}

static void ensure_table(void) {
  if (handlers_ready) return;
  for (int i = 0; i < NSIG_MAX; i++) handlers[i] = VAL_NONE;
  handlers_ready = true;
}

/* Runs the Python handlers of the signals that arrived. Returns -1 with vm->exc set if one raised. */
int signal_dispatch(VM *vm) {
  if (!thread_is_main()) return 0;  /* handlers run in the main thread; the flag stays set for it */
  signal_pending_flag = 0;
  for (int s = 1; s < NSIG_MAX; s++) {
    if (!pending[s]) continue;
    pending[s] = 0;
    Value h = handlers[s];
    if (h.tag == V_NONE || h.tag == V_INT) continue;
    Value args[2] = {val_int(s), VAL_NONE};
    Value r = vm_call(vm, h, args, 2, NULL, NULL, 0);
    if (val_is_err(r)) {
      for (int t = s + 1; t < NSIG_MAX; t++)
        if (pending[t]) signal_pending_flag = 1;
      return -1;
    }
    val_decref(r);
  }
  return 0;
}

static int check_signum(VM *vm, Value v, int *out) {
  int64_t n;
  if (val_as_index(vm, v, &n) < 0) return -1;
  if (n < 1 || n >= NSIG_MAX) {
    vm_raise(vm, EXC_ValueError, "signal number out of range%s", "");
    return -1;
  }
  *out = (int)n;
  return 0;
}

static Value sg_signal(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "signal", 2, 2) < 0) return VAL_ERR;
  ensure_table();
  int sig;
  if (check_signum(vm, a->pos[0], &sig) < 0) return VAL_ERR;
  Value h = a->pos[1];
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sigemptyset(&sa.sa_mask);
  if (h.tag == V_INT && h.u.i == 0) sa.sa_handler = SIG_DFL;
  else if (h.tag == V_INT && h.u.i == 1) sa.sa_handler = SIG_IGN;
  else if (h.tag == V_INT) return vm_raise(vm, EXC_TypeError, "signal handler must be signal.SIG_IGN, signal.SIG_DFL, or a callable object%s", "");
  else {
    if (h.tag != V_OBJ || (h.u.o->kind != K_FUNC && h.u.o->kind != K_BUILTIN && h.u.o->kind != K_BOUND &&
                           h.u.o->kind != K_CLASS && h.u.o->kind != K_INSTANCE))
      return vm_raise(vm, EXC_TypeError, "signal handler must be signal.SIG_IGN, signal.SIG_DFL, or a callable object%s", "");
    sa.sa_handler = on_signal;
  }
  if (sigaction(sig, &sa, NULL) != 0) return vm_raise_oserror(vm, errno, NULL);
  Value old = handlers[sig];
  handlers[sig] = val_incref(h);
  if (old.tag == V_NONE) return val_int(0);
  return old;
}

static Value sg_getsignal(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "getsignal", 1, 1) < 0) return VAL_ERR;
  ensure_table();
  int sig;
  if (check_signum(vm, a->pos[0], &sig) < 0) return VAL_ERR;
  if (handlers[sig].tag == V_NONE) return val_int(0);
  return val_incref(handlers[sig]);
}

static Value sg_raise_signal(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "raise_signal", 1, 1) < 0) return VAL_ERR;
  int sig;
  if (check_signum(vm, a->pos[0], &sig) < 0) return VAL_ERR;
  if (raise(sig) != 0) return vm_raise_oserror(vm, errno, NULL);
  if (signal_pending_flag && signal_dispatch(vm) < 0) return VAL_ERR;
  return VAL_NONE;
}

static Value sg_alarm(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "alarm", 1, 1) < 0) return VAL_ERR;
  int64_t secs;
  if (val_as_index(vm, a->pos[0], &secs) < 0) return VAL_ERR;
  return val_int((int64_t)alarm((unsigned)secs));
}

static Value sg_pause(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "pause", 0, 0) < 0) return VAL_ERR;
  pause();
  if (signal_pending_flag && signal_dispatch(vm) < 0) return VAL_ERR;
  return VAL_NONE;
}

/* The timer kinds are written out because glibc types the parameter as an enum. */
#define ITIMER_CALL(fn, which, ...)                                                                      \
  ((which) == ITIMER_REAL      ? fn(ITIMER_REAL, __VA_ARGS__)                                            \
   : (which) == ITIMER_VIRTUAL ? fn(ITIMER_VIRTUAL, __VA_ARGS__)                                         \
   : (which) == ITIMER_PROF    ? fn(ITIMER_PROF, __VA_ARGS__)                                            \
                               : (errno = EINVAL, -1))

static Value sg_setitimer(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "setitimer", 2, 3) < 0) return VAL_ERR;
  double secs, interval = 0;
  int64_t which;
  if (val_as_index(vm, a->pos[0], &which) < 0 || val_as_double(vm, a->pos[1], &secs) < 0) return VAL_ERR;
  if (a->npos > 2 && val_as_double(vm, a->pos[2], &interval) < 0) return VAL_ERR;
  struct itimerval nv, ov;
  nv.it_value.tv_sec = (time_t)secs;
  nv.it_value.tv_usec = (suseconds_t)((secs - (double)(time_t)secs) * 1e6);
  nv.it_interval.tv_sec = (time_t)interval;
  nv.it_interval.tv_usec = (suseconds_t)((interval - (double)(time_t)interval) * 1e6);
  if (ITIMER_CALL(setitimer, which, &nv, &ov) != 0) return vm_raise_oserror(vm, errno, NULL);
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = val_float((double)ov.it_value.tv_sec + (double)ov.it_value.tv_usec / 1e6);
  as_tuple(t)->items[1] = val_float((double)ov.it_interval.tv_sec + (double)ov.it_interval.tv_usec / 1e6);
  return t;
}

static Value sg_getitimer(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "getitimer", 1, 1) < 0) return VAL_ERR;
  int64_t which;
  if (val_as_index(vm, a->pos[0], &which) < 0) return VAL_ERR;
  struct itimerval ov;
  if (ITIMER_CALL(getitimer, which, &ov) != 0) return vm_raise_oserror(vm, errno, NULL);
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = val_float((double)ov.it_value.tv_sec + (double)ov.it_value.tv_usec / 1e6);
  as_tuple(t)->items[1] = val_float((double)ov.it_interval.tv_sec + (double)ov.it_interval.tv_usec / 1e6);
  return t;
}

static Value sg_siginterrupt(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "siginterrupt", 2, 2) < 0) return VAL_ERR;
  int sig;
  if (check_signum(vm, a->pos[0], &sig) < 0) return VAL_ERR;
  struct sigaction sa;
  if (sigaction(sig, NULL, &sa) != 0) return vm_raise_oserror(vm, errno, NULL);
  if (a->pos[1].tag == V_BOOL ? a->pos[1].u.i : (a->pos[1].tag == V_INT && a->pos[1].u.i)) sa.sa_flags &= ~SA_RESTART;
  else sa.sa_flags |= SA_RESTART;
  if (sigaction(sig, &sa, NULL) != 0) return vm_raise_oserror(vm, errno, NULL);
  return VAL_NONE;
}

static Value sg_set_wakeup_fd(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "set_wakeup_fd", 1, 1) < 0) return VAL_ERR;
  if (a->pos[0].tag != V_INT) return vm_raise(vm, EXC_TypeError, "an integer is required%s", "");
  int old = wakeup_fd;
  wakeup_fd = (sig_atomic_t)a->pos[0].u.i;
  return val_int(old);
}

static Value sg_strsignal(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "strsignal", 1, 1) < 0) return VAL_ERR;
  int sig;
  if (check_signum(vm, a->pos[0], &sig) < 0) return VAL_ERR;
  const char *s = strsignal(sig);
  return s ? str_from_cstr(s) : VAL_NONE;
}

static Value sg_default_int_handler(VM *vm, const CallArgs *a);

/* As CPython does at start-up: SIGINT raises KeyboardInterrupt, unless the parent process had it ignored. */
void signal_install_default(VM *vm) {
  struct sigaction sa;
  if (sigaction(SIGINT, NULL, &sa) != 0 || sa.sa_handler == SIG_IGN) return;
  Value mod = import_name(vm, "_signal", 0, VAL_NONE, NULL);
  if (val_is_err(mod)) {
    vm_clear_error(vm);
    return;
  }
  Value h = dict_get_cstr(((ModuleObj *)mod.u.o)->dict, "default_int_handler");
  if (!val_is_err(h)) {
    ensure_table();
    val_set(&handlers[SIGINT], val_incref(h));
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_signal;  /* no SA_RESTART: a blocking call returns, so the handler can run */
    sigaction(SIGINT, &sa, NULL);
  }
  val_decref(mod);
}

static Value sg_default_int_handler(VM *vm, const CallArgs *a) {
  (void)a;
  return vm_raise(vm, EXC_KeyboardInterrupt, "%s", "");
}

/* _mask(how, [signums]) -> set of previously blocked signals as a list. */
static Value sg_mask(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "pthread_sigmask", 2, 2) < 0) return VAL_ERR;
  if (a->pos[0].tag != V_INT || !val_is_obj(a->pos[1], K_LIST)) return vm_raise(vm, EXC_TypeError, "bad arguments%s", "");
  sigset_t set, old;
  sigemptyset(&set);
  List *l = as_list(a->pos[1]);
  for (size_t i = 0; i < l->n; i++) {
    int sig;
    if (check_signum(vm, l->items[i], &sig) < 0) return VAL_ERR;
    sigaddset(&set, sig);
  }
  if (sigprocmask((int)a->pos[0].u.i, &set, &old) != 0) return vm_raise_oserror(vm, errno, NULL);
  Value r = list_new(0);
  for (int s = 1; s < NSIG_MAX; s++)
    if (sigismember(&old, s) == 1) list_append(as_list(r), val_int(s));
  if (signal_pending_flag && signal_dispatch(vm) < 0) {
    val_decref(r);
    return VAL_ERR;
  }
  return r;
}

static Value sg_pending(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "sigpending", 0, 0) < 0) return VAL_ERR;
  sigset_t set;
  sigpending(&set);
  Value r = list_new(0);
  for (int s = 1; s < NSIG_MAX; s++)
    if (sigismember(&set, s) == 1) list_append(as_list(r), val_int(s));
  return r;
}

Value mod_signal_init(VM *vm) {
  ensure_table();
  Value m = mod_create(vm, "_signal");
  mod_def(vm, m, "signal", sg_signal);
  mod_def(vm, m, "getsignal", sg_getsignal);
  mod_def(vm, m, "raise_signal", sg_raise_signal);
  mod_def(vm, m, "alarm", sg_alarm);
  mod_def(vm, m, "pause", sg_pause);
  mod_def(vm, m, "setitimer", sg_setitimer);
  mod_def(vm, m, "getitimer", sg_getitimer);
  mod_def(vm, m, "siginterrupt", sg_siginterrupt);
  mod_def(vm, m, "set_wakeup_fd", sg_set_wakeup_fd);
  mod_def(vm, m, "strsignal", sg_strsignal);
  mod_def(vm, m, "default_int_handler", sg_default_int_handler);
  mod_def(vm, m, "_mask", sg_mask);
  mod_def(vm, m, "sigpending", sg_pending);
  static const struct { const char *name; int v; } consts[] = {
      {"SIGHUP", SIGHUP}, {"SIGINT", SIGINT}, {"SIGQUIT", SIGQUIT}, {"SIGILL", SIGILL}, {"SIGTRAP", SIGTRAP},
      {"SIGABRT", SIGABRT}, {"SIGBUS", SIGBUS}, {"SIGFPE", SIGFPE}, {"SIGKILL", SIGKILL}, {"SIGUSR1", SIGUSR1},
      {"SIGSEGV", SIGSEGV}, {"SIGUSR2", SIGUSR2}, {"SIGPIPE", SIGPIPE}, {"SIGALRM", SIGALRM}, {"SIGTERM", SIGTERM},
      {"SIGCHLD", SIGCHLD}, {"SIGCONT", SIGCONT}, {"SIGSTOP", SIGSTOP}, {"SIGTSTP", SIGTSTP}, {"SIGTTIN", SIGTTIN},
      {"SIGTTOU", SIGTTOU}, {"SIGURG", SIGURG}, {"SIGXCPU", SIGXCPU}, {"SIGXFSZ", SIGXFSZ}, {"SIGVTALRM", SIGVTALRM},
      {"SIGPROF", SIGPROF}, {"SIGWINCH", SIGWINCH}, {"SIGIO", SIGIO}, {"SIGSYS", SIGSYS},
      {"ITIMER_REAL", ITIMER_REAL}, {"ITIMER_VIRTUAL", ITIMER_VIRTUAL}, {"ITIMER_PROF", ITIMER_PROF},
      {"SIG_BLOCK", SIG_BLOCK}, {"SIG_UNBLOCK", SIG_UNBLOCK}, {"SIG_SETMASK", SIG_SETMASK}, {"NSIG", 65}};
  for (size_t i = 0; i < sizeof consts / sizeof consts[0]; i++) mod_set(vm, m, consts[i].name, val_int(consts[i].v));
  return m;
}
