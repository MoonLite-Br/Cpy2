/* types_num.c - int, float and bool: construction from strings and numbers, and their methods. */
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "bigint.h"
#include "buf.h"
#include "types.h"
#include "unicode.h"

static Value bad_literal(VM *vm, const char *what, Str *s) {
  Value r = val_repr(vm, val_obj(s));
  if (val_is_err(r)) return VAL_ERR;
  vm_raise(vm, EXC_ValueError, "%s: %s", what, as_str(r)->data);
  val_decref(r);
  return VAL_ERR;
}

static int digit_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'z') return c - 'a' + 10;
  if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
  return 99;
}

Value int_from_str(VM *vm, Str *s, int base) {
  char what[64];
  snprintf(what, sizeof what, "invalid literal for int() with base %d", base);
  const char *p = s->data;
  const char *end = p + s->len;
  while (p < end && isspace((unsigned char)*p)) p++;
  while (end > p && isspace((unsigned char)end[-1])) end--;
  bool neg = false;
  if (p < end && (*p == '+' || *p == '-')) neg = *p++ == '-';
  int b = base;
  if (p + 1 < end && p[0] == '0') {
    char c = (char)tolower((unsigned char)p[1]);
    int pb = c == 'x' ? 16 : (c == 'o' ? 8 : (c == 'b' ? 2 : 0));
    if (pb && (base == 0 || base == pb)) {
      b = pb;
      p += 2;
      if (p < end && *p == '_') p++;
    }
  }
  bool no_leading_zero = false;
  if (b == 0) {
    b = 10;
    no_leading_zero = p < end && *p == '0';
  }
  if (p >= end) return bad_literal(vm, what, s);
  const char *start = p;
  uint64_t acc = 0;
  bool prev_us = true, overflow = false;
  for (; p < end; p++) {
    if (*p == '_') {
      if (prev_us) return bad_literal(vm, what, s);
      prev_us = true;
      continue;
    }
    int d = digit_value(*p);
    if (d >= b) return bad_literal(vm, what, s);
    prev_us = false;
    if (acc > (UINT64_MAX - (uint64_t)d) / (uint64_t)b) overflow = true;
    else acc = acc * (uint64_t)b + (uint64_t)d;
  }
  if (prev_us || (no_leading_zero && (acc || overflow))) return bad_literal(vm, what, s);
  if (overflow || acc > (neg ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX)) {
    char *digits = xmalloc((size_t)(end - start) + 1);
    size_t k = 0;
    for (const char *q = start; q < end; q++) {
      if (*q != '_') digits[k++] = *q;
    }
    Value big = big_from_digits(digits, k, b, neg);
    free(digits);
    return big;
  }
  return val_int(neg ? (int64_t)(0 - acc) : (int64_t)acc);
}

Value float_from_str(VM *vm, Str *s) {
  const char *p = s->data;
  const char *end = p + s->len;
  while (p < end && isspace((unsigned char)*p)) p++;
  while (end > p && isspace((unsigned char)end[-1])) end--;
  size_t n = (size_t)(end - p);
  if (n == 0 || n > 400) return bad_literal(vm, "could not convert string to float", s);
  char buf[420];
  size_t k = 0;
  for (size_t i = 0; i < n; i++) {
    if (p[i] == '_') {
      bool ok = i > 0 && i + 1 < n && isdigit((unsigned char)p[i - 1]) && isdigit((unsigned char)p[i + 1]);
      if (!ok) return bad_literal(vm, "could not convert string to float", s);
      continue;
    }
    if (p[i] == 'x' || p[i] == 'X' || p[i] == 'p' || p[i] == 'P') return bad_literal(vm, "could not convert string to float", s);
    buf[k++] = p[i];
  }
  buf[k] = '\0';
  char *stop;
  double d = strtod(buf, &stop);
  if (*stop != '\0' || stop == buf) return bad_literal(vm, "could not convert string to float", s);
  return val_float(d);
}

/* ---- int ---- */

static Value int_new_impl(VM *vm, const CallArgs *a, Value x);

/* int(b'12') parses bytes like a str; everything else goes straight to int_new_impl. */
static Value int_new_fn(VM *vm, const CallArgs *a) {
  if (a->npos >= 2 && val_is_bytes_like(a->pos[1])) {
    Bytes *b = as_bytes(a->pos[1]);
    Value s = str_new((const char *)b->data, b->len);
    Value r = int_new_impl(vm, a, s);
    val_decref(s);
    return r;
  }
  return int_new_impl(vm, a, a->npos >= 2 ? a->pos[1] : VAL_NONE);
}

static Value int_new_impl(VM *vm, const CallArgs *a, Value x) {
  size_t n = a->npos - 1;
  Value basev = args_get(a, 2, "base");
  if (n == 0) return val_int(0);
  int64_t base = 10;
  bool has_base = !val_is_err(basev);
  if (has_base) {
    if (!val_is_str(x)) return vm_raise(vm, EXC_TypeError, "int() can't convert non-string with explicit base");
    if (val_as_index(vm, basev, &base) < 0) return VAL_ERR;
    if (base != 0 && (base < 2 || base > 36)) return vm_raise(vm, EXC_ValueError, "int() base must be >= 2 and <= 36, or 0");
  }
  if (x.tag == V_INT || x.tag == V_BOOL) return val_int(x.u.i);
  if (val_is_obj(x, K_BIGINT)) return val_incref(x);
  if (x.tag == V_FLOAT) {
    if (isnan(x.u.d)) return vm_raise(vm, EXC_ValueError, "cannot convert float NaN to integer");
    if (isinf(x.u.d)) return vm_raise(vm, EXC_OverflowError, "cannot convert float infinity to integer");
    if (x.u.d >= 9.2233720368547758e18 || x.u.d <= -9.2233720368547758e18) {
      return big_from_double(x.u.d);
    }
    return val_int((int64_t)x.u.d);
  }
  if (val_is_str(x)) return int_from_str(vm, as_str(x), (int)base);
  if (val_is_obj(x, K_INSTANCE)) {
    Value m = class_lookup_cstr(((Instance *)x.u.o)->cls, "__int__");
    if (!val_is_err(m)) return vm_call1(vm, m, x);
  }
  return vm_raise(vm, EXC_TypeError, "int() argument must be a string or a real number, not '%s'", val_type_name(vm, x));
}

static Value num_conjugate(VM *vm, const CallArgs *a) {
  static const char *const kw_num_conjugate[] = {NULL};
  if (method_args(vm, a, "conjugate", 0, kw_num_conjugate, 0) < 0) return VAL_ERR;
  if (args_count(vm, a, "conjugate", 1, 1) < 0) return VAL_ERR;
  Value v = a->pos[0];
  return v.tag == V_BOOL ? val_int(v.u.i) : val_incref(v);
}

static Value i_bit_length(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "bit_length")) return VAL_ERR;
  (void)vm;
  if (val_is_obj(a->pos[0], K_BIGINT)) return val_int(big_bit_length(a->pos[0]));
  int64_t v = a->pos[0].u.i;
  uint64_t m = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
  int64_t n = 0;
  while (m) {
    n++;
    m >>= 1;
  }
  return val_int(n);
}


/* ---- int.to_bytes / int.from_bytes ---- */

/* Picks "byteorder" and "signed" (and "length" when want_len) from positional and keyword arguments. */
static int bytes_args(VM *vm, const CallArgs *a, const char *fname, size_t first, bool want_len, int64_t *length,
                      bool *little, bool *is_signed) {
  Value pos[3] = {VAL_NONE, VAL_NONE, VAL_NONE};
  bool have[3] = {false, false, false};
  size_t maxpos = want_len ? 2 : 1;
  if (a->npos - first > maxpos) {
    vm_raise(vm, EXC_TypeError, "%s() takes at most %zu positional arguments (%zu given)", fname, maxpos,
             a->npos - first);
    return -1;
  }
  for (size_t i = first; i < a->npos; i++) {
    pos[i - first] = a->pos[i];
    have[i - first] = true;
  }
  size_t bo = want_len ? 1 : 0;
  Value sg = VAL_NONE;
  bool have_sg = false;
  for (size_t k = 0; k < a->nkw; k++) {
    const char *n = a->kwn[k]->data;
    if (want_len && strcmp(n, "length") == 0 && !have[0]) {
      pos[0] = a->kwv[k], have[0] = true;
    } else if (strcmp(n, "byteorder") == 0 && !have[bo]) {
      pos[bo] = a->kwv[k], have[bo] = true;
    } else if (strcmp(n, "signed") == 0) {
      sg = a->kwv[k], have_sg = true;
    } else {
      vm_raise(vm, EXC_TypeError, "%s() got an unexpected keyword argument '%s'", fname, n);
      return -1;
    }
  }
  *length = 1;
  if (want_len && have[0]) {
    if (pos[0].tag != V_INT) {
      vm_raise(vm, EXC_TypeError, "'%s' object cannot be interpreted as an integer", val_type_name(vm, pos[0]));
      return -1;
    }
    *length = pos[0].u.i;
    if (*length < 0) {
      vm_raise(vm, EXC_ValueError, "length argument must be non-negative%s", "");
      return -1;
    }
  }
  *little = false;
  if (have[bo]) {
    if (!val_is_str(pos[bo])) {
      vm_raise(vm, EXC_TypeError, "%s() argument 'byteorder' must be str, not %s", fname, val_type_name(vm, pos[bo]));
      return -1;
    }
    const char *bs = as_str(pos[bo])->data;
    if (strcmp(bs, "little") == 0) *little = true;
    else if (strcmp(bs, "big") != 0) {
      vm_raise(vm, EXC_ValueError, "byteorder must be either 'little' or 'big'%s", "");
      return -1;
    }
  }
  *is_signed = have_sg && val_truthy(vm, sg) > 0;
  return 0;
}

static Value i_to_bytes(VM *vm, const CallArgs *a) {
  int64_t length;
  bool little, sgn;
  if (bytes_args(vm, a, "to_bytes", 1, true, &length, &little, &sgn) < 0) return VAL_ERR;
  Value v = a->pos[0];
  /* magnitude as little-endian bytes */
  unsigned char tmp[8];
  unsigned char *mag;
  size_t mlen;
  bool neg;
  char *digits = NULL;
  if (val_is_obj(v, K_BIGINT)) {
    size_t dl;
    digits = big_digits(v, 16, false, &neg, &dl);
    mlen = (dl + 1) / 2;
    mag = xcalloc(mlen ? mlen : 1);
    for (size_t i = 0; i < dl; i++) {
      char c = digits[dl - 1 - i];
      unsigned d = (unsigned)(c <= '9' ? c - '0' : c - 'a' + 10);
      mag[i / 2] = (unsigned char)(mag[i / 2] | (i % 2 ? d << 4 : d));
    }
    free(digits);
  } else {
    int64_t x = v.u.i;
    neg = x < 0;
    uint64_t m = neg ? (uint64_t)0 - (uint64_t)x : (uint64_t)x;
    for (int i = 0; i < 8; i++) tmp[i] = (unsigned char)(m >> (8 * i));
    mag = tmp;
    mlen = 8;
  }
  while (mlen > 0 && mag[mlen - 1] == 0) mlen--;
  Value out = VAL_ERR;
  size_t L = (size_t)length;
  if (length > 0 && !mem_check(vm, 2 * L)) goto done;
  if (neg && !sgn) {
    vm_raise(vm, EXC_OverflowError, "can't convert negative int to unsigned%s", "");
    goto done;
  }
  /* range check: unsigned needs mlen <= L; signed needs magnitude < 2^(8L-1) (or == for negatives) */
  bool too_big = mlen > L;
  if (!too_big && sgn) {
    if (L == 0) too_big = mlen > 0;
    else if (mlen == L) {
      unsigned top = mag[L - 1];
      if (top > 0x80) too_big = true;
      else if (top == 0x80) {
        bool rest = false;
        for (size_t i = 0; i + 1 < L; i++) rest = rest || mag[i];
        too_big = !neg || rest;
      }
    }
  }
  if (too_big) {
    vm_raise(vm, EXC_OverflowError, "int too big to convert%s", "");
    goto done;
  }
  {
    unsigned char *le = xcalloc(L ? L : 1);
    memcpy(le, mag, mlen);
    if (neg) {  /* two's complement */
      unsigned carry = 1;
      for (size_t i = 0; i < L; i++) {
        unsigned x = (unsigned)(unsigned char)~le[i] + carry;
        le[i] = (unsigned char)x;
        carry = x >> 8;
      }
    }
    if (!little)
      for (size_t i = 0; i < L / 2; i++) {
        unsigned char t = le[i];
        le[i] = le[L - 1 - i];
        le[L - 1 - i] = t;
      }
    out = bytes_new(le, L, false);
    free(le);
  }
done:
  if (mag != tmp) free(mag);
  return out;
}

static Value i_from_bytes(VM *vm, const CallArgs *a) {  /* classmethod: pos[0] is the class */
  int64_t dummy;
  bool little, sgn;
  if (a->npos < 2) return vm_raise(vm, EXC_TypeError, "from_bytes() missing required argument 'bytes' (pos 1)%s", "");
  if (bytes_args(vm, a, "from_bytes", 2, false, &dummy, &little, &sgn) < 0) return VAL_ERR;
  Value src = a->pos[1];
  if (!val_is_bytes_like(src)) {
    return vm_raise(vm, EXC_TypeError, "cannot convert '%s' object to bytes", val_type_name(vm, src));
  }
  Bytes *b = as_bytes(src);
  size_t n = b->len;
  unsigned char *be = xcalloc(n ? n : 1);
  for (size_t i = 0; i < n; i++) be[i] = little ? b->data[n - 1 - i] : b->data[i];
  bool neg = sgn && n > 0 && (be[0] & 0x80);
  if (neg) {
    unsigned carry = 1;
    for (size_t i = n; i-- > 0;) {
      unsigned x = (unsigned)(unsigned char)~be[i] + carry;
      be[i] = (unsigned char)x;
      carry = x >> 8;
    }
  }
  char *hex = xcalloc(2 * n + 2);
  static const char H[] = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) {
    hex[2 * i] = H[be[i] >> 4];
    hex[2 * i + 1] = H[be[i] & 15];
  }
  Value out = n == 0 ? val_int(0) : big_from_digits(hex, 2 * n, 16, neg);
  free(hex);
  free(be);
  return out;
}

/* ---- float ---- */

static Value float_new_fn(VM *vm, const CallArgs *a) {
  if (a->npos == 1) return val_float(0.0);
  Value x = a->pos[1];
  if (val_is_bytes_like(x)) {
    Bytes *b = as_bytes(x);
    Value sv = str_new((const char *)b->data, b->len);
    Value r = float_from_str(vm, as_str(sv));
    val_decref(sv);
    return r;
  }
  if (x.tag == V_FLOAT) return x;
  if (x.tag == V_INT || x.tag == V_BOOL) return val_float((double)x.u.i);
  if (val_is_obj(x, K_BIGINT)) {
    double d;
    return big_to_double(vm, x, &d) < 0 ? VAL_ERR : val_float(d);
  }
  if (val_is_str(x)) return float_from_str(vm, as_str(x));
  if (val_is_obj(x, K_INSTANCE)) {
    Value m = class_lookup_cstr(((Instance *)x.u.o)->cls, "__float__");
    if (!val_is_err(m)) return vm_call1(vm, m, x);
  }
  return vm_raise(vm, EXC_TypeError, "float() argument must be a string or a real number, not '%s'", val_type_name(vm, x));
}

static Value f_is_integer(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "is_integer")) return VAL_ERR;
  (void)vm;
  double d = a->pos[0].u.d;
  return val_bool(isfinite(d) && d == floor(d));
}

/* float.as_integer_ratio(): exact (numerator, denominator) in lowest terms; denominator is a power of two */
static Value f_as_integer_ratio(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "as_integer_ratio")) return VAL_ERR;
  double d = a->pos[0].u.d;
  if (isnan(d)) return vm_raise(vm, EXC_ValueError, "cannot convert NaN to integer ratio%s", "");
  if (isinf(d)) return vm_raise(vm, EXC_OverflowError, "cannot convert Infinity to integer ratio%s", "");
  int e;
  double m = frexp(d, &e);
  int64_t num = (int64_t)ldexp(m, 53);  /* exact: m has at most 53 significant bits */
  e -= 53;
  while (num != 0 && (num & 1) == 0 && e < 0) {
    num /= 2;
    e++;
  }
  if (num == 0) e = 0;
  Value n = val_int(num), one = val_int(1), sh = val_int(e < 0 ? -e : e);
  Value den, numv;
  if (e >= 0) {
    numv = val_binop(vm, B_LSHIFT, n, sh, false);
    den = one;
  } else {
    numv = n;
    den = val_binop(vm, B_LSHIFT, one, sh, false);
  }
  if (val_is_err(numv) || val_is_err(den)) return VAL_ERR;
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = numv;
  as_tuple(t)->items[1] = den;
  return t;
}

static Value i_as_integer_ratio(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "as_integer_ratio")) return VAL_ERR;
  (void)vm;
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = val_incref(a->pos[0]);
  as_tuple(t)->items[1] = val_int(1);
  return t;
}

static Value bool_new_fn(VM *vm, const CallArgs *a) {
  if (a->npos == 1) return val_bool(false);
  int t = val_truthy(vm, a->pos[1]);
  return t < 0 ? VAL_ERR : val_bool(t != 0);
}

static Value none_new_fn(VM *vm, const CallArgs *a) {
  (void)a;
  return vm_raise(vm, EXC_TypeError, "cannot create 'NoneType' instances");
}

static Value f_hex(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "hex")) return VAL_ERR;
  if (a->pos[0].tag != V_FLOAT) return vm_raise(vm, EXC_TypeError, "descriptor 'hex' requires a float%s", "");
  double x = a->pos[0].u.d;
  if (isnan(x) || isinf(x)) return val_str(vm, a->pos[0]);
  char buf[48];
  const char *sign = signbit(x) ? "-" : "";
  if (x == 0) {
    snprintf(buf, sizeof buf, "%s0x0.0p+0", sign);
  } else {
    int e;
    double m = frexp(fabs(x), &e);
    int shift = 1 - (e < -1021 ? -1021 - e : 0);  /* 1 leading bit, fewer for subnormals */
    m = ldexp(m, shift);
    e -= shift;
    uint64_t frac = (uint64_t)ldexp(m - floor(m), 52);
    snprintf(buf, sizeof buf, "%s0x%d.%013llxp%+d", sign, (int)m, (unsigned long long)frac, e);
  }
  return str_from_cstr(buf);
}

void types_num_init(VM *vm) {
  static const MethodDef int_defs[] = {{"bit_length", i_bit_length}, {"conjugate", num_conjugate}, {"to_bytes", i_to_bytes}, {"from_bytes", i_from_bytes}, {"as_integer_ratio", i_as_integer_ratio}, {"__new__", int_new_fn}};
  static const MethodDef float_defs[] = {{"is_integer", f_is_integer}, {"conjugate", num_conjugate}, {"as_integer_ratio", f_as_integer_ratio}, {"__new__", float_new_fn}, {"hex", f_hex}};
  static const MethodDef bool_defs[] = {{"__new__", bool_new_fn}};
  static const MethodDef none_defs[] = {{"__new__", none_new_fn}};
  register_methods(vm, vm->int_class, int_defs, sizeof int_defs / sizeof *int_defs);
  register_classmethod(vm, vm->int_class, "from_bytes");
  register_methods(vm, vm->float_class, float_defs, sizeof float_defs / sizeof *float_defs);
  register_methods(vm, vm->bool_class, bool_defs, sizeof bool_defs / sizeof *bool_defs);
  register_methods(vm, vm->none_class, none_defs, sizeof none_defs / sizeof *none_defs);
}
