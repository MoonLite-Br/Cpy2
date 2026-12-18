/* mod_re.c - the _re module: bindings of the regex engine. lib/re.cpi builds the public re API on top of it. */
#include <stdlib.h>
#include <string.h>

#include "regex.h"
#include "types.h"
#include "vm_internal.h"

typedef struct Compiled {
  Iter it;
  Regex *re;
  Value pattern;  /* str or bytes, owned */
  bool is_bytes;
  Value subject;  /* the object whose code points are cached in cps (owned), or None */
  uint32_t *cps;
  size_t ncps;
} Compiled;

/* Decodes UTF-8 (already validated) into code points. */
static uint32_t *decode_utf8(const Str *s, size_t *n) {
  uint32_t *out = xmalloc((s->nchars + 1) * sizeof *out);
  size_t k = 0;
  const unsigned char *p = (const unsigned char *)s->data, *end = p + s->len;
  while (p < end) {
    uint32_t c = *p;
    if (c < 0x80) {
      p += 1;
    } else if (c < 0xE0) {
      c = ((c & 0x1F) << 6) | (p[1] & 0x3F);
      p += 2;
    } else if (c < 0xF0) {
      c = ((c & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
      p += 3;
    } else {
      c = ((c & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) | ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
      p += 4;
    }
    out[k++] = c;
  }
  *n = k;
  return out;
}

static uint32_t *widen_bytes(const Bytes *b, size_t *n) {
  uint32_t *out = xmalloc((b->len + 1) * sizeof *out);
  for (size_t i = 0; i < b->len; i++) out[i] = (unsigned char)b->data[i];
  *n = b->len;
  return out;
}

static void compiled_fin(Iter *it) {
  Compiled *c = (Compiled *)it;
  re_free(c->re);
  val_decref(c->pattern);
  val_decref(c->subject);
  free(c->cps);
}

static Value no_next(VM *vm, Iter *it) {
  (void)it;
  return vm_raise(vm, EXC_TypeError, "'re.Pattern' object is not an iterator%s", "");
}

static Value compiled_getattr(VM *vm, Iter *it, Str *name) {
  (void)vm;
  Compiled *c = (Compiled *)it;
  if (strcmp(name->data, "pattern") == 0) return val_incref(c->pattern);
  if (strcmp(name->data, "flags") == 0) return val_int(re_flags(c->re));
  if (strcmp(name->data, "groups") == 0) return val_int(re_groups(c->re));
  if (strcmp(name->data, "groupindex") == 0) {
    Value d = dict_new();
    for (int g = 1; g <= re_groups(c->re); g++) {
      const char *nm = re_group_name(c->re, g);
      if (!nm) continue;
      Value k = str_from_cstr(nm);
      dict_set_str(as_dict(d), as_str(k), val_int(g));
      val_decref(k);
    }
    return d;
  }
  return VAL_ERR;
}

/* _re.compile(pattern, flags) -> _Compiled, or (message, position) when the pattern is invalid. */
static Value re_compile_fn(VM *vm, const CallArgs *a) {
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "compile() takes exactly 2 arguments (%zu given)", a->npos);
  Value pat = a->pos[0];
  int64_t flags = 0;
  if (a->pos[1].tag != V_INT) return vm_raise(vm, EXC_TypeError, "flags must be an int%s", "");
  flags = a->pos[1].u.i;
  size_t n;
  uint32_t *cps;
  bool is_bytes = false;
  if (val_is_str(pat)) {
    cps = decode_utf8(as_str(pat), &n);
  } else if (val_is_obj(pat, K_BYTES) || val_is_obj(pat, K_BYTEARRAY)) {
    cps = widen_bytes(as_bytes(pat), &n);
    is_bytes = true;
  } else {
    return vm_raise(vm, EXC_TypeError, "first argument must be string or compiled pattern%s", "");
  }
  ReError err;
  Regex *re = re_compile(cps, n, (int)flags, is_bytes, &err);
  free(cps);
  if (!re) {
    if (err.overflow) return vm_raise(vm, EXC_OverflowError, "%s", err.msg);
    Value t = tuple_new(2);
    as_tuple(t)->items[0] = str_from_cstr(err.msg);
    as_tuple(t)->items[1] = err.pos < 0 ? VAL_NONE : val_int(err.pos);
    return t;
  }
  Compiled *c = obj_alloc(sizeof *c, K_ITER);
  c->it.next = no_next;
  c->it.fin = compiled_fin;
  c->it.cls = vm->re_compiled_class;
  c->it.getattr = compiled_getattr;
  c->it.src = VAL_NONE;
  c->it.aux = VAL_NONE;
  c->re = re;
  c->pattern = val_incref(pat);
  c->is_bytes = is_bytes;
  c->subject = VAL_NONE;
  return val_obj(c);
}

static Compiled *self_compiled(VM *vm, const CallArgs *a, const char *fname) {
  if (a->npos < 1 || !val_is_obj(a->pos[0], K_ITER) || ((Iter *)a->pos[0].u.o)->next != no_next) {
    vm_raise(vm, EXC_TypeError, "descriptor '%s' requires a 're.Pattern' object", fname);
    return NULL;
  }
  return (Compiled *)a->pos[0].u.o;
}

/* Loads the subject's code points into the one-entry cache. */
static int load_subject(VM *vm, Compiled *c, Value s) {
  if (!val_is_err(c->subject) && c->subject.tag == V_OBJ && s.tag == V_OBJ && c->subject.u.o == s.u.o && s.u.o->kind != K_BYTEARRAY) {
    return 0;
  }
  uint32_t *cps;
  size_t n;
  if (val_is_str(s)) {
    if (c->is_bytes) {
      vm_raise(vm, EXC_TypeError, "cannot use a bytes pattern on a string-like object%s", "");
      return -1;
    }
    cps = decode_utf8(as_str(s), &n);
  } else if (val_is_obj(s, K_BYTES) || val_is_obj(s, K_BYTEARRAY)) {
    if (!c->is_bytes) {
      vm_raise(vm, EXC_TypeError, "cannot use a string pattern on a bytes-like object%s", "");
      return -1;
    }
    cps = widen_bytes(as_bytes(s), &n);
  } else {
    vm_raise(vm, EXC_TypeError, "expected string or bytes-like object, got '%s'", val_type_name(vm, s));
    return -1;
  }
  free(c->cps);
  val_decref(c->subject);
  c->cps = cps;
  c->ncps = n;
  c->subject = val_incref(s);
  return 0;
}

/* exec(string, pos, endpos, mode, must_advance) -> tuple of 2*(groups+1) offsets followed by lastindex, or None */
static Value compiled_exec(VM *vm, const CallArgs *a) {
  Compiled *c = self_compiled(vm, a, "exec");
  if (!c) return VAL_ERR;
  if (a->npos != 6 || a->pos[2].tag != V_INT || a->pos[3].tag != V_INT || a->pos[4].tag != V_INT) {
    return vm_raise(vm, EXC_TypeError, "exec(string, pos, endpos, mode, must_advance)%s", "");
  }
  if (load_subject(vm, c, a->pos[1]) < 0) return VAL_ERR;
  int64_t pos = a->pos[2].u.i, endpos = a->pos[3].u.i;
  if (pos < 0) pos = 0;
  if (endpos < 0) endpos = 0;
  if ((size_t)endpos > c->ncps) endpos = (int64_t)c->ncps;
  if (pos > endpos) return VAL_NONE;
  size_t ncap = 2 * (size_t)(re_groups(c->re) + 1);
  long *caps = xmalloc(ncap * sizeof *caps);
  int lastindex = -1;
  bool adv = a->pos[5].tag == V_BOOL ? a->pos[5].u.i != 0 : a->pos[5].u.i != 0;
  int r = re_exec(c->re, c->cps, (size_t)pos, (size_t)endpos, (int)a->pos[4].u.i, adv, caps, &lastindex);
  if (r < 0) {
    free(caps);
    return vm_raise(vm, EXC_RecursionError, "maximum recursion limit exceeded while matching%s", "");
  }
  if (r == 0) {
    free(caps);
    return VAL_NONE;
  }
  Value t = tuple_new(ncap + 1);
  for (size_t i = 0; i < ncap; i++) as_tuple(t)->items[i] = val_int(caps[i]);
  as_tuple(t)->items[ncap] = val_int(lastindex);
  free(caps);
  return t;
}

Value mod_re_init(VM *vm) {
  Value m = mod_create(vm, "_re");
  mod_def(vm, m, "compile", re_compile_fn);
  static const MethodDef defs[] = {{"exec", compiled_exec}};
  register_methods(vm, vm->re_compiled_class, defs, 1);
  mod_set(vm, m, "MAXGROUPS", val_int(100000));
  return m;
}
