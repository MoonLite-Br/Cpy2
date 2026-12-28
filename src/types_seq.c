/* types_seq.c - list, tuple, dict, set, range and slice. */
#include <stdlib.h>
#include <string.h>

#include "buf.h"
#include "types.h"
#include "vm_internal.h"

#define SELF_KIND(var, kind_, tname, mname) \
  if (a->npos < 1 || !val_is_obj(a->pos[0], kind_)) \
    return vm_raise(vm, EXC_TypeError, "descriptor '%s' requires a '%s' object", mname, tname); \
  var = a->pos[0]

#define SELF_LIST(mname) \
  Value selfv; \
  SELF_KIND(selfv, K_LIST, "list", mname); \
  List *self = as_list(selfv)

static Value none(void) { return VAL_NONE; }

int check_args(VM *vm, const CallArgs *a, const char *name, size_t min, size_t max) {
  /* counts exclude self */
  size_t n = a->npos ? a->npos - 1 : 0;
  if (n < min || n > max) {
    if (min == max) vm_raise(vm, EXC_TypeError, "%s() takes exactly %zu argument%s (%zu given)", name, min, min == 1 ? "" : "s", n);
    else if (n < min) vm_raise(vm, EXC_TypeError, "%s() takes at least %zu argument%s (%zu given)", name, min, min == 1 ? "" : "s", n);
    else vm_raise(vm, EXC_TypeError, "%s() takes at most %zu argument%s (%zu given)", name, max, max == 1 ? "" : "s", n);
    return -1;
  }
  return 0;
}

/* ---- sorting ---- */

typedef struct SortItem {
  Value key;
  Value val;
} SortItem;

static int less(VM *vm, Value a, Value b) {
  if (a.tag == V_INT && b.tag == V_INT) return a.u.i < b.u.i;
  if (val_is_str(a) && val_is_str(b)) return str_cmp(as_str(a), as_str(b)) < 0;
  Value r = val_compare(vm, a, b, C_LT);
  if (val_is_err(r)) return -1;
  int t = r.tag == V_BOOL ? (int)r.u.i : val_truthy(vm, r);
  val_decref(r);
  return t;
}

static int merge_sort(VM *vm, SortItem *a, SortItem *tmp, size_t n) {
  if (n < 2) return 0;
  size_t mid = n / 2;
  if (merge_sort(vm, a, tmp, mid) < 0 || merge_sort(vm, a + mid, tmp, n - mid) < 0) return -1;
  size_t i = 0, j = mid, k = 0;
  while (i < mid && j < n) {
    int lt = less(vm, a[j].key, a[i].key);  /* take from the right only when strictly smaller: stable */
    if (lt < 0) return -1;
    tmp[k++] = lt ? a[j++] : a[i++];
  }
  while (i < mid) tmp[k++] = a[i++];
  while (j < n) tmp[k++] = a[j++];
  memcpy(a, tmp, n * sizeof *a);
  return 0;
}

/* Sorts the items of `l` in place; key may be None/absent (VAL_NONE or VAL_ERR). */
static int sort_items(VM *vm, List *l, Value key, bool reverse);

/* __lt__, key= and other threads can reach the list while it is sorted. So its storage is taken away for the duration:
 * they see an empty list, and whatever they put into it is dropped with a ValueError. */
int list_sort(VM *vm, List *l, Value key, bool reverse) {
  if (l->n < 2) return 0;
  List work = *l;
  l->items = NULL;
  l->n = 0;
  l->cap = 0;
  int rc = sort_items(vm, &work, key, reverse);
  Value *added = l->items;
  size_t nadded = l->n;
  l->items = work.items;
  l->n = work.n;
  l->cap = work.cap;
  if (added) {
    for (size_t i = 0; i < nadded; i++) val_decref(added[i]);
    free(added);
    if (rc == 0) {
      vm_raise(vm, EXC_ValueError, "list modified during sort");
      rc = -1;
    }
  }
  return rc;
}

static int sort_items(VM *vm, List *l, Value key, bool reverse) {
  size_t n = l->n;
  if (n < 2) return 0;
  if (!mem_check(vm, 2 * n * sizeof(SortItem))) return -1;
  SortItem *items = xmalloc(n * sizeof *items);
  SortItem *tmp = xmalloc(n * sizeof *tmp);
  bool use_key = !val_is_err(key) && key.tag != V_NONE;
  int rc = 0;
  size_t made = 0;
  for (size_t i = 0; i < n; i++) {
    items[i].val = l->items[i];
    if (use_key) {
      items[i].key = vm_call1(vm, key, l->items[i]);
      if (val_is_err(items[i].key)) {
        rc = -1;
        break;
      }
    } else {
      items[i].key = l->items[i];
    }
    made++;
  }
  if (rc == 0) {
    if (reverse) {  /* reversing before and after a stable sort keeps equal elements in their original order */
      for (size_t i = 0; i < n / 2; i++) {
        SortItem t = items[i];
        items[i] = items[n - 1 - i];
        items[n - 1 - i] = t;
      }
    }
    rc = merge_sort(vm, items, tmp, n);
    if (rc == 0 && reverse) {
      for (size_t i = 0; i < n / 2; i++) {
        SortItem t = items[i];
        items[i] = items[n - 1 - i];
        items[n - 1 - i] = t;
      }
    }
  }
  if (use_key) {
    for (size_t i = 0; i < made; i++) val_decref(items[i].key);
  }
  if (rc == 0) {
    for (size_t i = 0; i < n; i++) l->items[i] = items[i].val;
  }
  free(items);
  free(tmp);
  return rc;
}

/* ---- list ---- */

static Value l_append(VM *vm, const CallArgs *a) {
  SELF_LIST("append");
  if (check_args(vm, a, "append", 1, 1) < 0) return VAL_ERR;
  list_append(self, val_incref(a->pos[1]));
  return none();
}

static Value l_extend(VM *vm, const CallArgs *a) {
  SELF_LIST("extend");
  if (check_args(vm, a, "extend", 1, 1) < 0) return VAL_ERR;
  if (val_is_obj(a->pos[1], K_LIST) && as_list(a->pos[1]) == self) {
    size_t n = self->n;
    for (size_t i = 0; i < n; i++) list_append(self, val_incref(self->items[i]));
    return none();
  }
  return list_extend(vm, self, a->pos[1]) < 0 ? VAL_ERR : none();
}

static Value l_insert(VM *vm, const CallArgs *a) {
  SELF_LIST("insert");
  if (check_args(vm, a, "insert", 2, 2) < 0) return VAL_ERR;
  int64_t i;
  if (val_as_index(vm, a->pos[1], &i) < 0) return VAL_ERR;
  int64_t n = (int64_t)self->n;
  if (i < 0) i = i + n < 0 ? 0 : i + n;
  if (i > n) i = n;
  list_append(self, VAL_NONE);
  memmove(self->items + i + 1, self->items + i, (size_t)(n - i) * sizeof *self->items);
  self->items[i] = val_incref(a->pos[2]);
  return none();
}

static Value l_pop(VM *vm, const CallArgs *a) {
  if (a->nkw) return vm_raise(vm, EXC_TypeError, "%s() takes no keyword arguments", "pop");
  SELF_LIST("pop");
  if (check_args(vm, a, "pop", 0, 1) < 0) return VAL_ERR;
  if (self->n == 0) return vm_raise(vm, EXC_IndexError, "pop from empty list");
  int64_t i = (int64_t)self->n - 1;
  if (a->npos == 2) {
    if (val_as_index(vm, a->pos[1], &i) < 0) return VAL_ERR;
    if (i < 0) i += (int64_t)self->n;
    if (i < 0 || i >= (int64_t)self->n) return vm_raise(vm, EXC_IndexError, "pop index out of range");
  }
  Value v = self->items[i];
  memmove(self->items + i, self->items + i + 1, (self->n - (size_t)i - 1) * sizeof *self->items);
  self->n--;
  return v;
}

static int64_t list_find(VM *vm, List *l, Value x, size_t from) {
  for (size_t i = from; i < l->n; i++) {
    int eq = val_eq(vm, l->items[i], x);
    if (eq < 0) return -2;
    if (eq) return (int64_t)i;
  }
  return -1;
}

static Value l_remove(VM *vm, const CallArgs *a) {
  SELF_LIST("remove");
  if (check_args(vm, a, "remove", 1, 1) < 0) return VAL_ERR;
  int64_t i = list_find(vm, self, a->pos[1], 0);
  if (i == -2) return VAL_ERR;
  if (i < 0) return vm_raise(vm, EXC_ValueError, "list.remove(x): x not in list");
  if ((size_t)i < self->n) list_delete_stride(self, (size_t)i, 1, 1);  /* __eq__ may have shortened the list */
  return none();
}

static Value l_index(VM *vm, const CallArgs *a) {
  SELF_LIST("index");
  if (check_args(vm, a, "index", 1, 3) < 0) return VAL_ERR;
  int64_t start = 0;
  int64_t stop = INT64_MAX;
  if (a->npos > 2 && val_as_bound(vm, a->pos[2], &start) < 0) return VAL_ERR;
  if (a->npos > 3 && val_as_bound(vm, a->pos[3], &stop) < 0) return VAL_ERR;
  if (start < 0) start = start + (int64_t)self->n < 0 ? 0 : start + (int64_t)self->n;
  if (stop < 0) stop += (int64_t)self->n;
  int64_t i = list_find(vm, self, a->pos[1], (size_t)start);
  if (i == -2) return VAL_ERR;
  if (i < 0 || i >= stop) {
    Value r = val_repr(vm, a->pos[1]);
    if (val_is_err(r)) return VAL_ERR;
    vm_raise(vm, EXC_ValueError, "%s is not in list", as_str(r)->data);
    val_decref(r);
    return VAL_ERR;
  }
  return val_int(i);
}

static Value l_count(VM *vm, const CallArgs *a) {
  SELF_LIST("count");
  if (check_args(vm, a, "count", 1, 1) < 0) return VAL_ERR;
  int64_t n = 0;
  for (size_t i = 0; i < self->n; i++) {
    int eq = val_eq(vm, self->items[i], a->pos[1]);
    if (eq < 0) return VAL_ERR;
    n += eq;
  }
  return val_int(n);
}

static Value l_sort(VM *vm, const CallArgs *a) {
  SELF_LIST("sort");
  if (a->npos != 1) return vm_raise(vm, EXC_TypeError, "sort() takes no positional arguments");
  Value key = VAL_NONE;
  bool reverse = false;
  for (size_t i = 0; i < a->nkw; i++) {
    if (strcmp(a->kwn[i]->data, "key") == 0) key = a->kwv[i];
    else if (strcmp(a->kwn[i]->data, "reverse") == 0) reverse = val_truthy(vm, a->kwv[i]) > 0;
    else return vm_raise(vm, EXC_TypeError, "'%s' is an invalid keyword argument for sort()", a->kwn[i]->data);
  }
  return list_sort(vm, self, key, reverse) < 0 ? VAL_ERR : none();
}

static Value l_reverse(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "reverse")) return VAL_ERR;
  SELF_LIST("reverse");
  for (size_t i = 0; i < self->n / 2; i++) {
    Value t = self->items[i];
    self->items[i] = self->items[self->n - 1 - i];
    self->items[self->n - 1 - i] = t;
  }
  return none();
}

static Value l_copy(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "copy")) return VAL_ERR;
  SELF_LIST("copy");
  Value out = list_new(self->n);
  for (size_t i = 0; i < self->n; i++) list_append(as_list(out), val_incref(self->items[i]));
  return out;
}

static Value l_clear(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "clear")) return VAL_ERR;
  SELF_LIST("clear");
  list_clear(self);
  return none();
}

/* __new__ called with a user subclass: the fresh container remembers its class. */
static Value tag_subclass(VM *vm, const CallArgs *a, Value r) {
  Sub *sb = val_is_err(r) ? NULL : obj_sub(r);
  if (sb && a->npos >= 1 && val_is_obj(a->pos[0], K_CLASS) && class_of(vm, r) != (Class *)a->pos[0].u.o && !sb->cls) {
    sb->cls = (Class *)val_incref(a->pos[0]).u.o;
  }
  return r;
}

static Value list_new_fn(VM *vm, const CallArgs *a) {
  if (check_args(vm, a, "list", 0, 1) < 0) return VAL_ERR;
  if (a->npos == 1) return tag_subclass(vm, a, list_new(0));
  return tag_subclass(vm, a, list_from_iterable(vm, a->pos[1]));
}

/* ---- tuple ---- */

static Value tuple_new_fn(VM *vm, const CallArgs *a) {
  if (check_args(vm, a, "tuple", 0, 1) < 0) return VAL_ERR;
  if (a->npos == 1) return tag_subclass(vm, a, tuple_new(0));
  if (val_is_obj(a->pos[1], K_TUPLE) && class_of(vm, a->pos[1]) == (Class *)a->pos[0].u.o) return val_incref(a->pos[1]);
  Value l = list_from_iterable(vm, a->pos[1]);
  if (val_is_err(l)) return l;
  if (!mem_check(vm, as_list(l)->n * sizeof(Value))) {
    val_decref(l);
    return VAL_ERR;
  }
  Value t = tuple_new(as_list(l)->n);
  for (size_t i = 0; i < as_list(l)->n; i++) as_tuple(t)->items[i] = val_incref(as_list(l)->items[i]);
  val_decref(l);
  return tag_subclass(vm, a, t);
}

static Value t_index(VM *vm, const CallArgs *a) {
  Value selfv;
  SELF_KIND(selfv, K_TUPLE, "tuple", "index");
  if (check_args(vm, a, "index", 1, 3) < 0) return VAL_ERR;
  int64_t start = 0, stop = INT64_MAX;
  if (a->npos > 2 && val_as_bound(vm, a->pos[2], &start) < 0) return VAL_ERR;
  if (a->npos > 3 && val_as_bound(vm, a->pos[3], &stop) < 0) return VAL_ERR;
  Tuple *t = as_tuple(selfv);
  if (start < 0) start = start + (int64_t)t->n < 0 ? 0 : start + (int64_t)t->n;
  if (stop < 0) stop += (int64_t)t->n;
  for (size_t i = (size_t)start; i < t->n && (int64_t)i < stop; i++) {
    int eq = val_eq(vm, t->items[i], a->pos[1]);
    if (eq < 0) return VAL_ERR;
    if (eq) return val_int((int64_t)i);
  }
  return vm_raise(vm, EXC_ValueError, "tuple.index(x): x not in tuple");
}

static Value t_count(VM *vm, const CallArgs *a) {
  Value selfv;
  SELF_KIND(selfv, K_TUPLE, "tuple", "count");
  if (check_args(vm, a, "count", 1, 1) < 0) return VAL_ERR;
  Tuple *t = as_tuple(selfv);
  int64_t n = 0;
  for (size_t i = 0; i < t->n; i++) {
    int eq = val_eq(vm, t->items[i], a->pos[1]);
    if (eq < 0) return VAL_ERR;
    n += eq;
  }
  return val_int(n);
}

/* ---- dict ---- */

#define SELF_DICT(mname) \
  Value selfv; \
  SELF_KIND(selfv, K_DICT, "dict", mname); \
  Dict *self = as_dict(selfv); \
  (void)self

static Value d_get(VM *vm, const CallArgs *a) {
  SELF_DICT("get");
  if (check_args(vm, a, "get", 1, 2) < 0) return VAL_ERR;
  Value v = dict_get(vm, self, a->pos[1]);
  if (!val_is_err(v)) return val_incref(v);
  if (!val_is_err(vm->exc)) return VAL_ERR;
  return a->npos == 3 ? val_incref(a->pos[2]) : VAL_NONE;
}

static Value d_pop(VM *vm, const CallArgs *a) {
  SELF_DICT("pop");
  if (check_args(vm, a, "pop", 1, 2) < 0) return VAL_ERR;
  Value v = dict_get(vm, self, a->pos[1]);
  if (val_is_err(v)) {
    if (!val_is_err(vm->exc)) return VAL_ERR;
    if (a->npos == 3) return val_incref(a->pos[2]);
    return vm_raise_key(vm, a->pos[1]);
  }
  Value keep = val_incref(v);
  if (dict_del(vm, self, a->pos[1]) < 0) {
    val_decref(keep);
    return VAL_ERR;
  }
  return keep;
}

static Value d_popitem(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "popitem")) return VAL_ERR;
  SELF_DICT("popitem");
  for (size_t i = self->nentries; i-- > 0;) {
    if (self->entries[i].key.tag == V_ERR) continue;
    Value t = tuple_new(2);
    as_tuple(t)->items[0] = val_incref(self->entries[i].key);
    as_tuple(t)->items[1] = val_incref(self->entries[i].value);
    Value key = as_tuple(t)->items[0];
    dict_del(vm, self, key);
    return t;
  }
  return vm_raise(vm, EXC_KeyError, "popitem(): dictionary is empty");
}

static Value d_setdefault(VM *vm, const CallArgs *a) {
  SELF_DICT("setdefault");
  if (check_args(vm, a, "setdefault", 1, 2) < 0) return VAL_ERR;
  Value v = dict_get(vm, self, a->pos[1]);
  if (!val_is_err(v)) return val_incref(v);
  if (!val_is_err(vm->exc)) return VAL_ERR;
  Value d = a->npos == 3 ? a->pos[2] : VAL_NONE;
  if (dict_set(vm, self, a->pos[1], d) < 0) return VAL_ERR;
  return val_incref(d);
}

int dict_update_from(VM *vm, Dict *self, Value src) {
  if (val_is_obj(src, K_DICT)) {
    Dict *s = as_dict(src);
    size_t pos = 0;
    Value key, value;
    int64_t hash;
    while (dict_next_held(s, &pos, &key, &value, &hash)) {
      int rc = dict_set(vm, self, key, value);
      val_decref(key);
      val_decref(value);
      if (rc < 0) return -1;
    }
    return 0;
  }
  if (val_is_obj(src, K_INSTANCE)) {  /* a mapping-like object: keys() and __getitem__ */
    Value kname = str_from_cstr("keys");
    Value km = val_getattr(vm, src, as_str(kname));
    val_decref(kname);
    if (!val_is_err(km)) {
      Value keys = vm_call(vm, km, NULL, 0, NULL, NULL, 0);
      val_decref(km);
      if (val_is_err(keys)) return -1;
      Value kit = val_iter(vm, keys);
      val_decref(keys);
      if (val_is_err(kit)) return -1;
      int rc = 0;
      for (Value k = val_next(vm, kit); !val_is_err(k); k = val_next(vm, kit)) {
        Value v = val_getitem(vm, src, k);
        if (val_is_err(v) || dict_set(vm, self, k, v) < 0) rc = -1;
        if (!val_is_err(v)) val_decref(v);
        val_decref(k);
        if (rc < 0) break;
      }
      val_decref(kit);
      return rc < 0 || !val_is_err(vm->exc) ? -1 : 0;
    }
    if (!vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_AttributeError]))) return -1;
    vm_clear_error(vm);
  }
  Value it = val_iter(vm, src);
  if (val_is_err(it)) return -1;
  for (size_t idx = 0;; idx++) {
    Value pair = val_next(vm, it);
    if (val_is_err(pair)) break;
    Value seq = list_from_iterable(vm, pair);
    if (val_is_err(seq)) {
      vm_clear_error(vm);
      vm_raise(vm, EXC_TypeError, "cannot convert dictionary update sequence element #%zu to a sequence", idx);
      val_decref(pair);
      val_decref(it);
      return -1;
    }
    val_decref(pair);
    if (as_list(seq)->n != 2) {
      vm_raise(vm, EXC_ValueError, "dictionary update sequence element #%zu has length %zu; 2 is required", idx, as_list(seq)->n);
      val_decref(seq);
      val_decref(it);
      return -1;
    }
    int rc = dict_set(vm, self, as_list(seq)->items[0], as_list(seq)->items[1]);
    val_decref(seq);
    if (rc < 0) {
      val_decref(it);
      return -1;
    }
  }
  val_decref(it);
  return val_is_err(vm->exc) ? 0 : -1;
}

static Value d_update(VM *vm, const CallArgs *a) {
  SELF_DICT("update");
  if (check_args(vm, a, "update", 0, 1) < 0) return VAL_ERR;
  if (a->npos == 2 && dict_update_from(vm, self, a->pos[1]) < 0) return VAL_ERR;
  for (size_t i = 0; i < a->nkw; i++) {
    if (dict_set(vm, self, val_obj(a->kwn[i]), a->kwv[i]) < 0) return VAL_ERR;
  }
  return none();
}

/* A list holding the keys (mode 0), values (1) or (key, value) tuples (2) of `self` in insertion order. */
Value dict_snapshot(const Dict *self, int mode) {
  Value out = list_new(self->used);
  for (size_t i = 0; i < self->nentries; i++) {
    const DictEntry *e = &self->entries[i];
    if (e->key.tag == V_ERR) continue;
    if (mode == 0) {
      list_append(as_list(out), val_incref(e->key));
    } else if (mode == 1) {
      list_append(as_list(out), val_incref(e->value));
    } else {
      Value t = tuple_new(2);
      as_tuple(t)->items[0] = val_incref(e->key);
      as_tuple(t)->items[1] = val_incref(e->value);
      list_append(as_list(out), t);
    }
  }
  return out;
}

/* keys(), values() and items() return live views: instances of the classes in lib/_dictviews.cpi. */
static Value dict_view(VM *vm, const CallArgs *a, const char *method, const char *cls_name) {
  SELF_DICT(method);
  if (check_args(vm, a, method, 0, 0) < 0) return VAL_ERR;
  Value cls = vm_lazy_name(vm, cls_name);
  if (val_is_err(cls)) return VAL_ERR;
  return vm_call1(vm, cls, selfv);
}
static Value d_keys(VM *vm, const CallArgs *a) {
  static const char *const kw_d_keys[] = {NULL};
  if (method_args(vm, a, "keys", 0, kw_d_keys, 0) < 0) return VAL_ERR;
  return dict_view(vm, a, "keys", "__dict_keys__");
}
static Value d_values(VM *vm, const CallArgs *a) {
  static const char *const kw_d_values[] = {NULL};
  if (method_args(vm, a, "values", 0, kw_d_values, 0) < 0) return VAL_ERR;
  return dict_view(vm, a, "values", "__dict_values__");
}
static Value d_items(VM *vm, const CallArgs *a) {
  static const char *const kw_d_items[] = {NULL};
  if (method_args(vm, a, "items", 0, kw_d_items, 0) < 0) return VAL_ERR;
  return dict_view(vm, a, "items", "__dict_items__");
}

static Value d_copy(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "copy")) return VAL_ERR;
  SELF_DICT("copy");
  (void)self;
  Value out = dict_new();
  if (dict_update_from(vm, as_dict(out), selfv) < 0) {
    val_decref(out);
    return VAL_ERR;
  }
  return out;
}

static Value d_clear(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "clear")) return VAL_ERR;
  SELF_DICT("clear");
  dict_clear(self);
  return none();
}

static Value d_fromkeys(VM *vm, const CallArgs *a) {  /* registered as a classmethod: pos[0] is the class */
  if (a->npos < 2 || a->npos > 3) return vm_raise(vm, EXC_TypeError, "fromkeys expected 1 or 2 arguments");
  Class *cls = val_is_obj(a->pos[0], K_CLASS) ? (Class *)a->pos[0].u.o : vm->dict_class;
  Value out = cls == vm->dict_class ? dict_new() : type_call(vm, cls, NULL, 0, NULL, NULL, 0);
  if (val_is_err(out)) return out;
  Value it = val_iter(vm, a->pos[1]);
  if (val_is_err(it)) {
    val_decref(out);
    return VAL_ERR;
  }
  Value v = a->npos == 3 ? a->pos[2] : VAL_NONE;
  for (;;) {
    Value k = val_next(vm, it);
    if (val_is_err(k)) break;
    int rc = val_setitem(vm, out, k, v);
    val_decref(k);
    if (rc < 0) {
      val_decref(it);
      val_decref(out);
      return VAL_ERR;
    }
  }
  val_decref(it);
  if (!val_is_err(vm->exc)) {
    val_decref(out);
    return VAL_ERR;
  }
  return out;
}

static Value dict_new_fn(VM *vm, const CallArgs *a) {
  if (check_args(vm, a, "dict", 0, 1) < 0) return VAL_ERR;
  Value out = dict_new();
  if (a->npos == 2 && dict_update_from(vm, as_dict(out), a->pos[1]) < 0) {
    val_decref(out);
    return VAL_ERR;
  }
  for (size_t i = 0; i < a->nkw; i++) {
    if (dict_set(vm, as_dict(out), val_obj(a->kwn[i]), a->kwv[i]) < 0) {
      val_decref(out);
      return VAL_ERR;
    }
  }
  return tag_subclass(vm, a, out);
}

/* ---- set ---- */

#define SELF_SET(mname) \
  Value selfv; \
  SELF_KIND(selfv, K_SET, "set", mname); \
  Dict *self = as_dict(selfv); \
  (void)self

static int set_add_all(VM *vm, Dict *self, Value src) {
  Value l = list_from_iterable(vm, src);
  if (val_is_err(l)) return -1;
  for (size_t i = 0; i < as_list(l)->n; i++) {
    if (dict_set(vm, self, as_list(l)->items[i], VAL_NONE) < 0) {
      val_decref(l);
      return -1;
    }
  }
  val_decref(l);
  return 0;
}

static Value s_add(VM *vm, const CallArgs *a) {
  SELF_SET("add");
  if (check_args(vm, a, "add", 1, 1) < 0) return VAL_ERR;
  return dict_set(vm, self, a->pos[1], VAL_NONE) < 0 ? VAL_ERR : none();
}

static Value s_remove(VM *vm, const CallArgs *a) {
  SELF_SET("remove");
  if (check_args(vm, a, "remove", 1, 1) < 0) return VAL_ERR;
  int r = dict_del(vm, self, a->pos[1]);
  if (r < 0) return VAL_ERR;
  if (r == 1) {
    return vm_raise_key(vm, a->pos[1]);
  }
  return none();
}

static Value s_discard(VM *vm, const CallArgs *a) {
  SELF_SET("discard");
  if (check_args(vm, a, "discard", 1, 1) < 0) return VAL_ERR;
  return dict_del(vm, self, a->pos[1]) < 0 ? VAL_ERR : none();
}

static Value s_pop(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "pop")) return VAL_ERR;
  SELF_SET("pop");
  for (size_t i = 0; i < self->nentries; i++) {
    if (self->entries[i].key.tag == V_ERR) continue;
    Value k = val_incref(self->entries[i].key);
    dict_del(vm, self, k);
    return k;
  }
  return vm_raise(vm, EXC_KeyError, "pop from an empty set");
}

static Value s_clear(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "clear")) return VAL_ERR;
  SELF_SET("clear");
  dict_clear(self);
  return none();
}

static Value s_copy(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "copy")) return VAL_ERR;
  SELF_SET("copy");
  Value out = set_new();
  if (set_add_all(vm, as_dict(out), selfv) < 0) {
    val_decref(out);
    return VAL_ERR;
  }
  if (val_isinstance(vm, selfv, vm->frozenset_class)) as_dict(out)->sub.cls = (Class *)val_incref(val_obj(vm->frozenset_class)).u.o;
  return out;
}

static Value s_update(VM *vm, const CallArgs *a) {
  SELF_SET("update");
  if (a->nkw) return vm_raise(vm, EXC_TypeError, "%s() takes no keyword arguments", "set.update");
  for (size_t i = 1; i < a->npos; i++) {
    if (set_add_all(vm, self, a->pos[i]) < 0) return VAL_ERR;
  }
  return none();
}

/* op: 0 union, 1 intersection, 2 difference, 3 symmetric difference */
Value set_combine(VM *vm, Value left, Value right, int op) {
  Value rset = right;
  Value tmp = VAL_ERR;
  if (!val_is_obj(right, K_SET)) {
    tmp = set_new();
    if (set_add_all(vm, as_dict(tmp), right) < 0) {
      val_decref(tmp);
      return VAL_ERR;
    }
    rset = tmp;
  }
  Dict *l = as_dict(left), *r = as_dict(rset);
  Value out = set_new();
  bool err = false;
  size_t pos = 0;
  Value key, value;
  int64_t hash;
  while (!err && dict_next_held(l, &pos, &key, &value, &hash)) {
    DictEntry *f = dict_find(vm, r, key, hash, &err);
    bool keep = !err && (op == 0 || (op == 1 && f) || (op == 2 && !f) || (op == 3 && !f));
    if (keep && dict_set(vm, as_dict(out), key, VAL_NONE) < 0) err = true;
    val_decref(key);
    val_decref(value);
  }
  pos = 0;
  while (!err && (op == 0 || op == 3) && dict_next_held(r, &pos, &key, &value, &hash)) {
    DictEntry *f = dict_find(vm, l, key, hash, &err);
    if (!err && (op == 0 || !f) && dict_set(vm, as_dict(out), key, VAL_NONE) < 0) err = true;
    val_decref(key);
    val_decref(value);
  }
  if (!val_is_err(tmp)) val_decref(tmp);
  if (err) {
    val_decref(out);
    return VAL_ERR;
  }
  if (val_isinstance(vm, left, vm->frozenset_class)) as_dict(out)->sub.cls = (Class *)val_incref(val_obj(class_of(vm, left))).u.o;
  return out;
}

static Value s_union(VM *vm, const CallArgs *a) {
  SELF_SET("union");
  (void)self;
  Value cur = val_incref(selfv);
  for (size_t i = 1; i < a->npos; i++) {
    Value n = set_combine(vm, cur, a->pos[i], 0);
    val_decref(cur);
    if (val_is_err(n)) return n;
    cur = n;
  }
  if (a->npos == 1) {
    val_decref(cur);
    return s_copy(vm, a);
  }
  return cur;
}

static Value s_op(VM *vm, const CallArgs *a, const char *name, int op) {
  SELF_SET(name);
  (void)self;
  if (check_args(vm, a, name, 1, 1) < 0) return VAL_ERR;
  return set_combine(vm, selfv, a->pos[1], op);
}

static Value s_intersection(VM *vm, const CallArgs *a) { return s_op(vm, a, "intersection", 1); }
static Value s_difference(VM *vm, const CallArgs *a) { return s_op(vm, a, "difference", 2); }
static Value s_symdiff(VM *vm, const CallArgs *a) { return s_op(vm, a, "symmetric_difference", 3); }

static Value s_subset_impl(VM *vm, const CallArgs *a, const char *name, bool sup, bool disjoint) {
  SELF_SET(name);
  if (check_args(vm, a, name, 1, 1) < 0) return VAL_ERR;
  Value other = set_new();
  if (set_add_all(vm, as_dict(other), a->pos[1]) < 0) {
    val_decref(other);
    return VAL_ERR;
  }
  Dict *x = sup ? as_dict(other) : self;
  Dict *y = sup ? self : as_dict(other);
  bool result = true, err = false;
  size_t pos = 0;
  Value key, value;
  int64_t hash;
  while (result && !err && dict_next_held(x, &pos, &key, &value, &hash)) {
    DictEntry *f = dict_find(vm, y, key, hash, &err);
    if (!err && (disjoint ? f != NULL : f == NULL)) result = false;
    val_decref(key);
    val_decref(value);
  }
  val_decref(other);
  return err ? VAL_ERR : val_bool(result);
}

static Value s_issubset(VM *vm, const CallArgs *a) { return s_subset_impl(vm, a, "issubset", false, false); }
static Value s_issuperset(VM *vm, const CallArgs *a) { return s_subset_impl(vm, a, "issuperset", true, false); }
static Value s_isdisjoint(VM *vm, const CallArgs *a) { return s_subset_impl(vm, a, "isdisjoint", false, true); }

static Value set_new_fn(VM *vm, const CallArgs *a) {
  if (check_args(vm, a, "set", 0, 1) < 0) return VAL_ERR;
  Value out = set_new();
  if (a->npos == 2 && set_add_all(vm, as_dict(out), a->pos[1]) < 0) {
    val_decref(out);
    return VAL_ERR;
  }
  return tag_subclass(vm, a, out);
}

static Value frozenset_new_fn(VM *vm, const CallArgs *a) {
  if (check_args(vm, a, "frozenset", 0, 1) < 0) return VAL_ERR;
  Value out = set_new();
  if (a->npos == 2 && set_add_all(vm, as_dict(out), a->pos[1]) < 0) {
    val_decref(out);
    return VAL_ERR;
  }
  Class *cls = val_is_obj(a->pos[0], K_CLASS) ? (Class *)a->pos[0].u.o : vm->frozenset_class;
  as_dict(out)->sub.cls = (Class *)val_incref(val_obj(cls)).u.o;
  return out;
}

/* ---- range and slice ---- */

static Value range_new_fn(VM *vm, const CallArgs *a) {
  if (a->nkw) return vm_raise(vm, EXC_TypeError, "range() takes no keyword arguments");
  size_t n = a->npos - 1;
  if (n < 1 || n > 3) return vm_raise(vm, EXC_TypeError, "range expected 1 to 3 arguments, got %zu", n);
  int64_t v[3] = {0, 0, 1};
  for (size_t i = 0; i < n; i++) {
    Value x = a->pos[1 + i];
    if (val_is_obj(x, K_BIGINT)) {  /* some bound needs more than 64 bits: the slower range written in Cpy2 */
      Value fn = vm_lazy_name(vm, "__big_range__");
      if (val_is_err(fn)) return fn;
      return vm_call(vm, fn, a->pos + 1, n, NULL, NULL, 0);
    }
    if (val_as_index(vm, x, &v[i]) < 0) return VAL_ERR;
  }
  int64_t start = 0, stop, step = 1;
  if (n == 1) {
    stop = v[0];
  } else {
    start = v[0];
    stop = v[1];
    if (n == 3) step = v[2];
  }
  if (step == 0) return vm_raise(vm, EXC_ValueError, "range() arg 3 must not be zero");
  return range_new(start, stop, step);
}

static Value slice_new_fn(VM *vm, const CallArgs *a) {
  size_t n = a->npos - 1;
  if (n < 1 || n > 3) return vm_raise(vm, EXC_TypeError, "slice expected 1 to 3 arguments, got %zu", n);
  if (n == 1) return slice_new(VAL_NONE, a->pos[1], VAL_NONE);
  return slice_new(a->pos[1], a->pos[2], n == 3 ? a->pos[3] : VAL_NONE);
}

static Value r_index(VM *vm, const CallArgs *a) {
  Value selfv;
  SELF_KIND(selfv, K_RANGE, "range", "index");
  if (check_args(vm, a, "index", 1, 1) < 0) return VAL_ERR;
  int c = val_contains(vm, selfv, a->pos[1]);
  if (c < 0) return VAL_ERR;
  Range *r = (Range *)selfv.u.o;
  if (!c || a->pos[1].tag != V_INT) return vm_raise(vm, EXC_ValueError, "%lld is not in range", (long long)(a->pos[1].tag == V_INT ? a->pos[1].u.i : 0));
  return val_int((a->pos[1].u.i - r->start) / r->step);
}

/* slice.indices(length) -> (start, stop, step) for a sequence of that length */
static Value sl_indices(VM *vm, const CallArgs *a) {
  Value selfv;
  SELF_KIND(selfv, K_SLICE, "slice", "indices");
  if (check_args(vm, a, "indices", 1, 1) < 0) return VAL_ERR;
  int64_t n;
  if (val_as_index(vm, a->pos[1], &n) < 0) return VAL_ERR;
  if (n < 0) return vm_raise(vm, EXC_ValueError, "length should not be negative");
  int64_t start, stop, step, count;
  if (slice_resolve(vm, (Slice *)selfv.u.o, n, &start, &stop, &step, &count) < 0) return VAL_ERR;
  Value t = tuple_new(3);
  as_tuple(t)->items[0] = val_int(start);
  as_tuple(t)->items[1] = val_int(stop);
  as_tuple(t)->items[2] = val_int(step);
  return t;
}

/* ---- dunders shared by the builtin containers, so that subclasses can delegate with super() ---- */

#define SELF_ANY(selfv) \
  if (a->npos < 1 || a->pos[0].tag != V_OBJ) return vm_raise(vm, EXC_TypeError, "descriptor requires a container object"); \
  Value selfv = a->pos[0]

static Value c_getitem(VM *vm, const CallArgs *a) {
  SELF_ANY(s);
  if (check_args(vm, a, "__getitem__", 1, 1) < 0) return VAL_ERR;
  return val_getitem_raw(vm, s, a->pos[1]);
}

static Value c_setitem(VM *vm, const CallArgs *a) {
  SELF_ANY(s);
  if (check_args(vm, a, "__setitem__", 2, 2) < 0) return VAL_ERR;
  return val_setitem_raw(vm, s, a->pos[1], a->pos[2]) < 0 ? VAL_ERR : none();
}

static Value c_delitem(VM *vm, const CallArgs *a) {
  SELF_ANY(s);
  if (check_args(vm, a, "__delitem__", 1, 1) < 0) return VAL_ERR;
  return val_delitem_raw(vm, s, a->pos[1]) < 0 ? VAL_ERR : none();
}

static Value c_len(VM *vm, const CallArgs *a) {
  SELF_ANY(s);
  int64_t n = val_len_raw(vm, s);
  return n < 0 ? VAL_ERR : val_int(n);
}

static Value c_contains(VM *vm, const CallArgs *a) {
  SELF_ANY(s);
  if (check_args(vm, a, "__contains__", 1, 1) < 0) return VAL_ERR;
  int r = val_contains_raw(vm, s, a->pos[1]);
  return r < 0 ? VAL_ERR : val_bool(r);
}

static Value c_iter(VM *vm, const CallArgs *a) {
  SELF_ANY(s);
  return val_iter_raw(vm, s);
}

static Value c_repr(VM *vm, const CallArgs *a) {
  SELF_ANY(s);
  return val_repr_raw(vm, s);
}

static Value l_init(VM *vm, const CallArgs *a) {
  SELF_LIST("__init__");
  if (check_args(vm, a, "list", 0, 1) < 0) return VAL_ERR;
  if (a->npos == 2) {
    Value tmp = list_from_iterable(vm, a->pos[1]);  /* built first: the source may be the list itself */
    if (val_is_err(tmp)) return tmp;
    for (size_t i = 0; i < self->n; i++) val_decref(self->items[i]);
    self->n = 0;
    int rc = list_extend(vm, self, tmp);
    val_decref(tmp);
    if (rc < 0) return VAL_ERR;
  }
  return none();
}

static Value d_init(VM *vm, const CallArgs *a) {
  Value selfv;
  SELF_KIND(selfv, K_DICT, "dict", "__init__");
  if (check_args(vm, a, "dict", 0, 1) < 0) return VAL_ERR;
  if (a->npos == 2 && dict_update_from(vm, as_dict(selfv), a->pos[1]) < 0) return VAL_ERR;
  for (size_t i = 0; i < a->nkw; i++) {
    if (dict_set(vm, as_dict(selfv), val_obj(a->kwn[i]), a->kwv[i]) < 0) return VAL_ERR;
  }
  return none();
}

static Value s_init(VM *vm, const CallArgs *a) {
  Value selfv;
  SELF_KIND(selfv, K_SET, "set", "__init__");
  if (check_args(vm, a, "set", 0, 1) < 0) return VAL_ERR;
  if (a->npos == 2 && set_add_all(vm, as_dict(selfv), a->pos[1]) < 0) return VAL_ERR;
  return none();
}

#define CONTAINER_DUNDERS \
  {"__getitem__", c_getitem}, {"__len__", c_len}, {"__contains__", c_contains}, {"__iter__", c_iter}, {"__repr__", c_repr}

void types_seq_init(VM *vm) {
  static const MethodDef list_defs[] = {
      {"append", l_append}, {"extend", l_extend}, {"insert", l_insert}, {"pop", l_pop},   {"remove", l_remove},
      {"index", l_index},   {"count", l_count},   {"sort", l_sort},     {"reverse", l_reverse},
      {"copy", l_copy},     {"clear", l_clear},   {"__new__", list_new_fn}, {"__init__", l_init},
      {"__setitem__", c_setitem}, {"__delitem__", c_delitem}, CONTAINER_DUNDERS,
  };
  static const MethodDef tuple_defs[] = {{"index", t_index}, {"count", t_count}, {"__new__", tuple_new_fn}, CONTAINER_DUNDERS};
  static const MethodDef dict_defs[] = {
      {"get", d_get},       {"pop", d_pop},       {"popitem", d_popitem}, {"setdefault", d_setdefault},
      {"update", d_update}, {"keys", d_keys},     {"values", d_values},   {"items", d_items},
      {"copy", d_copy},     {"clear", d_clear},   {"fromkeys", d_fromkeys}, {"__new__", dict_new_fn}, {"__init__", d_init},
      {"__setitem__", c_setitem}, {"__delitem__", c_delitem}, CONTAINER_DUNDERS,
  };
  static const MethodDef set_defs[] = {
      {"add", s_add},           {"remove", s_remove},         {"discard", s_discard},     {"pop", s_pop},
      {"clear", s_clear},       {"copy", s_copy},             {"update", s_update},       {"union", s_union},
      {"intersection", s_intersection}, {"difference", s_difference}, {"symmetric_difference", s_symdiff},
      {"issubset", s_issubset}, {"issuperset", s_issuperset}, {"isdisjoint", s_isdisjoint}, {"__new__", set_new_fn}, {"__init__", s_init},
      {"__len__", c_len}, {"__contains__", c_contains}, {"__iter__", c_iter}, {"__repr__", c_repr},
  };
  static const MethodDef range_defs[] = {{"index", r_index}, {"__new__", range_new_fn}};
  static const MethodDef slice_defs[] = {{"__new__", slice_new_fn}, {"indices", sl_indices}};
  register_methods(vm, vm->list_class, list_defs, sizeof list_defs / sizeof *list_defs);
  register_methods(vm, vm->tuple_class, tuple_defs, sizeof tuple_defs / sizeof *tuple_defs);
  register_methods(vm, vm->dict_class, dict_defs, sizeof dict_defs / sizeof *dict_defs);
  register_classmethod(vm, vm->dict_class, "fromkeys");
  register_methods(vm, vm->set_class, set_defs, sizeof set_defs / sizeof *set_defs);
  static const MethodDef frozenset_defs[] = {
      {"copy", s_copy},         {"union", s_union},           {"intersection", s_intersection},
      {"difference", s_difference}, {"symmetric_difference", s_symdiff}, {"issubset", s_issubset},
      {"issuperset", s_issuperset}, {"isdisjoint", s_isdisjoint}, {"__new__", frozenset_new_fn},
      {"__len__", c_len},       {"__contains__", c_contains}, {"__iter__", c_iter}, {"__repr__", c_repr},
  };
  register_methods(vm, vm->frozenset_class, frozenset_defs, sizeof frozenset_defs / sizeof *frozenset_defs);
  register_methods(vm, vm->range_class, range_defs, sizeof range_defs / sizeof *range_defs);
  register_methods(vm, vm->slice_class, slice_defs, sizeof slice_defs / sizeof *slice_defs);
}
