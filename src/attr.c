/* attr.c - classes (MRO, lookup), type queries and attribute access. */
#include <stdlib.h>
#include <string.h>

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
    case K_STR: return vm->str_class;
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
    case K_CLASS: return vm->type_class;
    case K_INSTANCE: return ((Instance *)v.u.o)->cls;
    case K_MODULE: return vm->module_class;
    case K_BIGINT: return vm->int_class;
    case K_BYTES: return vm->bytes_class;
    case K_BYTEARRAY: return vm->bytearray_class;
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

Value class_lookup(Class *cls, Str *name) {
  for (size_t i = 0; i < cls->nmro; i++) {
    Value v = dict_get_str(cls->mro[i]->dict, name);
    if (!val_is_err(v)) return v;
  }
  return VAL_ERR;
}

Value class_lookup_cstr(Class *cls, const char *name) {
  Value key = str_from_cstr(name);
  Value v = class_lookup(cls, as_str(key));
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

Class *class_new(VM *vm, Str *name, Tuple *bases, Dict *dict) {
  Class *cls = obj_alloc(sizeof(Class), K_CLASS);
  cls->name = (Str *)val_incref(val_obj(name)).u.o;
  if (bases->n == 0 && vm->object_class) {
    Value t = tuple_new(1);
    as_tuple(t)->items[0] = val_incref(val_obj(vm->object_class));
    cls->bases = as_tuple(t);
  } else {
    cls->bases = (Tuple *)val_incref(val_obj(bases)).u.o;
  }
  cls->dict = dict ? (Dict *)val_incref(val_obj(dict)).u.o : as_dict(dict_new());
  if (class_set_mro(vm, cls) < 0) {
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

static bool name_is(Str *name, const char *s) { return name->len == strlen(s) && memcmp(name->data, s, name->len) == 0; }

/* Attribute lookup on a super() proxy: search the MRO of the instance's class after the current class. */
static Value super_getattr(VM *vm, Instance *proxy, Str *name) {
  Value self = dict_get_str(proxy->dict, vm->names[N_self_attr]);
  Value here = dict_get_str(proxy->dict, vm->names[N_thisclass]);
  bool on_class = val_is_obj(self, K_CLASS);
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

Value val_getattr(VM *vm, Value obj, Str *name) {
  if (val_is_obj(obj, K_INSTANCE)) {
    Instance *inst = (Instance *)obj.u.o;
    if (inst->cls == vm->super_class) return super_getattr(vm, inst, name);
    Value cv = class_lookup(inst->cls, name);
    if (!val_is_err(cv) && is_property(vm, cv)) return descr_get(vm, cv, obj, inst->cls);
    Value v = dict_get_str(inst->dict, name);
    if (!val_is_err(v)) return val_incref(v);
    v = cv;
    if (!val_is_err(v)) return descr_get(vm, v, obj, inst->cls);
    if (name_is(name, "__class__")) return val_incref(val_obj(inst->cls));
    Value ga = class_lookup(inst->cls, vm->names[N_getattr]);
    if (!val_is_err(ga)) return vm_call2(vm, ga, obj, val_obj(name));
    return attr_error(vm, obj, name);
  }
  if (val_is_obj(obj, K_CLASS)) {
    Class *cls = (Class *)obj.u.o;
    Value v = class_lookup(cls, name);
    if (!val_is_err(v)) return descr_get(vm, v, VAL_ERR, cls);
    if (name_is(name, "__name__")) return val_incref(val_obj(cls->name));
    if (name_is(name, "__bases__")) return val_incref(val_obj(cls->bases));
    if (name_is(name, "__dict__")) return val_incref(val_obj(cls->dict));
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
  if (val_is_obj(obj, K_FUNC) && name_is(name, "__name__")) return val_incref(val_obj(as_func(obj)->name));
  if (val_is_obj(obj, K_BUILTIN) && name_is(name, "__name__")) return str_from_cstr(((Builtin *)obj.u.o)->name);
  if (val_is_obj(obj, K_BOUND)) {
    Bound *b = (Bound *)obj.u.o;
    if (name_is(name, "__self__")) return val_incref(b->self);
    if (name_is(name, "__func__")) return val_incref(b->func);
    if (name_is(name, "__name__")) return val_getattr(vm, b->func, name);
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
  return NULL;
}

static int raw_setattr(VM *vm, Value obj, Str *name, Value v) {
  if (val_is_obj(obj, K_INSTANCE) || (obj_sub(obj) && obj_sub(obj)->cls)) {
    Value cv = class_lookup(class_of(vm, obj), name);
    if (!val_is_err(cv) && is_property(vm, cv)) return descr_set(vm, cv, obj, v, false);
  }
  Dict *d = writable_dict(obj);
  if (!d) {
    vm_raise(vm, EXC_AttributeError, "'%s' object has no attribute '%s' and no __dict__ for setting new attributes",
             val_type_name(vm, obj), name->data);
    return -1;
  }
  return dict_set_str(d, name, v);
}

static int raw_delattr(VM *vm, Value obj, Str *name) {
  if (val_is_obj(obj, K_INSTANCE) || (obj_sub(obj) && obj_sub(obj)->cls)) {
    Value cv = class_lookup(class_of(vm, obj), name);
    if (!val_is_err(cv) && is_property(vm, cv)) return descr_set(vm, cv, obj, VAL_NONE, true);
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
  Sub *s = obj_sub(obj);
  if (!s || !s->cls) return VAL_ERR;
  Value h = class_lookup(s->cls, vm->names[name_id]);
  return val_is_obj(h, K_FUNC) ? h : VAL_ERR;
}
