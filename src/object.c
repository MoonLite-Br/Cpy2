/* object.c - allocation, destruction and constructors of the basic objects. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "value.h"
#include "code.h"
#include "vm_internal.h"

/* ---- memory ---- */

static void oom(void) {
  fputs("cpy2: out of memory\n", stderr);
  abort();
}

/* Running out of memory. A few spare blocks are held back. When the system refuses an allocation one block is given
   back, the allocation is retried, and MemoryError is raised at the next safe point (vm_safe_point, val_next).
   Allocations whose size the program chooses are tried first with mem_check. The process aborts only when the spares
   are used up, or a single internal allocation is larger than they are. */
#define SPARE_BLOCKS 4
#define SPARE_SIZE ((size_t)8 << 20)
static void *spare[SPARE_BLOCKS];
bool mem_low;

bool mem_refill(void) {
  bool full = true;
  for (int i = 0; i < SPARE_BLOCKS; i++) {
    if (!spare[i]) spare[i] = malloc(SPARE_SIZE);
    if (!spare[i]) full = false;
  }
  return full;
}

static void mem_pressure(void) {
  mem_low = true;
  gc_pending = true;
}

static bool give_back_spare(void) {
  for (int i = 0; i < SPARE_BLOCKS; i++) {
    if (spare[i]) {
      free(spare[i]);
      spare[i] = NULL;
      mem_pressure();
      return true;
    }
  }
  return false;
}

void *xmalloc(size_t n) {
  void *p;
  while (!(p = malloc(n ? n : 1))) {
    if (!give_back_spare()) oom();
  }
  return p;
}

void *xcalloc(size_t n) {
  void *p;
  while (!(p = calloc(1, n ? n : 1))) {
    if (!give_back_spare()) oom();
  }
  return p;
}

void *xrealloc(void *p, size_t n) {
  void *q;
  while (!(q = realloc(p, n ? n : 1))) {
    if (!give_back_spare()) oom();
  }
  return q;
}

bool mem_short(VM *vm) {
  if (!mem_low) return false;
  mem_low = false;
  vm_raise(vm, EXC_MemoryError, "out of memory");
  return true;
}

bool mem_check(VM *vm, size_t bytes) {
  if (bytes < ((size_t)64 << 10)) return true;
  void *volatile p = malloc(bytes);  /* volatile: the compiler must not drop the malloc/free pair */
  if (p) {
    free(p);
    return true;
  }
  vm_raise(vm, EXC_MemoryError, "out of memory");
  return false;
}

/* ---- cycle collector registry ---- */

/* Circular list of every live container; gc.c walks it. */
static GcObj gc_head = {{0, K_TUPLE, 0, 0, 0, 0}, &gc_head, &gc_head, 0};

GcObj *gc_head_ptr(void) { return &gc_head; }

void gc_track(GcObj *o) {
  o->gc_next = gc_head.gc_next;
  o->gc_prev = &gc_head;
  gc_head.gc_next->gc_prev = o;
  gc_head.gc_next = o;
  o->base.gc_tracked = 1;
  gc_note_alloc();
}

void gc_untrack(GcObj *o) {
  if (!o->base.gc_tracked) return;
  o->gc_prev->gc_next = o->gc_next;
  o->gc_next->gc_prev = o->gc_prev;
  o->base.gc_tracked = 0;
  gc_note_free();
}

static bool kind_is_container(ObjKind k) {
  switch (k) {
    case K_TUPLE: case K_LIST: case K_DICT: case K_SET: case K_FUNC: case K_BOUND:
    case K_CELL: case K_CLASS: case K_INSTANCE: case K_MODULE: case K_ITER:
      return true;
    default:
      return false;
  }
}

void *obj_alloc(size_t size, ObjKind kind) {
  Obj *o = xcalloc(size);
  o->rc = 1;
  o->kind = kind;
  if (kind_is_container(kind)) gc_track((GcObj *)o);
  return o;
}

/* ---- destruction ---- */

static void release_tuple(Tuple *t) {
  if (!t) return;
  val_decref(val_obj(t));
}

static void free_dict_contents(Dict *d) {
  for (size_t i = 0; i < d->nentries; i++) {
    val_decref(d->entries[i].key);
    val_decref(d->entries[i].value);
  }
  free(d->entries);
  free(d->index);
}

static void free_code(Code *c) {
  free(c->instrs);
  free(c->lines);
  free(c->arg_cells);
  free(c->exctab);
  release_tuple(c->consts);
  release_tuple(c->names);
  release_tuple(c->varnames);
  release_tuple(c->cellnames);
  release_tuple(c->freenames);
  val_decref(val_obj(c->name));
  val_decref(val_obj(c->qualname));
  val_decref(val_obj(c->filename));
  if (c->doc) val_decref(val_obj(c->doc));
}

Sub *obj_sub(Value v) {
  if (v.tag != V_OBJ) return NULL;
  switch (v.u.o->kind) {
    case K_STR: case K_BYTES: case K_BYTEARRAY:
      return v.u.o->has_sub ? (Sub *)((char *)v.u.o - sizeof(Sub)) : NULL;
    case K_TUPLE: return &((Tuple *)v.u.o)->sub;
    case K_LIST: return &((List *)v.u.o)->sub;
    case K_DICT: case K_SET: return &((Dict *)v.u.o)->sub;
    default: return NULL;
  }
}

static void release_sub(Sub *s) {
  if (s->cls) val_decref(val_obj(s->cls));
  if (s->attrs) val_decref(val_obj(s->attrs));
}

bool obj_del_possible;

static Class *finalizable_class(const Obj *o) {
  if (o->kind == K_INSTANCE) return ((const Instance *)o)->cls;
  Sub *s = obj_sub((Value){V_OBJ, {.o = (Obj *)o}});
  return s ? s->cls : NULL;
}

bool obj_needs_finalizer(const Obj *o) {
  if (!obj_del_possible || o->finalized || !obj_vm || obj_vm->closing) return false;
  Class *cls = finalizable_class(o);
  return cls && val_is_obj(class_lookup_cstr(cls, "__del__"), K_FUNC);
}

/* Calls __del__ with the error state of whoever triggered the release set aside; a failure is reported and dropped. */
void obj_run_finalizer(Obj *o) {
  VM *vm = obj_vm;
  o->finalized = 1;
  Value m = class_lookup_cstr(finalizable_class(o), "__del__");
  ErrorState saved;
  vm_error_save(vm, &saved);
  Value r = vm_call1(vm, m, val_obj(o));
  if (val_is_err(r)) {
    char *msg = NULL;
    fflush(stdout);
    if (vm_exc_message(vm, vm->exc, &msg) == 0) {
      fprintf(stderr, "Exception ignored in: <function __del__ of %s object>\n%s\n", finalizable_class(o)->name->data, msg);
      free(msg);
    }
    vm_clear_error(vm);
  } else {
    val_decref(r);
  }
  vm_error_restore(vm, &saved);
}

static void obj_free_now(Obj *o) {
  if (obj_del_possible && obj_needs_finalizer(o)) {
    o->rc = 1;  /* the finalizer sees a live object and may resurrect it */
    obj_run_finalizer(o);
    if (--o->rc != 0) return;
  }
  /* Untrack first: weakref callbacks run Python code, which may start a collection that must not see this dying object. */
  if (o->gc_tracked) gc_untrack((GcObj *)o);
  if (o->weak) weakref_target_dying(o);
  {
    Sub *s = obj_sub((Value){V_OBJ, {.o = o}});
    if (s) release_sub(s);
  }
  switch (o->kind) {
    case K_BIGINT:
      break;
    case K_BYTES:
    case K_BYTEARRAY:
      free(((Bytes *)o)->data);
      break;
    case K_STR:
    case K_RANGE:
    case K_BUILTIN:
      break;
    case K_TUPLE: {
      Tuple *t = (Tuple *)o;
      for (size_t i = t->n; i-- > 0;) val_decref(t->items[i]);  /* last item first, like CPython */
      break;
    }
    case K_LIST: {
      List *l = (List *)o;
      for (size_t i = l->n; i-- > 0;) val_decref(l->items[i]);
      free(l->items);
      break;
    }
    case K_DICT:
    case K_SET:
      free_dict_contents((Dict *)o);
      break;
    case K_SLICE: {
      Slice *s = (Slice *)o;
      val_decref(s->start);
      val_decref(s->stop);
      val_decref(s->step);
      break;
    }
    case K_CELL:
      val_decref(((Cell *)o)->value);
      break;
    case K_BOUND:
      val_decref(((Bound *)o)->self);
      val_decref(((Bound *)o)->func);
      break;
    case K_FUNC: {
      Func *f = (Func *)o;
      val_decref(val_obj(f->code));
      val_decref(val_obj(f->globals));
      release_tuple(f->defaults);
      if (f->kwdefaults) val_decref(val_obj(f->kwdefaults));
      release_tuple(f->closure);
      val_decref(val_obj(f->name));
      if (f->attrs) val_decref(val_obj(f->attrs));
      if (f->meta) val_decref(val_obj(f->meta));
      break;
    }
    case K_CODE:
      free_code((Code *)o);
      break;
    case K_CLASS: {
      Class *c = (Class *)o;
      val_decref(val_obj(c->name));
      release_tuple(c->bases);
      val_decref(val_obj(c->dict));
      free(c->mro);
      if (c->meta) val_decref(val_obj(c->meta));
      break;
    }
    case K_INSTANCE: {
      Instance *i = (Instance *)o;
      Class *cls = i->cls;
      if (i->dict) val_decref(val_obj(i->dict));
      for (uint32_t k = 0; k < i->nslots; k++) {
        if (!val_is_err(i->slots[k])) val_decref(i->slots[k]);
      }
      val_decref(val_obj(cls));
      break;
    }
    case K_MODULE: {
      ModuleObj *m = (ModuleObj *)o;
      val_decref(val_obj(m->name));
      val_decref(val_obj(m->dict));
      break;
    }
    case K_ITER:
      if (((Iter *)o)->fin) ((Iter *)o)->fin((Iter *)o);
      val_decref(((Iter *)o)->src);
      val_decref(((Iter *)o)->aux);
      break;
  }
  free(o->has_sub ? (void *)((char *)o - sizeof(Sub)) : (void *)o);
}

/* Releasing a long chain (nested lists, a traceback grown by raising one exception again and again) would recurse once
 * per link and overflow the C stack. Past FREE_DEPTH_MAX nested releases an object is queued instead and freed when the
 * outermost release returns, as CPython's "trashcan" does. A queued object has already left the cycle collector's
 * lists and told its weak references, so nothing can reach it while it waits. */
#define FREE_DEPTH_MAX 100
static _Thread_local int free_depth;  /* per thread: a finalizer may let another thread run in the middle of a release */
static _Thread_local Obj **free_queue;
static _Thread_local size_t free_queue_n, free_queue_cap;

void gc_thread_exit(void) {
  free(free_queue);
  free_queue = NULL;
  free_queue_cap = 0;
}

void obj_free(Obj *o) {
  if (free_depth >= FREE_DEPTH_MAX) {
    if (o->gc_tracked) gc_untrack((GcObj *)o);
    if (o->weak) weakref_target_dying(o);
    if (free_queue_n == free_queue_cap) {
      free_queue_cap = free_queue_cap ? free_queue_cap * 2 : 64;
      free_queue = xrealloc(free_queue, free_queue_cap * sizeof *free_queue);
    }
    free_queue[free_queue_n++] = o;
    return;
  }
  free_depth++;
  obj_free_now(o);
  free_depth--;
  if (free_depth == 0) {
    while (free_queue_n) {
      Obj *q = free_queue[--free_queue_n];
      free_depth++;
      obj_free_now(q);
      free_depth--;
    }
  }
}

/* ---- strings ---- */

static size_t utf8_count(const char *s, size_t len, bool *ascii) {
  size_t n = 0;
  bool all_ascii = true;
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c >= 0x80) all_ascii = false;
    if ((c & 0xC0) != 0x80) n++;
  }
  *ascii = all_ascii;
  return n;
}

Value str_new(const char *data, size_t len) {
  Str *s = obj_alloc(sizeof(Str) + len + 1, K_STR);
  memcpy(s->data, data, len);
  s->data[len] = '\0';
  s->len = len;
  bool ascii;
  s->nchars = utf8_count(data, len, &ascii);
  s->ascii = ascii ? 1 : 0;
  return val_obj(s);
}

/* str, bytes and bytearray objects of a user subclass carry their Sub block in front of the object, so that every
 * native that reads a Str or Bytes keeps working on them unchanged. */
Value obj_as_subclass(Value v, Class *cls) {
  if (v.tag != V_OBJ) return v;
  ObjKind k = v.u.o->kind;
  if (k != K_STR && k != K_BYTES && k != K_BYTEARRAY) return v;
  Sub *old = obj_sub(v);
  if (old && old->cls == cls) return v;
  size_t size = k == K_STR ? sizeof(Str) + ((Str *)v.u.o)->len + 1 : sizeof(Bytes);
  char *block = xcalloc(sizeof(Sub) + size);
  Obj *o = (Obj *)(block + sizeof(Sub));
  memcpy(o, v.u.o, size);
  o->rc = 1;
  o->gc_tracked = 0;
  o->weak = 0;
  o->finalized = 0;
  o->has_sub = 1;
  if (k != K_STR) {
    Bytes *src = (Bytes *)v.u.o, *dst = (Bytes *)o;
    dst->data = xcalloc(src->len + 1);
    memcpy(dst->data, src->data, src->len);
    dst->cap = src->len;
  } else {
    ((Str *)o)->grown = 0;
  }
  ((Sub *)block)->cls = (Class *)val_incref(val_obj(cls)).u.o;
  val_decref(v);
  return val_obj(o);
}

Value new_for_class(const CallArgs *a, Value r, Class *base) {
  if (val_is_err(r) || a->npos < 1 || !val_is_obj(a->pos[0], K_CLASS) || (Class *)a->pos[0].u.o == base) return r;
  return obj_as_subclass(r, (Class *)a->pos[0].u.o);
}

/* Capacity (bytes of text) of a grown string: doubling keeps repeated appends linear even where realloc must copy. */
static size_t str_capacity(size_t len) {
  size_t cap = 64;
  while (cap < len) cap *= 2;
  return cap;
}

/* `s += t` without copying s when nothing else refers to it (CPython does the same for rc == 1). */
bool str_append_owned(Value *a, const Str *b) {
  Str *s = as_str(*a);
  size_t newlen = s->len + b->len;
  if (!s->grown || str_capacity(newlen) != str_capacity(s->len)) {
    s = xrealloc(s, sizeof(Str) + str_capacity(newlen) + 1);
    s->grown = 1;
  }
  memcpy(s->data + s->len, b->data, b->len);
  s->len = newlen;
  s->data[newlen] = '\0';
  s->nchars += b->nchars;
  s->ascii = (uint8_t)(s->ascii && b->ascii);
  s->hashed = 0;
  *a = val_obj(s);
  return true;
}

Value str_from_cstr(const char *s) { return str_new(s, strlen(s)); }

/* GCC (with -fsanitize=undefined) wrongly reports "null format string" for the fmt parameter of this
 * printf-style wrapper under -Wformat-truncation; the parameter is never null. Scoped to this function. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-truncation"
Value str_format(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  va_list copy;
  va_copy(copy, ap);
  int n = vsnprintf(NULL, 0, fmt, copy);
  va_end(copy);
  if (n < 0) n = 0;
  char *buf = xmalloc((size_t)n + 1);
  vsnprintf(buf, (size_t)n + 1, fmt, ap);
  va_end(ap);
  Value v = str_new(buf, (size_t)n);
  free(buf);
  return v;
}
#pragma GCC diagnostic pop

int64_t str_hash(Str *s) {
  if (!s->hashed) {
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < s->len; i++) {
      h ^= (unsigned char)s->data[i];
      h *= 1099511628211ULL;
    }
    s->hash = (int64_t)h;
    s->hashed = 1;
  }
  return s->hash;
}

bool str_eq(const Str *a, const Str *b) {
  return a == b || (a->len == b->len && memcmp(a->data, b->data, a->len) == 0);
}

int str_cmp(const Str *a, const Str *b) {
  size_t n = a->len < b->len ? a->len : b->len;
  int c = memcmp(a->data, b->data, n);
  if (c != 0) return c < 0 ? -1 : 1;
  if (a->len == b->len) return 0;
  return a->len < b->len ? -1 : 1;
}

/* ---- tuples and lists ---- */

Value tuple_new(size_t n) {
  Tuple *t = obj_alloc(sizeof(Tuple) + n * sizeof(Value), K_TUPLE);
  t->n = n;
  return val_obj(t);
}

Value list_new(size_t capacity) {
  List *l = obj_alloc(sizeof(List), K_LIST);
  if (capacity) {
    l->items = xmalloc(capacity * sizeof(Value));
    l->cap = capacity;
  }
  return val_obj(l);
}

void release_values(Value *v, size_t n) {
  for (size_t i = 0; i < n; i++) val_decref(v[i]);
  free(v);
}

void list_clear(List *l) {
  Value *items = l->items;
  size_t n = l->n;
  l->items = NULL;
  l->n = 0;
  l->cap = 0;
  release_values(items, n);
}

void list_delete_stride(List *l, size_t from, size_t step, size_t count) {
  if (!count) return;
  Value *out = xmalloc(count * sizeof *out);
  size_t w = from, taken = 0;
  for (size_t i = from; i < l->n; i++) {
    if (taken < count && i == from + taken * step) out[taken++] = l->items[i];
    else l->items[w++] = l->items[i];
  }
  l->n = w;
  release_values(out, taken);
}

int list_append(List *l, Value v) {
  if (l->n == l->cap) {
    size_t cap = l->cap ? l->cap * 2 : 4;
    Value *items = realloc(l->items, cap * sizeof(Value));
    if (!items) {  /* no room to double: grow a little and report the shortage */
      mem_pressure();
      cap = l->cap + l->cap / 16 + 16;
      items = xrealloc(l->items, cap * sizeof(Value));
    }
    l->items = items;
    l->cap = cap;
  }
  l->items[l->n++] = v;
  return 0;
}

/* ---- small objects ---- */

Value builtin_new(const char *name, NativeFn fn) {
  Builtin *b = obj_alloc(sizeof(Builtin), K_BUILTIN);
  b->name = name;
  b->fn = fn;
  b->bytes_args = false;
  return val_obj(b);
}

Value cell_new(Value initial) {
  Cell *c = obj_alloc(sizeof(Cell), K_CELL);
  c->value = val_incref(initial);
  return val_obj(c);
}

Value bound_new(Value self, Value func) {
  Bound *b = obj_alloc(sizeof(Bound), K_BOUND);
  b->self = val_incref(self);
  b->func = val_incref(func);
  return val_obj(b);
}

Value instance_new(Class *cls) {
  Instance *i = obj_alloc(sizeof(Instance) + cls->nslots * sizeof(Value), K_INSTANCE);
  i->cls = (Class *)val_incref(val_obj(cls)).u.o;
  i->dict = cls->no_dict ? NULL : as_dict(dict_new());
  i->nslots = cls->nslots;
  for (uint32_t k = 0; k < i->nslots; k++) i->slots[k] = VAL_ERR;
  return val_obj(i);
}

Value module_new(Str *name) {
  ModuleObj *m = obj_alloc(sizeof(ModuleObj), K_MODULE);
  m->name = (Str *)val_incref(val_obj(name)).u.o;
  m->dict = as_dict(dict_new());
  return val_obj(m);
}

Value slice_new(Value start, Value stop, Value step) {
  Slice *s = obj_alloc(sizeof(Slice), K_SLICE);
  s->start = val_incref(start);
  s->stop = val_incref(stop);
  s->step = val_incref(step);
  return val_obj(s);
}

Value range_new(int64_t start, int64_t stop, int64_t step) {
  Range *r = obj_alloc(sizeof(Range), K_RANGE);
  r->start = start;
  r->stop = stop;
  r->step = step;
  return val_obj(r);
}

Value iter_new(Value (*next)(VM *, Iter *), Value src, Value aux) {
  Iter *it = obj_alloc(sizeof(Iter), K_ITER);
  it->next = next;
  it->src = val_incref(src);
  it->aux = val_incref(aux);
  return val_obj(it);
}
