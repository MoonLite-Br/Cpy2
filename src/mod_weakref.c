/* mod_weakref.c - the native half of weakref: a registry of weak references keyed by target object.
 *
 * A weak reference is an ordinary Cpy2 instance (made by lib/weakref.cpi) whose "_addr" attribute holds the
 * target's address. The registry owns one strong reference to each such instance until the target dies, which
 * is when obj_free calls weakref_target_dying: the references are detached first (so they read as dead) and
 * their callbacks run afterwards. Callbacks run in the middle of a release, so the pending error state of
 * whoever triggered it is set aside, as for generator finalisers. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "types.h"
#include "vm_internal.h"

#define NBUCKETS 4096

typedef struct WNode {
  Obj *target;
  Value ref;  /* strong reference to the weakref instance */
  struct WNode *next;
} WNode;

static WNode *buckets[NBUCKETS];
static VM *weak_vm;

static size_t bucket_of(const Obj *o) {
  return ((size_t)(uintptr_t)o >> 4) % NBUCKETS;
}

static bool weakrefable(const Obj *o) {
  switch (o->kind) {
    case K_INSTANCE: case K_FUNC: case K_CLASS: case K_SET: case K_MODULE:
      return true;
    default:
      return false;
  }
}

static Obj *addr_of_ref(VM *vm, Value ref) {
  if (!val_is_obj(ref, K_INSTANCE)) return NULL;
  Value a = dict_get_cstr(((Instance *)ref.u.o)->dict, "_addr");
  if (val_is_err(a) || a.tag != V_INT) return NULL;
  (void)vm;
  return (Obj *)(uintptr_t)a.u.i;
}

/* _register(target, ref): ref becomes a weak reference to target. */
static Value wr_register(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_register", 2, 2) < 0) return VAL_ERR;
  Value t = a->pos[0];
  if (t.tag != V_OBJ || !weakrefable(t.u.o))
    return vm_raise(vm, EXC_TypeError, "cannot create weak reference to '%s' object", val_type_name(vm, t));
  if (!val_is_obj(a->pos[1], K_INSTANCE)) return vm_raise(vm, EXC_TypeError, "bad weak reference%s", "");
  weak_vm = vm;
  Obj *o = t.u.o;
  o->weak = 1;
  WNode *n = xmalloc(sizeof *n);
  n->target = o;
  n->ref = val_incref(a->pos[1]);
  size_t b = bucket_of(o);
  n->next = buckets[b];
  buckets[b] = n;
  return VAL_NONE;
}

/* _get(ref) -> the target while it lives, else None. */
static Value wr_get(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_get", 1, 1) < 0) return VAL_ERR;
  Obj *o = addr_of_ref(vm, a->pos[0]);
  if (!o) return VAL_NONE;
  for (WNode *n = buckets[bucket_of(o)]; n; n = n->next)
    if (n->target == o && n->ref.u.o == a->pos[0].u.o) return val_incref(val_obj(o));
  return VAL_NONE;
}

/* _refs(target) -> list of the live weak references to target (oldest first). */
static Value wr_refs(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_refs", 1, 1) < 0) return VAL_ERR;
  Value l = list_new(0);
  Value t = a->pos[0];
  if (t.tag != V_OBJ || !t.u.o->weak) return l;
  WNode *found[64];
  size_t nf = 0;
  for (WNode *n = buckets[bucket_of(t.u.o)]; n && nf < 64; n = n->next)
    if (n->target == t.u.o) found[nf++] = n;
  for (size_t i = nf; i-- > 0;) list_append(as_list(l), val_incref(found[i]->ref));
  return l;
}

/* _unregister(ref): detaches ref from its target without running its callback. */
static Value wr_unregister(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_unregister", 1, 1) < 0) return VAL_ERR;
  Obj *o = addr_of_ref(vm, a->pos[0]);
  if (!o) return VAL_NONE;
  for (WNode **pp = &buckets[bucket_of(o)]; *pp; pp = &(*pp)->next) {
    WNode *n = *pp;
    if (n->target == o && n->ref.u.o == a->pos[0].u.o) {
      *pp = n->next;
      val_decref(n->ref);
      free(n);
      break;
    }
  }
  return VAL_NONE;
}

void weakref_target_dying(Obj *o) {
  VM *vm = weak_vm;
  WNode *dead = NULL, **tail = &dead;
  for (WNode **pp = &buckets[bucket_of(o)]; *pp;) {
    WNode *n = *pp;
    if (n->target == o) {
      *pp = n->next;
      n->next = NULL;
      *tail = n;
      tail = &n->next;
    } else {
      pp = &n->next;
    }
  }
  /* Each reference is dead from here on: a lookup by address no longer finds its node. */
  Value saved_exc = VAL_ERR;
  TbEntry *saved_tb = NULL;
  size_t saved_n = 0, saved_cap = 0;
  bool run = vm && !vm->closing;
  if (run) {
    saved_exc = vm->exc;
    saved_tb = vm->tb;
    saved_n = vm->ntb;
    saved_cap = vm->tbcap;
    vm->exc = VAL_ERR;
    vm->tb = NULL;
    vm->ntb = vm->tbcap = 0;
  }
  while (dead) {
    WNode *n = dead;
    dead = n->next;
    if (run) {
      Value cb = dict_get_cstr(((Instance *)n->ref.u.o)->dict, "_callback");
      if (!val_is_err(cb) && cb.tag != V_NONE) {
        Value r = vm_call1(vm, cb, n->ref);
        if (val_is_err(r)) {
          char *msg = NULL;
          fflush(stdout);
          if (vm_exc_message(vm, vm->exc, &msg) == 0) {
            fprintf(stderr, "Exception ignored in weakref callback:\n%s\n", msg);
            free(msg);
          }
          vm_clear_error(vm);
        } else {
          val_decref(r);
        }
      }
    }
    val_decref(n->ref);
    free(n);
  }
  if (run) {
    tb_clear(vm);
    free(vm->tb);
    vm->exc = saved_exc;
    vm->tb = saved_tb;
    vm->ntb = saved_n;
    vm->tbcap = saved_cap;
  }
}

void weakref_shutdown(void) {
  for (size_t i = 0; i < NBUCKETS; i++) {
    while (buckets[i]) {
      WNode *n = buckets[i];
      buckets[i] = n->next;
      val_decref(n->ref);
      free(n);
    }
  }
  weak_vm = NULL;
}

/* _addr(obj) -> an integer identifying obj (its address) for storing in a weakref instance. */
static Value wr_addr(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_addr", 1, 1) < 0) return VAL_ERR;
  if (a->pos[0].tag != V_OBJ) return val_int(0);
  return val_int((int64_t)(uintptr_t)a->pos[0].u.o);
}

/* _bind(func, obj) -> the bound method func.__get__(obj). */
static Value wr_bind(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_bind", 2, 2) < 0) return VAL_ERR;
  return bound_new(a->pos[1], a->pos[0]);
}

Value mod_weakref_init(VM *vm) {
  Value m = mod_create(vm, "_weakref");
  mod_def(vm, m, "_register", wr_register);
  mod_def(vm, m, "_get", wr_get);
  mod_def(vm, m, "_refs", wr_refs);
  mod_def(vm, m, "_unregister", wr_unregister);
  mod_def(vm, m, "_addr", wr_addr);
  mod_def(vm, m, "_bind", wr_bind);
  return m;
}
