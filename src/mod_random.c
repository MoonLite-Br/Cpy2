/* mod_random.c - the random module on MT19937, producing the same sequences as CPython for int seeds. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "types.h"
#include "vm_internal.h"

#define MT_N 624
#define MT_M 397

typedef struct Mt {
  uint32_t state[MT_N];
  int index;
  bool seeded;
  bool have_gauss;
  double gauss_next;
} Mt;

static Mt rng;

static void init_genrand(uint32_t s) {
  rng.state[0] = s;
  for (int i = 1; i < MT_N; i++) rng.state[i] = 1812433253u * (rng.state[i - 1] ^ (rng.state[i - 1] >> 30)) + (uint32_t)i;
  rng.index = MT_N;
}

static void init_by_array(const uint32_t *key, size_t keylen) {
  init_genrand(19650218u);
  size_t i = 1, j = 0;
  for (size_t k = MT_N > keylen ? MT_N : keylen; k; k--) {
    rng.state[i] = (rng.state[i] ^ ((rng.state[i - 1] ^ (rng.state[i - 1] >> 30)) * 1664525u)) + key[j] + (uint32_t)j;
    i++;
    j++;
    if (i >= MT_N) {
      rng.state[0] = rng.state[MT_N - 1];
      i = 1;
    }
    if (j >= keylen) j = 0;
  }
  for (size_t k = MT_N - 1; k; k--) {
    rng.state[i] = (rng.state[i] ^ ((rng.state[i - 1] ^ (rng.state[i - 1] >> 30)) * 1566083941u)) - (uint32_t)i;
    i++;
    if (i >= MT_N) {
      rng.state[0] = rng.state[MT_N - 1];
      i = 1;
    }
  }
  rng.state[0] = 0x80000000u;
  rng.index = MT_N;
  rng.seeded = true;
  rng.have_gauss = false;
}

static uint32_t genrand(void) {
  if (rng.index >= MT_N) {
    for (int k = 0; k < MT_N; k++) {
      uint32_t y = (rng.state[k] & 0x80000000u) | (rng.state[(k + 1) % MT_N] & 0x7fffffffu);
      rng.state[k] = rng.state[(k + MT_M) % MT_N] ^ (y >> 1) ^ ((y & 1u) ? 0x9908b0dfu : 0u);
    }
    rng.index = 0;
  }
  uint32_t y = rng.state[rng.index++];
  y ^= y >> 11;
  y ^= (y << 7) & 0x9d2c5680u;
  y ^= (y << 15) & 0xefc60000u;
  y ^= y >> 18;
  return y;
}

static void seed_from_urandom(void) {
  uint32_t key[8] = {0};
  FILE *f = fopen("/dev/urandom", "rb");
  if (!f || fread(key, sizeof key[0], 8, f) != 8) {
    key[0] = (uint32_t)(uintptr_t)&key;
    key[1] = (uint32_t)clock();
  }
  if (f) fclose(f);
  init_by_array(key, 8);
}

static void ensure_seeded(void) {
  if (!rng.seeded) seed_from_urandom();
}

static double next_double(void) {
  ensure_seeded();
  uint32_t a = genrand() >> 5, b = genrand() >> 6;
  return ((double)a * 67108864.0 + (double)b) * (1.0 / 9007199254740992.0);
}

/* k random bits, 0 < k <= 63; word order and shifts follow CPython's getrandbits */
static uint64_t getrandbits(int k) {
  ensure_seeded();
  if (k <= 32) return genrand() >> (32 - k);
  uint64_t out = 0;
  for (int shift = 0; k > 0; shift += 32, k -= 32) {
    uint32_t r = genrand();
    if (k < 32) r >>= (32 - k);
    out |= (uint64_t)r << shift;
  }
  return out;
}

static int bit_length(uint64_t n) {
  int b = 0;
  while (n) {
    b++;
    n >>= 1;
  }
  return b;
}

static int64_t randbelow(uint64_t n) {
  int k = bit_length(n);
  uint64_t r = getrandbits(k);
  while (r >= n) r = getrandbits(k);
  return (int64_t)r;
}

/* ---- seeding ---- */

static Value r_seed(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "seed", 0, 2) < 0) return VAL_ERR;
  if (a->npos == 0 || a->pos[0].tag == V_NONE) {
    seed_from_urandom();
    return VAL_NONE;
  }
  Value s = a->pos[0];
  uint64_t mag;
  if (s.tag == V_INT || s.tag == V_BOOL) {
    mag = s.u.i < 0 ? (uint64_t)0 - (uint64_t)s.u.i : (uint64_t)s.u.i;
  } else {
    int64_t h;
    if (val_hash(vm, s, &h) < 0) return VAL_ERR;  /* non-int seeds are only reproducible within this implementation */
    mag = (uint64_t)h;
  }
  uint32_t key[2] = {(uint32_t)mag, (uint32_t)(mag >> 32)};
  init_by_array(key, key[1] ? 2 : 1);
  return VAL_NONE;
}

static Value r_random(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "random", 0, 0) < 0) return VAL_ERR;
  return val_float(next_double());
}

static Value r_getrandbits(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "getrandbits", 1, 1) < 0) return VAL_ERR;
  int64_t k;
  if (val_as_index(vm, a->pos[0], &k) < 0) return VAL_ERR;
  if (k < 0) return vm_raise(vm, EXC_ValueError, "number of bits must be non-negative%s", "");
  if (k == 0) return val_int(0);
  if (k > 63) {
    if (k > ((int64_t)1 << 24)) return vm_raise(vm, EXC_OverflowError, "number of bits too large%s", "");
    size_t words = (size_t)(k + 31) / 32;
    uint32_t *w = xmalloc(words * sizeof *w);
    ensure_seeded();
    int64_t left = k;
    for (size_t i = 0; i < words; i++, left -= 32) {
      uint32_t r = genrand();
      w[i] = left < 32 ? r >> (32 - left) : r;  /* same word order as CPython: low word first */
    }
    Value acc = val_int(0);
    for (size_t i = words; i-- > 0;) {
      Value sh = val_binop(vm, B_LSHIFT, acc, val_int(32), false);
      val_decref(acc);
      acc = val_binop(vm, B_BITOR, sh, val_int((int64_t)w[i]), false);
      val_decref(sh);
    }
    free(w);
    return acc;
  }
  return val_int((int64_t)getrandbits((int)k));
}

/* ---- integer ranges ---- */

static Value randrange_impl(VM *vm, const CallArgs *a, const char *name, int64_t extra_stop) {
  int64_t start, stop, step = 1;
  if (a->npos < 1 || a->npos > 3) return vm_raise(vm, EXC_TypeError, "%s() takes from 1 to 3 positional arguments but %zu were given", name, a->npos);
  if (a->npos == 1) {
    if (val_as_index(vm, a->pos[0], &stop) < 0) return VAL_ERR;
    start = 0;
  } else {
    if (val_as_index(vm, a->pos[0], &start) < 0 || val_as_index(vm, a->pos[1], &stop) < 0) return VAL_ERR;
    if (a->npos == 3 && val_as_index(vm, a->pos[2], &step) < 0) return VAL_ERR;
  }
  stop += extra_stop;
  int64_t width;
  if (__builtin_sub_overflow(stop, start, &width)) return vm_raise(vm, EXC_OverflowError, "randrange range too large%s", "");
  if (a->npos <= 2 || step == 1) {
    if (step == 1 && width > 0) return val_int(start + randbelow((uint64_t)width));
    if (a->npos == 1) return vm_raise(vm, EXC_ValueError, "empty range for randrange()%s", "");
    return vm_raise(vm, EXC_ValueError, "empty range in randrange(%lld, %lld)", (long long)start, (long long)stop);
  }
  if (step == 0) return vm_raise(vm, EXC_ValueError, "zero step for randrange()%s", "");
  int64_t n = step > 0 ? (width + step - 1) / step : (width + step + 1) / step;
  if (n <= 0) return vm_raise(vm, EXC_ValueError, "empty range in randrange(%lld, %lld, %lld)", (long long)start, (long long)stop, (long long)step);
  return val_int(start + step * randbelow((uint64_t)n));
}

static Value r_randrange(VM *vm, const CallArgs *a) { return randrange_impl(vm, a, "randrange", 0); }

static Value r_randint(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "randint", 2, 2) < 0) return VAL_ERR;
  int64_t lo, hi;
  if (val_as_index(vm, a->pos[0], &lo) < 0 || val_as_index(vm, a->pos[1], &hi) < 0) return VAL_ERR;
  if (hi < lo) return vm_raise(vm, EXC_ValueError, "empty range in randrange(%lld, %lld)", (long long)lo, (long long)hi + 1);
  uint64_t span = (uint64_t)hi - (uint64_t)lo;
  if (span == UINT64_MAX) return vm_raise(vm, EXC_OverflowError, "randint range too large%s", "");  /* 2**64 values: the Python fallback handles it */
  return val_int((int64_t)((uint64_t)lo + (uint64_t)randbelow(span + 1)));
}

/* ---- sequences ---- */

static Value r_choice(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "choice", 1, 1) < 0) return VAL_ERR;
  int64_t n = val_len(vm, a->pos[0]);
  if (n < 0) return VAL_ERR;
  if (n == 0) return vm_raise(vm, EXC_IndexError, "Cannot choose from an empty sequence%s", "");
  Value idx = val_int(randbelow((uint64_t)n));
  return val_getitem(vm, a->pos[0], idx);
}

static Value r_shuffle(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "shuffle", 1, 1) < 0) return VAL_ERR;
  if (!val_is_obj(a->pos[0], K_LIST)) return vm_raise(vm, EXC_TypeError, "shuffle() needs a list, not %s", val_type_name(vm, a->pos[0]));
  List *l = as_list(a->pos[0]);
  for (size_t i = l->n; i-- > 1;) {
    size_t j = (size_t)randbelow(i + 1);
    Value t = l->items[i];
    l->items[i] = l->items[j];
    l->items[j] = t;
  }
  return VAL_NONE;
}

static Value r_sample(VM *vm, const CallArgs *a) {
  if (a->npos != 2 && !(a->npos == 1 && a->nkw == 1)) return vm_raise(vm, EXC_TypeError, "sample() takes exactly 2 arguments%s", "");
  Value kv = a->npos == 2 ? a->pos[1] : a->kwv[0];
  int64_t k;
  if (val_as_index(vm, kv, &k) < 0) return VAL_ERR;
  Value pop = a->pos[0];
  int64_t n = val_len(vm, pop);
  if (n < 0) return VAL_ERR;
  if (k < 0 || k > n) return vm_raise(vm, EXC_ValueError, "Sample larger than population or is negative%s", "");
  Value result = list_new((size_t)k);
  size_t setsize = 21;
  if (k > 5) setsize += (size_t)pow(4.0, ceil(log((double)k * 3) / log(4.0)));
  if ((size_t)n <= setsize) {
    Value pool = list_from_iterable(vm, pop);
    if (val_is_err(pool)) {
      val_decref(result);
      return pool;
    }
    List *p = as_list(pool);
    for (int64_t i = 0; i < k; i++) {
      size_t j = (size_t)randbelow((uint64_t)(n - i));
      list_append(as_list(result), p->items[j]);  /* the pool's reference moves into the result */
      p->items[j] = p->items[n - i - 1];
      p->items[n - i - 1] = VAL_NONE;
    }
    val_decref(pool);
  } else {
    bool *used = xcalloc((size_t)n);
    for (int64_t i = 0; i < k; i++) {
      int64_t j = randbelow((uint64_t)n);
      while (used[j]) j = randbelow((uint64_t)n);
      used[j] = true;
      Value item = val_getitem(vm, pop, val_int(j));
      if (val_is_err(item)) {
        free(used);
        val_decref(result);
        return item;
      }
      list_append(as_list(result), item);
    }
    free(used);
  }
  return result;
}

static Value r_choices(VM *vm, const CallArgs *a) {
  if (a->npos != 1) return vm_raise(vm, EXC_TypeError, "choices() takes 1 positional argument but %zu were given", a->npos);
  Value weights = VAL_NONE;
  int64_t k = 1;
  for (size_t i = 0; i < a->nkw; i++) {
    const char *kn = a->kwn[i]->data;
    if (strcmp(kn, "weights") == 0 || strcmp(kn, "cum_weights") == 0) weights = a->kwv[i];
    else if (strcmp(kn, "k") == 0) {
      if (val_as_index(vm, a->kwv[i], &k) < 0) return VAL_ERR;
    } else return vm_raise(vm, EXC_TypeError, "choices() got an unexpected keyword argument '%s'", kn);
  }
  int64_t n = val_len(vm, a->pos[0]);
  if (n < 0) return VAL_ERR;
  Value out = list_new((size_t)(k > 0 ? k : 0));
  double *cum = NULL;
  double total = 0;
  if (weights.tag != V_NONE) {
    bool is_cum = false;
    for (size_t i = 0; i < a->nkw; i++) is_cum = is_cum || strcmp(a->kwn[i]->data, "cum_weights") == 0;
    Value wl = list_from_iterable(vm, weights);
    if (val_is_err(wl)) {
      val_decref(out);
      return wl;
    }
    if ((int64_t)as_list(wl)->n != n) {
      val_decref(wl);
      val_decref(out);
      return vm_raise(vm, EXC_ValueError, "The number of weights does not match the population%s", "");
    }
    cum = xmalloc((size_t)(n > 0 ? n : 1) * sizeof *cum);
    double run = 0;
    for (int64_t i = 0; i < n; i++) {
      double w;
      if (val_as_double(vm, as_list(wl)->items[i], &w) < 0) {
        free(cum);
        val_decref(wl);
        val_decref(out);
        return VAL_ERR;
      }
      run = is_cum ? w : run + w;
      cum[i] = run;
    }
    val_decref(wl);
    total = n ? cum[n - 1] : 0;
    if (!(total > 0)) {
      free(cum);
      val_decref(out);
      return vm_raise(vm, EXC_ValueError, "Total of weights must be greater than zero%s", "");
    }
  } else if (n == 0 && k > 0) {
    val_decref(out);
    return vm_raise(vm, EXC_IndexError, "Cannot choose from an empty sequence%s", "");
  }
  for (int64_t i = 0; i < k; i++) {
    int64_t idx;
    if (cum) {
      double x = next_double() * total;
      int64_t lo = 0, hi = n - 1;
      while (lo < hi) {  /* bisect_right on cum[0..n-2] */
        int64_t mid = (lo + hi) / 2;
        if (x < cum[mid]) hi = mid;
        else lo = mid + 1;
      }
      idx = lo;
    } else {
      idx = (int64_t)floor(next_double() * (double)n);
    }
    Value item = val_getitem(vm, a->pos[0], val_int(idx));
    if (val_is_err(item)) {
      free(cum);
      val_decref(out);
      return item;
    }
    list_append(as_list(out), item);
  }
  free(cum);
  return out;
}

/* ---- distributions ---- */

static Value r_uniform(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "uniform", 2, 2) < 0) return VAL_ERR;
  double lo, hi;
  if (val_as_double(vm, a->pos[0], &lo) < 0 || val_as_double(vm, a->pos[1], &hi) < 0) return VAL_ERR;
  return val_float(lo + (hi - lo) * next_double());
}

static Value r_gauss(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "gauss", 0, 2) < 0) return VAL_ERR;
  double mu = 0, sigma = 1;
  if (a->npos >= 1 && val_as_double(vm, a->pos[0], &mu) < 0) return VAL_ERR;
  if (a->npos == 2 && val_as_double(vm, a->pos[1], &sigma) < 0) return VAL_ERR;
  double z;
  if (rng.have_gauss) {
    z = rng.gauss_next;
    rng.have_gauss = false;
  } else {
    double x2pi = next_double() * 2.0 * 3.14159265358979323846;
    double g2rad = sqrt(-2.0 * log(1.0 - next_double()));
    z = cos(x2pi) * g2rad;
    rng.gauss_next = sin(x2pi) * g2rad;
    rng.have_gauss = true;
  }
  return val_float(mu + z * sigma);
}

/* ---- state access: getstate/setstate and swapping the global generator for Random instances ---- */

static Value r_getstate(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "getstate", 0, 0) < 0) return VAL_ERR;
  ensure_seeded();
  Value st = tuple_new(MT_N + 1);
  for (int i = 0; i < MT_N; i++) as_tuple(st)->items[i] = val_int((int64_t)rng.state[i]);
  as_tuple(st)->items[MT_N] = val_int(rng.index);
  Value out = tuple_new(3);
  as_tuple(out)->items[0] = val_int(3);
  as_tuple(out)->items[1] = st;
  as_tuple(out)->items[2] = rng.have_gauss ? val_float(rng.gauss_next) : VAL_NONE;
  return out;
}

static Value r_setstate(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "setstate", 1, 1) < 0) return VAL_ERR;
  Value t = a->pos[0];
  if (!val_is_obj(t, K_TUPLE) || as_tuple(t)->n != 3 || !val_is_obj(as_tuple(t)->items[1], K_TUPLE))
    return vm_raise(vm, EXC_TypeError, "state vector is the wrong size%s", "");
  int64_t version;
  if (val_as_index(vm, as_tuple(t)->items[0], &version) < 0) return VAL_ERR;
  if (version != 3 && version != 2) return vm_raise(vm, EXC_ValueError, "state with version %lld passed to Random.setstate() of version 3", (long long)version);
  Tuple *internal = as_tuple(as_tuple(t)->items[1]);
  if (internal->n != MT_N + 1) return vm_raise(vm, EXC_ValueError, "state vector is the wrong size%s", "");
  Mt next;
  memset(&next, 0, sizeof next);
  for (int i = 0; i < MT_N; i++) {
    int64_t w;
    if (val_as_index(vm, internal->items[i], &w) < 0) return VAL_ERR;
    if (w < 0 || w > 0xffffffffLL) return vm_raise(vm, EXC_OverflowError, "Python int too large to convert to C unsigned long%s", "");
    next.state[i] = (uint32_t)w;
  }
  int64_t idx;
  if (val_as_index(vm, internal->items[MT_N], &idx) < 0) return VAL_ERR;
  if (idx < 0 || idx > MT_N) return vm_raise(vm, EXC_ValueError, "invalid state%s", "");
  next.index = (int)idx;
  Value g = as_tuple(t)->items[2];
  if (g.tag != V_NONE) {
    if (val_as_double(vm, g, &next.gauss_next) < 0) return VAL_ERR;
    next.have_gauss = true;
  }
  next.seeded = true;
  rng = next;
  return VAL_NONE;
}

/* _swap(blob): load a saved generator (None = blank, unseeded) and return the previous one as bytes */
static Value r_swap(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_swap", 1, 1) < 0) return VAL_ERR;
  Value in = a->pos[0];
  Mt next;
  if (in.tag == V_NONE) {
    memset(&next, 0, sizeof next);
  } else {
    if (!val_is_obj(in, K_BYTES) || as_bytes(in)->len != sizeof next) return vm_raise(vm, EXC_ValueError, "invalid generator state%s", "");
    memcpy(&next, as_bytes(in)->data, sizeof next);
  }
  Value old = bytes_new(&rng, sizeof rng, false);
  rng = next;
  return old;
}

Value mod_random_init(VM *vm) {
  Value m = mod_create(vm, "_random");
  static const MethodDef fns[] = {
      {"seed", r_seed},       {"random", r_random},   {"getrandbits", r_getrandbits}, {"randrange", r_randrange},
      {"randint", r_randint}, {"choice", r_choice},   {"shuffle", r_shuffle},         {"sample", r_sample},
      {"choices", r_choices}, {"uniform", r_uniform}, {"gauss", r_gauss},
      {"getstate", r_getstate}, {"setstate", r_setstate}, {"_swap", r_swap},
  };
  for (size_t i = 0; i < sizeof fns / sizeof *fns; i++) mod_def(vm, m, fns[i].name, fns[i].fn);
  return m;
}
