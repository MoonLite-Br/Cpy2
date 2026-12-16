/* mod_time.c - the time module (clocks and sleep). */
#include <errno.h>
#include <time.h>

#include "types.h"
#include "vm_internal.h"

static double clock_s(clockid_t id) {
  struct timespec ts;
  clock_gettime(id, &ts);
  return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int64_t clock_ns(clockid_t id) {
  struct timespec ts;
  clock_gettime(id, &ts);
  return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

#define CLOCK_FN(fname, id) \
  static Value t_##fname(VM *vm, const CallArgs *a) { \
    if (args_count(vm, a, #fname, 0, 0) < 0) return VAL_ERR; \
    return val_float(clock_s(id)); \
  } \
  static Value t_##fname##_ns(VM *vm, const CallArgs *a) { \
    if (args_count(vm, a, #fname "_ns", 0, 0) < 0) return VAL_ERR; \
    return val_int(clock_ns(id)); \
  }

CLOCK_FN(time, CLOCK_REALTIME)
CLOCK_FN(monotonic, CLOCK_MONOTONIC)
CLOCK_FN(perf_counter, CLOCK_MONOTONIC)
CLOCK_FN(process_time, CLOCK_PROCESS_CPUTIME_ID)

static Value t_sleep(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "sleep", 1, 1) < 0) return VAL_ERR;
  double s;
  if (val_as_double(vm, a->pos[0], &s) < 0) return VAL_ERR;
  if (s < 0) return vm_raise(vm, EXC_ValueError, "sleep length must be non-negative%s", "");
  struct timespec ts = {(time_t)s, (long)((s - (double)(time_t)s) * 1e9)};
  fflush(stdout);
  while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
  }
  return VAL_NONE;
}

Value mod_time_init(VM *vm) {
  Value m = mod_create(vm, "time");
  static const MethodDef fns[] = {
      {"time", t_time},           {"time_ns", t_time_ns},         {"monotonic", t_monotonic},   {"monotonic_ns", t_monotonic_ns},
      {"perf_counter", t_perf_counter}, {"perf_counter_ns", t_perf_counter_ns}, {"process_time", t_process_time},
      {"process_time_ns", t_process_time_ns}, {"sleep", t_sleep},
  };
  for (size_t i = 0; i < sizeof fns / sizeof *fns; i++) mod_def(vm, m, fns[i].name, fns[i].fn);
  return m;
}
