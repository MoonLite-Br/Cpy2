/* mod_math.c - the math module. */
#include <math.h>
#include <string.h>

#include "bigint.h"
#include "types.h"
#include "vm_internal.h"

#define CPY_PI 3.14159265358979323846
#define CPY_E 2.71828182845904523536

static int num_arg(VM *vm, const CallArgs *a, const char *name, size_t n, double *out) {
  if (args_count(vm, a, name, n, n) < 0) return -1;
  for (size_t i = 0; i < n; i++) {
    if (val_as_double(vm, a->pos[i], &out[i]) < 0) return -1;
  }
  return 0;
}

static Value domain_error(VM *vm) { return vm_raise(vm, EXC_ValueError, "math domain error%s", ""); }

#define MATH1(fname, expr) \
  static Value m_##fname(VM *vm, const CallArgs *a) { \
    double x[1]; \
    if (num_arg(vm, a, #fname, 1, x) < 0) return VAL_ERR; \
    double r = (expr); \
    if (isnan(r) && !isnan(x[0])) return domain_error(vm); \
    return val_float(r); \
  }

MATH1(sin, sin(x[0]))
MATH1(cos, cos(x[0]))
MATH1(tan, tan(x[0]))
MATH1(asin, asin(x[0]))
MATH1(acos, acos(x[0]))
MATH1(atan, atan(x[0]))
MATH1(sinh, sinh(x[0]))
MATH1(cosh, cosh(x[0]))
MATH1(tanh, tanh(x[0]))
MATH1(fabs, fabs(x[0]))
MATH1(degrees, x[0] * (180.0 / CPY_PI))
MATH1(radians, x[0] * (CPY_PI / 180.0))

static Value m_sqrt(VM *vm, const CallArgs *a) {
  double x[1];
  if (num_arg(vm, a, "sqrt", 1, x) < 0) return VAL_ERR;
  if (x[0] < 0) return domain_error(vm);
  return val_float(sqrt(x[0]));
}

static Value m_exp(VM *vm, const CallArgs *a) {
  double x[1];
  if (num_arg(vm, a, "exp", 1, x) < 0) return VAL_ERR;
  double r = exp(x[0]);
  if (isinf(r) && !isinf(x[0])) return vm_raise(vm, EXC_OverflowError, "math range error%s", "");
  return val_float(r);
}

static Value log_impl(VM *vm, const CallArgs *a, const char *name, double (*fn)(double)) {
  double x[1];
  if (num_arg(vm, a, name, 1, x) < 0) return VAL_ERR;
  if (x[0] <= 0) return domain_error(vm);
  return val_float(fn(x[0]));
}
static Value m_log2(VM *vm, const CallArgs *a) { return log_impl(vm, a, "log2", log2); }
static Value m_log10(VM *vm, const CallArgs *a) { return log_impl(vm, a, "log10", log10); }

static Value m_log(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "log", 1, 2) < 0) return VAL_ERR;
  double x, base = 0;
  if (val_as_double(vm, a->pos[0], &x) < 0) return VAL_ERR;
  if (a->npos == 2 && val_as_double(vm, a->pos[1], &base) < 0) return VAL_ERR;
  if (x <= 0) return domain_error(vm);
  if (a->npos == 1) return val_float(log(x));
  if (base <= 0 || base == 1.0) return base == 1.0 ? vm_raise(vm, EXC_ZeroDivisionError, "float division by zero") : domain_error(vm);
  return val_float(log(x) / log(base));
}

static Value m_pow(VM *vm, const CallArgs *a) {
  double x[2];
  if (num_arg(vm, a, "pow", 2, x) < 0) return VAL_ERR;
  double r = pow(x[0], x[1]);
  if (isnan(r) && !isnan(x[0]) && !isnan(x[1])) return domain_error(vm);
  if (isinf(r) && isfinite(x[0]) && isfinite(x[1])) {
    if (x[0] == 0) return domain_error(vm);
    return vm_raise(vm, EXC_OverflowError, "math range error%s", "");
  }
  return val_float(r);
}

static Value m_atan2(VM *vm, const CallArgs *a) {
  double x[2];
  if (num_arg(vm, a, "atan2", 2, x) < 0) return VAL_ERR;
  return val_float(atan2(x[0], x[1]));
}

static Value m_fmod(VM *vm, const CallArgs *a) {
  double x[2];
  if (num_arg(vm, a, "fmod", 2, x) < 0) return VAL_ERR;
  if (x[1] == 0 && !isnan(x[0])) return domain_error(vm);
  return val_float(fmod(x[0], x[1]));
}

static Value m_copysign(VM *vm, const CallArgs *a) {
  double x[2];
  if (num_arg(vm, a, "copysign", 2, x) < 0) return VAL_ERR;
  return val_float(copysign(x[0], x[1]));
}

static Value m_hypot(VM *vm, const CallArgs *a) {
  double r = 0;
  for (size_t i = 0; i < a->npos; i++) {
    double x;
    if (val_as_double(vm, a->pos[i], &x) < 0) return VAL_ERR;
    r = hypot(r, x);
  }
  return val_float(r);
}

/* floor/ceil/trunc return ints of any size */
static Value to_int(VM *vm, double r) {
  if (isnan(r)) return vm_raise(vm, EXC_ValueError, "cannot convert float NaN to integer");
  if (isinf(r)) return vm_raise(vm, EXC_OverflowError, "cannot convert float infinity to integer");
  if (fabs(r) >= 9.2233720368547758e18) return big_from_double(r);
  return val_int((int64_t)r);
}

static Value rounding(VM *vm, const CallArgs *a, const char *name, double (*fn)(double)) {
  if (args_count(vm, a, name, 1, 1) < 0) return VAL_ERR;
  if (a->pos[0].tag == V_INT || a->pos[0].tag == V_BOOL) return val_int(a->pos[0].u.i);
  if (val_is_obj(a->pos[0], K_BIGINT)) return val_incref(a->pos[0]);
  double x;
  if (val_as_double(vm, a->pos[0], &x) < 0) return VAL_ERR;
  return to_int(vm, fn(x));
}
static Value m_floor(VM *vm, const CallArgs *a) { return rounding(vm, a, "floor", floor); }
static Value m_ceil(VM *vm, const CallArgs *a) { return rounding(vm, a, "ceil", ceil); }
static Value m_trunc(VM *vm, const CallArgs *a) { return rounding(vm, a, "trunc", trunc); }

static Value m_isnan(VM *vm, const CallArgs *a) {
  double x[1];
  if (num_arg(vm, a, "isnan", 1, x) < 0) return VAL_ERR;
  return val_bool(isnan(x[0]));
}
static Value m_isinf(VM *vm, const CallArgs *a) {
  double x[1];
  if (num_arg(vm, a, "isinf", 1, x) < 0) return VAL_ERR;
  return val_bool(isinf(x[0]));
}
static Value m_isfinite(VM *vm, const CallArgs *a) {
  double x[1];
  if (num_arg(vm, a, "isfinite", 1, x) < 0) return VAL_ERR;
  return val_bool(isfinite(x[0]));
}

static Value m_isclose(VM *vm, const CallArgs *a) {
  double x, y, rel = 1e-9, abs_tol = 0.0;
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "isclose() takes exactly 2 positional arguments (%zu given)", a->npos);
  if (val_as_double(vm, a->pos[0], &x) < 0 || val_as_double(vm, a->pos[1], &y) < 0) return VAL_ERR;
  for (size_t k = 0; k < a->nkw; k++) {
    double *dst = strcmp(a->kwn[k]->data, "rel_tol") == 0 ? &rel : (strcmp(a->kwn[k]->data, "abs_tol") == 0 ? &abs_tol : NULL);
    if (!dst) return vm_raise(vm, EXC_TypeError, "isclose() got an unexpected keyword argument '%s'", a->kwn[k]->data);
    if (val_as_double(vm, a->kwv[k], dst) < 0) return VAL_ERR;
  }
  if (rel < 0 || abs_tol < 0) return vm_raise(vm, EXC_ValueError, "tolerances must be non-negative%s", "");
  if (x == y) return val_bool(true);
  if (isinf(x) || isinf(y)) return val_bool(false);
  double diff = fabs(y - x);
  return val_bool(diff <= fabs(rel * y) || diff <= fabs(rel * x) || diff <= abs_tol);
}

/* ---- integer functions ---- */

/* An int argument (any size); TypeError for anything else. */
static int int_value(VM *vm, Value v) {
  if (val_is_intlike(v)) return 0;
  vm_raise(vm, EXC_TypeError, "'%s' object cannot be interpreted as an integer", val_type_name(vm, v));
  return -1;
}

static bool is_zero(Value v) { return v.tag != V_OBJ && v.u.i == 0; }

/* gcd of two ints of any size (non-negative result); steals nothing. */
static Value gcd_values(VM *vm, Value x, Value y) {
  Value a = big_abs(x), b = big_abs(y);
  while (!is_zero(b)) {
    Value r = val_binop(vm, B_MOD, a, b, false);
    val_decref(a);
    a = b;
    b = r;
  }
  val_decref(b);
  return a;
}

static Value m_frexp(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "frexp", 1, 1) < 0) return VAL_ERR;
  double x;
  if (val_as_double(vm, a->pos[0], &x) < 0) return VAL_ERR;
  int e = 0;
  double m = (isfinite(x) && x != 0) ? frexp(x, &e) : x;
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = val_float(m);
  as_tuple(t)->items[1] = val_int(e);
  return t;
}

static Value m_ldexp(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "ldexp", 2, 2) < 0) return VAL_ERR;
  double x;
  int64_t e;
  if (val_as_double(vm, a->pos[0], &x) < 0 || val_as_index(vm, a->pos[1], &e) < 0) return VAL_ERR;
  if (e > 100000) e = 100000;
  if (e < -100000) e = -100000;
  double r = ldexp(x, (int)e);
  if (isinf(r) && isfinite(x)) return vm_raise(vm, EXC_OverflowError, "math range error%s", "");
  return val_float(r);
}

static Value m_modf(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "modf", 1, 1) < 0) return VAL_ERR;
  double x;
  if (val_as_double(vm, a->pos[0], &x) < 0) return VAL_ERR;
  double ip;
  double fp = modf(x, &ip);
  if (isinf(x)) fp = copysign(0.0, x);
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = val_float(fp);
  as_tuple(t)->items[1] = val_float(ip);
  return t;
}

static Value m_gcd(VM *vm, const CallArgs *a) {
  Value g = val_int(0);
  for (size_t i = 0; i < a->npos; i++) {
    if (int_value(vm, a->pos[i]) < 0) {
      val_decref(g);
      return VAL_ERR;
    }
    Value n = gcd_values(vm, g, a->pos[i]);
    val_decref(g);
    g = n;
  }
  return g;
}

static Value m_lcm(VM *vm, const CallArgs *a) {
  Value l = val_int(1);
  for (size_t i = 0; i < a->npos; i++) {
    if (int_value(vm, a->pos[i]) < 0) {
      val_decref(l);
      return VAL_ERR;
    }
    if (is_zero(a->pos[i])) {
      val_decref(l);
      return val_int(0);
    }
    Value g = gcd_values(vm, l, a->pos[i]);
    Value q = val_binop(vm, B_FLOORDIV, l, g, false);
    Value ab = big_abs(a->pos[i]);
    Value n = val_binop(vm, B_MUL, q, ab, false);
    val_decref(g);
    val_decref(q);
    val_decref(ab);
    val_decref(l);
    l = n;
  }
  return l;
}

/* A non-negative count that must fit int64 (the work is proportional to it). */
static int count_arg(VM *vm, Value v, const char *what, int64_t *out) {
  if (int_value(vm, v) < 0) return -1;
  if (val_is_obj(v, K_BIGINT)) {
    if (as_big(v)->neg) vm_raise(vm, EXC_ValueError, "%s", what);
    else vm_raise(vm, EXC_OverflowError, "argument is too large");
    return -1;
  }
  *out = v.u.i;
  if (*out < 0) {
    vm_raise(vm, EXC_ValueError, "%s", what);
    return -1;
  }
  return 0;
}

static Value m_factorial(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "factorial", 1, 1) < 0) return VAL_ERR;
  int64_t n;
  if (a->pos[0].tag == V_FLOAT) return vm_raise(vm, EXC_TypeError, "'float' object cannot be interpreted as an integer");
  if (count_arg(vm, a->pos[0], "factorial() not defined for negative values", &n) < 0) return VAL_ERR;
  Value r = val_int(1);
  for (int64_t i = 2; i <= n; i++) {
    Value m = val_binop(vm, B_MUL, r, val_int(i), false);
    val_decref(r);
    r = m;
  }
  return r;
}

static Value m_isqrt(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "isqrt", 1, 1) < 0) return VAL_ERR;
  Value n = a->pos[0];
  if (int_value(vm, n) < 0) return VAL_ERR;
  if ((n.tag != V_OBJ && n.u.i < 0) || (val_is_obj(n, K_BIGINT) && as_big(n)->neg)) {
    return vm_raise(vm, EXC_ValueError, "isqrt() argument must be nonnegative%s", "");
  }
  if (n.tag != V_OBJ) {
    uint64_t r = (uint64_t)sqrt((double)n.u.i);
    while (r * r > (uint64_t)n.u.i) r--;
    while ((r + 1) * (r + 1) <= (uint64_t)n.u.i) r++;
    return val_int((int64_t)r);
  }
  /* Newton iteration from an over-estimate: x = 2^ceil(bits/2) */
  Value x = val_binop(vm, B_LSHIFT, val_int(1), val_int((big_bit_length(n) + 1) / 2), false);
  for (;;) {
    Value q = val_binop(vm, B_FLOORDIV, n, x, false);
    Value sum = val_binop(vm, B_ADD, x, q, false);
    Value y = val_binop(vm, B_RSHIFT, sum, val_int(1), false);
    val_decref(q);
    val_decref(sum);
    if (big_cmp(y, x) >= 0) {
      val_decref(y);
      return x;
    }
    val_decref(x);
    x = y;
  }
}

static Value comb_perm(VM *vm, const CallArgs *a, bool perm) {
  const char *name = perm ? "perm" : "comb";
  if (args_count(vm, a, name, perm ? 1 : 2, 2) < 0) return VAL_ERR;
  int64_t n, k;
  if (count_arg(vm, a->pos[0], "n must be a non-negative integer", &n) < 0) return VAL_ERR;
  if (a->npos == 2) {
    if (count_arg(vm, a->pos[1], "k must be a non-negative integer", &k) < 0) return VAL_ERR;
  } else {
    k = n;
  }
  if (k > n) return val_int(0);
  if (!perm && k > n - k) k = n - k;
  Value r = val_int(1);
  for (int64_t i = 1; i <= k; i++) {
    Value m = val_binop(vm, B_MUL, r, val_int(n - k + i), false);
    val_decref(r);
    r = m;
    if (!perm) {
      Value d = val_binop(vm, B_FLOORDIV, r, val_int(i), false);
      val_decref(r);
      r = d;
    }
  }
  return r;
}
static Value m_comb(VM *vm, const CallArgs *a) { return comb_perm(vm, a, false); }
static Value m_perm(VM *vm, const CallArgs *a) { return comb_perm(vm, a, true); }

Value mod_math_init(VM *vm) {
  Value m = mod_create(vm, "math");
  static const struct {
    const char *name;
    NativeFn fn;
  } fns[] = {
      {"sin", m_sin},       {"cos", m_cos},         {"tan", m_tan},       {"asin", m_asin},     {"acos", m_acos},
      {"atan", m_atan},     {"atan2", m_atan2},     {"sinh", m_sinh},     {"cosh", m_cosh},     {"tanh", m_tanh},
      {"sqrt", m_sqrt},     {"exp", m_exp},         {"log", m_log},       {"log2", m_log2},     {"log10", m_log10},
      {"pow", m_pow},       {"fabs", m_fabs},       {"fmod", m_fmod},     {"copysign", m_copysign}, {"hypot", m_hypot},
      {"degrees", m_degrees}, {"radians", m_radians}, {"floor", m_floor}, {"ceil", m_ceil},     {"trunc", m_trunc},
      {"isnan", m_isnan},   {"isinf", m_isinf},     {"isfinite", m_isfinite}, {"isclose", m_isclose}, {"gcd", m_gcd}, {"frexp", m_frexp}, {"ldexp", m_ldexp}, {"modf", m_modf},
      {"lcm", m_lcm},       {"factorial", m_factorial}, {"isqrt", m_isqrt}, {"comb", m_comb},   {"perm", m_perm},
  };
  for (size_t i = 0; i < sizeof fns / sizeof *fns; i++) mod_def(vm, m, fns[i].name, fns[i].fn);
  mod_set(vm, m, "pi", val_float(CPY_PI));
  mod_set(vm, m, "e", val_float(CPY_E));
  mod_set(vm, m, "tau", val_float(2 * CPY_PI));
  mod_set(vm, m, "inf", val_float(INFINITY));
  mod_set(vm, m, "nan", val_float(NAN));
  return m;
}
