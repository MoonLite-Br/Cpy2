/* gc.c - the cycle collector and the gc module.
 *
 * Every container (see kind_is_container in object.c) is linked into one list.  A collection is a full
 * trial deletion in the style of CPython:
 *   1. gc_refs := refcount for every tracked object;
 *   2. for every tracked object, subtract one from gc_refs of each tracked object it owns a reference to;
 *      what is left is the number of references from outside the tracked set (frames, C code, untracked holders);
 *   3. objects with gc_refs > 0 are reachable, and so is everything they own;
 *   4. the rest is garbage: it is kept alive with an extra reference, its contents are cleared to break the
 *      cycles, and the extra reference is dropped, which frees it.
 * References held by untracked holders count as outside references, so the collector can only err by
 * keeping garbage, never by freeing something in use.  Collections start at safe points of the interpreter
 * loop (jumps and calls), never inside an allocation. */
#include <stdlib.h>
#include <string.h>

#include "code.h"
#include "types.h"
#include "vm_internal.h"

#define GC_DEFAULT_THRESHOLD 2000
#define GC_REACHABLE ((int64_t)-1)

typedef void (*GcVisit)(Obj *child, void *ctx);

static bool gc_enabled = true;
static bool gc_running = false;
static size_t gc_threshold0 = GC_DEFAULT_THRESHOLD;
static int gc_threshold1 = 10, gc_threshold2 = 10;
static size_t gc_live_after_last = 0;
static size_t gc_collections = 0, gc_collected = 0;
bool gc_pending = false;
size_t gc_young = 0;  /* containers created minus containers freed since the last collection */

static void put_int(Value d, const char *key, int64_t v) {
  Value k = str_from_cstr(key);
  dict_set_str(as_dict(d), as_str(k), val_int(v));
  val_decref(k);
}

static void visit_value(Value v, GcVisit fn, void *ctx) {
  if (v.tag == V_OBJ && v.u.o->gc_tracked) fn(v.u.o, ctx);
}

static void visit_obj(const void *p, GcVisit fn, void *ctx) {
  if (p && ((const Obj *)p)->gc_tracked) fn((Obj *)p, ctx);
}

/* Calls fn for every tracked object that `o` holds a counted reference to. */
static void gc_traverse(Obj *o, GcVisit fn, void *ctx) {
  Sub *sub = obj_sub((Value){V_OBJ, {.o = o}});
  if (sub) {
    visit_obj(sub->cls, fn, ctx);
    visit_obj(sub->attrs, fn, ctx);
  }
  switch (o->kind) {
    case K_TUPLE: {
      Tuple *t = (Tuple *)o;
      for (size_t i = 0; i < t->n; i++) visit_value(t->items[i], fn, ctx);
      break;
    }
    case K_LIST: {
      List *l = (List *)o;
      for (size_t i = 0; i < l->n; i++) visit_value(l->items[i], fn, ctx);
      break;
    }
    case K_DICT:
    case K_SET: {
      Dict *d = (Dict *)o;
      for (size_t i = 0; i < d->nentries; i++) {
        visit_value(d->entries[i].key, fn, ctx);
        visit_value(d->entries[i].value, fn, ctx);
      }
      break;
    }
    case K_CELL: visit_value(((Cell *)o)->value, fn, ctx); break;
    case K_BOUND:
      visit_value(((Bound *)o)->self, fn, ctx);
      visit_value(((Bound *)o)->func, fn, ctx);
      break;
    case K_FUNC: {
      Func *f = (Func *)o;
      visit_obj(f->globals, fn, ctx);
      visit_obj(f->defaults, fn, ctx);
      visit_obj(f->kwdefaults, fn, ctx);
      visit_obj(f->closure, fn, ctx);
      visit_obj(f->meta, fn, ctx);
      visit_obj(f->attrs, fn, ctx);
      break;
    }
    case K_CLASS: {
      Class *c = (Class *)o;
      visit_obj(c->bases, fn, ctx);
      visit_obj(c->dict, fn, ctx);
      visit_obj(c->meta, fn, ctx);
      break;
    }
    case K_INSTANCE: {
      Instance *i = (Instance *)o;
      visit_obj(i->cls, fn, ctx);
      if (i->dict) visit_obj(i->dict, fn, ctx);
      for (uint32_t k = 0; k < i->nslots; k++) visit_value(i->slots[k], fn, ctx);
      break;
    }
    case K_MODULE: visit_obj(((ModuleObj *)o)->dict, fn, ctx); break;
    case K_ITER:
      visit_value(((Iter *)o)->src, fn, ctx);
      visit_value(((Iter *)o)->aux, fn, ctx);
      break;
    default: break;
  }
}

/* Drops what a garbage object owns, enough to break any cycle through it (see the header comment). */
static void gc_clear(Obj *o) {
  switch (o->kind) {
    case K_LIST: {
      List *l = (List *)o;
      size_t n = l->n;
      Value *items = l->items;
      l->n = l->cap = 0;
      l->items = NULL;
      for (size_t i = 0; i < n; i++) val_decref(items[i]);
      free(items);
      break;
    }
    case K_DICT:
    case K_SET: dict_clear((Dict *)o); break;
    case K_CELL: val_set(&((Cell *)o)->value, VAL_NONE); break;
    case K_INSTANCE: {
      Instance *i = (Instance *)o;
      for (uint32_t k = 0; k < i->nslots; k++) {
        Value old = i->slots[k];
        i->slots[k] = VAL_ERR;
        if (!val_is_err(old)) val_decref(old);
      }
      break;
    }
    case K_BOUND:
      val_set(&((Bound *)o)->self, VAL_NONE);
      val_set(&((Bound *)o)->func, VAL_NONE);
      break;
    case K_ITER:
      val_set(&((Iter *)o)->src, VAL_NONE);
      val_set(&((Iter *)o)->aux, VAL_NONE);
      break;
    default: break;
  }
}

static void sub_visit(Obj *child, void *ctx) {
  (void)ctx;
  ((GcObj *)child)->gc_refs--;
}

typedef struct Marker {
  GcObj **stack;
  size_t n, cap;
} Marker;

static void mark_visit(Obj *child, void *ctx) {
  Marker *m = ctx;
  GcObj *g = (GcObj *)child;
  if (g->gc_refs == GC_REACHABLE) return;
  g->gc_refs = GC_REACHABLE;
  if (m->n == m->cap) {
    m->cap = m->cap ? m->cap * 2 : 1024;
    m->stack = xrealloc(m->stack, m->cap * sizeof *m->stack);
  }
  m->stack[m->n++] = g;
}

/* Runs a full collection; returns the number of unreachable objects found. */
size_t gc_collect(void) {
  if (gc_running) return 0;
  gc_running = true;
  GcObj *head = gc_head_ptr();
  size_t total = 0;
again:
  total = 0;
  for (GcObj *g = head->gc_next; g != head; g = g->gc_next) {
    g->gc_refs = (int64_t)g->base.rc;
    total++;
  }
  for (GcObj *g = head->gc_next; g != head; g = g->gc_next) gc_traverse(&g->base, sub_visit, NULL);
  Marker m = {NULL, 0, 0};
  for (GcObj *g = head->gc_next; g != head; g = g->gc_next) {
    if (g->gc_refs > 0 && g->gc_refs != GC_REACHABLE) mark_visit(&g->base, &m);
  }
  while (m.n) {
    GcObj *g = m.stack[--m.n];
    gc_traverse(&g->base, mark_visit, &m);
  }
  free(m.stack);
  size_t ngarbage = 0;
  for (GcObj *g = head->gc_next; g != head; g = g->gc_next)
    if (g->gc_refs != GC_REACHABLE) ngarbage++;
  if (ngarbage) {
    GcObj **garbage = xmalloc(ngarbage * sizeof *garbage);
    size_t k = 0;
    for (GcObj *g = head->gc_next; g != head; g = g->gc_next)
      if (g->gc_refs != GC_REACHABLE) garbage[k++] = g;
    for (size_t i = 0; i < ngarbage; i++) garbage[i]->base.rc++;
    /* __del__ first (once per object); the finalizers may resurrect something or break a cycle, so look again. */
    bool finalized = false;
    if (obj_del_possible) {
      for (size_t i = ngarbage; i-- > 0;) {  /* oldest object first, as CPython does */
        if (!obj_needs_finalizer(&garbage[i]->base)) continue;
        obj_run_finalizer(&garbage[i]->base);
        finalized = true;
      }
    }
    if (finalized) {
      for (size_t i = 0; i < ngarbage; i++) val_decref(val_obj(garbage[i]));
      free(garbage);
      goto again;
    }
    for (size_t i = 0; i < ngarbage; i++) gc_clear(&garbage[i]->base);
    for (size_t i = 0; i < ngarbage; i++) val_decref(val_obj(garbage[i]));
    free(garbage);
  }
  gc_collections++;
  gc_collected += ngarbage;
  gc_live_after_last = total - ngarbage;
  gc_young = 0;
  gc_pending = false;
  gc_running = false;
  return ngarbage;
}

/* Called by object.c whenever a container is created or freed. */
#ifdef GC_STRESS
#define GC_STRESS_DIVISOR 64
#endif

void gc_note_alloc(void) {
  gc_young++;
  size_t limit = gc_live_after_last / 2 > gc_threshold0 ? gc_live_after_last / 2 : gc_threshold0;
#ifdef GC_STRESS
  /* Collect at every safe point after an allocation while the heap is small; a collection walks the whole heap, so
   * on a big heap (thousands of containers) wait for a fraction of it to keep the stress run linear-ish. */
  limit = gc_live_after_last / GC_STRESS_DIVISOR;
  if (limit < 1) limit = 1;
#endif
  if (gc_enabled && gc_threshold0 && gc_young >= limit) gc_pending = true;
}

void gc_note_free(void) {
  if (gc_young) gc_young--;
}

/* ---- the gc module ---- */

static Value m_collect(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "collect", 0, 1) < 0) return VAL_ERR;
  if (a->npos == 1) {
    int64_t gen;
    if (val_as_index(vm, a->pos[0], &gen) < 0) return VAL_ERR;
    if (gen < 0 || gen > 2) return vm_raise(vm, EXC_ValueError, "invalid generation%s", "");
  }
  return val_int((int64_t)gc_collect());
}

static Value m_enable(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "enable", 0, 0) < 0) return VAL_ERR;
  gc_enabled = true;
  return VAL_NONE;
}

static Value m_disable(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "disable", 0, 0) < 0) return VAL_ERR;
  gc_enabled = false;
  gc_pending = false;
  return VAL_NONE;
}

static Value m_isenabled(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "isenabled", 0, 0) < 0) return VAL_ERR;
  return val_bool(gc_enabled);
}

static Value m_get_count(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "get_count", 0, 0) < 0) return VAL_ERR;
  Value t = tuple_new(3);
  as_tuple(t)->items[0] = val_int((int64_t)gc_young);
  as_tuple(t)->items[1] = val_int(0);
  as_tuple(t)->items[2] = val_int(0);
  return t;
}

static Value m_get_threshold(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "get_threshold", 0, 0) < 0) return VAL_ERR;
  Value t = tuple_new(3);
  as_tuple(t)->items[0] = val_int((int64_t)gc_threshold0);
  as_tuple(t)->items[1] = val_int(gc_threshold1);
  as_tuple(t)->items[2] = val_int(gc_threshold2);
  return t;
}

static Value m_set_threshold(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "set_threshold", 1, 3) < 0) return VAL_ERR;
  int64_t v[3] = {(int64_t)gc_threshold0, gc_threshold1, gc_threshold2};
  for (size_t i = 0; i < a->npos; i++)
    if (val_as_index(vm, a->pos[i], &v[i]) < 0) return VAL_ERR;
  if (v[0] < 0) return vm_raise(vm, EXC_ValueError, "threshold0 must be non-negative%s", "");
  gc_threshold0 = (size_t)v[0];
  gc_threshold1 = (int)v[1];
  gc_threshold2 = (int)v[2];
  return VAL_NONE;
}

static Value m_get_stats(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "get_stats", 0, 0) < 0) return VAL_ERR;
  Value out = list_new(0);
  for (int gen = 0; gen < 3; gen++) {
    Value d = dict_new();
    put_int(d, "collections", gen == 2 ? (int64_t)gc_collections : 0);
    put_int(d, "collected", gen == 2 ? (int64_t)gc_collected : 0);
    put_int(d, "uncollectable", 0);
    list_append(as_list(out), d);
  }
  return out;
}

static Value m_get_objects(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "get_objects", 0, 1) < 0) return VAL_ERR;
  Value out = list_new(0);
  GcObj *head = gc_head_ptr();
  for (GcObj *g = head->gc_next; g != head; g = g->gc_next) list_append(as_list(out), val_incref(val_obj(g)));
  return out;
}

static Value m_is_tracked(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "is_tracked", 1, 1) < 0) return VAL_ERR;
  return val_bool(a->pos[0].tag == V_OBJ && a->pos[0].u.o->gc_tracked);
}

static void referent_visit(Obj *child, void *ctx) {
  Value list = *(Value *)ctx;
  for (size_t i = 0; i < as_list(list)->n; i++)
    if (as_list(list)->items[i].tag == V_OBJ && as_list(list)->items[i].u.o == child) return;
  list_append(as_list(list), val_incref(val_obj(child)));
}

static Value m_get_referents(VM *vm, const CallArgs *a) {
  (void)vm;
  Value out = list_new(0);
  for (size_t i = 0; i < a->npos; i++)
    if (a->pos[i].tag == V_OBJ && a->pos[i].u.o->gc_tracked) gc_traverse(a->pos[i].u.o, referent_visit, &out);
  return out;
}

typedef struct ReferrerCtx {
  Obj *target;
  bool found;
} ReferrerCtx;

static void referrer_visit(Obj *child, void *ctx) {
  ReferrerCtx *r = ctx;
  if (child == r->target) r->found = true;
}

static Value m_get_referrers(VM *vm, const CallArgs *a) {
  (void)vm;
  Value out = list_new(0);
  GcObj *head = gc_head_ptr();
  for (GcObj *g = head->gc_next; g != head; g = g->gc_next) {
    for (size_t i = 0; i < a->npos; i++) {
      if (a->pos[i].tag != V_OBJ || !a->pos[i].u.o->gc_tracked) continue;
      ReferrerCtx r = {a->pos[i].u.o, false};
      gc_traverse(&g->base, referrer_visit, &r);
      if (r.found) {
        list_append(as_list(out), val_incref(val_obj(g)));
        break;
      }
    }
  }
  return out;
}

Value mod_gc_init(VM *vm) {
  Value m = mod_create(vm, "gc");
  mod_def(vm, m, "collect", m_collect);
  mod_def(vm, m, "enable", m_enable);
  mod_def(vm, m, "disable", m_disable);
  mod_def(vm, m, "isenabled", m_isenabled);
  mod_def(vm, m, "get_count", m_get_count);
  mod_def(vm, m, "get_threshold", m_get_threshold);
  mod_def(vm, m, "set_threshold", m_set_threshold);
  mod_def(vm, m, "get_stats", m_get_stats);
  mod_def(vm, m, "get_objects", m_get_objects);
  mod_def(vm, m, "is_tracked", m_is_tracked);
  mod_def(vm, m, "get_referents", m_get_referents);
  mod_def(vm, m, "get_referrers", m_get_referrers);
  mod_set(vm, m, "garbage", list_new(0));
  mod_set(vm, m, "callbacks", list_new(0));
  mod_set(vm, m, "DEBUG_STATS", val_int(1));
  mod_set(vm, m, "DEBUG_COLLECTABLE", val_int(2));
  mod_set(vm, m, "DEBUG_UNCOLLECTABLE", val_int(4));
  mod_set(vm, m, "DEBUG_SAVEALL", val_int(32));
  mod_set(vm, m, "DEBUG_LEAK", val_int(38));
  return m;
}
