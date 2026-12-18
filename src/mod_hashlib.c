/* mod_hashlib.c - _hashlib: one-shot digests, HMAC and PBKDF2 for lib/hashlib.cpi and lib/hmac.cpi. */
#include <stdlib.h>
#include <string.h>

#include "bytes.h"
#include "hashes.h"
#include "types.h"
#include "vm_internal.h"

static const HashInfo *find_algo(VM *vm, Value name) {
  if (!val_is_str(name)) {
    vm_raise(vm, EXC_TypeError, "name must be a str, not %s", val_type_name(vm, name));
    return NULL;
  }
  const HashInfo *h = hash_find(as_str(name)->data);
  if (!h) vm_raise(vm, EXC_ValueError, "unsupported hash type %s", as_str(name)->data);
  return h;
}

static int get_data(VM *vm, Value v, const uint8_t **p, size_t *n) {
  if (val_is_str(v)) {
    vm_raise(vm, EXC_TypeError, "Strings must be encoded before hashing%s", "");
    return -1;
  }
  if (!val_is_bytes_like(v)) {
    vm_raise(vm, EXC_TypeError, "object supporting the buffer API required%s", "");
    return -1;
  }
  *p = as_bytes(v)->data;
  *n = as_bytes(v)->len;
  return 0;
}

/* digest(name, data, outlen=0, key=b"", salt=b"", person=b"") */
static Value h_digest(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "digest", 2, 6) < 0) return VAL_ERR;
  const HashInfo *h = find_algo(vm, a->pos[0]);
  if (!h) return VAL_ERR;
  const uint8_t *d;
  size_t n;
  if (get_data(vm, a->pos[1], &d, &n) < 0) return VAL_ERR;
  HashParams p = {0};
  if (a->npos > 2) {
    if (a->pos[2].tag != V_INT || a->pos[2].u.i < 0 || a->pos[2].u.i > (1 << 28)) {
      return vm_raise(vm, EXC_ValueError, "invalid digest length%s", "");
    }
    p.out_len = (size_t)a->pos[2].u.i;
  }
  if (a->npos > 3 && get_data(vm, a->pos[3], &p.key, &p.key_len) < 0) return VAL_ERR;
  if (a->npos > 4 && get_data(vm, a->pos[4], &p.salt, &p.salt_len) < 0) return VAL_ERR;
  if (a->npos > 5 && get_data(vm, a->pos[5], &p.person, &p.person_len) < 0) return VAL_ERR;
  size_t cap = p.out_len > HASH_MAX_DIGEST ? p.out_len : HASH_MAX_DIGEST;
  uint8_t *out = malloc(cap);
  if (!out) abort();
  size_t got = hash_digest(h, d, n, &p, out);
  Value r;
  if (got == 0) r = vm_raise(vm, EXC_ValueError, "invalid hash parameters%s", "");
  else r = bytes_new(out, got, false);
  free(out);
  return r;
}

/* info(name) -> (block_size, digest_size) or None */
static Value h_info(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "info", 1, 1) < 0) return VAL_ERR;
  if (!val_is_str(a->pos[0])) return VAL_NONE;
  const HashInfo *h = hash_find(as_str(a->pos[0])->data);
  if (!h) return VAL_NONE;
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = val_int((int64_t)h->block_size);
  as_tuple(t)->items[1] = val_int((int64_t)h->digest_size);
  return t;
}

static const HashInfo *fixed_algo(VM *vm, Value name) {
  const HashInfo *h = find_algo(vm, name);
  if (h && h->digest_size == 0) {
    vm_raise(vm, EXC_ValueError, "unsupported hash type %s", h->name);
    return NULL;
  }
  return h;
}

/* hmac(name, key, msg) -> bytes */
static Value h_hmac(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "hmac", 3, 3) < 0) return VAL_ERR;
  const HashInfo *h = fixed_algo(vm, a->pos[0]);
  if (!h) return VAL_ERR;
  const uint8_t *k, *m;
  size_t kn, mn;
  if (get_data(vm, a->pos[1], &k, &kn) < 0 || get_data(vm, a->pos[2], &m, &mn) < 0) return VAL_ERR;
  uint8_t out[HASH_MAX_DIGEST];
  hash_hmac(h, k, kn, m, mn, out);
  return bytes_new(out, h->digest_size, false);
}

/* pbkdf2_hmac(name, password, salt, iterations, dklen=None) */
static Value h_pbkdf2(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "pbkdf2_hmac", 4, 5) < 0) return VAL_ERR;
  const HashInfo *h = fixed_algo(vm, a->pos[0]);
  if (!h) return VAL_ERR;
  const uint8_t *pw, *salt;
  size_t pn, sn;
  if (get_data(vm, a->pos[1], &pw, &pn) < 0 || get_data(vm, a->pos[2], &salt, &sn) < 0) return VAL_ERR;
  if (a->pos[3].tag != V_INT) {
    return vm_raise(vm, EXC_TypeError, "'%s' object cannot be interpreted as an integer", val_type_name(vm, a->pos[3]));
  }
  if (a->pos[3].u.i < 1) return vm_raise(vm, EXC_ValueError, "iteration value must be greater than 0.%s", "");
  int64_t dk = (int64_t)h->digest_size;
  if (a->npos > 4 && !val_is_none(a->pos[4])) {
    if (a->pos[4].tag != V_INT) {
      return vm_raise(vm, EXC_TypeError, "'%s' object cannot be interpreted as an integer", val_type_name(vm, a->pos[4]));
    }
    dk = a->pos[4].u.i;
    if (dk < 1) return vm_raise(vm, EXC_ValueError, "key length must be greater than 0.%s", "");
  }
  uint8_t *out = malloc((size_t)dk);
  if (!out) abort();
  hash_pbkdf2(h, pw, pn, salt, sn, (uint64_t)a->pos[3].u.i, out, (size_t)dk);
  Value r = bytes_new(out, (size_t)dk, false);
  free(out);
  return r;
}

Value mod_hashlib_init(VM *vm) {
  Value m = mod_create(vm, "_hashlib");
  mod_def(vm, m, "digest", h_digest);
  mod_def(vm, m, "info", h_info);
  mod_def(vm, m, "hmac", h_hmac);
  mod_def(vm, m, "pbkdf2_hmac", h_pbkdf2);
  return m;
}
