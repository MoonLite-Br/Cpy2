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
  if (b == 0) b = 10;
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
  if (prev_us) return bad_literal(vm, what, s);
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

static Value int_new_fn(VM *vm, const CallArgs *a) {
  size_t n = a->npos - 1;
  Value basev = args_get(a, 2, "base");
  if (n == 0) return val_int(0);
  Value x = a->pos[1];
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

static Value i_bit_length(VM *vm, const CallArgs *a) {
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

/* ---- float ---- */

static Value float_new_fn(VM *vm, const CallArgs *a) {
  if (a->npos == 1) return val_float(0.0);
  Value x = a->pos[1];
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
  (void)vm;
  double d = a->pos[0].u.d;
  return val_bool(isfinite(d) && d == floor(d));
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

void types_num_init(VM *vm) {
  static const MethodDef int_defs[] = {{"bit_length", i_bit_length}, {"__new__", int_new_fn}};
  static const MethodDef float_defs[] = {{"is_integer", f_is_integer}, {"__new__", float_new_fn}};
  static const MethodDef bool_defs[] = {{"__new__", bool_new_fn}};
  static const MethodDef none_defs[] = {{"__new__", none_new_fn}};
  register_methods(vm, vm->int_class, int_defs, sizeof int_defs / sizeof *int_defs);
  register_methods(vm, vm->float_class, float_defs, sizeof float_defs / sizeof *float_defs);
  register_methods(vm, vm->bool_class, bool_defs, sizeof bool_defs / sizeof *bool_defs);
  register_methods(vm, vm->none_class, none_defs, sizeof none_defs / sizeof *none_defs);
}
