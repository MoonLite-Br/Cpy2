/* seq.c - subscripting, slicing, iteration, length and membership for the built-in containers. */
#include <stdlib.h>
#include <string.h>

#include "types.h"
#include "vm.h"
#include "vm_internal.h"

/* ---- string helpers (code-point indexing over UTF-8) ---- */

size_t str_offset(const Str *s, size_t idx) {
  if (s->ascii) return idx;
  size_t off = 0;
  while (idx > 0 && off < s->len) {
    off++;
    while (off < s->len && ((unsigned char)s->data[off] & 0xC0) == 0x80) off++;
    idx--;
  }
  return off;
}

Value str_substr(const Str *s, size_t start, size_t stop) {
  size_t a = str_offset(s, start);
  size_t b = str_offset(s, stop);
  return str_new(s->data + a, b - a);
}

static Value str_char_at(const Str *s, size_t idx) {
  size_t a = str_offset(s, idx);
  size_t b = a + 1;
  while (b < s->len && ((unsigned char)s->data[b] & 0xC0) == 0x80) b++;
  return str_new(s->data + a, b - a);
}

/* ---- slices ---- */

static int slice_bound(VM *vm, Value v, int64_t *out) {
  if (v.tag == V_INT || v.tag == V_BOOL) {
    *out = v.u.i;
  } else if (val_is_obj(v, K_BIGINT)) {
    Value r = val_compare(vm, v, val_int(0), C_LT);
    if (val_is_err(r)) return -1;
    *out = r.u.i ? INT64_MIN : INT64_MAX;
  } else if (val_as_index(vm, v, out) < 0) {
    return -1;
  }
  const int64_t limit = INT64_MAX / 4;  /* far beyond any length, and safe to add one to */
  if (*out > limit) *out = limit;
  if (*out < -limit) *out = -limit;
  return 0;
}

/* Resolves slice(start, stop, step) against a sequence of length n; *count is the number of selected items. */
int slice_resolve(VM *vm, const Slice *sl, int64_t n, int64_t *start, int64_t *stop, int64_t *step, int64_t *count) {
  int64_t st = 1;
  if (sl->step.tag != V_NONE) {
    if (slice_bound(vm, sl->step, &st) < 0) return -1;
    if (st == 0) {
      vm_raise(vm, EXC_ValueError, "slice step cannot be zero");
      return -1;
    }
  }
  int64_t lo_lim = st < 0 ? -1 : 0;
  int64_t hi_lim = st < 0 ? n - 1 : n;
  int64_t a, b;
  if (sl->start.tag == V_NONE) {
    a = st < 0 ? hi_lim : lo_lim;
  } else {
    if (slice_bound(vm, sl->start, &a) < 0) return -1;
    if (a < 0) {
      a += n;
      if (a < lo_lim) a = lo_lim;
    } else if (a > hi_lim) {
      a = hi_lim;
    }
  }
  if (sl->stop.tag == V_NONE) {
    b = st < 0 ? lo_lim : hi_lim;
  } else {
    if (slice_bound(vm, sl->stop, &b) < 0) return -1;
    if (b < 0) {
      b += n;
      if (b < lo_lim) b = lo_lim;
    } else if (b > hi_lim) {
      b = hi_lim;
    }
  }
  int64_t cnt = 0;
  if (st < 0) {
    if (b < a) cnt = (a - b - 1) / (-st) + 1;
  } else if (a < b) {
    cnt = (b - a - 1) / st + 1;
  }
  *start = a;
  *stop = b;
  *step = st;
  *count = cnt;
  return 0;
}

/* For a sequence that the bounds' __index__ methods can resize: they all run before the length is read. */
int slice_resolve_live(VM *vm, const Slice *sl, const size_t *len, int64_t *start, int64_t *stop, int64_t *step,
                       int64_t *count) {
  Slice ints = *sl;
  Value *bound[] = {&ints.start, &ints.stop, &ints.step};
  for (int k = 0; k < 3; k++) {
    int64_t x;
    if (bound[k]->tag == V_NONE) continue;
    if (slice_bound(vm, *bound[k], &x) < 0) return -1;
    *bound[k] = val_int(x);
  }
  return slice_resolve(vm, &ints, (int64_t)*len, start, stop, step, count);
}

/* ---- length ---- */

static int64_t range_len(const Range *r) {
  if (r->step > 0) return r->stop > r->start ? (r->stop - r->start + r->step - 1) / r->step : 0;
  return r->start > r->stop ? (r->start - r->stop - r->step - 1) / (-r->step) : 0;
}

/* Result of a user __len__ (m already looked up). */
static int64_t len_from_method(VM *vm, Value m, Value v) {
  Value r = vm_call1(vm, m, v);
  if (val_is_err(r)) return -1;
  if (r.tag != V_INT && r.tag != V_BOOL) {
    vm_raise(vm, EXC_TypeError, "'%s' object cannot be interpreted as an integer", val_type_name(vm, r));
    val_decref(r);
    return -1;
  }
  int64_t n = r.u.i;
  val_decref(r);
  if (n < 0) {
    vm_raise(vm, EXC_ValueError, "__len__() should return >= 0");
    return -1;
  }
  return n;
}

int64_t val_len(VM *vm, Value v) {
  Value h = sub_hook(vm, v, N_len);
  if (!val_is_err(h)) return len_from_method(vm, h, v);
  return val_len_raw(vm, v);
}

int64_t val_len_raw(VM *vm, Value v) {
  if (v.tag == V_OBJ) {
    switch (v.u.o->kind) {
      case K_STR: return (int64_t)as_str(v)->nchars;
      case K_BYTES: case K_BYTEARRAY: return (int64_t)as_bytes(v)->len;
      case K_TUPLE: return (int64_t)as_tuple(v)->n;
      case K_LIST: return (int64_t)as_list(v)->n;
      case K_DICT: case K_SET: return (int64_t)as_dict(v)->used;
      case K_RANGE: return range_len((Range *)v.u.o);
      case K_INSTANCE: {
        Value m = class_lookup(((Instance *)v.u.o)->cls, vm->names[N_len]);
        if (val_is_err(m)) break;
        return len_from_method(vm, m, v);
      }
      default: break;
    }
  }
  vm_raise(vm, EXC_TypeError, "object of type '%s' has no len()", val_type_name(vm, v));
  return -1;
}

/* ---- subscripting ---- */

static Value index_error(VM *vm, const char *what) { return vm_raise(vm, EXC_IndexError, "%s index out of range", what); }

static Value key_error(VM *vm, Value key) {
  return vm_raise_key(vm, key);
}

static bool is_int(Value v) { return v.tag == V_INT || v.tag == V_BOOL; }

/* Builtin sequences accept any object with __index__ as an index; returns a new reference to the key to use. */
static Value index_coerce(VM *vm, Value obj, Value key) {
  if (val_is_obj(key, K_INSTANCE) && obj.tag == V_OBJ &&
      (obj.u.o->kind == K_LIST || obj.u.o->kind == K_TUPLE || obj.u.o->kind == K_STR || obj.u.o->kind == K_BYTES ||
       obj.u.o->kind == K_BYTEARRAY || obj.u.o->kind == K_RANGE)) {
    Value m = class_lookup_cstr(((Instance *)key.u.o)->cls, "__index__");
    if (!val_is_err(m)) {
      Value r = vm_call1(vm, m, key);
      if (val_is_err(r)) return VAL_ERR;
      if (r.tag != V_INT && r.tag != V_BOOL && !val_is_obj(r, K_BIGINT)) {
        val_decref(r);
        return vm_raise(vm, EXC_TypeError, "__index__ returned non-int (type %s)", val_type_name(vm, r));
      }
      return r;
    }
  }
  return val_incref(key);
}

Value val_getitem(VM *vm, Value obj, Value key) {
  Value h = sub_hook(vm, obj, N_getitem);
  if (!val_is_err(h)) return vm_call2(vm, h, obj, key);
  Value k = index_coerce(vm, obj, key);
  if (val_is_err(k)) return VAL_ERR;
  Value r = val_getitem_raw(vm, obj, k);
  val_decref(k);
  return r;
}

Value val_getitem_raw(VM *vm, Value obj, Value key) {
  if (val_is_obj(key, K_BIGINT) && obj.tag == V_OBJ && (obj.u.o->kind == K_LIST || obj.u.o->kind == K_TUPLE || obj.u.o->kind == K_STR ||
                                                        obj.u.o->kind == K_BYTES || obj.u.o->kind == K_BYTEARRAY || obj.u.o->kind == K_RANGE)) {
    return vm_raise(vm, EXC_IndexError, "cannot fit 'int' into an index-sized integer");
  }
  if (obj.tag == V_OBJ) {
    switch (obj.u.o->kind) {
      case K_LIST: case K_TUPLE: {
        bool is_list = obj.u.o->kind == K_LIST;
        Value *items = is_list ? as_list(obj)->items : as_tuple(obj)->items;
        int64_t n = is_list ? (int64_t)as_list(obj)->n : (int64_t)as_tuple(obj)->n;
        if (is_int(key)) {
          int64_t i = key.u.i < 0 ? key.u.i + n : key.u.i;
          if (i < 0 || i >= n) return index_error(vm, is_list ? "list" : "tuple");
          return val_incref(items[i]);
        }
        if (val_is_obj(key, K_SLICE)) {
          int64_t a, b, st, cnt;
          if (slice_resolve_live(vm, (Slice *)key.u.o, is_list ? &as_list(obj)->n : &as_tuple(obj)->n, &a, &b, &st, &cnt) < 0) return VAL_ERR;
          if (is_list) items = as_list(obj)->items;  /* an __index__ may have replaced the storage */
          if (!mem_check(vm, (size_t)cnt * sizeof(Value))) return VAL_ERR;
          Value out = is_list ? list_new((size_t)cnt) : tuple_new((size_t)cnt);
          for (int64_t k = 0; k < cnt; k++) {
            Value item = val_incref(items[a + k * st]);
            if (is_list) list_append(as_list(out), item);
            else as_tuple(out)->items[k] = item;
          }
          return out;
        }
        return vm_raise(vm, EXC_TypeError, "%s indices must be integers or slices, not %s", is_list ? "list" : "tuple",
                        val_type_name(vm, key));
      }
      case K_STR: {
        Str *s = as_str(obj);
        int64_t n = (int64_t)s->nchars;
        if (is_int(key)) {
          int64_t i = key.u.i < 0 ? key.u.i + n : key.u.i;
          if (i < 0 || i >= n) return index_error(vm, "string");
          return str_char_at(s, (size_t)i);
        }
        if (val_is_obj(key, K_SLICE)) {
          int64_t a, b, st, cnt;
          if (slice_resolve(vm, (Slice *)key.u.o, n, &a, &b, &st, &cnt) < 0) return VAL_ERR;
          if (!mem_check(vm, 2 * s->len)) return VAL_ERR;
          if (st == 1) return cnt == 0 ? str_new("", 0) : str_substr(s, (size_t)a, (size_t)b);
          if (!mem_check(vm, (size_t)cnt * sizeof(Value))) return VAL_ERR;
          Value parts = list_new((size_t)cnt);
          size_t total = 0;
          for (int64_t k = 0; k < cnt; k++) {
            Value c = str_char_at(s, (size_t)(a + k * st));
            total += as_str(c)->len;
            list_append(as_list(parts), c);
            if (mem_short(vm)) {
              val_decref(parts);
              return VAL_ERR;
            }
          }
          char *buf = xmalloc(total + 1);
          size_t off = 0;
          for (int64_t k = 0; k < cnt; k++) {
            Str *c = as_str(as_list(parts)->items[k]);
            memcpy(buf + off, c->data, c->len);
            off += c->len;
          }
          Value out = str_new(buf, total);
          free(buf);
          val_decref(parts);
          return out;
        }
        return vm_raise(vm, EXC_TypeError, "string indices must be integers, not '%s'", val_type_name(vm, key));
      }
      case K_BYTES: case K_BYTEARRAY: return bytes_getitem(vm, obj, key);
      case K_DICT: {
        Value v = dict_get(vm, as_dict(obj), key);
        if (!val_is_err(v)) return val_incref(v);
        if (!val_is_err(vm->exc)) return VAL_ERR;  /* unhashable key or failing __eq__ */
        Value miss = sub_hook(vm, obj, N_missing);
        if (!val_is_err(miss)) return vm_call2(vm, miss, obj, key);
        return key_error(vm, key);
      }
      case K_RANGE: {
        if (val_is_obj(key, K_SLICE)) {  /* a slice of a range is a range */
          Range *r = (Range *)obj.u.o;
          int64_t a, b, st, cnt;
          if (slice_resolve(vm, (Slice *)key.u.o, range_len(r), &a, &b, &st, &cnt) < 0) return VAL_ERR;
          return range_new(r->start + a * r->step, r->start + b * r->step, r->step * st);
        }
        if (!is_int(key)) return vm_raise(vm, EXC_TypeError, "range indices must be integers or slices, not %s", val_type_name(vm, key));
        Range *r = (Range *)obj.u.o;
        int64_t n = range_len(r);
        int64_t i = key.u.i < 0 ? key.u.i + n : key.u.i;
        if (i < 0 || i >= n) return index_error(vm, "range object");
        return val_int(r->start + i * r->step);
      }
      case K_INSTANCE: {
        Value m = class_lookup(((Instance *)obj.u.o)->cls, vm->names[N_getitem]);
        if (!val_is_err(m)) return vm_call2(vm, m, obj, key);
        break;
      }
      case K_CLASS: {
        Class *cls = (Class *)obj.u.o;
        Value m = class_lookup_cstr(cls, "__class_getitem__");
        if (val_is_obj(m, K_FUNC)) return vm_call2(vm, m, obj, key);
        if (!val_is_err(m)) {
          Value callee = descr_get(vm, m, VAL_ERR, cls);
          if (val_is_err(callee)) return VAL_ERR;
          Value r = vm_call1(vm, callee, key);
          val_decref(callee);
          return r;
        }
        /* list[int], dict[str, int]...: a types.GenericAlias (lib/_genericalias.cpi, loaded on first use) */
        if (cls == vm->list_class || cls == vm->dict_class || cls == vm->set_class || cls == vm->tuple_class ||
            cls == vm->frozenset_class || cls == vm->type_class) {
          Value alias = vm_lazy_name(vm, "__generic_alias__");
          return val_is_err(alias) ? VAL_ERR : vm_call2(vm, alias, obj, key);
        }
        return vm_raise(vm, EXC_TypeError, "type '%s' is not subscriptable", cls->name->data);
      }
      default: break;
    }
  }
  return vm_raise(vm, EXC_TypeError, "'%s' object is not subscriptable", val_type_name(vm, obj));
}

static int list_set_slice(VM *vm, List *l, const Slice *sl, Value v) {
  Value seq = val_iter(vm, v);
  if (val_is_err(seq)) return -1;
  Value tmp = list_new(8);
  for (;;) {
    Value x = val_next(vm, seq);
    if (val_is_err(x)) break;
    list_append(as_list(tmp), x);
  }
  val_decref(seq);
  if (!val_is_err(vm->exc)) {
    val_decref(tmp);
    return -1;
  }
  int64_t a, b, st, cnt;
  if (slice_resolve_live(vm, sl, &l->n, &a, &b, &st, &cnt) < 0) {
    val_decref(tmp);
    return -1;
  }
  List *src = as_list(tmp);
  int rc = 0;
  if (st == 1) {
    if (b < a) b = a;
    size_t removed = (size_t)(b - a), added = src->n;
    size_t newn = l->n - removed + added;
    Value *old = removed ? xmalloc(removed * sizeof *old) : NULL;
    if (removed) memcpy(old, l->items + a, removed * sizeof *old);
    if (newn > l->cap) {
      l->cap = newn * 2;
      l->items = xrealloc(l->items, l->cap * sizeof *l->items);
    }
    if (l->n > (size_t)b) memmove(l->items + a + added, l->items + b, (l->n - (size_t)b) * sizeof *l->items);
    for (size_t i = 0; i < added; i++) l->items[(size_t)a + i] = val_incref(src->items[i]);
    l->n = newn;
    release_values(old, removed);  /* last: the list is complete when a __del__ runs */
  } else if ((int64_t)src->n != cnt) {
    vm_raise(vm, EXC_ValueError, "attempt to assign sequence of size %zu to extended slice of size %lld", src->n, (long long)cnt);
    rc = -1;
  } else {
    Value *old = cnt ? xmalloc((size_t)cnt * sizeof *old) : NULL;
    for (int64_t k = 0; k < cnt; k++) {
      old[k] = l->items[a + k * st];
      l->items[a + k * st] = val_incref(src->items[k]);
    }
    release_values(old, (size_t)cnt);
  }
  val_decref(tmp);
  return rc;
}

int val_setitem(VM *vm, Value obj, Value key, Value v) {
  Value h = sub_hook(vm, obj, N_setitem);
  if (val_is_err(h)) {
    Value k = index_coerce(vm, obj, key);
    if (val_is_err(k)) return -1;
    int rc = val_setitem_raw(vm, obj, k, v);
    val_decref(k);
    return rc;
  }
  Value args[3] = {obj, key, v};
  Value r = vm_call(vm, h, args, 3, NULL, NULL, 0);
  if (val_is_err(r)) return -1;
  val_decref(r);
  return 0;
}

int val_setitem_raw(VM *vm, Value obj, Value key, Value v) {
  if (obj.tag == V_OBJ) {
    switch (obj.u.o->kind) {
      case K_LIST: {
        List *l = as_list(obj);
        if (is_int(key)) {
          int64_t n = (int64_t)l->n;
          int64_t i = key.u.i < 0 ? key.u.i + n : key.u.i;
          if (i < 0 || i >= n) {
            index_error(vm, "list assignment");
            return -1;
          }
          val_set(&l->items[i], val_incref(v));
          return 0;
        }
        if (val_is_obj(key, K_SLICE)) return list_set_slice(vm, l, (Slice *)key.u.o, v);
        vm_raise(vm, EXC_TypeError, "list indices must be integers or slices, not %s", val_type_name(vm, key));
        return -1;
      }
      case K_BYTEARRAY: return bytes_setitem(vm, obj, key, v);
      case K_DICT: return dict_set(vm, as_dict(obj), key, v);
      case K_INSTANCE: {
        Value m = class_lookup(((Instance *)obj.u.o)->cls, vm->names[N_setitem]);
        if (val_is_err(m)) break;
        Value argv[3] = {obj, key, v};
        Value r = vm_call(vm, m, argv, 3, NULL, NULL, 0);
        if (val_is_err(r)) return -1;
        val_decref(r);
        return 0;
      }
      default: break;
    }
  }
  vm_raise(vm, EXC_TypeError, "'%s' object does not support item assignment", val_type_name(vm, obj));
  return -1;
}

int val_delitem(VM *vm, Value obj, Value key) {
  Value h = sub_hook(vm, obj, N_delitem);
  if (val_is_err(h)) {
    Value k = index_coerce(vm, obj, key);
    if (val_is_err(k)) return -1;
    int rc = val_delitem_raw(vm, obj, k);
    val_decref(k);
    return rc;
  }
  Value r = vm_call2(vm, h, obj, key);
  if (val_is_err(r)) return -1;
  val_decref(r);
  return 0;
}

int val_delitem_raw(VM *vm, Value obj, Value key) {
  if (obj.tag == V_OBJ) {
    switch (obj.u.o->kind) {
      case K_BYTEARRAY: return bytes_delitem(vm, obj, key);
      case K_LIST: {
        List *l = as_list(obj);
        int64_t n = (int64_t)l->n;
        if (is_int(key)) {
          int64_t i = key.u.i < 0 ? key.u.i + n : key.u.i;
          if (i < 0 || i >= n) {
            index_error(vm, "list assignment");
            return -1;
          }
          list_delete_stride(l, (size_t)i, 1, 1);
          return 0;
        }
        if (val_is_obj(key, K_SLICE)) {
          int64_t a, b, st, cnt;
          if (slice_resolve_live(vm, (Slice *)key.u.o, &l->n, &a, &b, &st, &cnt) < 0) return -1;
          if (cnt == 0) return 0;
          if (st < 0) {  /* the same indices, in ascending order */
            a += (cnt - 1) * st;
            st = -st;
          }
          list_delete_stride(l, (size_t)a, (size_t)st, (size_t)cnt);
          return 0;
        }
        vm_raise(vm, EXC_TypeError, "list indices must be integers or slices, not %s", val_type_name(vm, key));
        return -1;
      }
      case K_DICT: {
        int r = dict_del(vm, as_dict(obj), key);
        if (r == 1) {
          key_error(vm, key);
          return -1;
        }
        return r;
      }
      case K_INSTANCE: {
        Value m = class_lookup(((Instance *)obj.u.o)->cls, vm->names[N_delitem]);
        if (val_is_err(m)) break;
        Value r = vm_call2(vm, m, obj, key);
        if (val_is_err(r)) return -1;
        val_decref(r);
        return 0;
      }
      default: break;
    }
  }
  vm_raise(vm, EXC_TypeError, "'%s' object doesn't support item deletion", val_type_name(vm, obj));
  return -1;
}

/* ---- iteration ---- */

static Value seq_next(VM *vm, Iter *it) {
  (void)vm;
  if (it->src.u.o->kind == K_LIST) {
    List *l = as_list(it->src);
    if ((size_t)it->pos >= l->n) return VAL_ERR;
    return val_incref(l->items[it->pos++]);
  }
  Tuple *t = as_tuple(it->src);
  if ((size_t)it->pos >= t->n) return VAL_ERR;
  return val_incref(t->items[it->pos++]);
}

static Value str_next(VM *vm, Iter *it) {
  (void)vm;
  Str *s = as_str(it->src);
  if ((size_t)it->pos >= s->len) return VAL_ERR;
  size_t a = (size_t)it->pos, b = a + 1;
  while (b < s->len && ((unsigned char)s->data[b] & 0xC0) == 0x80) b++;
  it->pos = (int64_t)b;
  return str_new(s->data + a, b - a);
}

static Value range_next(VM *vm, Iter *it) {
  (void)vm;
  if (it->step > 0 ? it->pos >= it->stop : it->pos <= it->stop) return VAL_ERR;
  int64_t v = it->pos;
  if (__builtin_add_overflow(it->pos, it->step, &it->pos)) it->pos = it->stop;
  return val_int(v);
}

/* it->step selects what a dict iterator yields: 0 keys, 1 values, 2 (key, value) tuples. */
static Value dict_next(VM *vm, Iter *it) {
  Dict *d = as_dict(it->src);
  if (it->stop != (int64_t)d->used) {
    it->stop = -1;  /* stays broken */
    return vm_raise(vm, EXC_RuntimeError, "%s changed size during iteration",
                    d->gc.base.kind == K_DICT ? "dictionary" : "Set");
  }
  while ((size_t)it->pos < d->nentries) {
    DictEntry *e = &d->entries[it->pos++];
    if (e->key.tag == V_ERR) continue;
    if (it->step == 0) return val_incref(e->key);
    if (it->step == 1) return val_incref(e->value);
    Value t = tuple_new(2);
    as_tuple(t)->items[0] = val_incref(e->key);
    as_tuple(t)->items[1] = val_incref(e->value);
    return t;
  }
  return VAL_ERR;
}

Value dict_iter_new(Value d, int mode) {
  Value it = iter_new(dict_next, d, VAL_NONE);
  ((Iter *)it.u.o)->step = mode;
  ((Iter *)it.u.o)->stop = (int64_t)as_dict(d)->used;
  return it;
}

Value range_iter_new(const Range *r) {
  Value it = iter_new(range_next, VAL_NONE, VAL_NONE);
  Iter *i = (Iter *)it.u.o;
  i->pos = r->start;
  i->stop = r->stop;
  i->step = r->step;
  return it;
}

/* The number of items a builtin container iterator still has; false for iterators that cannot tell. */
bool iter_remaining(const Iter *it, int64_t *out) {
  if (it->next == seq_next) {
    size_t n = it->src.u.o->kind == K_LIST ? as_list(it->src)->n : as_tuple(it->src)->n;
    *out = (size_t)it->pos < n ? (int64_t)(n - (size_t)it->pos) : 0;
    return true;
  }
  if (it->next == str_next) {
    const Str *s = as_str(it->src);
    int64_t n = 0;
    for (size_t i = (size_t)it->pos; i < s->len; i++) n += ((unsigned char)s->data[i] & 0xC0) != 0x80;
    *out = n;
    return true;
  }
  if (it->next == range_next) {
    int64_t span = it->step > 0 ? it->stop - it->pos : it->pos - it->stop;
    int64_t step = it->step > 0 ? it->step : -it->step;
    *out = span > 0 ? (span - 1) / step + 1 : 0;
    return true;
  }
  if (it->next == dict_next) {
    const Dict *d = as_dict(it->src);
    int64_t n = 0;
    for (size_t i = (size_t)it->pos; i < d->nentries; i++) n += d->entries[i].key.tag != V_ERR;
    *out = n;
    return true;
  }
  return bytes_iter_remaining(it, out);
}

/* The old iteration protocol: __getitem__(0), __getitem__(1), ... until IndexError. */
static Value index_next(VM *vm, Iter *it) {
  if (it->stop) return VAL_ERR;
  Value r = val_getitem(vm, it->src, val_int(it->pos));
  if (!val_is_err(r)) {
    it->pos++;
    return r;
  }
  if (vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_IndexError])) ||
      vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_StopIteration]))) {
    vm_clear_error(vm);
    it->stop = 1;
  }
  return VAL_ERR;
}

Value val_iter(VM *vm, Value v) {
  Value h = sub_hook(vm, v, N_iter);
  if (!val_is_err(h)) return vm_call1(vm, h, v);
  return val_iter_raw(vm, v);
}

Value val_iter_raw(VM *vm, Value v) {
  if (v.tag == V_OBJ) {
    switch (v.u.o->kind) {
      case K_LIST: case K_TUPLE: return iter_new(seq_next, v, VAL_NONE);
      case K_STR: return iter_new(str_next, v, VAL_NONE);
      case K_BYTES: case K_BYTEARRAY: return bytes_iter(v);
      case K_RANGE: return range_iter_new((Range *)v.u.o);
      case K_DICT: case K_SET: return dict_iter_new(v, 0);
      case K_ITER: return val_incref(v);
      case K_INSTANCE: {
        Value m = class_lookup(((Instance *)v.u.o)->cls, vm->names[N_iter]);
        if (val_is_err(m)) {
          if (val_is_err(class_lookup(((Instance *)v.u.o)->cls, vm->names[N_getitem]))) break;
          return iter_new(index_next, v, VAL_NONE);
        }
        Value r = vm_call1(vm, m, v);
        if (val_is_err(r)) return r;
        if (!val_is_obj(r, K_ITER) && !(val_is_obj(r, K_INSTANCE) &&
            !val_is_err(class_lookup(((Instance *)r.u.o)->cls, vm->names[N_next])))) {
          Value e = vm_raise(vm, EXC_TypeError, "iter() returned non-iterator of type '%s'", val_type_name(vm, r));
          val_decref(r);
          return e;
        }
        return r;
      }
      default: break;
    }
  }
  return vm_raise(vm, EXC_TypeError, "'%s' object is not iterable", val_type_name(vm, v));
}

Value val_next(VM *vm, Value it) {
  if (val_is_obj(it, K_ITER)) {  /* adapters such as map(map(...)) recurse in C */
    if (mem_low) {  /* loops in C (list(range(...)), join, extend) have no other safe point */
      mem_low = false;
      return vm_raise(vm, EXC_MemoryError, "out of memory");
    }
    if (signal_pending_flag && signal_dispatch(vm) < 0) return VAL_ERR;
    if (!vm_enter_recursive(vm, " while iterating")) return VAL_ERR;
    Value r = ((Iter *)it.u.o)->next(vm, (Iter *)it.u.o);
    vm_leave_recursive(vm);
    return r;
  }
  if (val_is_obj(it, K_INSTANCE)) {
    Value m = class_lookup(((Instance *)it.u.o)->cls, vm->names[N_next]);
    if (!val_is_err(m)) {
      Value r = vm_call1(vm, m, it);
      if (val_is_err(r) && !val_is_err(vm->exc) && vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_StopIteration]))) {
        vm_clear_error(vm);
      }
      return r;
    }
  }
  return vm_raise(vm, EXC_TypeError, "'%s' object is not an iterator", val_type_name(vm, it));
}

/* ---- membership ---- */

int val_contains(VM *vm, Value c, Value item) {
  Value h = sub_hook(vm, c, N_contains);
  if (val_is_err(h)) return val_contains_raw(vm, c, item);
  Value r = vm_call2(vm, h, c, item);
  if (val_is_err(r)) return -1;
  int t = val_truthy(vm, r);
  val_decref(r);
  return t;
}

int val_contains_raw(VM *vm, Value c, Value item) {
  if (c.tag == V_OBJ) {
    switch (c.u.o->kind) {
      case K_STR: {
        if (!val_is_str(item)) {
          vm_raise(vm, EXC_TypeError, "'in <string>' requires string as left operand, not %s", val_type_name(vm, item));
          return -1;
        }
        Str *h = as_str(c), *n = as_str(item);
        if (n->len == 0) return 1;
        if (n->len > h->len) return 0;
        for (size_t i = 0; i + n->len <= h->len; i++) {
          if (h->data[i] == n->data[0] && memcmp(h->data + i, n->data, n->len) == 0) return 1;
        }
        return 0;
      }
      case K_BYTES: case K_BYTEARRAY: return bytes_contains(vm, c, item);
      case K_LIST: case K_TUPLE: {
        bool is_list = c.u.o->kind == K_LIST;
        for (size_t i = 0; i < (is_list ? as_list(c)->n : as_tuple(c)->n); i++) {
          Value x = is_list ? as_list(c)->items[i] : as_tuple(c)->items[i];
          int eq = val_eq(vm, x, item);
          if (eq != 0) return eq;
        }
        return 0;
      }
      case K_DICT: case K_SET: {
        int64_t h;
        if (val_hash(vm, item, &h) < 0) return -1;
        bool err;
        DictEntry *e = dict_find(vm, as_dict(c), item, h, &err);
        if (err) return -1;
        return e != NULL;
      }
      case K_RANGE: {
        if (!is_int(item)) break;
        Range *r = (Range *)c.u.o;
        int64_t x = item.u.i;
        if (r->step > 0 ? (x < r->start || x >= r->stop) : (x > r->start || x <= r->stop)) return 0;
        return (x - r->start) % r->step == 0;
      }
      case K_INSTANCE: {
        Value m = class_lookup(((Instance *)c.u.o)->cls, vm->names[N_contains]);
        if (val_is_err(m)) break;
        Value argv[2] = {c, item};
        Value r = vm_call(vm, m, argv, 2, NULL, NULL, 0);
        if (val_is_err(r)) return -1;
        int t = val_truthy(vm, r);
        val_decref(r);
        return t;
      }
      default: break;
    }
  }
  /* generic fallback: iterate */
  if (c.tag == V_OBJ && (c.u.o->kind == K_ITER || c.u.o->kind == K_INSTANCE || c.u.o->kind == K_RANGE)) {
    Value it = val_iter(vm, c);
    if (val_is_err(it)) return -1;
    int found = 0;
    for (;;) {
      Value x = val_next(vm, it);
      if (val_is_err(x)) {
        if (!val_is_err(vm->exc)) found = -1;
        break;
      }
      int eq = val_eq(vm, x, item);
      val_decref(x);
      if (eq != 0) {
        found = eq;
        break;
      }
    }
    val_decref(it);
    return found;
  }
  vm_raise(vm, EXC_TypeError, "argument of type '%s' is not iterable", val_type_name(vm, c));
  return -1;
}

/* ---- bulk helpers ---- */

int list_extend(VM *vm, List *out, Value src) {
  Sub *sb = obj_sub(src);
  if ((val_is_obj(src, K_LIST) || val_is_obj(src, K_TUPLE)) && !(sb && !val_is_err(sub_hook(vm, src, N_iter)))) {
    bool is_list = src.u.o->kind == K_LIST;
    size_t n = is_list ? as_list(src)->n : as_tuple(src)->n;
    if (n > out->cap - out->n && n > (1 << 16)) {  /* a big block: grow once, or report the shortage */
      Value *grown = realloc(out->items, (out->n + n) * sizeof(Value));
      if (!grown) {
        vm_raise(vm, EXC_MemoryError, "out of memory");
        return -1;
      }
      out->items = grown;
      out->cap = out->n + n;
    }
    for (size_t i = 0; i < n; i++) {
      Value *items = is_list ? as_list(src)->items : as_tuple(src)->items;
      list_append(out, val_incref(items[i]));
    }
    return 0;
  }
  Value it = val_iter(vm, src);
  if (val_is_err(it)) return -1;
  for (;;) {
    Value x = val_next(vm, it);
    if (val_is_err(x)) break;
    list_append(out, x);
  }
  val_decref(it);
  return val_is_err(vm->exc) ? 0 : -1;
}

Value list_from_iterable(VM *vm, Value src) {
  Value l = list_new(8);
  if (list_extend(vm, as_list(l), src) < 0) {
    val_decref(l);
    return VAL_ERR;
  }
  return l;
}
