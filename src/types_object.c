/* types_object.c - object, type, the exception hierarchy and super. */
#include <string.h>

#include "buf.h"
#include "code.h"
#include "types.h"
#include "vm_internal.h"

/* ---- object ---- */

static Value o_init(VM *vm, const CallArgs *a) {
  if (a->npos > 1 || a->nkw) {
    return vm_raise(vm, EXC_TypeError, "%s() takes no arguments", class_of(vm, a->pos[0])->name->data);
  }
  return VAL_NONE;
}

static Value o_repr(VM *vm, const CallArgs *a) {
  if (a->npos < 1) return vm_raise(vm, EXC_TypeError, "__repr__() takes exactly one argument");
  if (val_is_obj(a->pos[0], K_INSTANCE) && a->pos[0].u.o == vm->ellipsis.u.o) return str_from_cstr("Ellipsis");
  if (val_is_obj(a->pos[0], K_INSTANCE) && a->pos[0].u.o == vm->not_implemented.u.o) return str_from_cstr("NotImplemented");
  return str_format("<%s object>", val_type_name(vm, a->pos[0]));
}

static Value o_str(VM *vm, const CallArgs *a) {
  if (a->npos < 1) return vm_raise(vm, EXC_TypeError, "__str__() takes exactly one argument");
  return val_repr(vm, a->pos[0]);
}

static Value o_eq(VM *vm, const CallArgs *a) {
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "__eq__() takes exactly one argument");
  bool same = a->pos[0].tag == V_OBJ && a->pos[1].tag == V_OBJ && a->pos[0].u.o == a->pos[1].u.o;
  if (val_is_str(a->pos[0]) && val_is_str(a->pos[1])) same = str_eq(as_str(a->pos[0]), as_str(a->pos[1]));
  if (val_is_obj(a->pos[0], K_BYTES) && val_is_obj(a->pos[1], K_BYTES)) {
    Bytes *x = as_bytes(a->pos[0]), *y = as_bytes(a->pos[1]);
    same = x->len == y->len && memcmp(x->data, y->data, x->len) == 0;
  }
  return same ? val_bool(true) : val_incref(vm->not_implemented);
}

static Value o_ne(VM *vm, const CallArgs *a) {
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "__ne__() takes exactly one argument");
  Value r = val_compare(vm, a->pos[0], a->pos[1], C_EQ);
  if (val_is_err(r)) return r;
  if (r.tag == V_OBJ && r.u.o == vm->not_implemented.u.o) return r;
  int t = val_truthy(vm, r);
  val_decref(r);
  return t < 0 ? VAL_ERR : val_bool(t == 0);
}

static Value o_hash(VM *vm, const CallArgs *a) {
  if (a->npos != 1) return vm_raise(vm, EXC_TypeError, "__hash__() takes no arguments");
  if (val_is_str(a->pos[0])) return val_int(str_hash(as_str(a->pos[0])));
  if (val_is_obj(a->pos[0], K_BYTES)) return val_int(bytes_hash(as_bytes(a->pos[0])));
  return val_int((int64_t)((uintptr_t)a->pos[0].u.o >> 4));
}

/* ---- type ---- */

static Value type_new_fn(VM *vm, const CallArgs *a) {
  size_t n = a->npos - 1;
  if (n == 1) return val_incref(val_obj(class_of(vm, a->pos[1])));
  if (n != 3) return vm_raise(vm, EXC_TypeError, "type() takes 1 or 3 arguments");
  if (!val_is_str(a->pos[1]) || !val_is_obj(a->pos[2], K_TUPLE) || !val_is_obj(a->pos[3], K_DICT)) {
    return vm_raise(vm, EXC_TypeError, "type() argument types must be (str, tuple, dict)");
  }
  Tuple *bases = as_tuple(a->pos[2]);
  for (size_t i = 0; i < bases->n; i++) {
    if (!val_is_obj(bases->items[i], K_CLASS)) return vm_raise(vm, EXC_TypeError, "bases must be types");
  }
  if (val_is_obj(a->pos[0], K_CLASS)) {  /* a base with a more derived metaclass takes over */
    Class *winner = class_pick_meta(vm, a->pos[0], bases);
    if (val_obj(winner).u.o != a->pos[0].u.o && class_is_subclass(winner, (Class *)a->pos[0].u.o)) {
      return vm_call(vm, val_obj(winner), a->pos + 1, 3, a->kwn, a->kwv, a->nkw);
    }
  }
  Value ns = dict_new();
  Dict *src = as_dict(a->pos[3]);
  for (size_t i = 0; i < src->nentries; i++) {
    if (src->entries[i].key.tag == V_ERR) continue;
    dict_set(vm, as_dict(ns), src->entries[i].key, src->entries[i].value);
  }
  if (val_is_err(dict_get_cstr(as_dict(ns), "__qualname__"))) dict_set_str(as_dict(ns), vm->names[N_qualname], a->pos[1]);
  Class *c = class_new(vm, as_str(a->pos[1]), bases, as_dict(ns));
  val_decref(ns);
  if (!c) return VAL_ERR;
  if (val_is_obj(a->pos[0], K_CLASS) && (Class *)a->pos[0].u.o != vm->type_class) {
    c->meta = (Class *)val_incref(a->pos[0]).u.o;
  }
  if (class_finish(vm, c, a->kwn, a->kwv, a->nkw) < 0) {
    val_decref(val_obj(c));
    return VAL_ERR;
  }
  return val_obj(c);
}

/* type.__call__(cls, *args): ordinary instance creation, for metaclasses that override __call__. */
static Value type_call_fn(VM *vm, const CallArgs *a) {
  if (a->npos < 1 || !val_is_obj(a->pos[0], K_CLASS)) return vm_raise(vm, EXC_TypeError, "descriptor '__call__' requires a type%s", "");
  return type_call(vm, (Class *)a->pos[0].u.o, a->pos + 1, a->npos - 1, a->kwn, a->kwv, a->nkw);
}

/* type.__prepare__(name, bases): the namespace for a class body (always a plain dict here). */
static Value type_prepare_fn(VM *vm, const CallArgs *a) {
  (void)vm;
  (void)a;
  return dict_new();
}

/* object.__subclasshook__(cls, subclass): NotImplemented, so ABCMeta falls back to the registry and the MRO. */
static Value object_subclasshook_fn(VM *vm, const CallArgs *a) {
  (void)a;
  return val_incref(vm->not_implemented);
}

/* object.__init_subclass__(cls, **kw): does nothing, but rejects keyword arguments nobody consumed. */
static Value object_init_subclass_fn(VM *vm, const CallArgs *a) {
  if (a->nkw && a->npos >= 1 && val_is_obj(a->pos[0], K_CLASS)) {
    return vm_raise(vm, EXC_TypeError, "%s.__init_subclass__() takes no keyword arguments", ((Class *)a->pos[0].u.o)->name->data);
  }
  return VAL_NONE;
}

static Value type_init_fn(VM *vm, const CallArgs *a) {
  (void)vm;
  (void)a;
  return VAL_NONE;
}

/* ---- exceptions ---- */

static Value e_init(VM *vm, const CallArgs *a) {
  if (a->npos < 1 || !val_is_obj(a->pos[0], K_INSTANCE)) return vm_raise(vm, EXC_TypeError, "descriptor '__init__' requires an exception");
  if (a->nkw) return vm_raise(vm, EXC_TypeError, "%s() takes no keyword arguments", val_type_name(vm, a->pos[0]));
  Value t = tuple_new(a->npos - 1);
  for (size_t i = 1; i < a->npos; i++) as_tuple(t)->items[i - 1] = val_incref(a->pos[i]);
  int rc = dict_set_str(((Instance *)a->pos[0].u.o)->dict, vm->names[N_args], t);
  val_decref(t);
  return rc < 0 ? VAL_ERR : VAL_NONE;
}

static Tuple *exc_args(VM *vm, Value self) {
  Value t = dict_get_str(((Instance *)self.u.o)->dict, vm->names[N_args]);
  return val_is_obj(t, K_TUPLE) ? as_tuple(t) : NULL;
}

static Value e_str(VM *vm, const CallArgs *a) {
  Tuple *args = a->npos == 1 && val_is_obj(a->pos[0], K_INSTANCE) ? exc_args(vm, a->pos[0]) : NULL;
  if (!args || args->n == 0) return str_new("", 0);
  if (args->n == 1) {
    bool key_error = class_is_subclass(class_of(vm, a->pos[0]), vm->exc_class[EXC_KeyError]);
    return key_error ? val_repr(vm, args->items[0]) : val_str(vm, args->items[0]);
  }
  return val_repr(vm, val_obj(args));
}

/* OSError(errno, strerror[, filename]) keeps the first three arguments as attributes. */
static Value oe_init(VM *vm, const CallArgs *a) {
  Value r = e_init(vm, a);
  if (val_is_err(r) || a->npos < 3) return r;
  Dict *d = ((Instance *)a->pos[0].u.o)->dict;
  Value k;
  k = str_from_cstr("errno");
  dict_set_str(d, as_str(k), a->pos[1]);
  val_decref(k);
  k = str_from_cstr("strerror");
  dict_set_str(d, as_str(k), a->pos[2]);
  val_decref(k);
  if (a->npos >= 4) {
    k = str_from_cstr("filename");
    dict_set_str(d, as_str(k), a->pos[3]);
    val_decref(k);
  }
  return VAL_NONE;
}

static Value oe_str(VM *vm, const CallArgs *a) {
  if (a->npos != 1 || !val_is_obj(a->pos[0], K_INSTANCE)) return e_str(vm, a);
  Dict *d = ((Instance *)a->pos[0].u.o)->dict;
  Value en = dict_get_cstr(d, "errno"), se = dict_get_cstr(d, "strerror"), fn = dict_get_cstr(d, "filename");
  if (val_is_err(en) || val_is_err(se)) return e_str(vm, a);
  Value es = val_str(vm, en), ss = val_str(vm, se);
  Buf b = {0};
  buf_cstr(&b, "[Errno ");
  buf_cstr(&b, as_str(es)->data);
  buf_cstr(&b, "] ");
  buf_cstr(&b, as_str(ss)->data);
  val_decref(es);
  val_decref(ss);
  if (!val_is_err(fn) && fn.tag != V_NONE) {
    Value fr = val_repr(vm, fn);
    buf_cstr(&b, ": ");
    buf_cstr(&b, as_str(fr)->data);
    val_decref(fr);
  }
  return buf_to_str(&b);
}

/* UnicodeEncodeError/UnicodeDecodeError(encoding, object, start, end, reason) keep the five fields as attributes
 * and format their message the way CPython does. */
static Value ue_init(VM *vm, const CallArgs *a) {
  Value r = e_init(vm, a);
  if (val_is_err(r)) return r;
  if (a->npos != 6) return vm_raise(vm, EXC_TypeError, "function takes exactly 5 arguments (%zu given)", a->npos - 1);
  static const char *const names[5] = {"encoding", "object", "start", "end", "reason"};
  Dict *d = ((Instance *)a->pos[0].u.o)->dict;
  for (size_t i = 0; i < 5; i++) {
    Value k = str_from_cstr(names[i]);
    dict_set_str(d, as_str(k), a->pos[i + 1]);
    val_decref(k);
  }
  return VAL_NONE;
}

static Value ue_str(VM *vm, const CallArgs *a) {
  if (a->npos != 1 || !val_is_obj(a->pos[0], K_INSTANCE)) return e_str(vm, a);
  Dict *d = ((Instance *)a->pos[0].u.o)->dict;
  Value enc = dict_get_cstr(d, "encoding"), obj = dict_get_cstr(d, "object"), st = dict_get_cstr(d, "start"),
        en = dict_get_cstr(d, "end"), why = dict_get_cstr(d, "reason");
  if (val_is_err(enc) || val_is_err(obj) || val_is_err(st) || val_is_err(en) || val_is_err(why) || st.tag != V_INT ||
      en.tag != V_INT || !val_is_str(enc) || !val_is_str(why))
    return e_str(vm, a);
  bool encode = class_is_subclass(class_of(vm, a->pos[0]), vm->exc_class[EXC_UnicodeEncodeError]);
  Buf b = {0};
  char tmp[96];
  buf_putc(&b, '\'');
  buf_cstr(&b, as_str(enc)->data);
  if (encode) buf_cstr(&b, "' codec can't encode ");
  else buf_cstr(&b, "' codec can't decode ");
  int64_t start = st.u.i, end = en.u.i;
  if (end == start + 1 || end <= start) {
    if (encode) {
      uint32_t cp = 0;
      if (val_is_str(obj)) {
        size_t i = 0, idx = 0;
        while (i < as_str(obj)->len) {
          uint32_t c = u8_decode(as_str(obj)->data, as_str(obj)->len, &i);
          if ((int64_t)idx++ == start) { cp = c; break; }
        }
      }
      if (cp < 0x100) snprintf(tmp, sizeof tmp, "character '\\x%02x' in position %lld: ", cp, (long long)start);
      else if (cp < 0x10000) snprintf(tmp, sizeof tmp, "character '\\u%04x' in position %lld: ", cp, (long long)start);
      else snprintf(tmp, sizeof tmp, "character '\\U%08x' in position %lld: ", cp, (long long)start);
    } else {
      unsigned byte = 0;
      if (val_is_obj(obj, K_BYTES) && start >= 0 && (size_t)start < as_bytes(obj)->len) byte = as_bytes(obj)->data[start];
      snprintf(tmp, sizeof tmp, "byte 0x%02x in position %lld: ", byte, (long long)start);
    }
  } else {
    snprintf(tmp, sizeof tmp, "%s in position %lld-%lld: ", encode ? "characters" : "bytes", (long long)start, (long long)end - 1);
  }
  buf_cstr(&b, tmp);
  buf_cstr(&b, as_str(why)->data);
  return buf_to_str(&b);
}

/* StopIteration(value) exposes its first argument as .value */
static Value si_init(VM *vm, const CallArgs *a) {
  Value r = e_init(vm, a);
  if (val_is_err(r)) return r;
  Value key = str_from_cstr("value");
  dict_set_str(((Instance *)a->pos[0].u.o)->dict, as_str(key), a->npos > 1 ? a->pos[1] : VAL_NONE);
  val_decref(key);
  return VAL_NONE;
}

static Value e_add_note(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "add_note", 2, 2) < 0) return VAL_ERR;
  if (!val_is_obj(a->pos[0], K_INSTANCE)) return vm_raise(vm, EXC_TypeError, "descriptor 'add_note' requires an exception%s", "");
  if (!val_is_str(a->pos[1])) return vm_raise(vm, EXC_TypeError, "note must be a str, not '%s'", val_type_name(vm, a->pos[1]));
  Dict *d = ((Instance *)a->pos[0].u.o)->dict;
  Value notes = dict_get_cstr(d, "__notes__");
  if (val_is_err(notes)) {
    Value key = str_from_cstr("__notes__");
    notes = list_new(1);
    dict_set_str(d, as_str(key), notes);
    val_decref(key);
    val_decref(notes);  /* the dict keeps it */
  }
  if (!val_is_obj(notes, K_LIST)) return vm_raise(vm, EXC_TypeError, "Cannot add note: __notes__ is not a list%s", "");
  list_append(as_list(notes), val_incref(a->pos[1]));
  return VAL_NONE;
}

/* SystemExit.code: the single argument, None without arguments, otherwise the args tuple */
static Value sysexit_init(VM *vm, const CallArgs *a) {
  Value r = e_init(vm, a);
  if (val_is_err(r)) return r;
  Value code = VAL_NONE;
  if (a->npos == 2) {
    code = a->pos[1];
  } else if (a->npos > 2) {
    Value t = tuple_new(a->npos - 1);
    for (size_t i = 1; i < a->npos; i++) as_tuple(t)->items[i - 1] = val_incref(a->pos[i]);
    code = t;
  }
  Value key = str_from_cstr("code");
  dict_set_str(((Instance *)a->pos[0].u.o)->dict, as_str(key), code);
  val_decref(key);
  if (a->npos > 2) val_decref(code);
  return VAL_NONE;
}

static Value e_repr(VM *vm, const CallArgs *a) {
  Tuple *args = a->npos == 1 && val_is_obj(a->pos[0], K_INSTANCE) ? exc_args(vm, a->pos[0]) : NULL;
  Buf b = {0};
  buf_cstr(&b, val_type_name(vm, a->pos[0]));
  buf_putc(&b, '(');
  for (size_t i = 0; args && i < args->n; i++) {
    if (i) buf_cstr(&b, ", ");
    Value r = val_repr(vm, args->items[i]);
    if (val_is_err(r)) {
      buf_free(&b);
      return r;
    }
    buf_add(&b, as_str(r)->data, as_str(r)->len);
    val_decref(r);
  }
  buf_putc(&b, ')');
  return buf_to_str(&b);
}

/* ---- super ---- */

static Value super_new_fn(VM *vm, const CallArgs *a) {
  Value cls, self;
  size_t n = a->npos - 1;
  if (n == 0) {
    Frame *f = vm->frame;
    Code *co = f->code;
    if (!(co->flags & CO_FUNCTION) || co->argcount == 0) return vm_raise(vm, EXC_RuntimeError, "super(): no arguments");
    self = f->slots[0];
    for (size_t i = 0; i + 1 < co->narg_cells; i += 2) {
      if (co->arg_cells[i] == 0) self = ((Cell *)f->slots[co->arg_cells[i + 1]].u.o)->value;
    }
    if (self.tag == V_ERR) return vm_raise(vm, EXC_RuntimeError, "super(): arg[0] deleted");
    cls = VAL_ERR;
    for (size_t i = 0; i < co->freenames->n; i++) {
      if (strcmp(as_str(co->freenames->items[i])->data, "__class__") == 0) {
        cls = ((Cell *)f->slots[co->varnames->n + co->cellnames->n + i].u.o)->value;
      }
    }
    if (cls.tag != V_OBJ) return vm_raise(vm, EXC_RuntimeError, "super(): __class__ cell not found");
  } else if (n == 2) {
    cls = a->pos[1];
    self = a->pos[2];
    if (!val_is_obj(cls, K_CLASS)) return vm_raise(vm, EXC_TypeError, "super() argument 1 must be a type, not %s", val_type_name(vm, cls));
  } else {
    return vm_raise(vm, EXC_TypeError, "super() takes 0 or 2 arguments");
  }
  Value proxy = instance_new(vm->super_class);
  Dict *d = ((Instance *)proxy.u.o)->dict;
  dict_set_str(d, vm->names[N_self_attr], self);
  dict_set_str(d, vm->names[N_thisclass], cls);
  return proxy;
}

static Value o_setattr(VM *vm, const CallArgs *a) {
  if (a->npos != 3) return vm_raise(vm, EXC_TypeError, "__setattr__ expected 2 arguments, got %zu", a->npos ? a->npos - 1 : 0);
  Str *name = attr_name_arg(vm, a->pos[1]);
  if (!name) return VAL_ERR;
  return val_setattr_raw(vm, a->pos[0], name, a->pos[2]) < 0 ? VAL_ERR : VAL_NONE;
}

static Value o_getattribute(VM *vm, const CallArgs *a) {
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "__getattribute__ expected 1 argument, got %zu", a->npos ? a->npos - 1 : 0);
  Str *name = attr_name_arg(vm, a->pos[1]);
  if (!name) return VAL_ERR;
  return val_getattr_default(vm, a->pos[0], name);
}

static Value o_delattr(VM *vm, const CallArgs *a) {
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "__delattr__ expected 1 argument, got %zu", a->npos ? a->npos - 1 : 0);
  Str *name = attr_name_arg(vm, a->pos[1]);
  if (!name) return VAL_ERR;
  return val_delattr_raw(vm, a->pos[0], name) < 0 ? VAL_ERR : VAL_NONE;
}

/* object.__new__(cls, ...): a plain instance of cls. type_call treats it as "no __new__"; it exists for
 * explicit calls such as super().__new__(cls) and object.__new__(cls). */
Value object_new_fn(VM *vm, const CallArgs *a) {
  if (a->npos < 1 || !val_is_obj(a->pos[0], K_CLASS)) {
    return vm_raise(vm, EXC_TypeError, "object.__new__(X): X is not a type object%s", "");
  }
  return instance_new((Class *)a->pos[0].u.o);
}


/* ---- operator dunders for the builtin types ----
 * Every builtin type answers x.__add__(y), x.__len__() and friends by running the same operation the syntax would
 * (val_binop, val_compare, ...). They are native functions, so user-class dispatch (which only honours Python-level
 * functions) never sees them. Existing per-type dunders are kept. */

#define GEN_BIN(fname, op) \
  static Value gd_##fname(VM *vm, const CallArgs *a) { \
    if (args_count(vm, a, "operator", 2, 2) < 0) return VAL_ERR; \
    return val_binop(vm, op, a->pos[0], a->pos[1], false); \
  } \
  static Value gd_r##fname(VM *vm, const CallArgs *a) { \
    if (args_count(vm, a, "operator", 2, 2) < 0) return VAL_ERR; \
    return val_binop(vm, op, a->pos[1], a->pos[0], false); \
  }
GEN_BIN(add, B_ADD)
GEN_BIN(sub, B_SUB)
GEN_BIN(mul, B_MUL)
GEN_BIN(truediv, B_DIV)
GEN_BIN(floordiv, B_FLOORDIV)
GEN_BIN(mod, B_MOD)
GEN_BIN(pow, B_POW)
GEN_BIN(lshift, B_LSHIFT)
GEN_BIN(rshift, B_RSHIFT)
GEN_BIN(and, B_BITAND)
GEN_BIN(or, B_BITOR)
GEN_BIN(xor, B_BITXOR)

#define GEN_CMP(fname, op) \
  static Value gd_##fname(VM *vm, const CallArgs *a) { \
    if (args_count(vm, a, "comparison", 2, 2) < 0) return VAL_ERR; \
    return val_compare(vm, a->pos[0], a->pos[1], op); \
  }
GEN_CMP(lt, C_LT)
GEN_CMP(le, C_LE)
GEN_CMP(gt, C_GT)
GEN_CMP(ge, C_GE)

#define GEN_UN(fname, op) \
  static Value gd_##fname(VM *vm, const CallArgs *a) { \
    if (args_count(vm, a, "operator", 1, 1) < 0) return VAL_ERR; \
    return val_unop(vm, op, a->pos[0]); \
  }
GEN_UN(neg, U_NEG)
GEN_UN(pos, U_POS)
GEN_UN(invert, U_INVERT)

static Value gd_len(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "__len__", 1, 1) < 0) return VAL_ERR;
  int64_t n = val_len(vm, a->pos[0]);
  return n < 0 ? VAL_ERR : val_int(n);
}

static Value gd_getitem(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "__getitem__", 2, 2) < 0) return VAL_ERR;
  return val_getitem(vm, a->pos[0], a->pos[1]);
}

static Value gd_contains(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "__contains__", 2, 2) < 0) return VAL_ERR;
  int r = val_contains(vm, a->pos[0], a->pos[1]);
  return r < 0 ? VAL_ERR : val_bool(r > 0);
}

static Value gd_iter(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "__iter__", 1, 1) < 0) return VAL_ERR;
  return val_iter(vm, a->pos[0]);
}

static Value gd_bool(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "__bool__", 1, 1) < 0) return VAL_ERR;
  int r = val_truthy(vm, a->pos[0]);
  return r < 0 ? VAL_ERR : val_bool(r > 0);
}

static Value gd_int(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "__int__", 1, 1) < 0) return VAL_ERR;
  return type_call(vm, vm->int_class, a->pos, 1, NULL, NULL, 0);
}

static Value gd_float(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "__float__", 1, 1) < 0) return VAL_ERR;
  return type_call(vm, vm->float_class, a->pos, 1, NULL, NULL, 0);
}

static Value gd_format(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "__format__", 1, 2) < 0) return VAL_ERR;
  Str *spec = NULL;
  if (a->npos == 2 && !(spec = arg_str(vm, a->pos[1], "__format__"))) return VAL_ERR;
  return val_format(vm, a->pos[0], spec);
}

static void add_missing(VM *vm, Class *cls, const MethodDef *defs, size_t n) {
  for (size_t i = 0; i < n; i++) {
    Value have = class_lookup_cstr(cls, defs[i].name);
    if (!val_is_err(have) && !val_is_none(have)) {
      /* inherited from object is fine to shadow; a type's own definition is kept */
      Value own = dict_get_cstr(cls->dict, defs[i].name);
      if (!val_is_err(own)) continue;
    }
    register_methods(vm, cls, &defs[i], 1);
  }
}

static Value gd_repr(VM *vm, const CallArgs *a) {
  if (a->npos != 1) return vm_raise(vm, EXC_TypeError, "__repr__() takes no arguments (%zu given)", a->npos - 1);
  return val_repr_raw(vm, a->pos[0]);
}

static Value gd_str_self(VM *vm, const CallArgs *a) {
  if (a->npos != 1) return vm_raise(vm, EXC_TypeError, "__str__() takes no arguments (%zu given)", a->npos - 1);
  return val_is_str(a->pos[0]) ? val_incref(a->pos[0]) : val_repr_raw(vm, a->pos[0]);
}

void types_generic_dunders_init(VM *vm) {
  static const MethodDef arith[] = {
      {"__add__", gd_add}, {"__radd__", gd_radd}, {"__sub__", gd_sub}, {"__rsub__", gd_rsub}, {"__mul__", gd_mul},
      {"__rmul__", gd_rmul}, {"__truediv__", gd_truediv}, {"__rtruediv__", gd_rtruediv},
      {"__floordiv__", gd_floordiv}, {"__rfloordiv__", gd_rfloordiv}, {"__mod__", gd_mod}, {"__rmod__", gd_rmod},
      {"__pow__", gd_pow}, {"__rpow__", gd_rpow}, {"__lshift__", gd_lshift}, {"__rlshift__", gd_rlshift},
      {"__rshift__", gd_rshift}, {"__rrshift__", gd_rrshift}, {"__and__", gd_and}, {"__rand__", gd_rand},
      {"__or__", gd_or}, {"__ror__", gd_ror}, {"__xor__", gd_xor}, {"__rxor__", gd_rxor},
      {"__neg__", gd_neg}, {"__pos__", gd_pos}, {"__invert__", gd_invert},
  };
  static const MethodDef cmp[] = {{"__lt__", gd_lt}, {"__le__", gd_le}, {"__gt__", gd_gt}, {"__ge__", gd_ge}};
  static const MethodDef seqs[] = {{"__len__", gd_len}, {"__getitem__", gd_getitem}, {"__contains__", gd_contains},
                                   {"__iter__", gd_iter}};
  static const MethodDef misc[] = {{"__bool__", gd_bool}, {"__format__", gd_format}};
  static const MethodDef nums[] = {{"__int__", gd_int}, {"__float__", gd_float}};
  static const MethodDef idx[] = {{"__index__", gd_int}};
  Class *ordered[] = {vm->int_class, vm->float_class, vm->bool_class, vm->str_class, vm->list_class,
                      vm->tuple_class, vm->bytes_class, vm->bytearray_class, vm->set_class, vm->frozenset_class};
  Class *seq_types[] = {vm->str_class, vm->list_class, vm->tuple_class, vm->dict_class, vm->bytes_class,
                        vm->bytearray_class, vm->set_class, vm->frozenset_class};
  Class *num_types[] = {vm->int_class, vm->float_class, vm->bool_class};
  Class *arith_types[] = {vm->int_class, vm->float_class, vm->bool_class, vm->str_class, vm->list_class,
                          vm->tuple_class, vm->bytes_class, vm->bytearray_class, vm->dict_class, vm->set_class,
                          vm->frozenset_class};
  for (size_t i = 0; i < sizeof arith_types / sizeof *arith_types; i++) add_missing(vm, arith_types[i], arith, sizeof arith / sizeof *arith);
  for (size_t i = 0; i < sizeof ordered / sizeof *ordered; i++) add_missing(vm, ordered[i], cmp, 4);
  for (size_t i = 0; i < sizeof seq_types / sizeof *seq_types; i++) add_missing(vm, seq_types[i], seqs, 4);
  for (size_t i = 0; i < sizeof seq_types / sizeof *seq_types; i++) add_missing(vm, seq_types[i], misc, 2);
  for (size_t i = 0; i < sizeof num_types / sizeof *num_types; i++) {
    add_missing(vm, num_types[i], misc, 2);
    add_missing(vm, num_types[i], nums, 2);
  }
  add_missing(vm, vm->int_class, idx, 1);
  add_missing(vm, vm->bool_class, idx, 1);
  static const MethodDef reprs[] = {{"__repr__", gd_repr}};
  static const MethodDef strs[] = {{"__str__", gd_str_self}};
  Class *repr_types[] = {vm->int_class, vm->float_class, vm->bool_class, vm->str_class, vm->bytes_class,
                         vm->bytearray_class, vm->frozenset_class};
  for (size_t i = 0; i < sizeof repr_types / sizeof *repr_types; i++) add_missing(vm, repr_types[i], reprs, 1);
  add_missing(vm, vm->str_class, strs, 1);
}

/* types.ModuleType(name, doc=None): an empty module. */
static Value module_new_fn(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "module", 2, 3) < 0) return VAL_ERR;
  if (!val_is_str(a->pos[1])) return vm_raise(vm, EXC_TypeError, "module() argument 'name' must be str, not %s", val_type_name(vm, a->pos[1]));
  Value m = module_new(as_str(a->pos[1]));
  Dict *d = ((ModuleObj *)m.u.o)->dict;
  dict_set_str(d, vm->names[N_name], a->pos[1]);
  dict_set_str(d, vm->names[N_doc], a->npos == 3 ? a->pos[2] : VAL_NONE);
  return m;
}

/* ---- member descriptors (__slots__) ---- */

static bool member_self(VM *vm, const CallArgs *a, const char *method, size_t n) {
  if (args_count(vm, a, method, n, n + (strcmp(method, "__get__") == 0)) < 0) return false;
  if (val_is_obj(a->pos[0], K_INSTANCE) && ((Instance *)a->pos[0].u.o)->cls == vm->member_class) return true;
  vm_raise(vm, EXC_TypeError, "descriptor '%s' requires a 'member_descriptor' object", method);
  return false;
}

static Value md_get(VM *vm, const CallArgs *a) {
  if (!member_self(vm, a, "__get__", 2)) return VAL_ERR;
  return a->pos[1].tag == V_NONE ? val_incref(a->pos[0]) : member_get(vm, a->pos[0], a->pos[1]);
}

static Value md_set(VM *vm, const CallArgs *a) {
  if (!member_self(vm, a, "__set__", 3)) return VAL_ERR;
  return member_set(vm, a->pos[0], a->pos[1], a->pos[2]) < 0 ? VAL_ERR : VAL_NONE;
}

static Value md_delete(VM *vm, const CallArgs *a) {
  if (!member_self(vm, a, "__delete__", 2)) return VAL_ERR;
  return member_set(vm, a->pos[0], a->pos[1], VAL_ERR) < 0 ? VAL_ERR : VAL_NONE;
}

static Value md_repr(VM *vm, const CallArgs *a) {
  if (!member_self(vm, a, "__repr__", 1)) return VAL_ERR;
  const Instance *d = (const Instance *)a->pos[0].u.o;
  Value name = dict_get_cstr(d->dict, "__name__");
  Buf b = {0};
  buf_cstr(&b, "<member '");
  buf_cstr(&b, as_str(name)->data);
  buf_cstr(&b, "' of '");
  buf_cstr(&b, ((const Class *)d->slots[0].u.o)->name->data);
  buf_cstr(&b, "' objects>");
  return buf_to_str(&b);
}

void types_object_init(VM *vm) {
  static const MethodDef member_defs[] = {{"__get__", md_get}, {"__set__", md_set}, {"__delete__", md_delete},
                                          {"__repr__", md_repr}};
  register_methods(vm, vm->member_class, member_defs, sizeof member_defs / sizeof *member_defs);
  static const MethodDef object_defs[] = {{"__init__", o_init}, {"__repr__", o_repr}, {"__str__", o_str},
                                          {"__eq__", o_eq},     {"__ne__", o_ne},     {"__hash__", o_hash},
                                          {"__setattr__", o_setattr}, {"__delattr__", o_delattr}, {"__getattribute__", o_getattribute}, {"__new__", object_new_fn}};
  static const MethodDef type_defs[] = {{"__new__", type_new_fn}, {"__call__", type_call_fn}, {"__init__", type_init_fn}, {"__prepare__", type_prepare_fn}};
  static const MethodDef exc_defs[] = {{"__init__", e_init}, {"__str__", e_str}, {"__repr__", e_repr}, {"add_note", e_add_note}};
  static const MethodDef super_defs[] = {{"__new__", super_new_fn}};
  register_methods(vm, vm->object_class, object_defs, sizeof object_defs / sizeof *object_defs);
  register_methods(vm, vm->type_class, type_defs, sizeof type_defs / sizeof *type_defs);
  {
    static const MethodDef module_defs[] = {{"__new__", module_new_fn}};
    register_methods(vm, vm->module_class, module_defs, 1);
  }
  register_classmethod(vm, vm->type_class, "__prepare__");
  {
    static const MethodDef isc[] = {{"__init_subclass__", object_init_subclass_fn}, {"__subclasshook__", object_subclasshook_fn}};
    register_methods(vm, vm->object_class, isc, 2);
    register_classmethod(vm, vm->object_class, "__init_subclass__");
    register_classmethod(vm, vm->object_class, "__subclasshook__");
  }
  register_methods(vm, vm->exc_class[EXC_BaseException], exc_defs, sizeof exc_defs / sizeof *exc_defs);
  {
    Dict *d = vm->exc_class[EXC_BaseException]->dict;
    dict_set_str(d, vm->names[N_cause], VAL_NONE);
    dict_set_str(d, vm->names[N_context], VAL_NONE);
    dict_set_str(d, vm->names[N_suppress_context], val_bool(false));
    dict_set_str(d, vm->names[N_traceback], VAL_NONE);
  }
  static const MethodDef sysexit_defs[] = {{"__init__", sysexit_init}};
  register_methods(vm, vm->exc_class[EXC_SystemExit], sysexit_defs, 1);
  static const MethodDef unicode_defs[] = {{"__init__", ue_init}, {"__str__", ue_str}};
  register_methods(vm, vm->exc_class[EXC_UnicodeEncodeError], unicode_defs, 2);
  register_methods(vm, vm->exc_class[EXC_UnicodeDecodeError], unicode_defs, 2);
  static const MethodDef stopiter_defs[] = {{"__init__", si_init}};
  register_methods(vm, vm->exc_class[EXC_StopIteration], stopiter_defs, 1);
  static const MethodDef oserror_defs[] = {{"__init__", oe_init}, {"__str__", oe_str}};
  register_methods(vm, vm->exc_class[EXC_OSError], oserror_defs, sizeof oserror_defs / sizeof *oserror_defs);
  register_methods(vm, vm->super_class, super_defs, sizeof super_defs / sizeof *super_defs);
}
