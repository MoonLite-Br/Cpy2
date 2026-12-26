/* thread.c - the global interpreter lock, thread start-up and the _thread module (see thread.h). */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <time.h>

#include "thread.h"
#include "types.h"
#include "vm_internal.h"

#define SWITCH_INTERVAL_NS 5000000L
#define THREAD_STACK ((size_t)8 << 20)  /* bionic's default is 1 MiB, too small for VM_CDEPTH_MAX */

/* The per-thread part of VM. */
typedef struct ThreadState {
  Frame *frame;
  Value exc, handled, unwind_frame;
  const Frame *unwind_caller;
  int depth, cdepth;
  bool gen_yielded, throw_in;
} ThreadState;

atomic_bool gil_drop_request;

static pthread_mutex_t gil_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gil_freed = PTHREAD_COND_INITIALIZER;   /* the GIL was released */
static pthread_cond_t gil_taken = PTHREAD_COND_INITIALIZER;   /* somebody else got it */
static bool gil_held;
static unsigned long gil_switches;
static int gil_waiters;

/* Waiting for a lock: one condition for all locks, broadcast on every release. */
static pthread_mutex_t lock_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t lock_freed = PTHREAD_COND_INITIALIZER;

static bool threads_started;  /* written once, by the only thread there is at that moment */
static int running;           /* guarded by the GIL */
static _Thread_local ThreadState self_state;
static _Thread_local bool is_child;

bool thread_is_main(void) { return !is_child; }
int thread_running_count(void) { return running; }

static struct timespec deadline_in(long ns) {
  struct timespec t;
  clock_gettime(CLOCK_REALTIME, &t);
  t.tv_nsec += ns;
  while (t.tv_nsec >= 1000000000L) {
    t.tv_nsec -= 1000000000L;
    t.tv_sec++;
  }
  return t;
}

static void gil_take(void) {
  pthread_mutex_lock(&gil_mutex);
  gil_waiters++;
  while (gil_held) {
    unsigned long seen = gil_switches;
    struct timespec until = deadline_in(SWITCH_INTERVAL_NS);
    if (pthread_cond_timedwait(&gil_freed, &gil_mutex, &until) == ETIMEDOUT && gil_held && seen == gil_switches) {
      atomic_store(&gil_drop_request, true);
    }
  }
  gil_waiters--;
  gil_held = true;
  gil_switches++;
  atomic_store(&gil_drop_request, false);
  pthread_cond_broadcast(&gil_taken);
  pthread_mutex_unlock(&gil_mutex);
}

/* forced: a waiter asked for the lock, so do not return until one of them has had it. */
static void gil_drop(bool forced) {
  pthread_mutex_lock(&gil_mutex);
  gil_held = false;
  pthread_cond_signal(&gil_freed);
  if (forced && gil_waiters > 0) {
    unsigned long seen = gil_switches;
    while (seen == gil_switches && gil_waiters > 0) pthread_cond_wait(&gil_taken, &gil_mutex);
  }
  pthread_mutex_unlock(&gil_mutex);
}

static void save_state(const VM *vm) {
  ThreadState *t = &self_state;
  t->frame = vm->frame;
  t->exc = vm->exc;
  t->handled = vm->handled;
  t->unwind_frame = vm->unwind_frame;
  t->unwind_caller = vm->unwind_caller;
  t->depth = vm->depth;
  t->cdepth = vm->cdepth;
  t->gen_yielded = vm->gen_yielded;
  t->throw_in = vm->throw_in;
}

static void restore_state(VM *vm) {
  const ThreadState *t = &self_state;
  vm->frame = t->frame;
  vm->exc = t->exc;
  vm->handled = t->handled;
  vm->unwind_frame = t->unwind_frame;
  vm->unwind_caller = t->unwind_caller;
  vm->depth = t->depth;
  vm->cdepth = t->cdepth;
  vm->gen_yielded = t->gen_yielded;
  vm->throw_in = t->throw_in;
}

void thread_yield(VM *vm) {
  if (!threads_started) return;
  save_state(vm);
  gil_drop(true);
  gil_take();
  restore_state(vm);
}

void thread_allow_begin(VM *vm) {
  if (!threads_started) return;
  int e = errno;
  save_state(vm);
  gil_drop(false);
  errno = e;
}

void thread_allow_end(VM *vm) {
  if (!threads_started) return;
  int e = errno;
  gil_take();
  restore_state(vm);
  errno = e;
}

/* ---- locks ---- */

static bool try_flag(uint8_t *flag) {
  pthread_mutex_lock(&lock_mutex);
  bool got = !*flag;
  if (got) *flag = 1;
  pthread_mutex_unlock(&lock_mutex);
  return got;
}

static double monotonic_seconds(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

int thread_lock_acquire(VM *vm, uint8_t *flag, double timeout) {
  if (try_flag(flag)) return 1;
  if (timeout == 0) return 0;
  double until = monotonic_seconds() + timeout;
  for (;;) {
    if (thread_is_main() && signal_pending_flag && signal_dispatch(vm) < 0) return -1;
    if (timeout > 0 && monotonic_seconds() >= until) return 0;
    thread_allow_begin(vm);
    pthread_mutex_lock(&lock_mutex);
    if (*flag) {  /* wake at least every 10 ms to honour signals and the timeout */
      struct timespec slice = deadline_in(10000000L);
      pthread_cond_timedwait(&lock_freed, &lock_mutex, &slice);
    }
    pthread_mutex_unlock(&lock_mutex);
    thread_allow_end(vm);
    if (try_flag(flag)) return 1;
  }
}

bool thread_lock_release(uint8_t *flag) {
  pthread_mutex_lock(&lock_mutex);
  bool held = *flag != 0;
  *flag = 0;
  pthread_cond_broadcast(&lock_freed);
  pthread_mutex_unlock(&lock_mutex);
  return held;
}

static uint8_t import_flag;
static _Thread_local int import_depth;

void thread_import_lock(VM *vm) {
  if (import_depth++) return;
  while (!try_flag(&import_flag)) {
    thread_allow_begin(vm);
    pthread_mutex_lock(&lock_mutex);
    if (import_flag) pthread_cond_wait(&lock_freed, &lock_mutex);
    pthread_mutex_unlock(&lock_mutex);
    thread_allow_end(vm);
  }
}

void thread_import_unlock(void) {
  if (--import_depth) return;
  thread_lock_release(&import_flag);
}

/* ---- starting threads ---- */

typedef struct Start {
  VM *vm;
  Value func, args;
} Start;

static void *thread_main(void *arg) {
  Start s = *(Start *)arg;
  free(arg);
  is_child = true;
  self_state = (ThreadState){.exc = VAL_ERR, .handled = VAL_NONE, .unwind_frame = VAL_NONE};
  gil_take();
  restore_state(s.vm);
  Tuple *args = as_tuple(s.args);
  Value r = vm_call(s.vm, s.func, args->items, args->n, NULL, NULL, 0);
  if (val_is_err(r)) {
    if (!vm_exc_matches(s.vm, s.vm->exc, val_obj(s.vm->exc_class[EXC_SystemExit]))) vm_print_traceback(s.vm, stderr);
    vm_clear_error(s.vm);
  }
  val_decref(r);
  val_decref(s.func);
  val_decref(s.args);
  val_set(&s.vm->handled, VAL_NONE);
  val_set(&s.vm->unwind_frame, VAL_NONE);
  gc_thread_exit();
  running--;
  gil_drop(false);
  return NULL;
}

/* start_new_thread(function, args) -> identifier */
static Value th_start(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "start_new_thread", 2, 2) < 0) return VAL_ERR;
  if (!val_is_obj(a->pos[1], K_TUPLE)) return vm_raise(vm, EXC_TypeError, "2nd arg must be a tuple%s", "");
  if (!threads_started) {
    threads_started = true;
    gil_take();  /* from here on the main thread owns the GIL like any other */
  }
  Start *s = xmalloc(sizeof *s);
  *s = (Start){vm, val_incref(a->pos[0]), val_incref(a->pos[1])};
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, THREAD_STACK);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  sigset_t all, old;  /* signals are delivered to the main thread only */
  sigfillset(&all);
  sigdelset(&all, SIGSEGV);
  pthread_sigmask(SIG_BLOCK, &all, &old);
  pthread_t id;
  int rc = pthread_create(&id, &attr, thread_main, s);
  pthread_sigmask(SIG_SETMASK, &old, NULL);
  pthread_attr_destroy(&attr);
  if (rc != 0) {
    val_decref(s->func);
    val_decref(s->args);
    free(s);
    return vm_raise(vm, EXC_RuntimeError, "can't start new thread%s", "");
  }
  running++;
  return val_int((int64_t)(uintptr_t)id);
}

static Value th_get_ident(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "get_ident", 0, 0) < 0) return VAL_ERR;
  return val_int((int64_t)(uintptr_t)pthread_self());
}

static uint8_t *lock_byte(VM *vm, const CallArgs *a) {
  if (a->npos >= 1 && val_is_obj(a->pos[0], K_BYTEARRAY) && as_bytes(a->pos[0])->len == 1) return as_bytes(a->pos[0])->data;
  vm_raise(vm, EXC_TypeError, "expected a lock cell%s", "");
  return NULL;
}

/* _acquire(cell, timeout) -> bool; timeout < 0 waits for ever */
static Value th_acquire(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_acquire", 2, 2) < 0) return VAL_ERR;
  uint8_t *flag = lock_byte(vm, a);
  double timeout;
  if (!flag || val_as_double(vm, a->pos[1], &timeout) < 0) return VAL_ERR;
  int rc = thread_lock_acquire(vm, flag, timeout);
  return rc < 0 ? VAL_ERR : val_bool(rc == 1);
}

static Value th_release(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_release", 1, 1) < 0) return VAL_ERR;
  uint8_t *flag = lock_byte(vm, a);
  if (!flag) return VAL_ERR;
  return thread_lock_release(flag) ? VAL_NONE : vm_raise(vm, EXC_RuntimeError, "release unlocked lock%s", "");
}

Value mod_thread_init(VM *vm) {
  Value m = mod_create(vm, "_thread");
  mod_def(vm, m, "start_new_thread", th_start);
  mod_def(vm, m, "get_ident", th_get_ident);
  mod_def(vm, m, "_acquire", th_acquire);
  mod_def(vm, m, "_release", th_release);
  return m;
}
