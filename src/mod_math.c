/* mod_math.c - the math module. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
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

/* log of an int that may not fit a double: scale it down and add the scale back. 0 if x is not a positive big int. */
static int big_log(VM *vm, Value x, double (*fn)(double), double *out) {
  if (!val_is_obj(x, K_BIGINT)) return 0;
  bool neg;
  size_t bits;
  free(big_digits(x, 2, false, &neg, &bits));
  if (neg || bits <= 1000) return 0;  /* a double holds it */
  int64_t shift = (int64_t)bits - 64;
  Value top = big_binop(vm, B_RSHIFT, x, val_int(shift));
  double d;
  int rc = val_is_err(top) ? -1 : val_as_double(vm, top, &d);
  val_decref(top);
  if (rc < 0) return -1;
  int e;
  double m = frexp(d, &e);  /* split as CPython does, so the last digit agrees */
  *out = fn(m) + fn(2.0) * (double)(shift + e);
  return 1;
}

static Value log_impl(VM *vm, const CallArgs *a, const char *name, double (*fn)(double)) {
  if (a->npos == 1) {
    double big;
    int rc = big_log(vm, a->pos[0], fn, &big);
    if (rc) return rc < 0 ? VAL_ERR : val_float(big);
  }
  double x[1];
  if (num_arg(vm, a, name, 1, x) < 0) return VAL_ERR;
  if (x[0] <= 0) return domain_error(vm);
  return val_float(fn(x[0]));
}
static Value m_log2(VM *vm, const CallArgs *a) { return log_impl(vm, a, "log2", log2); }
static Value m_log10(VM *vm, const CallArgs *a) { return log_impl(vm, a, "log10", log10); }

/* Natural log of one argument of math.log, which may be an int beyond the range of a double. */
static int natural_log(VM *vm, Value v, double *out) {
  int rc = big_log(vm, v, log, out);
  if (rc) return rc < 0 ? -1 : 0;
  double x;
  if (val_as_double(vm, v, &x) < 0) return -1;
  if (x <= 0) {
    domain_error(vm);
    return -1;
  }
  *out = log(x);
  return 0;
}

static Value m_log(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "log", 1, 2) < 0) return VAL_ERR;
  double num, den;
  if (natural_log(vm, a->pos[0], &num) < 0) return VAL_ERR;
  if (a->npos == 1) return val_float(num);
  if (natural_log(vm, a->pos[1], &den) < 0) return VAL_ERR;
  if (den == 0) return vm_raise(vm, EXC_ZeroDivisionError, "float division by zero");
  return val_float(num / den);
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
  if (val_is_obj(a->pos[0], K_INSTANCE)) {  /* __floor__ / __ceil__ / __trunc__ of the object */
    char hook[16];
    snprintf(hook, sizeof hook, "__%s__", name);
    Value m = class_lookup_cstr(((Instance *)a->pos[0].u.o)->cls, hook);
    if (!val_is_err(m)) return vm_call1(vm, m, a->pos[0]);
  }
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

MATH1(asinh, asinh(x[0]))
MATH1(cbrt, cbrt(x[0]))
MATH1(erf, erf(x[0]))
MATH1(erfc, erfc(x[0]))

static Value m_acosh(VM *vm, const CallArgs *a) {
  double x[1];
  if (num_arg(vm, a, "acosh", 1, x) < 0) return VAL_ERR;
  if (x[0] < 1) return domain_error(vm);
  return val_float(acosh(x[0]));
}

static Value m_atanh(VM *vm, const CallArgs *a) {
  double x[1];
  if (num_arg(vm, a, "atanh", 1, x) < 0) return VAL_ERR;
  if (x[0] <= -1 || x[0] >= 1) return domain_error(vm);
  return val_float(atanh(x[0]));
}

static Value range_error(VM *vm) { return vm_raise(vm, EXC_OverflowError, "math range error%s", ""); }

static Value m_exp2(VM *vm, const CallArgs *a) {
  double x[1];
  if (num_arg(vm, a, "exp2", 1, x) < 0) return VAL_ERR;
  double r = exp2(x[0]);
  return isinf(r) && !isinf(x[0]) ? range_error(vm) : val_float(r);
}

static Value m_expm1(VM *vm, const CallArgs *a) {
  double x[1];
  if (num_arg(vm, a, "expm1", 1, x) < 0) return VAL_ERR;
  double r = expm1(x[0]);
  return isinf(r) && !isinf(x[0]) ? range_error(vm) : val_float(r);
}

static Value m_log1p(VM *vm, const CallArgs *a) {
  double x[1];
  if (num_arg(vm, a, "log1p", 1, x) < 0) return VAL_ERR;
  if (x[0] <= -1) return domain_error(vm);
  return val_float(log1p(x[0]));
}

/* gamma and lgamma follow CPython's Lanczos implementation so the results agree across platforms. */
#define LANCZOS_N 13
static const double lanczos_g = 6.024680040776729583740234375;
static const double lanczos_g_minus_half = 5.524680040776729583740234375;
static const double lanczos_num[LANCZOS_N] = {
    23531376880.410759688572007674451636754734846804940, 42919803642.649098768957899047001988850926355848959,
    35711959237.355668049440185451547166705960488635843, 17921034426.037209699919755754458931112671403265390,
    6039542586.3520280050642916443072979210699388420708, 1439720407.3117216736632230727949123939715485786772,
    248874557.86205415651146038641322942321632125127801, 31426415.585400194380614231628318205362874684987640,
    2876370.6289353724412254090516208496135991145378768, 186056.26539522349504029498971604569928220784236328,
    8071.6720023658162106380029022722506138218516325024, 210.82427775157934587250973392071336271166969580291,
    2.5066282746310002701649081771338373386264310793408};
static const double lanczos_den[LANCZOS_N] = {0.0,        39916800.0, 120543840.0, 150917976.0, 105258076.0,
                                             45995730.0, 13339535.0, 2637558.0,   357423.0,    32670.0,
                                             1925.0,     66.0,       1.0};
static const double gamma_integral[23] = {
    1.0, 1.0, 2.0, 6.0, 24.0, 120.0, 720.0, 5040.0, 40320.0, 362880.0, 3628800.0, 39916800.0, 479001600.0,
    6227020800.0, 87178291200.0, 1307674368000.0, 20922789888000.0, 355687428096000.0, 6402373705728000.0,
    121645100408832000.0, 2432902008176640000.0, 51090942171709440000.0, 1124000727777607680000.0};

static double lanczos_sum(double x) {
  double num = 0.0, den = 0.0;
  if (x < 5.0) {
    for (int i = LANCZOS_N; --i >= 0;) {
      num = num * x + lanczos_num[i];
      den = den * x + lanczos_den[i];
    }
  } else {
    x = 1.0 / x;
    for (int i = 0; i < LANCZOS_N; i++) {
      num = num * x + lanczos_num[i];
      den = den * x + lanczos_den[i];
    }
  }
  return num / den;
}

static double m_sinpi(double x) {
  double y = fmod(fabs(x), 2.0);
  int n = (int)round(2.0 * y);
  double r;
  switch (n) {
    case 0: r = sin(CPY_PI * y); break;
    case 1: r = cos(CPY_PI * (y - 0.5)); break;
    case 2: r = sin(CPY_PI * (1.0 - y)); break;
    case 3: r = -cos(CPY_PI * (y - 1.5)); break;
    default: r = sin(CPY_PI * (y - 2.0)); break;
  }
  return copysign(1.0, x) * r;
}

static Value m_gamma(VM *vm, const CallArgs *a) {
  double x[1];
  if (num_arg(vm, a, "gamma", 1, x) < 0) return VAL_ERR;
  double v = x[0];
  if (isnan(v)) return val_float(v);
  if (isinf(v)) return v > 0 ? val_float(v) : domain_error(vm);
  if (v == 0.0) return domain_error(vm);
  if (v == floor(v)) {
    if (v < 0.0) return domain_error(vm);
    if (v < 23.0) return val_float(gamma_integral[(int)v - 1]);
  }
  double absx = fabs(v);
  double r;
  if (absx < 1e-20) {
    r = 1.0 / v;
    return isinf(r) ? range_error(vm) : val_float(r);
  }
  if (absx > 200.0) {
    if (v < 0.0) return val_float(0.0 / -m_sinpi(absx));
    return range_error(vm);
  }
  double y = absx + lanczos_g_minus_half;
  double q, z;
  if (absx > lanczos_g_minus_half) {
    q = y - absx;
    z = q - lanczos_g_minus_half;
  } else {
    q = y - lanczos_g_minus_half;
    z = q - absx;
  }
  z = z * lanczos_g / y;
  if (v < 0.0) {
    r = -CPY_PI / m_sinpi(absx) / absx * exp(y) / lanczos_sum(absx);
    r -= z * r;
    if (absx < 140.0) {
      r /= pow(y, absx - 0.5);
    } else {
      double sqrtpow = pow(y, absx / 2.0 - 0.25);
      r /= sqrtpow;
      r /= sqrtpow;
    }
  } else {
    r = lanczos_sum(absx) / exp(y);
    r += z * r;
    if (absx < 140.0) {
      r *= pow(y, absx - 0.5);
    } else {
      double sqrtpow = pow(y, absx / 2.0 - 0.25);
      r *= sqrtpow;
      r *= sqrtpow;
    }
  }
  return isinf(r) ? range_error(vm) : val_float(r);
}

static Value m_lgamma(VM *vm, const CallArgs *a) {
  double x[1];
  if (num_arg(vm, a, "lgamma", 1, x) < 0) return VAL_ERR;
  double v = x[0];
  if (isnan(v)) return val_float(v);
  if (isinf(v)) return val_float(INFINITY);
  if (v == floor(v) && v <= 2.0) {
    if (v <= 0.0) return domain_error(vm);
    return val_float(0.0);
  }
  double absx = fabs(v);
  if (absx < 1e-20) return val_float(-log(absx));
  double r = log(lanczos_sum(absx)) - lanczos_g;
  r += (absx - 0.5) * (log(absx + lanczos_g - 0.5) - 1);
  if (v < 0.0) r = log(CPY_PI / fabs(m_sinpi(absx))) - log(absx) - r;
  return isinf(r) ? range_error(vm) : val_float(r);
}

static Value m_remainder(VM *vm, const CallArgs *a) {
  double x[2];
  if (num_arg(vm, a, "remainder", 2, x) < 0) return VAL_ERR;
  if (isinf(x[0]) && !isnan(x[1])) return domain_error(vm);
  if (x[1] == 0 && !isnan(x[0])) return domain_error(vm);
  return val_float(remainder(x[0], x[1]));
}

static Value m_fma(VM *vm, const CallArgs *a) {
  double x[3];
  if (num_arg(vm, a, "fma", 3, x) < 0) return VAL_ERR;
  double r = fma(x[0], x[1], x[2]);
  if (isnan(r) && !isnan(x[0]) && !isnan(x[1]) && !isnan(x[2])) return domain_error(vm);
  if (isinf(r) && !isinf(x[0]) && !isinf(x[1]) && !isinf(x[2])) return range_error(vm);
  return val_float(r);
}

static Value m_ulp(VM *vm, const CallArgs *a) {
  double x[1];
  if (num_arg(vm, a, "ulp", 1, x) < 0) return VAL_ERR;
  if (isnan(x[0])) return val_float(x[0]);
  double ax = fabs(x[0]);
  if (isinf(ax)) return val_float(ax);
  double next = nextafter(ax, INFINITY);
  if (isinf(next)) return val_float(ax - nextafter(ax, 0.0));
  return val_float(next - ax);
}

static Value m_nextafter(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "nextafter", 2, 2) < 0) return VAL_ERR;
  double x[2];
  if (val_as_double(vm, a->pos[0], &x[0]) < 0 || val_as_double(vm, a->pos[1], &x[1]) < 0) return VAL_ERR;
  int64_t steps = 1;
  for (size_t k = 0; k < a->nkw; k++) {
    if (strcmp(a->kwn[k]->data, "steps") != 0) return vm_raise(vm, EXC_TypeError, "nextafter() got an unexpected keyword argument '%s'", a->kwn[k]->data);
    if (a->kwv[k].tag == V_NONE) continue;
    if (val_as_index(vm, a->kwv[k], &steps) < 0) return VAL_ERR;
  }
  if (steps < 0) return vm_raise(vm, EXC_ValueError, "steps must be a non-negative integer%s", "");
  double r = x[0];
  for (int64_t i = 0; i < steps && r != x[1] && !isnan(r); i++) r = nextafter(r, x[1]);
  return val_float(r);
}

/* fsum: exact summation of floats (Shewchuk's partials, as in CPython). */
static Value m_fsum(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "fsum", 1, 1) < 0) return VAL_ERR;
  Value it = val_iter(vm, a->pos[0]);
  if (val_is_err(it)) return VAL_ERR;
  size_t n = 0, cap = 32;
  double *p = xmalloc(cap * sizeof *p);
  double special = 0.0;
  bool have_special = false;
  Value err = VAL_NONE;
  for (Value v = val_next(vm, it); !val_is_err(v); v = val_next(vm, it)) {
    double x;
    int rc = val_as_double(vm, v, &x);
    val_decref(v);
    if (rc < 0) {
      err = VAL_ERR;
      break;
    }
    if (!isfinite(x)) {
      special = have_special ? special + x : x;
      have_special = true;
      continue;
    }
    size_t i = 0;
    for (size_t j = 0; j < n; j++) {
      double y = p[j];
      if (fabs(x) < fabs(y)) {
        double t = x;
        x = y;
        y = t;
      }
      double hi = x + y;
      double lo = y - (hi - x);
      if (lo != 0.0) p[i++] = lo;
      x = hi;
    }
    n = i;
    if (n == cap) {
      cap *= 2;
      p = xrealloc(p, cap * sizeof *p);
    }
    p[n++] = x;
  }
  val_decref(it);
  if (val_is_err(err) || !val_is_err(vm->exc)) {
    free(p);
    return VAL_ERR;
  }
  if (have_special) {
    free(p);
    if (isnan(special) && true) return val_float(special);
    return val_float(special);
  }
  double hi = 0.0;
  if (n > 0) {
    size_t i = n;
    hi = p[--i];
    double lo = 0.0;
    while (i > 0) {
      double x = hi;
      double y = p[--i];
      hi = x + y;
      double yr = hi - x;
      lo = y - yr;
      if (lo != 0.0) break;
    }
    if (i > 0 && ((lo < 0.0 && p[i - 1] < 0.0) || (lo > 0.0 && p[i - 1] > 0.0))) {
      double y = lo * 2.0;
      double x = hi + y;
      double yr = x - hi;
      if (y == yr) hi = x;
    }
  }
  free(p);
  return val_float(hi);
}

static Value m_dist(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "dist", 2, 2) < 0) return VAL_ERR;
  double *v[2] = {NULL, NULL};
  size_t len[2] = {0, 0};
  Value r = VAL_ERR;
  for (int k = 0; k < 2; k++) {
    Value it = val_iter(vm, a->pos[k]);
    if (val_is_err(it)) goto out;
    size_t cap = 8;
    v[k] = xmalloc(cap * sizeof(double));
    for (Value e = val_next(vm, it); !val_is_err(e); e = val_next(vm, it)) {
      double x;
      int rc = val_as_double(vm, e, &x);
      val_decref(e);
      if (rc < 0) {
        val_decref(it);
        goto out;
      }
      if (len[k] == cap) {
        cap *= 2;
        v[k] = xrealloc(v[k], cap * sizeof(double));
      }
      v[k][len[k]++] = x;
    }
    val_decref(it);
    if (!val_is_err(vm->exc)) goto out;
  }
  if (len[0] != len[1]) {
    vm_raise(vm, EXC_ValueError, "both points must have the same number of dimensions%s", "");
    goto out;
  }
  {
    double mx = 0;
    bool inf = false, nan = false;
    for (size_t i = 0; i < len[0]; i++) {
      double d = fabs(v[0][i] - v[1][i]);
      if (isinf(d)) inf = true;
      else if (isnan(d)) nan = true;
      else if (d > mx) mx = d;
    }
    if (inf) r = val_float(INFINITY);
    else if (nan) r = val_float(NAN);
    else if (mx == 0.0) r = val_float(0.0);
    else {
      /* scaled sum of squares, compensated with fma-free Neumaier summation */
      double sum = 0, c = 0;
      for (size_t i = 0; i < len[0]; i++) {
        double d = (v[0][i] - v[1][i]) / mx;
        double t = sum + d * d;
        c += fabs(sum) >= fabs(d * d) ? (sum - t) + d * d : (d * d - t) + sum;
        sum = t;
      }
      r = val_float(mx * sqrt(sum + c));
    }
  }
out:
  free(v[0]);
  free(v[1]);
  return r;
}

Value mod_math_init(VM *vm) {
  Value m = mod_create(vm, "_math");
  static const struct {
    const char *name;
    NativeFn fn;
  } fns[] = {
      {"acosh", m_acosh},   {"asinh", m_asinh},     {"atanh", m_atanh},   {"cbrt", m_cbrt},     {"erf", m_erf},
      {"erfc", m_erfc},     {"exp2", m_exp2},       {"expm1", m_expm1},   {"log1p", m_log1p},   {"gamma", m_gamma},
      {"lgamma", m_lgamma}, {"remainder", m_remainder}, {"fma", m_fma},   {"ulp", m_ulp},       {"nextafter", m_nextafter},
      {"fsum", m_fsum},     {"dist", m_dist},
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
