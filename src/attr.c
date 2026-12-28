/* attr.c - classes (MRO, lookup), type queries and attribute access. */
#include <stdlib.h>
#include <string.h>

#include "buf.h"
#include "code.h"
#include "types.h"
#include "vm.h"

/* ---- type queries ---- */

Class *class_of(VM *vm, Value v) {
  switch (v.tag) {
    case V_NONE: return vm->none_class;
    case V_BOOL: return vm->bool_class;
    case V_INT: return vm->int_class;
    case V_FLOAT: return vm->float_class;
    case V_ERR: return vm->object_class;
    default: break;
  }
  switch (v.u.o->kind) {
    case K_STR: return v.u.o->has_sub ? ((Sub *)((char *)v.u.o - sizeof(Sub)))->cls : vm->str_class;
    case K_TUPLE: return ((Tuple *)v.u.o)->sub.cls ? ((Tuple *)v.u.o)->sub.cls : vm->tuple_class;
    case K_LIST: return ((List *)v.u.o)->sub.cls ? ((List *)v.u.o)->sub.cls : vm->list_class;
    case K_DICT: return ((Dict *)v.u.o)->sub.cls ? ((Dict *)v.u.o)->sub.cls : vm->dict_class;
    case K_SET: return ((Dict *)v.u.o)->sub.cls ? ((Dict *)v.u.o)->sub.cls : vm->set_class;
    case K_RANGE: return vm->range_class;
    case K_SLICE: return vm->slice_class;
    case K_ITER: return ((Iter *)v.u.o)->cls ? ((Iter *)v.u.o)->cls : vm->iterator_class;
    case K_FUNC: return vm->function_class;
    case K_BUILTIN: return vm->builtin_class;
    case K_BOUND: return vm->method_class;
    case K_CELL: return vm->cell_class;
    case K_CODE: return vm->code_class;
    case K_CLASS: return ((Class *)v.u.o)->meta ? ((Class *)v.u.o)->meta : vm->type_class;
    case K_INSTANCE: return ((Instance *)v.u.o)->cls;
    case K_MODULE: return vm->module_class;
    case K_BIGINT: return vm->int_class;
    case K_BYTES: return v.u.o->has_sub ? ((Sub *)((char *)v.u.o - sizeof(Sub)))->cls : vm->bytes_class;
    case K_BYTEARRAY: return v.u.o->has_sub ? ((Sub *)((char *)v.u.o - sizeof(Sub)))->cls : vm->bytearray_class;
  }
  return vm->object_class;
}

const char *val_type_name(VM *vm, Value v) { return class_of(vm, v)->name->data; }

bool class_is_subclass(Class *cls, Class *base) {
  for (size_t i = 0; i < cls->nmro; i++) {
    if (cls->mro[i] == base) return true;
  }
  return false;
}

bool val_isinstance(VM *vm, Value v, Class *cls) {
  Class *c = class_of(vm, v);
  if (class_is_subclass(c, cls)) return true;
  /* bool is an int, int is not a float, etc. are all expressed through the MRO of the built-in classes */
  return false;
}

static Value mro_find(const Class *cls, Str *name) {
  for (size_t i = 0; i < cls->nmro; i++) {
    Value v = dict_get_str(cls->mro[i]->dict, name);
    if (!val_is_err(v)) return v;
  }
  return VAL_ERR;
}

/* The attribute cache: what a name resolves to along a class's MRO, misses included. An entry is good while no class
 * namespace has changed (class_epoch). The value is borrowed from a namespace, which therefore still holds it; the
 * name is referenced, so that no other string can turn up at its address. Guarded by the GIL. */
#define CACHE_SIZE 4096
typedef struct CacheEntry {
  uint64_t id, epoch;
  Str *name;
  Value value;
} CacheEntry;
static CacheEntry cache[CACHE_SIZE];

Value class_lookup(Class *cls, Str *name) {
  CacheEntry *e = &cache[(((uintptr_t)name >> 4) ^ (cls->id * 0x9E3779B1u)) & (CACHE_SIZE - 1)];
  if (e->id == cls->id && e->name == name && e->epoch == class_epoch) return e->value;
  uint64_t epoch = class_epoch;
  Value v = mro_find(cls, name);
  if (e->name != name) {
    val_incref(val_obj(name));
    if (e->name) val_decref(val_obj(e->name));
  }
  *e = (CacheEntry){cls->id, epoch, name, v};
  return v;
}

void attr_cache_clear(void) {
  for (size_t i = 0; i < CACHE_SIZE; i++) {
    if (cache[i].name) val_decref(val_obj(cache[i].name));
    cache[i] = (CacheEntry){0, 0, NULL, VAL_ERR};
  }
}

Value class_lookup_cstr(Class *cls, const char *name) {
  Value key = str_from_cstr(name);
  Value v = mro_find(cls, as_str(key));  /* a fresh string: caching it would only push useful entries out */
  val_decref(key);
  return v;
}

/* ---- C3 linearisation ---- */

typedef struct MroList {
  Class **items;
  size_t n, pos;
} MroList;

static bool in_tail(const MroList *l, Class *c) {
  for (size_t i = l->pos + 1; i < l->n; i++) {
    if (l->items[i] == c) return true;
  }
  return false;
}

int class_set_mro(VM *vm, Class *cls) {
  size_t nb = cls->bases->n;
  MroList *lists = xcalloc((nb + 1) * sizeof *lists);
  size_t total = 1;
  for (size_t i = 0; i < nb; i++) {
    Class *b = (Class *)cls->bases->items[i].u.o;
    lists[i].items = b->mro;
    lists[i].n = b->nmro;
    total += b->nmro;
  }
  Class **bases_list = xmalloc((nb + 1) * sizeof *bases_list);
  for (size_t i = 0; i < nb; i++) bases_list[i] = (Class *)cls->bases->items[i].u.o;
  lists[nb].items = bases_list;
  lists[nb].n = nb;

  Class **out = xmalloc((total + 1) * sizeof *out);
  size_t nout = 0;
  out[nout++] = cls;
  bool ok = true;
  for (;;) {
    Class *pick = NULL;
    bool any = false;
    for (size_t i = 0; i <= nb && !pick; i++) {
      if (lists[i].pos >= lists[i].n) continue;
      any = true;
      Class *cand = lists[i].items[lists[i].pos];
      bool blocked = false;
      for (size_t j = 0; j <= nb; j++) {
        if (in_tail(&lists[j], cand)) {
          blocked = true;
          break;
        }
      }
      if (!blocked) pick = cand;
    }
    if (!any) break;
    if (!pick) {
      ok = false;
      break;
    }
    out[nout++] = pick;
    for (size_t i = 0; i <= nb; i++) {
      if (lists[i].pos < lists[i].n && lists[i].items[lists[i].pos] == pick) lists[i].pos++;
    }
  }
  free(lists);
  free(bases_list);
  if (!ok) {
    free(out);
    vm_raise(vm, EXC_TypeError, "Cannot create a consistent method resolution order (MRO) for bases of '%s'", cls->name->data);
    return -1;
  }
  free(cls->mro);
  cls->mro = out;
  cls->nmro = nout;
  return 0;
}

/* The names listed in a __slots__ value: a string, or a tuple or list of strings. */
static size_t slot_items(const Value *slots, const Value **items) {
  if (val_is_obj(*slots, K_TUPLE)) {
    *items = as_tuple(*slots)->items;
    return as_tuple(*slots)->n;
  }
  if (val_is_obj(*slots, K_LIST)) {
    *items = as_list(*slots)->items;
    return as_list(*slots)->n;
  }
  *items = slots;
  return val_is_str(*slots) ? 1 : 0;
}

/* Instances of these are not K_INSTANCE objects, so they cannot hold slots. */
static bool builtin_layout(VM *vm, const Class *cls) {
  for (size_t i = 1; i < cls->nmro; i++) {
    const Class *c = cls->mro[i];
    if (c == vm->str_class || c == vm->bytes_class || c == vm->bytearray_class || c == vm->list_class ||
        c == vm->tuple_class || c == vm->dict_class || c == vm->set_class || c == vm->frozenset_class ||
        c == vm->type_class) {
      return true;
    }
  }
  return false;
}

static void add_member(VM *vm, Class *cls, Str *name, uint32_t index) {
  Value m = instance_new(vm->member_class);
  Instance *d = (Instance *)m.u.o;
  d->slots[0] = val_incref(val_obj(cls));
  d->slots[1] = val_int(index);
  Value key = str_from_cstr("__name__");
  dict_set_str(d->dict, as_str(key), val_obj(name));
  val_decref(key);
  dict_set_str(cls->dict, name, m);
  val_decref(m);
}

/* "__x" listed in class C is the attribute _C__x. */
static Value mangled(const Class *cls, Str *s) {
  const char *c = cls->name->data;
  while (*c == '_') c++;
  size_t n = s->len;
  if (!*c || n < 3 || s->data[0] != '_' || s->data[1] != '_' || (s->data[n - 1] == '_' && s->data[n - 2] == '_')) {
    return val_incref(val_obj(s));
  }
  Buf b = {0};
  buf_putc(&b, '_');
  buf_cstr(&b, c);
  buf_add(&b, s->data, n);
  return buf_to_str(&b);
}

static void set_slot_only(VM *vm, Class *cls) {
  Value slots = dict_get_cstr(cls->dict, "__slots__");
  if (val_is_err(slots)) return;
  const Value *items;
  size_t n = slot_items(&slots, &items);
  for (size_t i = 0; i < n; i++) {
    if (val_is_str(items[i]) && strcmp(as_str(items[i])->data, "__dict__") == 0) return;
  }
  for (size_t i = 0; i < cls->bases->n; i++) {
    const Class *b = (const Class *)cls->bases->items[i].u.o;
    bool builtin = b == vm->object_class || b == vm->list_class || b == vm->dict_class || b == vm->str_class ||
                   b == vm->tuple_class || b == vm->set_class || b == vm->frozenset_class || b == vm->bytes_class ||
                   b == vm->bytearray_class;
    if (!builtin && !b->slot_only && !b->no_dict) return;
  }
  cls->slot_only = true;
}

static bool slot_declared(const Class *cls, const Str *name) {
  for (size_t i = 0; i < cls->nmro; i++) {
    Value slots = dict_get_cstr(cls->mro[i]->dict, "__slots__");
    if (val_is_err(slots)) continue;
    const Value *items;
    size_t n = slot_items(&slots, &items);
    for (size_t k = 0; k < n; k++) {
      if (!val_is_str(items[k])) continue;
      Value m = mangled(cls->mro[i], as_str(items[k]));
      bool same = str_eq(as_str(m), name);
      val_decref(m);
      if (same) return true;
    }
  }
  return false;
}

/* Lays out the instance: the slots of the base with the most of them first, then one member descriptor per name. */
static int class_apply_slots(VM *vm, Class *cls) {
  if (!vm->member_class) return 0;
  if (builtin_layout(vm, cls)) {  /* not K_INSTANCE: the values live in the attribute dict, restricted to the names */
    if (cls != vm->type_class && !class_is_subclass(cls, vm->type_class)) set_slot_only(vm, cls);
    return 0;
  }
  const Class *layout = NULL;
  for (size_t i = 0; i < cls->bases->n; i++) {
    const Class *b = (const Class *)cls->bases->items[i].u.o;
    if (b->nslots && (!layout || b->nslots > layout->nslots)) layout = b;
  }
  for (size_t i = 0; i < cls->bases->n; i++) {
    Class *b = (Class *)cls->bases->items[i].u.o;
    if (b->nslots && !class_is_subclass((Class *)(uintptr_t)layout, b)) {
      vm_raise(vm, EXC_TypeError, "multiple bases have instance lay-out conflict%s", "");
      return -1;
    }
  }
  cls->nslots = layout ? layout->nslots : 0;
  Value slots = dict_get_cstr(cls->dict, "__slots__");
  if (val_is_err(slots) || !(val_is_str(slots) || val_is_obj(slots, K_TUPLE) || val_is_obj(slots, K_LIST))) return 0;
  const Value *items;
  size_t n = slot_items(&slots, &items);
  bool no_dict = true, no_weakref = true;
  for (size_t i = 0; i < cls->bases->n; i++) {
    const Class *b = (const Class *)cls->bases->items[i].u.o;
    if (b == vm->object_class) continue;
    no_dict = no_dict && b->no_dict;
    no_weakref = no_weakref && b->no_weakref;
  }
  for (size_t i = 0; i < n; i++) {
    if (!val_is_str(items[i])) {
      vm_raise(vm, EXC_TypeError, "__slots__ items must be strings, not '%s'", val_type_name(vm, items[i]));
      return -1;
    }
    Str *s = as_str(items[i]);
    if (strcmp(s->data, "__dict__") == 0) {
      no_dict = false;
      continue;
    }
    if (strcmp(s->data, "__weakref__") == 0) {
      no_weakref = false;
      continue;
    }
    if (!val_is_err(dict_get_str(cls->dict, s))) {
      vm_raise(vm, EXC_ValueError, "'%s' in __slots__ conflicts with class variable", s->data);
      return -1;
    }
    Value name = mangled(cls, s);
    add_member(vm, cls, as_str(name), cls->nslots++);
    val_decref(name);
  }
  cls->no_dict = no_dict;
  cls->no_weakref = no_weakref;
  return 0;
}

static bool is_member(VM *vm, Value v) { return val_is_obj(v, K_INSTANCE) && ((Instance *)v.u.o)->cls == vm->member_class; }

/* The storage a member descriptor names inside obj; NULL with TypeError pending if obj is not of its class. */
static Value *member_slot(VM *vm, Value member, Value obj) {
  const Instance *d = (const Instance *)member.u.o;
  Class *owner = (Class *)d->slots[0].u.o;
  if (val_is_obj(obj, K_INSTANCE) && class_is_subclass(((Instance *)obj.u.o)->cls, owner)) {
    return &((Instance *)obj.u.o)->slots[d->slots[1].u.i];
  }
  vm_raise(vm, EXC_TypeError, "descriptor for '%s' objects doesn't apply to a '%s' object", owner->name->data,
           val_type_name(vm, obj));
  return NULL;
}

Value member_get(VM *vm, Value member, Value obj) {
  Value *slot = member_slot(vm, member, obj);
  if (!slot) return VAL_ERR;
  if (!val_is_err(*slot)) return val_incref(*slot);
  Value name = dict_get_cstr(((Instance *)member.u.o)->dict, "__name__");
  return vm_raise(vm, EXC_AttributeError, "'%s' object has no attribute '%s'", val_type_name(vm, obj), as_str(name)->data);
}

/* v = VAL_ERR deletes. */
int member_set(VM *vm, Value member, Value obj, Value v) {
  Value *slot = member_slot(vm, member, obj);
  if (!slot) return -1;
  Value old = *slot;
  if (val_is_err(v) && val_is_err(old)) {
    Value name = dict_get_cstr(((Instance *)member.u.o)->dict, "__name__");
    vm_raise(vm, EXC_AttributeError, "'%s' object has no attribute '%s'", val_type_name(vm, obj), as_str(name)->data);
    return -1;
  }
  *slot = val_is_err(v) ? v : val_incref(v);
  if (!val_is_err(old)) val_decref(old);  /* last: a finalizer may look at the slot */
  return 0;
}

Value instance_field(const Instance *inst, const char *name) {
  if (inst->dict) {
    Value v = dict_get_cstr(inst->dict, name);
    if (!val_is_err(v)) return v;
  }
  Value m = class_lookup_cstr(inst->cls, name);
  if (val_is_obj(m, K_INSTANCE) && ((Instance *)m.u.o)->nslots == 2 && val_is_obj(((Instance *)m.u.o)->slots[0], K_CLASS)) {
    return inst->slots[((Instance *)m.u.o)->slots[1].u.i];
  }
  return VAL_ERR;
}

Class *class_new(VM *vm, Str *name, Tuple *bases, Dict *dict) {
  Class *cls = obj_alloc(sizeof(Class), K_CLASS);
  static uint64_t last_id;
  cls->id = ++last_id;
  cls->name = (Str *)val_incref(val_obj(name)).u.o;
  if (bases->n == 0 && vm->object_class) {
    Value t = tuple_new(1);
    as_tuple(t)->items[0] = val_incref(val_obj(vm->object_class));
    cls->bases = as_tuple(t);
  } else {
    cls->bases = (Tuple *)val_incref(val_obj(bases)).u.o;
  }
  cls->dict = dict ? (Dict *)val_incref(val_obj(dict)).u.o : as_dict(dict_new());
  cls->dict->watched = true;
  class_epoch++;
  if (!val_is_err(dict_get_cstr(cls->dict, "__del__"))) obj_del_possible = true;
  if (!val_is_err(dict_get_cstr(cls->dict, "__getattribute__"))) obj_getattribute_possible = true;
  if (class_set_mro(vm, cls) < 0) {
    val_decref(val_obj(cls));
    return NULL;
  }
  if (class_apply_slots(vm, cls) < 0) {
    val_decref(val_obj(cls));
    return NULL;
  }
  return cls;
}

/* ---- attribute access ---- */

static Value attr_error(VM *vm, Value obj, Str *name) {
  if (val_is_obj(obj, K_CLASS)) {
    return vm_raise(vm, EXC_AttributeError, "type object '%s' has no attribute '%s'", ((Class *)obj.u.o)->name->data, name->data);
  }
  if (val_is_obj(obj, K_MODULE)) {
    return vm_raise(vm, EXC_AttributeError, "module '%s' has no attribute '%s'", ((ModuleObj *)obj.u.o)->name->data, name->data);
  }
  return vm_raise(vm, EXC_AttributeError, "'%s' object has no attribute '%s'", val_type_name(vm, obj), name->data);
}

/* A property found on the class wins over the instance dict (it is a data descriptor). */
static bool is_property(VM *vm, Value v) { return v.tag == V_OBJ && v.u.o->kind == K_INSTANCE && ((Instance *)v.u.o)->cls == vm->property_class; }

/* A user-defined descriptor method (__get__/__set__/__delete__) of an instance found on a class, or VAL_ERR. */
static Value user_descr_method(Value v, const char *method) {
  if (!val_is_obj(v, K_INSTANCE)) return VAL_ERR;
  Value h = class_lookup_cstr(((Instance *)v.u.o)->cls, method);
  return val_is_obj(h, K_FUNC) ? h : VAL_ERR;
}

/* Data descriptors (property, or a class with __set__/__delete__) win over the instance dict. */
static bool is_data_descr(VM *vm, Value v) {
  return is_property(vm, v) || is_member(vm, v) || !val_is_err(user_descr_method(v, "__set__")) ||
         !val_is_err(user_descr_method(v, "__delete__"));
}

static bool name_is(Str *name, const char *s) { return name->len == strlen(s) && memcmp(name->data, s, name->len) == 0; }

/* Attribute lookup on a super() proxy: search the MRO of the instance's class after the current class. */
static Value super_getattr(VM *vm, Instance *proxy, Str *name) {
  Value self = dict_get_str(proxy->dict, vm->names[N_self_attr]);
  Value here = dict_get_str(proxy->dict, vm->names[N_thisclass]);
  /* super() in a classmethod: self is the class itself. In a metaclass method self is a class too, but an instance of `here`. */
  bool on_class = val_is_obj(self, K_CLASS) && class_is_subclass((Class *)self.u.o, (Class *)here.u.o);
  Class *start = on_class ? (Class *)self.u.o : class_of(vm, self);
  size_t i = 0;
  while (i < start->nmro && start->mro[i] != (Class *)here.u.o) i++;
  for (i++; i < start->nmro; i++) {
    Value v = dict_get_str(start->mro[i]->dict, name);
    if (val_is_err(v)) continue;
    return descr_get(vm, v, on_class ? VAL_ERR : self, on_class ? (Class *)self.u.o : start);
  }
  return vm_raise(vm, EXC_AttributeError, "'super' object has no attribute '%s'", name->data);
}

bool obj_getattribute_possible;

Str *attr_name_arg(VM *vm, Value v) {
  if (val_is_str(v)) return as_str(v);
  vm_raise(vm, EXC_TypeError, "attribute name must be string, not '%s'", val_type_name(vm, v));
  return NULL;
}

/* The ordinary lookup on an instance: data descriptors, the instance dict, other class attributes; `fallback` adds the
 * class's __getattr__ for a miss (the part of the lookup that does not belong to object.__getattribute__). */
static Value instance_getattr(VM *vm, Value obj, Instance *inst, Str *name, bool fallback) {
  Value cv = class_lookup(inst->cls, name);
  if (!val_is_err(cv) && is_data_descr(vm, cv)) {
    Value r = descr_get(vm, cv, obj, inst->cls);
    if (val_is_err(r) && fallback && is_member(vm, cv) &&
        vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_AttributeError]))) {
      Value ga = class_lookup(inst->cls, vm->names[N_getattr]);  /* an unset slot falls back to __getattr__ */
      if (!val_is_err(ga)) {
        vm_clear_error(vm);
        return vm_call2(vm, ga, obj, val_obj(name));
      }
    }
    return r;
  }
  Value v = inst->dict ? dict_get_str(inst->dict, name) : VAL_ERR;
  if (!val_is_err(v)) return val_incref(v);
  v = cv;
  if (!val_is_err(v)) return descr_get(vm, v, obj, inst->cls);
  if (name_is(name, "__class__")) return val_incref(val_obj(inst->cls));
  if (name_is(name, "__dict__") && inst->dict) return val_incref(val_obj(inst->dict));
  if (name_is(name, "__doc__")) return VAL_NONE;
  if (fallback) {
    Value ga = class_lookup(inst->cls, vm->names[N_getattr]);
    if (!val_is_err(ga)) return vm_call2(vm, ga, obj, val_obj(name));
  }
  return attr_error(vm, obj, name);
}

Value val_getattr_default(VM *vm, Value obj, Str *name) {
  if (val_is_obj(obj, K_INSTANCE) && ((Instance *)obj.u.o)->cls != vm->super_class) {
    return instance_getattr(vm, obj, (Instance *)obj.u.o, name, false);
  }
  return val_getattr(vm, obj, name);
}

Value val_getattr(VM *vm, Value obj, Str *name) {
  if (val_is_obj(obj, K_INSTANCE)) {
    Instance *inst = (Instance *)obj.u.o;
    if (inst->cls == vm->super_class) return super_getattr(vm, inst, name);
    if (obj_getattribute_possible) {
      Value gb = class_lookup(inst->cls, vm->names[N_getattribute]);
      if (val_is_obj(gb, K_FUNC)) {  /* a user __getattribute__; __getattr__ still catches its AttributeError */
        Value r = vm_call2(vm, gb, obj, val_obj(name));
        if (!val_is_err(r)) return r;
        Value ga = class_lookup(inst->cls, vm->names[N_getattr]);
        if (val_is_err(ga) || !val_isinstance(vm, vm->exc, vm->exc_class[EXC_AttributeError])) return VAL_ERR;
        vm_clear_error(vm);
        return vm_call2(vm, ga, obj, val_obj(name));
      }
    }
    return instance_getattr(vm, obj, inst, name, true);
  }
  if (val_is_obj(obj, K_CLASS)) {
    Class *cls = (Class *)obj.u.o;
    Value v = class_lookup(cls, name);
    if (!val_is_err(v)) return descr_get(vm, v, VAL_ERR, cls);
    if (name_is(name, "__name__")) return val_incref(val_obj(cls->name));
    if (name_is(name, "__class__")) return val_incref(val_obj(cls->meta ? cls->meta : vm->type_class));
    if (cls->meta) {  /* attributes of the metaclass: methods bind to the class itself */
      Value mv = class_lookup(cls->meta, name);
      if (!val_is_err(mv)) return descr_get(vm, mv, obj, cls->meta);
    }
    if (name_is(name, "__doc__")) return VAL_NONE;
    if (name_is(name, "__module__")) return str_from_cstr("builtins");  /* native classes have no module in their dict */
    if (name_is(name, "__qualname__")) return val_incref(val_obj(cls->name));
    if (name_is(name, "__bases__")) return val_incref(val_obj(cls->bases));
    if (name_is(name, "__dict__")) {  /* read-only, as in CPython */
      Value proxy = vm_lazy_name(vm, "__mappingproxy__");
      if (val_is_err(proxy)) return VAL_ERR;
      return vm_call1(vm, proxy, val_obj(cls->dict));
    }
    if (name_is(name, "__mro__")) {
      Value t = tuple_new(cls->nmro);
      for (size_t i = 0; i < cls->nmro; i++) as_tuple(t)->items[i] = val_incref(val_obj(cls->mro[i]));
      return t;
    }
    return attr_error(vm, obj, name);
  }
  if (val_is_obj(obj, K_MODULE)) {
    ModuleObj *m = (ModuleObj *)obj.u.o;
    Value v = dict_get_str(m->dict, name);
    if (!val_is_err(v)) return val_incref(v);
    if (name_is(name, "__name__")) return val_incref(val_obj(m->name));
    if (name_is(name, "__dict__")) return val_incref(val_obj(m->dict));
    Value hook = dict_get_cstr(m->dict, "__getattr__");  /* PEP 562 */
    if (val_is_obj(hook, K_FUNC) || val_is_obj(hook, K_BUILTIN)) return vm_call1(vm, hook, val_obj(name));
    return attr_error(vm, obj, name);
  }
  if (val_is_obj(obj, K_ITER) && ((Iter *)obj.u.o)->getattr) {
    Value hv = ((Iter *)obj.u.o)->getattr(vm, (Iter *)obj.u.o, name);
    if (!val_is_err(hv) || !val_is_err(vm->exc)) return hv;
  }
  if (val_is_obj(obj, K_SLICE)) {
    Slice *sl = (Slice *)obj.u.o;
    if (name_is(name, "start")) return val_incref(sl->start);
    if (name_is(name, "stop")) return val_incref(sl->stop);
    if (name_is(name, "step")) return val_incref(sl->step);
  }
  if (val_is_obj(obj, K_CODE)) {
    const Code *co = (const Code *)obj.u.o;
    if (name_is(name, "co_name")) return val_incref(val_obj(co->name));
    if (name_is(name, "co_qualname")) return val_incref(val_obj(co->qualname));
    if (name_is(name, "co_filename")) return val_incref(val_obj(co->filename));
    if (name_is(name, "co_firstlineno")) return val_int(co->firstline);
    if (name_is(name, "co_argcount")) return val_int((int64_t)co->argcount);
    if (name_is(name, "co_posonlyargcount")) return val_int((int64_t)co->posonlycount);
    if (name_is(name, "co_kwonlyargcount")) return val_int((int64_t)co->kwonlycount);
    if (name_is(name, "co_varnames")) return val_incref(val_obj(co->varnames));
    if (name_is(name, "co_cellvars")) return val_incref(val_obj(co->cellnames));
    if (name_is(name, "co_freevars")) return val_incref(val_obj(co->freenames));
    if (name_is(name, "co_names")) return val_incref(val_obj(co->names));
    if (name_is(name, "co_consts")) return val_incref(val_obj(co->consts));
  }
  if (val_is_obj(obj, K_FUNC)) {
    Func *fn = as_func(obj);
    if (fn->attrs) {
      Value av = dict_get_str(fn->attrs, name);
      if (!val_is_err(av)) return val_incref(av);
    }
    if (name_is(name, "__name__")) return val_incref(val_obj(fn->name));
    if (fn->meta) {
      Value mv = dict_get_str(fn->meta, name);
      if (!val_is_err(mv)) return val_incref(mv);
    }
    if (name_is(name, "__qualname__")) return val_incref(val_obj(fn->code->qualname));
    if (name_is(name, "__code__")) return val_incref(val_obj(fn->code));
    if (name_is(name, "__doc__")) return fn->code->doc ? val_incref(val_obj(fn->code->doc)) : VAL_NONE;
    if (name_is(name, "__module__")) {
      Value mn = dict_get_cstr(fn->globals, "__name__");
      return val_is_err(mn) ? VAL_NONE : val_incref(mn);
    }
    if (name_is(name, "__dict__")) {
      if (!fn->attrs) fn->attrs = (Dict *)dict_new().u.o;
      return val_incref(val_obj(fn->attrs));
    }
    if (name_is(name, "__annotations__")) {
      if (!fn->attrs) fn->attrs = (Dict *)dict_new().u.o;
      Value d = dict_new();
      if (dict_set_str(fn->attrs, name, d) < 0) return VAL_ERR;
      return d;
    }
    if (name_is(name, "__defaults__")) return fn->defaults ? val_incref(val_obj(fn->defaults)) : VAL_NONE;
    if (name_is(name, "__kwdefaults__")) return fn->kwdefaults ? val_incref(val_obj(fn->kwdefaults)) : VAL_NONE;
  }
  if (name_is(name, "__dict__")) {
    Sub *sb = obj_sub(obj);
    if (sb && sb->cls && !sb->cls->slot_only) {
      if (!sb->attrs) sb->attrs = (Dict *)dict_new().u.o;
      return val_incref(val_obj(sb->attrs));
    }
  }
  if (obj.tag == V_INT || obj.tag == V_BOOL || val_is_obj(obj, K_BIGINT)) {  /* numbers' data attributes */
    if (name_is(name, "real") || name_is(name, "numerator")) return obj.tag == V_BOOL ? val_int(obj.u.i) : val_incref(obj);
    if (name_is(name, "imag")) return val_int(0);
    if (name_is(name, "denominator")) return val_int(1);
  }
  if (obj.tag == V_FLOAT) {
    if (name_is(name, "real")) return obj;
    if (name_is(name, "imag")) return val_float(0.0);
  }
  if (val_is_obj(obj, K_BUILTIN) && name_is(name, "__name__")) return str_from_cstr(((Builtin *)obj.u.o)->name);
  if (val_is_obj(obj, K_BOUND)) {
    Bound *b = (Bound *)obj.u.o;
    if (name_is(name, "__self__")) return val_incref(b->self);
    if (name_is(name, "__func__")) return val_incref(b->func);
    if (name_is(name, "__name__")) return val_getattr(vm, b->func, name);
    if (val_is_obj(b->func, K_FUNC)) {  /* other attributes read through to the function */
      Func *fn = as_func(b->func);
      if (fn->attrs) {
        Value av = dict_get_str(fn->attrs, name);
        if (!val_is_err(av)) return val_incref(av);
      }
      if (name_is(name, "__qualname__") || name_is(name, "__doc__") || name_is(name, "__module__")) return val_getattr(vm, b->func, name);
    }
  }
  Class *cls = class_of(vm, obj);
  Value v = class_lookup(cls, name);
  Sub *sb = obj_sub(obj);
  if (sb && sb->cls) {  /* instance of a user subclass of a builtin container: properties, then its own attributes */
    if (!val_is_err(v) && is_property(vm, v)) return descr_get(vm, v, obj, cls);
    if (sb->attrs) {
      Value av = dict_get_str(sb->attrs, name);
      if (!val_is_err(av)) return val_incref(av);
    }
    if (!val_is_err(v)) return descr_get(vm, v, obj, cls);
  }
  if (!val_is_err(v)) return descr_get(vm, v, obj, cls);
  if (name_is(name, "__class__")) return val_incref(val_obj(cls));
  if (name_is(name, "__doc__")) return VAL_NONE;
  return attr_error(vm, obj, name);
}

static Dict *writable_dict(Value obj) {
  Sub *sb = obj_sub(obj);
  if (sb && sb->cls) {
    if (!sb->attrs) sb->attrs = (Dict *)dict_new().u.o;
    return sb->attrs;
  }
  if (val_is_obj(obj, K_INSTANCE)) return ((Instance *)obj.u.o)->dict;
  if (val_is_obj(obj, K_CLASS)) return ((Class *)obj.u.o)->dict;
  if (val_is_obj(obj, K_MODULE)) return ((ModuleObj *)obj.u.o)->dict;
  if (val_is_obj(obj, K_FUNC)) {
    Func *fn = as_func(obj);
    if (!fn->attrs) fn->attrs = (Dict *)dict_new().u.o;
    return fn->attrs;
  }
  return NULL;
}

static int func_set_special(VM *vm, Func *fn, Str *name, Value v) {
  if (name_is(name, "__name__")) {
    if (!val_is_str(v)) {
      vm_raise(vm, EXC_TypeError, "__name__ must be set to a string object%s", "");
      return -1;
    }
    Str *old = fn->name;
    fn->name = (Str *)val_incref(v).u.o;
    val_decref(val_obj(old));
    return 0;
  }
  if (!fn->meta) fn->meta = (Dict *)dict_new().u.o;
  return dict_set_str(fn->meta, name, v);
}

static bool is_func_special(Str *name) {
  return name_is(name, "__name__") || name_is(name, "__qualname__") || name_is(name, "__doc__") || name_is(name, "__module__");
}

static int set_instance_dict(VM *vm, Instance *inst, Value v) {
  if (!val_is_obj(v, K_DICT)) {
    vm_raise(vm, EXC_TypeError, "__dict__ must be set to a dictionary, not a '%s'", val_type_name(vm, v));
    return -1;
  }
  Value old = val_obj(inst->dict);
  inst->dict = (Dict *)val_incref(v).u.o;
  val_decref(old);
  return 0;
}

static int raw_setattr(VM *vm, Value obj, Str *name, Value v) {
  if (val_is_obj(obj, K_FUNC) && is_func_special(name)) return func_set_special(vm, as_func(obj), name, v);
  if (val_is_obj(obj, K_INSTANCE) || (obj_sub(obj) && obj_sub(obj)->cls)) {
    Value cv = class_lookup(class_of(vm, obj), name);
    if (!val_is_err(cv) && is_property(vm, cv)) return descr_set(vm, cv, obj, v, false);
    if (!val_is_err(cv) && is_member(vm, cv)) return member_set(vm, cv, obj, v);
    Value us = val_is_err(cv) ? VAL_ERR : user_descr_method(cv, "__set__");
    if (!val_is_err(us)) {
      Value args[3] = {cv, obj, v};
      Value r = vm_call(vm, us, args, 3, NULL, NULL, 0);
      if (val_is_err(r)) return -1;
      val_decref(r);
      return 0;
    }
  }
  if (val_is_obj(obj, K_CLASS) && strcmp(name->data, "__del__") == 0) obj_del_possible = true;
  if (val_is_obj(obj, K_CLASS) && strcmp(name->data, "__getattribute__") == 0) obj_getattribute_possible = true;
  if (val_is_obj(obj, K_INSTANCE) && ((Instance *)obj.u.o)->dict && name_is(name, "__dict__")) {
    return set_instance_dict(vm, (Instance *)obj.u.o, v);
  }
  const Sub *sb = obj_sub(obj);
  if (sb && sb->cls && sb->cls->slot_only && !slot_declared(sb->cls, name)) {
    attr_error(vm, obj, name);
    return -1;
  }
  Dict *d = writable_dict(obj);
  if (!d) {
    if (val_is_obj(obj, K_INSTANCE)) attr_error(vm, obj, name);
    else {
      vm_raise(vm, EXC_AttributeError, "'%s' object has no attribute '%s' and no __dict__ for setting new attributes",
               val_type_name(vm, obj), name->data);
    }
    return -1;
  }
  return dict_set_str(d, name, v);
}

static int raw_delattr(VM *vm, Value obj, Str *name) {
  if (val_is_obj(obj, K_INSTANCE) || (obj_sub(obj) && obj_sub(obj)->cls)) {
    Value cv = class_lookup(class_of(vm, obj), name);
    if (!val_is_err(cv) && is_property(vm, cv)) return descr_set(vm, cv, obj, VAL_NONE, true);
    if (!val_is_err(cv) && is_member(vm, cv)) return member_set(vm, cv, obj, VAL_ERR);
    Value ud = val_is_err(cv) ? VAL_ERR : user_descr_method(cv, "__delete__");
    if (!val_is_err(ud)) {
      Value args[2] = {cv, obj};
      Value r = vm_call(vm, ud, args, 2, NULL, NULL, 0);
      if (val_is_err(r)) return -1;
      val_decref(r);
      return 0;
    }
  }
  if (val_is_obj(obj, K_INSTANCE) && ((Instance *)obj.u.o)->dict && name_is(name, "__dict__")) {
    Value empty = dict_new();  /* as in CPython, the next access sees a fresh dict */
    int rc = set_instance_dict(vm, (Instance *)obj.u.o, empty);
    val_decref(empty);
    return rc;
  }
  Dict *d = writable_dict(obj);
  if (!d) {
    attr_error(vm, obj, name);
    return -1;
  }
  int r = dict_del(vm, d, val_obj(name));
  if (r == 1) {
    attr_error(vm, obj, name);
    return -1;
  }
  return r;
}

/* A user-defined __setattr__/__delattr__ (a Python function found on the class) takes over; object's own is the raw operation. */
static Value user_hook(VM *vm, Value obj, int name_id) {
  if (val_is_obj(obj, K_CLASS)) {  /* __setattr__/__delattr__ defined by a metaclass */
    Class *m = ((Class *)obj.u.o)->meta;
    if (!m) return VAL_ERR;
    Value h = class_lookup(m, vm->names[name_id]);
    return val_is_obj(h, K_FUNC) ? h : VAL_ERR;
  }
  if (!val_is_obj(obj, K_INSTANCE) || ((Instance *)obj.u.o)->cls == vm->super_class) return VAL_ERR;
  Value h = class_lookup(((Instance *)obj.u.o)->cls, vm->names[name_id]);
  return val_is_obj(h, K_FUNC) ? h : VAL_ERR;
}

int val_setattr(VM *vm, Value obj, Str *name, Value v) {
  Value h = user_hook(vm, obj, N_setattr_);
  if (val_is_err(h)) return raw_setattr(vm, obj, name, v);
  Value args[3] = {obj, val_obj(name), v};
  Value r = vm_call(vm, h, args, 3, NULL, NULL, 0);
  if (val_is_err(r)) return -1;
  val_decref(r);
  return 0;
}

int val_delattr(VM *vm, Value obj, Str *name) {
  Value h = user_hook(vm, obj, N_delattr_);
  if (val_is_err(h)) return raw_delattr(vm, obj, name);
  Value args[2] = {obj, val_obj(name)};
  Value r = vm_call(vm, h, args, 2, NULL, NULL, 0);
  if (val_is_err(r)) return -1;
  val_decref(r);
  return 0;
}

int val_setattr_raw(VM *vm, Value obj, Str *name, Value v) { return raw_setattr(vm, obj, name, v); }
int val_delattr_raw(VM *vm, Value obj, Str *name) { return raw_delattr(vm, obj, name); }

Value sub_hook(VM *vm, Value obj, int name_id) {
  if (val_is_obj(obj, K_CLASS)) {  /* dunders defined by a metaclass */
    Class *m = ((Class *)obj.u.o)->meta;
    if (!m) return VAL_ERR;
    Value h = class_lookup(m, vm->names[name_id]);
    return val_is_obj(h, K_FUNC) ? h : VAL_ERR;
  }
  Sub *s = obj_sub(obj);
  if (!s || !s->cls) return VAL_ERR;
  Value h = class_lookup(s->cls, vm->names[name_id]);
  return val_is_obj(h, K_FUNC) ? h : VAL_ERR;
}
