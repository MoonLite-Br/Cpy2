/* mod_fp.c - _fp: IEEE-754 binary16/32/64 packing used by struct. Bytes are little-endian. */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "types.h"
#include "vm_internal.h"

static uint16_t half_from_double(double d, bool *overflow) {
  union { double d; uint64_t u; } x = {d};
  uint16_t sign = (uint16_t)((x.u >> 48) & 0x8000u);
  if (isnan(d)) return (uint16_t)(sign | 0x7e00u);
  if (isinf(d)) return (uint16_t)(sign | 0x7c00u);
  double a = fabs(d);
  if (a == 0) return sign;
  int e;
  double m = frexp(a, &e);  /* a = m * 2^e, m in [0.5, 1) */
  int exp = e - 1;          /* a = 1.f * 2^exp */
  if (exp < -14) {          /* subnormal: units of 2^-24 */
    double q = nearbyint(ldexp(a, 24));
    return (uint16_t)(sign | (uint16_t)q);
  }
  double frac = nearbyint(ldexp(m * 2 - 1, 10));  /* 0..1024 */
  int ex = exp + 15;
  if (frac >= 1024) {
    frac = 0;
    ex++;
  }
  if (ex >= 31) {
    *overflow = true;
    return sign;
  }
  return (uint16_t)(sign | (uint16_t)(ex << 10) | (uint16_t)frac);
}

static double half_to_double(uint16_t h) {
  int ex = (h >> 10) & 31;
  double frac = h & 1023;
  double v;
  if (ex == 0) v = ldexp(frac, -24);
  else if (ex == 31) v = frac == 0 ? INFINITY : NAN;
  else v = ldexp(1 + frac / 1024, ex - 15);
  return (h & 0x8000u) ? -v : v;
}

/* pack(code, x) -> bytes: code is 'e', 'f' or 'd' */
static Value fp_pack(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "pack", 2, 2) < 0) return VAL_ERR;
  const char *code = as_str(a->pos[0])->data;
  double d;
  if (val_as_double(vm, a->pos[1], &d) < 0) return VAL_ERR;
  unsigned char out[8];
  if (code[0] == 'd') {
    memcpy(out, &d, 8);
    return bytes_new(out, 8, false);
  }
  if (code[0] == 'f') {
    float f = (float)d;
    if (isinf(f) && !isinf(d)) return vm_raise(vm, EXC_OverflowError, "float too large to pack with f format%s", "");
    memcpy(out, &f, 4);
    return bytes_new(out, 4, false);
  }
  bool ov = false;
  uint16_t h = half_from_double(d, &ov);
  if (ov) return vm_raise(vm, EXC_OverflowError, "float too large to pack with e format%s", "");
  out[0] = (unsigned char)h;
  out[1] = (unsigned char)(h >> 8);
  return bytes_new(out, 2, false);
}

static Value fp_unpack(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "unpack", 2, 2) < 0) return VAL_ERR;
  const char *code = as_str(a->pos[0])->data;
  Bytes *b = as_bytes(a->pos[1]);
  if (code[0] == 'd') {
    double d;
    memcpy(&d, b->data, 8);
    return val_float(d);
  }
  if (code[0] == 'f') {
    float f;
    memcpy(&f, b->data, 4);
    return val_float((double)f);
  }
  return val_float(half_to_double((uint16_t)(b->data[0] | (b->data[1] << 8))));
}

Value mod_fp_init(VM *vm) {
  Value m = mod_create(vm, "_fp");
  mod_def(vm, m, "pack", fp_pack);
  mod_def(vm, m, "unpack", fp_unpack);
  return m;
}
