/* gen.c - generator objects: a suspended heap frame that vm_run resumes on demand. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "opcode.h"
#include "types.h"
#include "vm_internal.h"

typedef enum GenState { GEN_CREATED, GEN_SUSPENDED, GEN_RUNNING, GEN_DONE } GenState;

typedef struct Gen {
  Iter it;
  VM *vm;
  Frame *frame;    /* NULL once the generator has finished */
  GenState state;
  Str *name;       /* function name, kept for repr after the frame is gone */
  Value handled;   /* the exception being handled inside the generator (swapped with the VM's while it runs) */
} Gen;

static Value gen_close(VM *vm, Gen *g);
static int gen_resume(VM *vm, Gen *g, Value sent, Value exc, Value *out);

/* A suspended generator that is released runs its pending finally blocks (as close() would). The pending
 * exception and traceback of whoever triggered the release are set aside meanwhile. */
static void gen_finalize(Gen *g) {
  VM *vm = g->vm;
  ErrorState saved;
  vm_error_save(vm, &saved);
  Value r = gen_close(vm, g);
  if (val_is_err(r)) {
    char *msg = NULL;
    fflush(stdout);
    if (vm_exc_message(vm, vm->exc, &msg) == 0) {
      fprintf(stderr, "Exception ignored in: <generator object %s>\n%s\n", g->name->data, msg);
      free(msg);
    }
    vm_clear_error(vm);
  } else {
    val_decref(r);
  }
  vm_error_restore(vm, &saved);
}

static void gen_fin(Iter *it) {
  Gen *g = (Gen *)it;
  if (g->frame && g->state == GEN_SUSPENDED && !g->vm->closing) gen_finalize(g);
  if (g->frame) frame_free(g->frame);
  val_decref(g->handled);
  val_decref(val_obj(g->name));
}

Value gen_new(VM *vm, Frame *f) {
  Gen *g = obj_alloc(sizeof(Gen), K_ITER);
  g->vm = vm;
  g->it.next = gen_next;
  g->it.fin = gen_fin;
  g->it.cls = vm->generator_class;
  g->it.src = VAL_NONE;
  g->it.aux = VAL_NONE;
  g->frame = f;
  g->name = (Str *)val_incref(val_obj(f->code->name)).u.o;
  g->state = GEN_CREATED;
  g->handled = VAL_NONE;
  return val_obj(g);
}

const char *gen_name(const Iter *it) {
  const Gen *g = (const Gen *)it;
  return g->name->data;
}

static void stop_to_runtime_error(VM *vm) {
  Value cause = val_incref(vm->exc);
  vm_clear_error(vm);
  vm_raise(vm, EXC_RuntimeError, "generator raised StopIteration");
  Dict *d = ((Instance *)vm->exc.u.o)->dict;
  const char *const names[] = {"__cause__", "__context__", "__suppress_context__"};
  const Value values[] = {cause, cause, val_bool(true)};
  for (int i = 0; i < 3; i++) {
    Value key = str_from_cstr(names[i]);
    dict_set_str(d, as_str(key), values[i]);
    val_decref(key);
  }
  val_decref(cause);
}

/* Runs the generator until its next yield or its end. `exc` (or VAL_ERR) is raised at the yield point.
 * Returns 1 when it yielded (*out), 0 when it returned (*out), -1 when an exception is pending. */
static int gen_resume_local(VM *vm, Gen *g, Value sent, Value exc, Value *out) {
  bool throwing = !val_is_err(exc);
  if (g->state == GEN_RUNNING) {
    vm_raise(vm, EXC_ValueError, "generator already executing");
    return -1;
  }
  if (g->state == GEN_DONE) {
    if (throwing) {
      vm_raise_obj(vm, exc);
      return -1;
    }
    *out = VAL_NONE;
    return 0;
  }
  Frame *f = g->frame;
  if (g->state == GEN_CREATED) {
    if (throwing) {
      frame_free(f);
      g->frame = NULL;
      g->state = GEN_DONE;
      vm_raise_obj(vm, exc);
      return -1;
    }
    if (sent.tag != V_NONE && !val_is_err(sent)) {
      vm_raise(vm, EXC_TypeError, "can't send non-None value to a just-started generator");
      return -1;
    }
  } else if (!throwing) {
    *f->sp++ = val_incref(val_is_err(sent) ? VAL_NONE : sent);
  }
  if (vm->cdepth >= VM_CDEPTH_MAX || vm->depth >= vm->max_depth) {
    vm_raise(vm, EXC_RecursionError, "maximum recursion depth exceeded");
    return -1;
  }
  f->is_entry = true;
  f->back = vm->frame;
  vm->frame = f;
  vm->depth++;
  vm->cdepth++;
  Value tmp = vm->handled;
  vm->handled = g->handled;
  g->handled = tmp;
  vm->gen_yielded = false;
  if (throwing) {
    vm_raise_obj(vm, exc);
    vm->throw_in = true;
  }
  g->state = GEN_RUNNING;
  Value r = vm_run(vm, f);
  vm->cdepth--;
  tmp = vm->handled;
  vm->handled = g->handled;
  g->handled = tmp;
  if (vm->gen_yielded) {
    vm->gen_yielded = false;
    g->state = GEN_SUSPENDED;
    *out = r;
    return 1;
  }
  g->frame = NULL;  /* freed by the return or by the unwinding */
  g->state = GEN_DONE;
  if (val_is_err(r)) {
    if (!val_is_err(vm->exc) && vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_StopIteration]))) {
      stop_to_runtime_error(vm);  /* otherwise the caller's for loop would end as if the generator had */
    }
    return -1;
  }
  *out = r;
  return 0;
}

/* When the suspended generator is parked inside `yield from`, the delegated iterator sits on top of its
 * stack and the next instruction jumps back to the SEND that drives it. Returns that iterator's slot. */
static Value *delegate_slot(Gen *g, uint32_t *send_end) {
  Frame *f = g->frame;
  const uint32_t *ins = f->code->instrs;
  uint32_t next = ins[f->pc];
  if (INSTR_OP(next) != OP_JUMP) return NULL;
  uint32_t target = ins[INSTR_ARG(next)];
  if (INSTR_OP(target) != OP_SEND) return NULL;
  *send_end = INSTR_ARG(target);
  return &f->sp[-1];
}

/* throw()/close() reach the innermost delegated iterator first, as PEP 380 requires. */
static int gen_resume(VM *vm, Gen *g, Value sent, Value exc, Value *out) {
  uint32_t end;
  Value *slot;
  if (val_is_err(exc) || g->state != GEN_SUSPENDED || !(slot = delegate_slot(g, &end))) return gen_resume_local(vm, g, sent, exc, out);
  Value inner = *slot;
  bool closing = val_is_obj(exc, K_INSTANCE) && class_is_subclass(((Instance *)exc.u.o)->cls, vm->exc_class[EXC_GeneratorExit]);
  Value r = VAL_ERR;
  int rc = 1;
  if (val_is_obj(inner, K_ITER) && ((Iter *)inner.u.o)->next == gen_next) {
    if (closing) {
      r = gen_close(vm, (Gen *)inner.u.o);
      rc = val_is_err(r) ? -1 : 2;  /* 2: closed cleanly, now raise GeneratorExit in the outer generator */
    } else {
      rc = gen_resume(vm, (Gen *)inner.u.o, VAL_NONE, exc, &r);
    }
  } else {
    Value m = val_getattr(vm, inner, closing ? vm->names[N_close] : vm->names[N_throw]);
    if (val_is_err(m)) {
      if (!vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_AttributeError]))) return -1;
      vm_clear_error(vm);
      rc = 2;
    } else {
      r = closing ? vm_call(vm, m, NULL, 0, NULL, NULL, 0) : vm_call1(vm, m, exc);
      val_decref(m);
      if (!val_is_err(r)) rc = closing ? 2 : 1;
      else if (!val_is_err(vm->exc) && vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_StopIteration]))) {
        Value v = dict_get_cstr(((Instance *)vm->exc.u.o)->dict, "value");
        r = val_incref(val_is_err(v) ? VAL_NONE : v);
        vm_clear_error(vm);
        rc = 0;
      } else rc = -1;
    }
  }
  if (rc == 1) {  /* the inner iterator yielded: this generator stays parked */
    *out = r;
    return 1;
  }
  if (rc == 0) {  /* the inner iterator returned: continue after the yield from with its value */
    Frame *f = g->frame;
    val_decref(*--f->sp);
    f->pc = end;
    int res = gen_resume_local(vm, g, r, VAL_ERR, out);
    val_decref(r);
    return res;
  }
  if (rc == 2) {
    val_decref(r);
    return gen_resume_local(vm, g, VAL_NONE, exc, out);
  }
  /* the inner iterator raised: raise that exception at this generator's yield point */
  Value raised = vm->exc;
  vm->exc = VAL_ERR;
  int res = gen_resume_local(vm, g, VAL_NONE, raised, out);
  val_decref(raised);
  return res;
}

Value gen_next(VM *vm, Iter *it) {
  Value out = VAL_ERR;
  int rc = gen_resume(vm, (Gen *)it, VAL_NONE, VAL_ERR, &out);
  if (rc > 0) return out;
  if (rc == 0) val_decref(out);
  return VAL_ERR;  /* exhausted (no pending exception) or failed (exception pending) */
}

int iter_send(VM *vm, Value it, Value val, Value *out) {
  if (val_is_obj(it, K_ITER) && ((Iter *)it.u.o)->next == gen_next) return gen_resume(vm, (Gen *)it.u.o, val, VAL_ERR, out);
  if (val.tag != V_NONE) {
    Value m = val_getattr(vm, it, vm->names[N_send]);
    if (val_is_err(m)) return -1;
    Value r = vm_call1(vm, m, val);
    val_decref(m);
    if (!val_is_err(r)) {
      *out = r;
      return 1;
    }
    if (!val_is_err(vm->exc) && vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_StopIteration]))) {
      vm_clear_error(vm);
      *out = VAL_NONE;
      return 0;
    }
    return -1;
  }
  Value r = val_next(vm, it);
  if (!val_is_err(r)) {
    *out = r;
    return 1;
  }
  if (!val_is_err(vm->exc)) return -1;
  *out = VAL_NONE;
  return 0;
}

/* ---- Python-visible methods ---- */

static Value stop_iteration(VM *vm, Value result) {
  Value args = tuple_new(result.tag == V_NONE ? 0 : 1);
  if (result.tag != V_NONE) as_tuple(args)->items[0] = val_incref(result);
  Value exc = exc_new(vm, vm->exc_class[EXC_StopIteration], args);
  val_decref(args);
  vm_raise_obj(vm, exc);
  val_decref(exc);
  return VAL_ERR;
}

static Gen *self_gen(VM *vm, const CallArgs *a, const char *name) {
  if (a->npos < 1 || !val_is_obj(a->pos[0], K_ITER) || ((Iter *)a->pos[0].u.o)->next != gen_next) {
    vm_raise(vm, EXC_TypeError, "descriptor '%s' requires a 'generator' object", name);
    return NULL;
  }
  return (Gen *)a->pos[0].u.o;
}

/* Maps a gen_resume result to the Python-level return of send/throw. */
static Value resume_result(VM *vm, int rc, Value out) {
  if (rc > 0) return out;
  if (rc == 0) {
    Value r = stop_iteration(vm, out);
    val_decref(out);
    return r;
  }
  return VAL_ERR;
}

static Value g_next(VM *vm, const CallArgs *a) {
  Gen *g = self_gen(vm, a, "__next__");
  if (!g) return VAL_ERR;
  Value out = VAL_ERR;
  int rc = gen_resume(vm, g, VAL_NONE, VAL_ERR, &out);
  if (rc == 0) {
    Value r = stop_iteration(vm, out);
    val_decref(out);
    return r;
  }
  return rc > 0 ? out : VAL_ERR;
}

static Value g_iter(VM *vm, const CallArgs *a) {
  if (!self_gen(vm, a, "__iter__")) return VAL_ERR;
  return val_incref(a->pos[0]);
}

static Value g_send(VM *vm, const CallArgs *a) {
  Gen *g = self_gen(vm, a, "send");
  if (!g || args_count(vm, a, "send", 2, 2) < 0) return VAL_ERR;
  Value out = VAL_ERR;
  int rc = gen_resume(vm, g, a->pos[1], VAL_ERR, &out);
  return resume_result(vm, rc, out);
}

/* Builds the exception instance for throw(): a class is instantiated, an instance is used as it is. */
static Value make_thrown(VM *vm, const CallArgs *a) {
  Value t = a->pos[1];
  if (val_is_obj(t, K_CLASS)) {
    if (!class_is_subclass((Class *)t.u.o, vm->exc_class[EXC_BaseException])) goto bad;
    if (a->npos == 3 && a->pos[2].tag != V_NONE) {
      if (val_is_obj(a->pos[2], K_TUPLE)) return type_call(vm, (Class *)t.u.o, as_tuple(a->pos[2])->items, as_tuple(a->pos[2])->n, NULL, NULL, 0);
      return type_call(vm, (Class *)t.u.o, &a->pos[2], 1, NULL, NULL, 0);
    }
    return type_call(vm, (Class *)t.u.o, NULL, 0, NULL, NULL, 0);
  }
  if (val_is_obj(t, K_INSTANCE) && class_is_subclass(((Instance *)t.u.o)->cls, vm->exc_class[EXC_BaseException])) return val_incref(t);
bad:
  return vm_raise(vm, EXC_TypeError, "exceptions must be classes or instances deriving from BaseException, not %s", val_type_name(vm, t));
}

static Value g_throw(VM *vm, const CallArgs *a) {
  Gen *g = self_gen(vm, a, "throw");
  if (!g || args_count(vm, a, "throw", 2, 3) < 0) return VAL_ERR;
  Value exc = make_thrown(vm, a);
  if (val_is_err(exc)) return VAL_ERR;
  Value out = VAL_ERR;
  int rc = gen_resume(vm, g, VAL_NONE, exc, &out);
  val_decref(exc);
  return resume_result(vm, rc, out);
}

static Value gen_close(VM *vm, Gen *g) {
  if (g->state == GEN_CREATED) {
    frame_free(g->frame);
    g->frame = NULL;
    g->state = GEN_DONE;
    return VAL_NONE;
  }
  if (g->state == GEN_DONE) return VAL_NONE;
  Value exc = type_call(vm, vm->exc_class[EXC_GeneratorExit], NULL, 0, NULL, NULL, 0);
  if (val_is_err(exc)) return VAL_ERR;
  Value out = VAL_ERR;
  int rc = gen_resume(vm, g, VAL_NONE, exc, &out);
  val_decref(exc);
  if (rc > 0) {
    val_decref(out);
    return vm_raise(vm, EXC_RuntimeError, "generator ignored GeneratorExit%s", "");
  }
  if (rc == 0) {
    val_decref(out);
    return VAL_NONE;
  }
  if (vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_GeneratorExit])) ||
      vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_StopIteration]))) {
    vm_clear_error(vm);
    return VAL_NONE;
  }
  return VAL_ERR;
}

static Value g_close(VM *vm, const CallArgs *a) {
  Gen *g = self_gen(vm, a, "close");
  if (!g || args_count(vm, a, "close", 1, 1) < 0) return VAL_ERR;
  return gen_close(vm, g);
}

/* iterator.__length_hint__: exact for the iterators of builtin containers, NotImplemented for the rest. */
static Value it_length_hint(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "__length_hint__", 1, 1) < 0) return VAL_ERR;
  int64_t n;
  if (val_is_obj(a->pos[0], K_ITER) && iter_remaining((Iter *)a->pos[0].u.o, &n)) return val_int(n);
  return val_incref(vm->not_implemented);
}

static Value it_next(VM *vm, const CallArgs *a) {
  if (a->npos != 1 || !val_is_obj(a->pos[0], K_ITER)) return vm_raise(vm, EXC_TypeError, "descriptor '__next__' requires an iterator");
  Value v = val_next(vm, a->pos[0]);
  if (val_is_err(v) && val_is_err(vm->exc)) return VAL_ERR;
  if (val_is_err(v)) return vm_raise_stop_iteration(vm);
  return v;
}

static Value it_iter(VM *vm, const CallArgs *a) {
  if (a->npos != 1) return vm_raise(vm, EXC_TypeError, "__iter__() takes no arguments");
  return val_incref(a->pos[0]);
}

/* _AsyncGenWrapped(v): marks a value yielded by an async generator, as opposed to a suspension of an await. */
static Value wrapped_new(VM *vm, const CallArgs *a) {
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "_AsyncGenWrapped expected 1 argument");
  Value inst = instance_new(vm->asyncgen_wrapped_class);
  dict_set_str(((Instance *)inst.u.o)->dict, vm->names[N_value], a->pos[1]);
  return inst;
}

void types_gen_init(VM *vm) {
  static const MethodDef wdefs[] = {{"__new__", wrapped_new}};
  register_methods(vm, vm->asyncgen_wrapped_class, wdefs, 1);
  static const MethodDef idefs[] = {{"__next__", it_next}, {"__iter__", it_iter}, {"__length_hint__", it_length_hint}};
  static const MethodDef cdefs[] = {{"send", g_send}, {"throw", g_throw}, {"close", g_close}, {"__await__", it_iter}};
  register_methods(vm, vm->coroutine_class, cdefs, sizeof cdefs / sizeof *cdefs);
  register_methods(vm, vm->iterator_class, idefs, sizeof idefs / sizeof *idefs);
  static const MethodDef defs[] = {{"__next__", g_next}, {"__iter__", g_iter}, {"send", g_send},
                                   {"throw", g_throw},   {"close", g_close}};
  register_methods(vm, vm->generator_class, defs, sizeof defs / sizeof *defs);
}
