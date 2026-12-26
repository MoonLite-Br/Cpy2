/* mod_time.c - the native part of the time module (`_time`): clocks, sleep and calendar primitives; lib/time.cpi
 * wraps these with struct_time. */
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "types.h"
#include "vm_internal.h"
#include "thread.h"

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
  for (;;) {
    thread_allow_begin(vm);
    int rc = nanosleep(&ts, &ts);
    thread_allow_end(vm);
    if (rc == 0 || errno != EINTR) break;
    if (signal_pending_flag && signal_dispatch(vm) < 0) return VAL_ERR;
  }
  return VAL_NONE;
}

/* days since 1970-01-01 of a proleptic Gregorian date (Howard Hinnant's algorithm) */
static int64_t days_from_civil(int64_t y, int64_t m, int64_t d) {
  y -= m <= 2;
  int64_t era = (y >= 0 ? y : y - 399) / 400;
  int64_t yoe = y - era * 400;
  int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

static int64_t tm_as_utc_seconds(const struct tm *t) {
  return days_from_civil((int64_t)t->tm_year + 1900, (int64_t)t->tm_mon + 1, t->tm_mday) * 86400 + (int64_t)t->tm_hour * 3600 +
         (int64_t)t->tm_min * 60 + t->tm_sec;
}

static int get_secs(VM *vm, Value v, time_t *out) {
  if (v.tag == V_INT || v.tag == V_BOOL) {
    *out = (time_t)v.u.i;
    return 0;
  }
  double d;
  if (val_as_double(vm, v, &d) < 0) return -1;
  if (isnan(d)) {
    vm_raise(vm, EXC_ValueError, "Invalid value NaN (not a number)%s", "");
    return -1;
  }
  if (fabs(d) > 1e15) {
    vm_raise(vm, EXC_OverflowError, "timestamp out of range for platform time_t%s", "");
    return -1;
  }
  *out = (time_t)floor(d);
  return 0;
}

/* (year, mon, mday, hour, min, sec, wday[Mon=0], yday[1..366], isdst, zone, gmtoff) */
static Value breakdown(VM *vm, time_t secs, bool local) {
  struct tm t;
  if (!(local ? localtime_r(&secs, &t) : gmtime_r(&secs, &t))) {
    return vm_raise(vm, EXC_OverflowError, "timestamp out of range for platform time_t%s", "");
  }
  char zone[64] = "GMT";
  if (local) {
    if (strftime(zone, sizeof zone, "%Z", &t) == 0) zone[0] = 0;
  }
  int64_t gmtoff = local ? tm_as_utc_seconds(&t) - (int64_t)secs : 0;
  Value items[11] = {val_int(t.tm_year + 1900), val_int(t.tm_mon + 1), val_int(t.tm_mday), val_int(t.tm_hour),
                     val_int(t.tm_min),         val_int(t.tm_sec),     val_int((t.tm_wday + 6) % 7), val_int(t.tm_yday + 1),
                     val_int(local ? (t.tm_isdst > 0 ? 1 : 0) : 0), str_from_cstr(zone), val_int(gmtoff)};
  Value r = tuple_new(11);
  for (size_t i = 0; i < 11; i++) as_tuple(r)->items[i] = items[i];
  return r;
}

static Value t_localtime(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_localtime", 1, 1) < 0) return VAL_ERR;
  time_t s;
  if (get_secs(vm, a->pos[0], &s) < 0) return VAL_ERR;
  return breakdown(vm, s, true);
}

static Value t_gmtime(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_gmtime", 1, 1) < 0) return VAL_ERR;
  time_t s;
  if (get_secs(vm, a->pos[0], &s) < 0) return VAL_ERR;
  return breakdown(vm, s, false);
}

/* fills a struct tm from 9 integer arguments starting at a->pos[first] */
static int fill_tm(VM *vm, const CallArgs *a, size_t first, struct tm *t) {
  int64_t f[9];
  for (size_t i = 0; i < 9; i++) {
    if (val_as_index(vm, a->pos[first + i], &f[i]) < 0) return -1;
  }
  memset(t, 0, sizeof *t);
  t->tm_year = (int)(f[0] - 1900);
  t->tm_mon = (int)(f[1] - 1);
  t->tm_mday = (int)f[2];
  t->tm_hour = (int)f[3];
  t->tm_min = (int)f[4];
  t->tm_sec = (int)f[5];
  t->tm_wday = (int)((f[6] + 1) % 7);
  t->tm_yday = (int)(f[7] - 1);
  t->tm_isdst = (int)f[8];
  return 0;
}

static Value t_mktime(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_mktime", 9, 9) < 0) return VAL_ERR;
  struct tm t;
  if (fill_tm(vm, a, 0, &t) < 0) return VAL_ERR;
  time_t r = mktime(&t);
  if (r == (time_t)-1 && t.tm_wday == -1) return vm_raise(vm, EXC_OverflowError, "mktime argument out of range%s", "");
  return val_float((double)r);
}

static Value t_strftime(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_strftime", 10, 10) < 0) return VAL_ERR;
  if (!val_is_obj(a->pos[0], K_STR)) return vm_raise(vm, EXC_TypeError, "strftime() argument 1 must be str%s", "");
  Str *fmt = as_str(a->pos[0]);
  if (memchr(fmt->data, 0, fmt->len)) return vm_raise(vm, EXC_ValueError, "embedded null character%s", "");
  struct tm t;
  if (fill_tm(vm, a, 1, &t) < 0) return VAL_ERR;
  if (fmt->len == 0) return str_from_cstr("");
  size_t cap = 256 + 4 * fmt->len;
  for (;;) {
    char *buf = xmalloc(cap);
    size_t n = strftime(buf, cap, fmt->data, &t);
    if (n > 0 || cap > (1u << 22)) {
      Value r = str_new(buf, n);
      free(buf);
      return r;
    }
    free(buf);
    cap *= 4;
  }
}

/* (timezone, altzone, daylight, std_name, dst_name) derived from the offsets in January and July of this year */
static Value t_tzinfo(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_tzinfo", 0, 0) < 0) return VAL_ERR;
  tzset();
  time_t now = time(NULL);
  struct tm y;
  gmtime_r(&now, &y);
  int64_t off[2];
  char names[2][64] = {"", ""};
  bool isdst[2];
  for (int i = 0; i < 2; i++) {
    time_t probe = (time_t)(days_from_civil((int64_t)y.tm_year + 1900, i == 0 ? 1 : 7, 1) * 86400);
    struct tm t;
    localtime_r(&probe, &t);
    off[i] = tm_as_utc_seconds(&t) - (int64_t)probe;
    isdst[i] = t.tm_isdst > 0;
    if (strftime(names[i], sizeof names[i], "%Z", &t) == 0) names[i][0] = 0;
  }
  int std = isdst[0] && !isdst[1] ? 1 : 0;
  int dst = 1 - std;
  bool has_dst = isdst[0] != isdst[1];
  Value items[5] = {val_int(-off[std]), val_int(has_dst ? -off[dst] : -off[std]), val_int(has_dst ? 1 : 0),
                    str_from_cstr(names[std]), str_from_cstr(has_dst ? names[dst] : names[std])};
  Value r = tuple_new(5);
  for (size_t i = 0; i < 5; i++) as_tuple(r)->items[i] = items[i];
  return r;
}

Value mod_time_init(VM *vm) {
  Value m = mod_create(vm, "_time");
  static const MethodDef fns[] = {
      {"time", t_time},           {"time_ns", t_time_ns},         {"monotonic", t_monotonic},   {"monotonic_ns", t_monotonic_ns},
      {"perf_counter", t_perf_counter}, {"perf_counter_ns", t_perf_counter_ns}, {"process_time", t_process_time},
      {"process_time_ns", t_process_time_ns}, {"sleep", t_sleep},
      {"_localtime", t_localtime}, {"_gmtime", t_gmtime},   {"_mktime", t_mktime},      {"_strftime", t_strftime},
      {"_tzinfo", t_tzinfo},
  };
  for (size_t i = 0; i < sizeof fns / sizeof *fns; i++) mod_def(vm, m, fns[i].name, fns[i].fn);
  return m;
}
