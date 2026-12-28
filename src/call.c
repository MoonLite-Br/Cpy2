/* call.c - frames, argument binding, calling of every callable kind, class construction. */
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "vm_internal.h"
#include "types.h"

size_t code_nslots(const Code *co) { return co->varnames->n + co->cellnames->n + co->freenames->n; }

Frame *frame_new_code(VM *vm, Code *co, Dict *globals, Dict *locals, Tuple *closure) {
  (void)vm;
  size_t nslots = code_nslots(co);
  Frame *f = xcalloc(sizeof(Frame) + (nslots + co->stacksize) * sizeof(Value));
  f->slots = (Value *)(f + 1);
  f->stack = f->slots + nslots;
  f->sp = f->stack;
  f->code = (Code *)val_incref(val_obj(co)).u.o;
  f->globals = (Dict *)val_incref(val_obj(globals)).u.o;
  f->locals = locals ? (Dict *)val_incref(val_obj(locals)).u.o : NULL;
  f->kwnames = VAL_NONE;
  for (size_t i = 0; i < nslots; i++) f->slots[i] = VAL_ERR;
  size_t nvar = co->varnames->n;
  for (size_t i = 0; i < co->cellnames->n; i++) f->slots[nvar + i] = cell_new(VAL_ERR);
  if (closure) {
    for (size_t i = 0; i < closure->n; i++) f->slots[nvar + co->cellnames->n + i] = val_incref(closure->items[i]);
  }
  return f;
}

void frame_free(Frame *f) {
  size_t nslots = code_nslots(f->code);
  for (size_t i = 0; i < nslots; i++) val_decref(f->slots[i]);
  for (Value *p = f->stack; p < f->sp; p++) val_decref(*p);
  val_decref(val_obj(f->code));
  val_decref(val_obj(f->globals));
  if (f->locals) val_decref(val_obj(f->locals));
  if (f->func) val_decref(val_obj(f->func));
  free(f);
}

/* Calls a native that takes bytes-like arguments, passing each memoryview argument as the bytes it holds. */
bool vm_is_memoryview(VM *vm, Value v) {
  return vm->memoryview_class && val_is_obj(v, K_INSTANCE) && ((Instance *)v.u.o)->cls == vm->memoryview_class;
}

Value vm_memoryview_bytes(VM *vm, Value v) {
  return vm_call1(vm, class_lookup_cstr(vm->memoryview_class, "tobytes"), v);
}


static Value call_native_with_bytes(VM *vm, Builtin *b, const CallArgs *ca) {
  bool any = false;
  for (size_t i = 0; i < ca->npos && !any; i++) any = vm_is_memoryview(vm, ca->pos[i]);
  if (!any) return b->fn(vm, ca);
  Value *pos = xmalloc(ca->npos * sizeof *pos);
  for (size_t i = 0; i < ca->npos; i++) pos[i] = ca->pos[i];
  Value tobytes = class_lookup_cstr(vm->memoryview_class, "tobytes");
  Value result = VAL_ERR;
  bool ok = true;
  for (size_t i = 0; i < ca->npos && ok; i++) {
    if (!vm_is_memoryview(vm, ca->pos[i])) continue;
    pos[i] = vm_call1(vm, tobytes, ca->pos[i]);
    ok = !val_is_err(pos[i]);
    if (!ok) pos[i] = ca->pos[i];
  }
  if (ok) {
    CallArgs conv = {pos, ca->npos, ca->kwv, ca->kwn, ca->nkw};
    result = b->fn(vm, &conv);
  }
  for (size_t i = 0; i < ca->npos; i++) {
    if (pos[i].u.o != ca->pos[i].u.o) val_decref(pos[i]);
  }
  free(pos);
  return result;
}

/* ---- argument binding ---- */

static Value type_error_args(VM *vm, const Func *fn, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

static Value type_error_args(VM *vm, const Func *fn, const char *fmt, ...) {
  char msg[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  return vm_raise(vm, EXC_TypeError, "%s() %s", fn->code->qualname->data, msg);
}

/* Joins names as 'a', 'b' and 'c' the way CPython words missing-argument errors. */
static char *join_names(Str **names, size_t n) {
  size_t cap = 64;
  for (size_t i = 0; i < n; i++) cap += names[i]->len + 8;
  char *out = xmalloc(cap);
  out[0] = 0;
  for (size_t i = 0; i < n; i++) {
    if (i > 0) {
      if (n == 2) strcat(out, " and ");
      else if (i + 1 == n) strcat(out, ", and ");
      else strcat(out, ", ");
    }
    strcat(out, "'");
    strcat(out, names[i]->data);
    strcat(out, "'");
  }
  return out;
}

static bool report_missing(VM *vm, const Func *fn, Str **names, size_t n, const char *kind) {
  char *list = join_names(names, n);
  type_error_args(vm, fn, "missing %zu required %s argument%s: %s", n, kind, n == 1 ? "" : "s", list);
  free(list);
  return false;
}

static bool bind_args(VM *vm, Func *fn, Frame *fr, Value *args, size_t nargs, Str **kwn, Value *kwv, size_t nkw) {
  Code *co = fn->code;
  size_t argc = co->argcount, kwonly = co->kwonlycount;
  size_t ndef = fn->defaults ? fn->defaults->n : 0;
  Value *slots = fr->slots;
  size_t extra_slot = argc + kwonly;
  size_t ncopy = nargs < argc ? nargs : argc;
  for (size_t i = 0; i < ncopy; i++) slots[i] = val_incref(args[i]);
  if (co->flags & CO_VARARGS) {
    size_t rest = nargs > argc ? nargs - argc : 0;
    Value t = tuple_new(rest);
    for (size_t i = 0; i < rest; i++) as_tuple(t)->items[i] = val_incref(args[argc + i]);
    slots[extra_slot++] = t;
  } else if (nargs > argc) {
    if (ndef) type_error_args(vm, fn, "takes from %zu to %zu positional arguments but %zu %s given", argc - ndef, argc, nargs, nargs == 1 ? "was" : "were");
    else type_error_args(vm, fn, "takes %zu positional argument%s but %zu %s given", argc, argc == 1 ? "" : "s", nargs, nargs == 1 ? "was" : "were");
    return false;
  }
  Value kwdict = VAL_ERR;
  if (co->flags & CO_VARKEYWORDS) {
    kwdict = dict_new();
    slots[extra_slot] = kwdict;
  }
  for (size_t k = 0; k < nkw; k++) {
    size_t slot = argc + kwonly;
    for (size_t i = 0; i < argc + kwonly; i++) {
      if (str_eq(as_str(co->varnames->items[i]), kwn[k])) {
        slot = i;
        break;
      }
    }
    if (slot < argc + kwonly && slot >= co->posonlycount) {
      if (slots[slot].tag != V_ERR) {
        type_error_args(vm, fn, "got multiple values for argument '%s'", kwn[k]->data);
        return false;
      }
      slots[slot] = val_incref(kwv[k]);
    } else if (co->flags & CO_VARKEYWORDS) {
      if (dict_set(vm, as_dict(kwdict), val_obj(kwn[k]), kwv[k]) < 0) return false;
    } else if (slot < argc + kwonly) {
      type_error_args(vm, fn, "got some positional-only arguments passed as keyword arguments: '%s'", kwn[k]->data);
      return false;
    } else {
      type_error_args(vm, fn, "got an unexpected keyword argument '%s'", kwn[k]->data);
      return false;
    }
  }
  Str *missing[64];
  size_t nmissing = 0;
  for (size_t i = 0; i < argc; i++) {
    if (slots[i].tag != V_ERR) continue;
    if (i + ndef >= argc) slots[i] = val_incref(fn->defaults->items[i + ndef - argc]);
    else if (nmissing < 64) missing[nmissing++] = as_str(co->varnames->items[i]);
  }
  if (nmissing) return report_missing(vm, fn, missing, nmissing, "positional");
  for (size_t i = argc; i < argc + kwonly; i++) {
    if (slots[i].tag != V_ERR) continue;
    Value d = fn->kwdefaults ? dict_get_str(fn->kwdefaults, as_str(co->varnames->items[i])) : VAL_ERR;
    if (!val_is_err(d)) slots[i] = val_incref(d);
    else if (nmissing < 64) missing[nmissing++] = as_str(co->varnames->items[i]);
  }
  if (nmissing) return report_missing(vm, fn, missing, nmissing, "keyword-only");
  for (size_t i = 0; i < co->narg_cells; i += 2) {
    Cell *cell = (Cell *)slots[co->arg_cells[i + 1]].u.o;
    val_set(&cell->value, slots[co->arg_cells[i]]);
    slots[co->arg_cells[i]] = VAL_ERR;
  }
  return true;
}

static Frame *frame_new_func(VM *vm, Func *fn, Value *args, size_t n, Str **kwn, Value *kwv, size_t nkw) {
  Frame *f = frame_new_code(vm, fn->code, fn->globals, NULL, fn->closure);
  f->func = (Func *)val_incref(val_obj(fn)).u.o;
  if (!bind_args(vm, fn, f, args, n, kwn, kwv, nkw)) {
    frame_free(f);
    return NULL;
  }
  return f;
}

/* ---- calling ---- */

static InvokeResult push_frame(VM *vm, Frame *f) {
  if (vm->depth >= vm->max_depth) {
    frame_free(f);
    vm_raise(vm, EXC_RecursionError, "maximum recursion depth exceeded");
    return INV_ERROR;
  }
  f->back = vm->frame;
  vm->frame = f;
  vm->depth++;
  return INV_FRAME;
}

InvokeResult invoke(VM *vm, Value fn, Value *args, size_t n, Str **kwn, Value *kwv, size_t nkw, Value *out) {
  if (fn.tag == V_OBJ) {
    switch (fn.u.o->kind) {
      case K_FUNC: {
        Frame *f = frame_new_func(vm, as_func(fn), args, n, kwn, kwv, nkw);
        if (!f) return INV_ERROR;
        if (f->code->flags & (CO_GENERATOR | CO_COROUTINE)) {
          *out = gen_new(vm, f);
          if (f->code->flags & CO_ASYNC_GEN) {
            Value mod = import_name(vm, "_asyncgen", 0, VAL_NONE, NULL);
            if (val_is_err(mod)) {
              val_decref(*out);
              return INV_ERROR;
            }
            Value ctor = val_getattr(vm, mod, vm->names[N_asyncgen_ctor]);
            val_decref(mod);
            if (val_is_err(ctor)) {
              val_decref(*out);
              return INV_ERROR;
            }
            Value gen = *out;
            *out = vm_call(vm, ctor, &gen, 1, NULL, NULL, 0);
            val_decref(ctor);
            val_decref(gen);
            return val_is_err(*out) ? INV_ERROR : INV_VALUE;
          }
          if (f->code->flags & CO_COROUTINE) ((Iter *)out->u.o)->cls = vm->coroutine_class;
          return INV_VALUE;
        }
        return push_frame(vm, f);
      }
      case K_BUILTIN: {
        CallArgs ca = {args, n, kwv, kwn, nkw};
        if (((Builtin *)fn.u.o)->bytes_args && vm->memoryview_class) {
          *out = call_native_with_bytes(vm, (Builtin *)fn.u.o, &ca);
        } else {
          *out = ((Builtin *)fn.u.o)->fn(vm, &ca);
        }
        return val_is_err(*out) ? INV_ERROR : INV_VALUE;
      }
      case K_BOUND: {
        Bound *b = (Bound *)fn.u.o;
        Value local[9];
        Value *buf = n + 1 <= 9 ? local : xmalloc((n + 1) * sizeof *buf);
        buf[0] = b->self;
        for (size_t i = 0; i < n; i++) buf[i + 1] = args[i];
        InvokeResult r = invoke(vm, b->func, buf, n + 1, kwn, kwv, nkw, out);
        if (buf != local) free(buf);
        return r;
      }
      case K_CLASS: {
        Class *cc = (Class *)fn.u.o;
        Value mc = cc->meta ? class_lookup(cc->meta, vm->names[N_call]) : VAL_ERR;
        if (val_is_obj(mc, K_FUNC)) {  /* a metaclass __call__ replaces instance creation */
          Value local[9];
          Value *buf = n + 1 <= 9 ? local : xmalloc((n + 1) * sizeof *buf);
          buf[0] = fn;
          for (size_t i = 0; i < n; i++) buf[i + 1] = args[i];
          InvokeResult r = invoke(vm, mc, buf, n + 1, kwn, kwv, nkw, out);
          if (buf != local) free(buf);
          return r;
        }
        *out = type_call(vm, cc, args, n, kwn, kwv, nkw);
        return val_is_err(*out) ? INV_ERROR : INV_VALUE;
      }
      case K_INSTANCE: {
        Value m = class_lookup(((Instance *)fn.u.o)->cls, vm->names[N_call]);
        if (val_is_err(m)) break;
        Value local[9];
        Value *buf = n + 1 <= 9 ? local : xmalloc((n + 1) * sizeof *buf);
        buf[0] = fn;
        for (size_t i = 0; i < n; i++) buf[i + 1] = args[i];
        InvokeResult r = invoke(vm, m, buf, n + 1, kwn, kwv, nkw, out);
        if (buf != local) free(buf);
        return r;
      }
      default: break;
    }
  }
  vm_raise(vm, EXC_TypeError, "'%s' object is not callable", val_type_name(vm, fn));
  return INV_ERROR;
}

Value vm_run_frame(VM *vm, Frame *f) {
  if (vm->cdepth >= VM_CDEPTH_MAX) {
    frame_free(f);
    return vm_raise(vm, EXC_RecursionError, "maximum recursion depth exceeded");
  }
  f->is_entry = true;
  f->back = vm->frame;
  vm->frame = f;
  vm->depth++;
  vm->cdepth++;
  Value r = vm_run(vm, f);
  vm->cdepth--;
  return r;
}

Value vm_call(VM *vm, Value fn, Value *args, size_t n, Str **kwn, Value *kwv, size_t nkw) {
  Value out = VAL_ERR;
  InvokeResult r = invoke(vm, fn, args, n, kwn, kwv, nkw, &out);
  if (r == INV_VALUE) return out;
  if (r == INV_ERROR) return VAL_ERR;
  Frame *f = vm->frame;
  if (vm->cdepth >= VM_CDEPTH_MAX) {
    vm->frame = f->back;
    vm->depth--;
    frame_free(f);
    return vm_raise(vm, EXC_RecursionError, "maximum recursion depth exceeded");
  }
  f->is_entry = true;
  vm->cdepth++;
  Value result = vm_run(vm, f);
  vm->cdepth--;
  return result;
}

Value vm_call0(VM *vm, Value fn) { return vm_call(vm, fn, NULL, 0, NULL, NULL, 0); }
Value vm_call1(VM *vm, Value fn, Value a) { return vm_call(vm, fn, &a, 1, NULL, NULL, 0); }
Value vm_call2(VM *vm, Value fn, Value a, Value b) {
  Value argv[2] = {a, b};
  return vm_call(vm, fn, argv, 2, NULL, NULL, 0);
}

/* ---- classes ---- */

/* Calls init(inst, *args); consumes inst on failure and returns it on success. */
static Value run_init(VM *vm, Value inst, Value init, Value *args, size_t n, Str **kwn, Value *kwv, size_t nkw) {
  Value local[9];
  Value *buf = n + 1 <= 9 ? local : xmalloc((n + 1) * sizeof *buf);
  buf[0] = inst;
  for (size_t i = 0; i < n; i++) buf[i + 1] = args[i];
  Value r = vm_call(vm, init, buf, n + 1, kwn, kwv, nkw);
  if (buf != local) free(buf);
  if (val_is_err(r)) {
    val_decref(inst);
    return VAL_ERR;
  }
  if (r.tag != V_NONE) {
    val_decref(inst);
    Value e = vm_raise(vm, EXC_TypeError, "__init__() should return None, not '%s'", val_type_name(vm, r));
    val_decref(r);
    return e;
  }
  return inst;
}

/* A user-defined __new__(cls, *args): the result gets __init__ only if it is an instance of cls. */
static Value type_call_user_new(VM *vm, Class *cls, Value nw, Value *args, size_t n, Str **kwn, Value *kwv, size_t nkw) {
  Value local[9];
  Value *buf = n + 1 <= 9 ? local : xmalloc((n + 1) * sizeof *buf);
  buf[0] = val_obj(cls);
  for (size_t i = 0; i < n; i++) buf[i + 1] = args[i];
  Value r = vm_call(vm, nw, buf, n + 1, kwn, kwv, nkw);
  if (buf != local) free(buf);
  if (val_is_err(r)) return r;
  if (!val_isinstance(vm, r, cls)) return r;
  Value init = class_lookup(cls, vm->names[N_init]);
  if (val_is_err(init) || !val_is_obj(init, K_FUNC)) return r;
  return run_init(vm, r, init, args, n, kwn, kwv, nkw);
}

/* Calling a metaclass (a subclass of type): __new__ gets every argument, then __init__ runs if user-defined. */
static Value meta_call(VM *vm, Class *cls, Value nw, Value *args, size_t n, Str **kwn, Value *kwv, size_t nkw) {
  Value local[9];
  Value *buf = n + 1 <= 9 ? local : xmalloc((n + 1) * sizeof *buf);
  buf[0] = val_obj(cls);
  for (size_t i = 0; i < n; i++) buf[i + 1] = args[i];
  Value r = vm_call(vm, nw, buf, n + 1, kwn, kwv, nkw);
  if (buf != local) free(buf);
  if (val_is_err(r) || !val_isinstance(vm, r, cls)) return r;
  Value init = class_lookup(cls, vm->names[N_init]);
  if (val_is_err(init) || !val_is_obj(init, K_FUNC)) return r;
  return run_init(vm, r, init, args, n, kwn, kwv, nkw);
}

Value type_call(VM *vm, Class *cls, Value *args, size_t n, Str **kwn, Value *kwv, size_t nkw) {
  Value nw = class_lookup(cls, vm->names[N_new]);
  if (cls != vm->type_class && class_is_subclass(cls, vm->type_class) && !val_is_err(nw)) {
    return meta_call(vm, cls, nw, args, n, kwn, kwv, nkw);
  }
  if (!val_is_err(nw) && val_is_obj(nw, K_FUNC)) return type_call_user_new(vm, cls, nw, args, n, kwn, kwv, nkw);
  if (!val_is_err(nw) && val_is_obj(nw, K_BUILTIN) && ((Builtin *)nw.u.o)->fn != object_new_fn) {
    Value uinit = class_lookup(cls, vm->names[N_init]);
    bool user_init = !val_is_err(uinit) && val_is_obj(uinit, K_FUNC);
    Value local[9];
    Value *buf = n + 1 <= 9 ? local : xmalloc((n + 1) * sizeof *buf);
    buf[0] = val_obj(cls);
    size_t nn = user_init ? 0 : n;  /* a user __init__ receives the arguments, the builtin __new__ gets none */
    for (size_t i = 0; i < nn; i++) buf[i + 1] = args[i];
    CallArgs ca = {buf, nn + 1, user_init ? NULL : kwv, user_init ? NULL : kwn, user_init ? 0 : nkw};
    Value r = ((Builtin *)nw.u.o)->fn(vm, &ca);
    if (buf != local) free(buf);
    if (val_is_err(r)) return r;
    Sub *s = r.tag == V_OBJ ? obj_sub(r) : NULL;
    if (s && class_of(vm, r) != cls) {
      s->cls = (Class *)val_incref(val_obj(cls)).u.o;
    }
    if (user_init) return run_init(vm, r, uinit, args, n, kwn, kwv, nkw);
    return r;
  }
  Value inst = instance_new(cls);
  if (class_is_subclass(cls, vm->exc_class[EXC_BaseException])) {  /* args exists even if __init__ never passes it on */
    Value t = tuple_new(n);
    for (size_t i = 0; i < n; i++) as_tuple(t)->items[i] = val_incref(args[i]);
    dict_set_str(((Instance *)inst.u.o)->dict, vm->names[N_args], t);
    val_decref(t);
  }
  Value init = class_lookup(cls, vm->names[N_init]);
  if (val_is_err(init)) {
    if (n || nkw) {
      val_decref(inst);
      return vm_raise(vm, EXC_TypeError, "%s() takes no arguments", cls->name->data);
    }
    return inst;
  }
  Value local[9];
  Value *buf = n + 1 <= 9 ? local : xmalloc((n + 1) * sizeof *buf);
  buf[0] = inst;
  for (size_t i = 0; i < n; i++) buf[i + 1] = args[i];
  Value r = vm_call(vm, init, buf, n + 1, kwn, kwv, nkw);
  if (buf != local) free(buf);
  if (val_is_err(r)) {
    val_decref(inst);
    return VAL_ERR;
  }
  if (r.tag != V_NONE) {
    val_decref(r);
    val_decref(inst);
    return vm_raise(vm, EXC_TypeError, "__init__() should return None, not '%s'", val_type_name(vm, r));
  }
  return inst;
}

/* Runs once a class object exists: __set_name__ on its attributes, then the parent's __init_subclass__. */
int class_finish(VM *vm, Class *cls, Str **kwn, Value *kwv, size_t nkw) {
  Dict *d = cls->dict;
  size_t ne = d->nentries;
  for (size_t i = 0; i < ne && i < d->nentries; i++) {
    Value key = d->entries[i].key, val = d->entries[i].value;
    if (key.tag == V_ERR || !val_is_obj(val, K_INSTANCE) || !val_is_str(key)) continue;
    Value m = class_lookup_cstr(((Instance *)val.u.o)->cls, "__set_name__");
    if (val_is_err(m)) continue;
    Value argv[3] = {val, val_obj(cls), key};
    Value r = vm_call(vm, m, argv, 3, NULL, NULL, 0);
    if (val_is_err(r)) return -1;
    val_decref(r);
  }
  for (size_t i = 1; i < cls->nmro; i++) {
    Value h = dict_get_cstr(cls->mro[i]->dict, "__init_subclass__");
    if (val_is_err(h)) continue;
    Value callee = val_is_obj(h, K_FUNC) ? val_incref(h) : descr_get(vm, h, VAL_ERR, cls);
    if (val_is_err(callee)) return -1;
    Value arg0 = val_obj(cls);
    Value r = val_is_obj(h, K_FUNC) ? vm_call(vm, callee, &arg0, 1, kwn, kwv, nkw) : vm_call(vm, callee, NULL, 0, kwn, kwv, nkw);
    val_decref(callee);
    if (val_is_err(r)) return -1;
    val_decref(r);
    return 0;
  }
  return 0;
}

/* The metaclass that wins: the explicit one (if any) or the most derived metaclass among the bases. */
Class *class_pick_meta(VM *vm, Value explicit, Tuple *bases) {
  Class *meta = val_is_obj(explicit, K_CLASS) ? (Class *)explicit.u.o : NULL;
  for (size_t i = 0; i < bases->n; i++) {
    Class *b = (Class *)bases->items[i].u.o;
    Class *bm = b->meta ? b->meta : vm->type_class;
    if (!meta || (bm != meta && class_is_subclass(bm, meta))) meta = bm;
  }
  return meta ? meta : vm->type_class;
}

/* The base classes of a class statement. A base that is not a class but whose type has __mro_entries__ (typing aliases,
 * list[int]) stands for the classes that method returns; then *orig is the tuple of bases as written. */
static Value build_class_bases(VM *vm, const Value *argv, size_t n, Value *orig) {
  Value out = list_new(n);
  *orig = VAL_ERR;
  for (size_t i = 0; i < n; i++) {
    Value b = argv[i];
    if (val_is_obj(b, K_CLASS)) {
      list_append(as_list(out), val_incref(b));
      continue;
    }
    Value m = val_is_obj(b, K_INSTANCE) ? class_lookup_cstr(((Instance *)b.u.o)->cls, "__mro_entries__") : VAL_ERR;
    if (!val_is_obj(m, K_FUNC)) {
      val_decref(out);
      val_decref(*orig);
      *orig = VAL_ERR;
      return vm_raise(vm, EXC_TypeError, "bases must be types%s", "");
    }
    if (val_is_err(*orig)) {
      *orig = tuple_new(n);
      for (size_t k = 0; k < n; k++) as_tuple(*orig)->items[k] = val_incref(argv[k]);
    }
    Value r = vm_call2(vm, m, b, *orig);
    if (val_is_err(r)) {
      val_decref(out);
      val_decref(*orig);
      *orig = VAL_ERR;
      return VAL_ERR;
    }
    if (!val_is_obj(r, K_TUPLE)) {
      val_decref(r);
      val_decref(out);
      val_decref(*orig);
      *orig = VAL_ERR;
      return vm_raise(vm, EXC_TypeError, "__mro_entries__ must return a tuple%s", "");
    }
    for (size_t k = 0; k < as_tuple(r)->n; k++) list_append(as_list(out), val_incref(as_tuple(r)->items[k]));
    val_decref(r);
  }
  size_t cnt = as_list(out)->n;
  Value bases = tuple_new(cnt);
  for (size_t i = 0; i < cnt; i++) {
    Value b = as_list(out)->items[i];
    if (!val_is_obj(b, K_CLASS)) {
      val_decref(bases);
      val_decref(out);
      val_decref(*orig);
      *orig = VAL_ERR;
      return vm_raise(vm, EXC_TypeError, "bases must be types%s", "");
    }
    as_tuple(bases)->items[i] = val_incref(b);
  }
  val_decref(out);
  return bases;
}

/* __build_class__(body, name, *bases, metaclass=None, **kw): runs the class body in a fresh namespace and creates the class. */
Value builtin_build_class(VM *vm, const CallArgs *a) {
  if (a->npos < 2 || !val_is_obj(a->pos[0], K_FUNC) || !val_is_str(a->pos[1])) {
    return vm_raise(vm, EXC_TypeError, "__build_class__: not enough arguments");
  }
  Func *body = as_func(a->pos[0]);
  Str *name = as_str(a->pos[1]);
  Value orig_bases = VAL_ERR;  /* the bases as written, kept as __orig_bases__ when some were replaced by __mro_entries__ */
  Value bases = build_class_bases(vm, a->pos + 2, a->npos - 2, &orig_bases);
  if (val_is_err(bases)) return VAL_ERR;
  Value explicit = VAL_ERR;
  Str *kwn[16];
  Value kwv[16];
  size_t nkw = 0;
  for (size_t k = 0; k < a->nkw && nkw < 16; k++) {
    if (a->kwn[k]->len == 9 && memcmp(a->kwn[k]->data, "metaclass", 9) == 0) {
      if (a->kwv[k].tag != V_NONE) explicit = a->kwv[k];
      continue;
    }
    kwn[nkw] = a->kwn[k];
    kwv[nkw++] = a->kwv[k];
  }
  if (!val_is_err(explicit) && !val_is_obj(explicit, K_CLASS)) {
    val_decref(bases);
    return vm_raise(vm, EXC_TypeError, "metaclass must be a class%s", "");
  }
  Class *meta = class_pick_meta(vm, explicit, as_tuple(bases));
  Value ns = dict_new();
  if (!val_is_err(orig_bases)) {
    dict_set_str(as_dict(ns), vm->names[N_orig_bases], orig_bases);
    val_decref(orig_bases);
  }
  Frame *f = frame_new_code(vm, body->code, body->globals, as_dict(ns), body->closure);
  f->func = (Func *)val_incref(val_obj(body)).u.o;
  Value cell = vm_run_frame(vm, f);
  if (val_is_err(cell)) {
    val_decref(bases);
    val_decref(ns);
    return VAL_ERR;
  }
  Value result;
  if (meta == vm->type_class) {
    Class *cls = class_new(vm, name, as_tuple(bases), as_dict(ns));
    result = cls ? val_obj(cls) : VAL_ERR;
    if (cls && class_finish(vm, cls, kwn, kwv, nkw) < 0) {
      val_decref(result);
      result = VAL_ERR;
    }
  } else {
    Value argv[3] = {val_obj(name), bases, ns};
    result = vm_call(vm, val_obj(meta), argv, 3, kwn, kwv, nkw);
  }
  val_decref(bases);
  val_decref(ns);
  if (val_is_err(result)) {
    val_decref(cell);
    return VAL_ERR;
  }
  if (val_is_obj(cell, K_CELL)) val_set(&((Cell *)cell.u.o)->value, val_incref(result));
  val_decref(cell);
  return result;
}
