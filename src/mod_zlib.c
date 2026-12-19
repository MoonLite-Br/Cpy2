/* mod_zlib.c - _zlib: checksums and raw DEFLATE primitives for lib/zlib.cpi. */
#include <stdlib.h>
#include <string.h>

#include "bigint.h"
#include "bytes.h"
#include "types.h"
#include "vm_internal.h"
#include "zcore.h"

static int data_arg(VM *vm, Value v, const uint8_t **p, size_t *n) {
  if (!val_is_bytes_like(v)) {
    vm_raise(vm, EXC_TypeError, "a bytes-like object is required, not '%s'", val_type_name(vm, v));
    return -1;
  }
  *p = as_bytes(v)->data;
  *n = as_bytes(v)->len;
  return 0;
}

static int int_arg(VM *vm, Value v, int64_t *out) {
  if (v.tag != V_INT && v.tag != V_BOOL) {
    vm_raise(vm, EXC_TypeError, "'%s' object cannot be interpreted as an integer", val_type_name(vm, v));
    return -1;
  }
  *out = v.u.i;
  return 0;
}

/* Reads an optional integer start value, reduced modulo 2**32 (negative and large values wrap like CPython). */
static int start_arg(VM *vm, const CallArgs *a, uint32_t dflt, uint32_t *out) {
  *out = dflt;
  if (a->npos < 2) return 0;
  Value v = a->pos[1];
  if (v.tag == V_INT || v.tag == V_BOOL) {
    *out = (uint32_t)(uint64_t)v.u.i;
    return 0;
  }
  if (val_is_obj(v, K_BIGINT)) {
    Value mask = val_int(0xffffffffLL);
    Value r = big_binop(vm, B_BITAND, v, mask);
    if (val_is_err(r)) return -1;
    *out = (uint32_t)r.u.i;
    val_decref(r);
    return 0;
  }
  vm_raise(vm, EXC_TypeError, "'%s' object cannot be interpreted as an integer", val_type_name(vm, v));
  return -1;
}

static Value z_crc32_fn(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "crc32", 1, 2) < 0) return VAL_ERR;
  const uint8_t *p;
  size_t n;
  uint32_t start;
  if (data_arg(vm, a->pos[0], &p, &n) < 0 || start_arg(vm, a, 0, &start) < 0) return VAL_ERR;
  return val_int((int64_t)z_crc32(start, p, n));
}

static Value z_adler32_fn(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "adler32", 1, 2) < 0) return VAL_ERR;
  const uint8_t *p;
  size_t n;
  uint32_t start;
  if (data_arg(vm, a->pos[0], &p, &n) < 0 || start_arg(vm, a, 1, &start) < 0) return VAL_ERR;
  return val_int((int64_t)z_adler32(start, p, n));
}

/* deflate_raw(data, level, wbits, mem_level, strategy, final) -> bytes */
static Value z_deflate_fn(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "deflate_raw", 6, 6) < 0) return VAL_ERR;
  const uint8_t *p;
  size_t n;
  int64_t v[5];
  if (data_arg(vm, a->pos[0], &p, &n) < 0) return VAL_ERR;
  for (int i = 0; i < 5; i++)
    if (int_arg(vm, a->pos[i + 1], &v[i]) < 0) return VAL_ERR;
  size_t outn;
  uint8_t *out = z_deflate_raw(p, n, (int)v[0], (int)v[1], (int)v[2], (int)v[3], v[4] != 0, &outn);
  Value r = bytes_new(out, outn, false);
  free(out);
  return r;
}

/* inflate(data, wbits) -> (status, output, bytes_used, message) */
static Value z_inflate_fn(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "inflate", 2, 2) < 0) return VAL_ERR;
  const uint8_t *p;
  size_t n;
  int64_t wbits;
  if (data_arg(vm, a->pos[0], &p, &n) < 0 || int_arg(vm, a->pos[1], &wbits) < 0) return VAL_ERR;
  uint8_t *out;
  size_t outn, used;
  const char *msg = "";
  ZInflateStatus st = z_inflate(p, n, (int)wbits, &out, &outn, &used, &msg);
  Value t = tuple_new(4);
  as_tuple(t)->items[0] = val_int((int64_t)st);
  as_tuple(t)->items[1] = bytes_new(out, outn, false);
  as_tuple(t)->items[2] = val_int((int64_t)used);
  as_tuple(t)->items[3] = str_from_cstr(msg);
  free(out);
  return t;
}

Value mod_zlib_init(VM *vm) {
  Value m = mod_create(vm, "_zlib");
  mod_def(vm, m, "crc32", z_crc32_fn);
  mod_def(vm, m, "adler32", z_adler32_fn);
  mod_def(vm, m, "deflate_raw", z_deflate_fn);
  mod_def(vm, m, "inflate", z_inflate_fn);
  return m;
}
