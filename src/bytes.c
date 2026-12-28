/* bytes.c - the bytes and bytearray objects: storage, comparison, repr, indexing and iteration. */
#include <stdlib.h>
#include <string.h>

#include "buf.h"
#include "bytes.h"
#include "vm.h"

/* ---- storage ---- */

Value bytes_new(const void *data, size_t len, bool mutable_) {
  Bytes *b = obj_alloc(sizeof(Bytes), mutable_ ? K_BYTEARRAY : K_BYTES);
  b->data = xcalloc(len + 1);
  if (data) memcpy(b->data, data, len);
  b->len = b->cap = len;
  return val_obj(b);
}

void bytes_splice(Bytes *b, size_t at, size_t del, const unsigned char *ins, size_t n) {
  size_t tail = b->len - at - del;
  size_t nl = b->len - del + n;
  if (nl > b->cap) {
    size_t cap = b->cap ? b->cap : 8;
    while (cap < nl) cap *= 2;
    b->data = xrealloc(b->data, cap + 1);
    b->cap = cap;
  }
  memmove(b->data + at + n, b->data + at + del, tail);
  if (n) memcpy(b->data + at, ins, n);
  b->len = nl;
  b->data[nl] = 0;
}

/* ---- hash, comparison ---- */

int64_t bytes_hash(Bytes *b) {
  if (!b->hashed) {
    uint64_t h = 0x9e3779b97f4a7c15ULL;
    for (size_t i = 0; i < b->len; i++) {
      h ^= b->data[i];
      h *= 1099511628211ULL;
    }
    int64_t r = (int64_t)h;
    b->hash = r == -1 ? -2 : r;
    b->hashed = 1;
  }
  return b->hash;
}

int bytes_cmp(const Bytes *a, const Bytes *b) {
  size_t n = a->len < b->len ? a->len : b->len;
  int c = n ? memcmp(a->data, b->data, n) : 0;
  if (c) return c < 0 ? -1 : 1;
  return a->len < b->len ? -1 : (a->len > b->len ? 1 : 0);
}

/* ---- repr ---- */

Value bytes_repr(const Bytes *b) {
  bool sq = false, dq = false;
  for (size_t i = 0; i < b->len; i++) {
    if (b->data[i] == '\'') sq = true;
    if (b->data[i] == '"') dq = true;
  }
  char q = sq && !dq ? '"' : '\'';
  Buf out = {0};
  if (b->base.kind == K_BYTEARRAY) {
    Sub *sb = obj_sub(val_obj((Obj *)b));
    buf_cstr(&out, sb && sb->cls ? sb->cls->name->data : "bytearray");
    buf_putc(&out, '(');
  }
  buf_putc(&out, 'b');
  buf_putc(&out, q);
  for (size_t i = 0; i < b->len; i++) {
    unsigned char c = b->data[i];
    if (c == (unsigned char)q || c == '\\') {
      buf_putc(&out, '\\');
      buf_putc(&out, (char)c);
    } else if (c == '\t') {
      buf_cstr(&out, "\\t");
    } else if (c == '\n') {
      buf_cstr(&out, "\\n");
    } else if (c == '\r') {
      buf_cstr(&out, "\\r");
    } else if (c < 0x20 || c >= 0x7f) {
      buf_printf(&out, "\\x%02x", c);
    } else {
      buf_putc(&out, (char)c);
    }
  }
  buf_putc(&out, q);
  if (b->base.kind == K_BYTEARRAY) buf_putc(&out, ')');
  return buf_to_str(&out);
}

/* ---- arithmetic ---- */

Value bytes_concat(VM *vm, Value a, Value b) {
  Bytes *x = as_bytes(a), *y = as_bytes(b);
  if (!mem_check(vm, x->len + y->len)) return VAL_ERR;
  Value out = bytes_new(NULL, x->len + y->len, x->base.kind == K_BYTEARRAY);
  memcpy(as_bytes(out)->data, x->data, x->len);
  memcpy(as_bytes(out)->data + x->len, y->data, y->len);
  return out;
}

Value bytes_repeat(VM *vm, Value a, int64_t n) {
  Bytes *x = as_bytes(a);
  bool mut = x->base.kind == K_BYTEARRAY;
  if (n <= 0 || x->len == 0) return bytes_new(NULL, 0, mut);
  if ((uint64_t)n > (SIZE_MAX / 4) / x->len) return vm_raise(vm, EXC_OverflowError, "repeated bytes are too long");
  if (!mem_check(vm, x->len * (size_t)n)) return VAL_ERR;
  Value out = bytes_new(NULL, x->len * (size_t)n, mut);
  for (int64_t k = 0; k < n; k++) memcpy(as_bytes(out)->data + (size_t)k * x->len, x->data, x->len);
  return out;
}

void bytes_iadd(Value a, Value b) {
  Bytes *y = as_bytes(b);
  unsigned char *copy = xmalloc(y->len + 1);  /* b may be a */
  memcpy(copy, y->data, y->len);
  bytes_splice(as_bytes(a), as_bytes(a)->len, 0, copy, y->len);
  free(copy);
}

/* ---- collecting bytes from arbitrary values ---- */

int bytes_collect(VM *vm, Value src, Buf *out) {
  if (val_is_bytes_like(src)) {
    buf_add(out, (const char *)as_bytes(src)->data, as_bytes(src)->len);
    return 0;
  }
  if (src.tag != V_OBJ || val_is_str(src)) {
    vm_raise(vm, EXC_TypeError, "can assign only bytes, buffers, or iterables of ints in range(0, 256)");
    return -1;
  }
  Value it = val_iter(vm, src);
  if (val_is_err(it)) return -1;
  for (;;) {
    Value x = val_next(vm, it);
    if (val_is_err(x)) break;
    if (!(x.tag == V_INT || x.tag == V_BOOL)) {
      vm_raise(vm, EXC_TypeError, "'%s' object cannot be interpreted as an integer", val_type_name(vm, x));
      val_decref(x);
      val_decref(it);
      return -1;
    }
    int64_t v = x.u.i;
    if (v < 0 || v > 255) {
      vm_raise(vm, EXC_ValueError, "bytes must be in range(0, 256)");
      val_decref(it);
      return -1;
    }
    buf_putc(out, (char)v);
  }
  val_decref(it);
  return val_is_err(vm->exc) ? 0 : -1;
}

/* ---- indexing ---- */

int bytes_byte_arg(VM *vm, Value v, int64_t *out) {
  if (val_as_index(vm, v, out) < 0) return -1;
  if (*out < 0 || *out > 255) {
    vm_raise(vm, EXC_ValueError, "byte must be in range(0, 256)");
    return -1;
  }
  return 0;
}

Value bytes_getitem(VM *vm, Value obj, Value key) {
  Bytes *b = as_bytes(obj);
  bool mut = b->base.kind == K_BYTEARRAY;
  int64_t n = (int64_t)b->len;
  if (key.tag == V_INT || key.tag == V_BOOL) {
    int64_t i = key.u.i < 0 ? key.u.i + n : key.u.i;
    if (i < 0 || i >= n) return vm_raise(vm, EXC_IndexError, mut ? "bytearray index out of range" : "index out of range");
    return val_int(b->data[i]);
  }
  if (val_is_obj(key, K_SLICE)) {
    int64_t a, e, st, cnt;
    if (slice_resolve_live(vm, (Slice *)key.u.o, &b->len, &a, &e, &st, &cnt) < 0) return VAL_ERR;
    Value out = bytes_new(NULL, (size_t)cnt, mut);
    for (int64_t k = 0; k < cnt; k++) as_bytes(out)->data[k] = b->data[a + k * st];
    return out;
  }
  return vm_raise(vm, EXC_TypeError, "%s indices must be integers or slices, not %s", mut ? "bytearray" : "byte",
                  val_type_name(vm, key));
}

int bytes_setitem(VM *vm, Value obj, Value key, Value v) {
  Bytes *b = as_bytes(obj);
  int64_t n = (int64_t)b->len;
  if (key.tag == V_INT || key.tag == V_BOOL) {
    int64_t i = key.u.i < 0 ? key.u.i + n : key.u.i;
    if (i < 0 || i >= n) {
      vm_raise(vm, EXC_IndexError, "bytearray index out of range");
      return -1;
    }
    int64_t x;
    if (bytes_byte_arg(vm, v, &x) < 0) return -1;
    if (i >= (int64_t)b->len) {
      vm_raise(vm, EXC_IndexError, "bytearray index out of range");
      return -1;
    }
    b->data[i] = (unsigned char)x;
    return 0;
  }
  if (val_is_obj(key, K_SLICE)) {
    int64_t a, e, st, cnt;
    Buf src = {0};
    if (bytes_collect(vm, v, &src) < 0 ||  /* a generator may resize b: resolve the slice afterwards */
        slice_resolve_live(vm, (Slice *)key.u.o, &b->len, &a, &e, &st, &cnt) < 0) {
      buf_free(&src);
      return -1;
    }
    int rc = 0;
    if (st == 1) {
      bytes_splice(b, (size_t)a, (size_t)cnt, (const unsigned char *)src.p, src.len);
    } else if ((int64_t)src.len != cnt) {
      vm_raise(vm, EXC_ValueError, "attempt to assign bytes of size %zu to extended slice of size %lld", src.len,
               (long long)cnt);
      rc = -1;
    } else {
      for (int64_t k = 0; k < cnt; k++) b->data[a + k * st] = (unsigned char)src.p[k];
    }
    buf_free(&src);
    return rc;
  }
  vm_raise(vm, EXC_TypeError, "bytearray indices must be integers or slices, not %s", val_type_name(vm, key));
  return -1;
}

int bytes_delitem(VM *vm, Value obj, Value key) {
  Bytes *b = as_bytes(obj);
  int64_t n = (int64_t)b->len;
  if (key.tag == V_INT || key.tag == V_BOOL) {
    int64_t i = key.u.i < 0 ? key.u.i + n : key.u.i;
    if (i < 0 || i >= n) {
      vm_raise(vm, EXC_IndexError, "bytearray index out of range");
      return -1;
    }
    bytes_splice(b, (size_t)i, 1, NULL, 0);
    return 0;
  }
  if (val_is_obj(key, K_SLICE)) {
    int64_t a, e, st, cnt;
    if (slice_resolve_live(vm, (Slice *)key.u.o, &b->len, &a, &e, &st, &cnt) < 0) return -1;
    n = (int64_t)b->len;
    if (cnt == 0) return 0;
    if (st == 1) {
      bytes_splice(b, (size_t)a, (size_t)cnt, NULL, 0);
      return 0;
    }
    bool *drop = xcalloc((size_t)n);
    for (int64_t k = 0; k < cnt; k++) drop[a + k * st] = true;
    size_t w = 0;
    for (size_t i = 0; i < b->len; i++) {
      if (!drop[i]) b->data[w++] = b->data[i];
    }
    free(drop);
    b->len = w;
    b->data[w] = 0;
    return 0;
  }
  vm_raise(vm, EXC_TypeError, "bytearray indices must be integers or slices, not %s", val_type_name(vm, key));
  return -1;
}

/* ---- membership and iteration ---- */

int bytes_contains(VM *vm, Value c, Value item) {
  Bytes *b = as_bytes(c);
  if (item.tag == V_INT || item.tag == V_BOOL) {
    int64_t x;
    if (bytes_byte_arg(vm, item, &x) < 0) return -1;
    return b->len && memchr(b->data, (int)x, b->len) != NULL;
  }
  if (!val_is_bytes_like(item)) {
    vm_raise(vm, EXC_TypeError, "a bytes-like object is required, not '%s'", val_type_name(vm, item));
    return -1;
  }
  Bytes *n = as_bytes(item);
  if (n->len == 0) return 1;
  for (size_t i = 0; i + n->len <= b->len; i++) {
    if (b->data[i] == n->data[0] && memcmp(b->data + i, n->data, n->len) == 0) return 1;
  }
  return 0;
}

static Value bytes_next(VM *vm, Iter *it) {
  (void)vm;
  Bytes *b = as_bytes(it->src);
  if ((size_t)it->pos >= b->len) return VAL_ERR;
  return val_int(b->data[it->pos++]);
}

Value bytes_iter(Value v) { return iter_new(bytes_next, v, VAL_NONE); }

bool bytes_iter_remaining(const Iter *it, int64_t *out) {
  if (it->next != bytes_next) return false;
  size_t len = as_bytes(it->src)->len;
  *out = (size_t)it->pos < len ? (int64_t)(len - (size_t)it->pos) : 0;
  return true;
}
