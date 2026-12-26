/* descr.c - staticmethod, classmethod and property, and the descriptor protocol used by attribute access. */
#include <string.h>

#include "types.h"
#include "vm_internal.h"

/* The wrapped objects are instances of native classes whose dict holds their fields. */

static Value field(Value inst, const char *name) { return dict_get_cstr(((Instance *)inst.u.o)->dict, name); }

static void set_field(Value inst, const char *name, Value v) {  /* borrows v */
  Value k = str_from_cstr(name);
  dict_set_str(((Instance *)inst.u.o)->dict, as_str(k), v);
  val_decref(k);
}

bool descr_is(VM *vm, Value v, int which) {
  if (!val_is_obj(v, K_INSTANCE)) return false;
  Class *c = ((Instance *)v.u.o)->cls;
  return c == (which == DESCR_STATIC ? vm->staticmethod_class : which == DESCR_CLASS ? vm->classmethod_class : vm->property_class);
}

Value descr_get(VM *vm, Value attr, Value obj, Class *cls) {
  bool on_instance = !val_is_err(obj);
  if (val_is_obj(attr, K_FUNC) || val_is_obj(attr, K_BUILTIN)) return on_instance ? bound_new(obj, attr) : val_incref(attr);
  if (descr_is(vm, attr, DESCR_STATIC)) return val_incref(field(attr, "__func__"));
  if (descr_is(vm, attr, DESCR_CLASS)) return bound_new(val_obj(cls), field(attr, "__func__"));
  if (descr_is(vm, attr, DESCR_PROPERTY) && on_instance) {
    Value fget = field(attr, "fget");
    if (fget.tag == V_NONE) {
      return vm_raise(vm, EXC_AttributeError, "property of '%s' object has no getter", class_of(vm, obj)->name->data);
    }
    return vm_call1(vm, fget, obj);
  }
  if (val_is_obj(attr, K_INSTANCE) && ((Instance *)attr.u.o)->cls == vm->member_class) {
    return on_instance ? member_get(vm, attr, obj) : val_incref(attr);
  }
  if (val_is_obj(attr, K_INSTANCE)) {  /* user-defined descriptor: __get__(self, obj, owner) */
    Value h = class_lookup_cstr(((Instance *)attr.u.o)->cls, "__get__");
    if (val_is_obj(h, K_FUNC)) {
      Value args[3] = {attr, on_instance ? obj : VAL_NONE, val_obj(cls)};
      return vm_call(vm, h, args, 3, NULL, NULL, 0);
    }
  }
  return val_incref(attr);
}

static const char *prop_name(Value prop) {
  Value f = field(prop, "fget");
  return val_is_obj(f, K_FUNC) ? as_func(f)->name->data : "?";
}

int descr_set(VM *vm, Value attr, Value obj, Value v, bool del) {
  Value fn = field(attr, del ? "fdel" : "fset");
  if (fn.tag == V_NONE) {
    vm_raise(vm, EXC_AttributeError, "property '%s' of '%s' object has no %s", prop_name(attr), class_of(vm, obj)->name->data,
             del ? "deleter" : "setter");
    return -1;
  }
  Value r = del ? vm_call1(vm, fn, obj) : vm_call2(vm, fn, obj, v);
  if (val_is_err(r)) return -1;
  val_decref(r);
  return 0;
}

/* ---- constructors ---- */

static Value wrap_new(VM *vm, const CallArgs *a, const char *name, Class *cls) {
  if (a->npos != 2 || a->nkw) return vm_raise(vm, EXC_TypeError, "%s expected 1 argument, got %zu", name, a->npos - 1);
  Value inst = instance_new(cls);
  set_field(inst, "__func__", a->pos[1]);
  return inst;
}

static Value static_new(VM *vm, const CallArgs *a) { return wrap_new(vm, a, "staticmethod", vm->staticmethod_class); }
static Value class_new_fn(VM *vm, const CallArgs *a) { return wrap_new(vm, a, "classmethod", vm->classmethod_class); }

static Value prop_new(VM *vm, const CallArgs *a) {
  static const char *const names[] = {"fget", "fset", "fdel", "doc"};
  if (a->npos > 5) return vm_raise(vm, EXC_TypeError, "property expected at most 4 arguments, got %zu", a->npos - 1);
  Value inst = instance_new(vm->property_class);
  for (size_t i = 0; i < 4; i++) {
    Value v = a->npos > i + 1 ? a->pos[i + 1] : VAL_NONE;
    for (size_t k = 0; k < a->nkw; k++) {
      if (strcmp(a->kwn[k]->data, names[i]) == 0) v = a->kwv[k];
    }
    set_field(inst, names[i], v);
  }
  for (size_t k = 0; k < a->nkw; k++) {
    bool ok = false;
    for (size_t i = 0; i < 4; i++) ok = ok || strcmp(a->kwn[k]->data, names[i]) == 0;
    if (!ok) {
      val_decref(inst);
      return vm_raise(vm, EXC_TypeError, "property() got an unexpected keyword argument '%s'", a->kwn[k]->data);
    }
  }
  return inst;
}

/* property.getter/setter/deleter(f): a copy of the property with one accessor replaced. */
static Value prop_with(VM *vm, const CallArgs *a, const char *which) {
  if (a->npos != 2 || !descr_is(vm, a->pos[0], DESCR_PROPERTY)) return vm_raise(vm, EXC_TypeError, "%s() takes exactly one argument", which);
  Value src = a->pos[0];
  Value inst = instance_new(vm->property_class);
  static const char *const names[] = {"fget", "fset", "fdel", "doc"};
  const char *replace = strcmp(which, "getter") == 0 ? "fget" : strcmp(which, "setter") == 0 ? "fset" : "fdel";
  for (size_t i = 0; i < 4; i++) set_field(inst, names[i], strcmp(names[i], replace) == 0 ? a->pos[1] : field(src, names[i]));
  return inst;
}

static Value p_getter(VM *vm, const CallArgs *a) { return prop_with(vm, a, "getter"); }
static Value p_setter(VM *vm, const CallArgs *a) { return prop_with(vm, a, "setter"); }
static Value p_deleter(VM *vm, const CallArgs *a) { return prop_with(vm, a, "deleter"); }

void types_descr_init(VM *vm) {
  static const MethodDef s[] = {{"__new__", static_new}};
  static const MethodDef c[] = {{"__new__", class_new_fn}};
  static const MethodDef p[] = {{"__new__", prop_new}, {"getter", p_getter}, {"setter", p_setter}, {"deleter", p_deleter}};
  register_methods(vm, vm->staticmethod_class, s, 1);
  register_methods(vm, vm->classmethod_class, c, 1);
  register_methods(vm, vm->property_class, p, 4);
}
