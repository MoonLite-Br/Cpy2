/* value.h - tagged values and the object model.
 *
 * Ownership convention: every function that returns a Value returns a NEW reference (the caller must
 * val_decref it) unless its comment says "borrowed". A function that fails returns VAL_ERR (tag V_ERR)
 * after storing the exception in the VM (vm_raise); callers must check val_is_err().
 * Functions returning int return -1 on error, and bool-returning ones are infallible. */
#ifndef CPY2_VALUE_H
#define CPY2_VALUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct VM VM;
typedef struct Obj Obj;
typedef struct Class Class;

typedef enum Tag {
  V_NONE = 0,
  V_BOOL,
  V_INT,
  V_FLOAT,
  V_OBJ,
  V_ERR  /* "an exception is pending in the VM"; also used as the NULL marker on the VM stack */
} Tag;

typedef struct Value {
  Tag tag;
  union {
    int64_t i;
    double d;
    Obj *o;
  } u;
} Value;

typedef enum ObjKind {
  K_STR,
  K_TUPLE,
  K_LIST,
  K_DICT,
  K_SET,
  K_RANGE,
  K_SLICE,
  K_ITER,
  K_FUNC,
  K_BUILTIN,
  K_BOUND,
  K_CELL,
  K_CODE,
  K_CLASS,
  K_INSTANCE,
  K_MODULE,
  K_BYTES,
  K_BYTEARRAY,
  K_BIGINT
} ObjKind;

struct Obj {
  size_t rc;
  ObjKind kind;
  uint8_t gc_tracked;
  uint8_t weak;  /* weak references to this object exist (see mod_weakref.c) */
  uint8_t finalized;  /* __del__ has run (or was found absent): it never runs twice */
  uint8_t has_sub;  /* a str/bytes/bytearray of a user subclass: a Sub block sits in memory just before the object */
};

/* Container objects are linked into the cycle collector's list (see gc.c). */
typedef struct GcObj {
  Obj base;
  struct GcObj *gc_prev;
  struct GcObj *gc_next;
  int64_t gc_refs;  /* scratch space of the collector (gc.c) */
} GcObj;

/* ---- constructors and reference counting ---- */

#define VAL_NONE ((Value){V_NONE, {0}})
#define VAL_ERR ((Value){V_ERR, {0}})

static inline Value val_bool(bool b) { return (Value){V_BOOL, {.i = b ? 1 : 0}}; }
static inline Value val_int(int64_t i) { return (Value){V_INT, {.i = i}}; }
static inline Value val_float(double d) { return (Value){V_FLOAT, {.d = d}}; }
/* Takes over one reference to o. */
static inline Value val_obj(void *o) { return (Value){V_OBJ, {.o = (Obj *)o}}; }

static inline bool val_is_err(Value v) { return v.tag == V_ERR; }
static inline bool val_is_none(Value v) { return v.tag == V_NONE; }
static inline bool val_is_obj(Value v, ObjKind k) { return v.tag == V_OBJ && v.u.o->kind == k; }

void obj_free(Obj *o);
extern VM *obj_vm;  /* the VM that runs __del__ finalizers */
extern bool obj_del_possible;  /* some class defines __del__: obj_free looks for finalizers */
bool obj_needs_finalizer(const Obj *o);  /* has a __del__ that has not run */
void obj_run_finalizer(Obj *o);  /* runs __del__ once; the caller holds a reference */
void weakref_target_dying(Obj *o);  /* obj_free hook for objects that have weak references */
void weakref_shutdown(void);
GcObj *gc_head_ptr(void);
size_t gc_collect(void);
void gc_note_alloc(void);
void gc_note_free(void);
extern bool gc_pending;  /* a collection is due; the interpreter runs it at its next safe point */
void gc_track(GcObj *o);
void gc_untrack(GcObj *o);
void *xmalloc(size_t n);
void *xcalloc(size_t n);
void *xrealloc(void *p, size_t n);
extern bool mem_low;                    /* an allocation failed: MemoryError is due */
void gc_thread_exit(void);               /* releases the calling thread's deallocation queue */
bool mem_short(VM *vm);                 /* for loops in C: true with MemoryError pending once memory has run out */
bool mem_refill(void);                  /* re-takes the spare blocks; false while memory is still short */
bool mem_check(VM *vm, size_t bytes);   /* false with MemoryError pending if that much cannot be allocated */
/* Allocates a zeroed object of `size` bytes with refcount 1; container kinds are tracked by the collector. */
void *obj_alloc(size_t size, ObjKind kind);

static inline Value val_incref(Value v) {
  if (v.tag == V_OBJ) v.u.o->rc++;
  return v;
}

static inline void val_decref(Value v) {
  if (v.tag == V_OBJ && --v.u.o->rc == 0) obj_free(v.u.o);
}

/* Replaces *slot with v (stealing v) and releases the old value. */
static inline void val_set(Value *slot, Value v) {
  Value old = *slot;
  *slot = v;
  val_decref(old);
}

/* ---- concrete object layouts ---- */

typedef struct Str {
  Obj base;
  size_t len;      /* bytes, excluding the terminating NUL */
  size_t nchars;   /* code points */
  int64_t hash;    /* valid when hashed != 0 */
  uint8_t hashed;
  uint8_t ascii;   /* all bytes < 0x80: code-point index == byte index */
  uint8_t grown;   /* built by str_append_owned: the block has the capacity str_capacity(len) */
  char data[];
} Str;

bool str_append_owned(Value *a, const Str *b);  /* a's refcount must be 1; appends in place, may move *a */

/* Set when a Python class derives from tuple/list/dict/set/str/bytes/bytearray (or for frozenset): the real class and the instance attributes. */
typedef struct Sub {
  struct Class *cls;
  struct Dict *attrs;
} Sub;

typedef struct Tuple {
  GcObj gc;
  Sub sub;
  size_t n;
  Value items[];
} Tuple;

typedef struct List {
  GcObj gc;
  Sub sub;
  size_t n;
  size_t cap;
  Value *items;
} List;

typedef struct DictEntry {
  int64_t hash;
  Value key;  /* V_ERR key marks a deleted entry */
  Value value;
} DictEntry;

/* Insertion-ordered hash table; also backs K_SET (values unused). */
typedef struct Dict {
  GcObj gc;
  Sub sub;
  size_t used;      /* live entries */
  size_t nentries;  /* entries in use, including deleted ones */
  size_t ecap;      /* capacity of entries */
  size_t icap;      /* size of index (power of two) */
  bool watched;     /* a class namespace: changing it invalidates the attribute cache */
  int32_t *index;   /* -1 empty, -2 tombstone, else entry number */
  DictEntry *entries;
} Dict;

typedef struct Range {
  Obj base;
  int64_t start, stop, step;
} Range;

typedef struct Slice {
  Obj base;
  Value start, stop, step;
} Slice;

typedef struct Cell {
  GcObj gc;
  Value value;  /* V_ERR when the variable is unbound */
} Cell;

/* Native iterator: `next` returns a new reference, or VAL_ERR with no pending exception when exhausted. */
typedef struct Iter {
  GcObj gc;
  Value (*next)(struct VM *vm, struct Iter *it);
  Value src;   /* iterated object (owned) */
  Value aux;   /* extra state (owned), None when unused */
  void (*fin)(struct Iter *it);  /* releases extra state when the iterator is freed (may be NULL) */
  struct Class *cls;             /* Python-visible class; NULL means the plain iterator class */
  /* optional attribute hook (read-only data attributes); VAL_ERR without exception means "not found" */
  Value (*getattr)(struct VM *vm, struct Iter *it, struct Str *name);
  int64_t pos, stop, step;
} Iter;

typedef struct CallArgs {
  Value *pos;
  size_t npos;
  Value *kwv;     /* keyword values */
  Str **kwn;      /* keyword names, parallel to kwv */
  size_t nkw;
} CallArgs;

typedef Value (*NativeFn)(VM *vm, const CallArgs *args);

typedef struct Builtin {
  Obj base;
  const char *name;
  NativeFn fn;
  bool bytes_args;  /* takes bytes-like arguments: a memoryview argument is passed as bytes (see call.c) */
} Builtin;

typedef struct Class {
  GcObj gc;
  Str *name;
  Tuple *bases;
  Dict *dict;
  struct Class **mro;
  size_t nmro;
  struct Class *meta;  /* metaclass, or NULL for plain `type` */
  uint32_t nslots;     /* __slots__ storage in each instance, inherited slots first */
  bool no_dict;        /* it and every base but object declare __slots__ without "__dict__" */
  bool no_weakref;     /* likewise for "__weakref__": instances cannot be weakly referenced */
  uint64_t id;         /* never reused, unlike the address: the attribute cache's key */
  bool slot_only;      /* a slotted subclass of str, list, dict...: only the names in __slots__ can be attributes */
} Class;

typedef struct Instance {
  GcObj gc;
  Class *cls;
  Dict *dict;          /* NULL when cls->no_dict */
  uint32_t nslots;
  Value slots[];       /* V_ERR = not set */
} Instance;

typedef struct ModuleObj {
  GcObj gc;
  Str *name;
  Dict *dict;
} ModuleObj;

typedef struct Bound {
  GcObj gc;
  Value self;
  Value func;
} Bound;

/* ---- strings ---- */

Value str_new(const char *data, size_t len);  /* data must be valid UTF-8 */
Value str_from_cstr(const char *s);
Value str_format(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static inline Str *as_str(Value v) { return (Str *)v.u.o; }
static inline bool val_is_str(Value v) { return val_is_obj(v, K_STR); }
int64_t str_hash(Str *s);
bool str_eq(const Str *a, const Str *b);
int str_cmp(const Str *a, const Str *b);

/* ---- bytes and bytearray (one layout; data is always NUL-terminated and heap-allocated) ---- */

typedef struct Bytes {
  Obj base;
  size_t len;
  size_t cap;
  int64_t hash;     /* bytes only; valid when hashed != 0 */
  uint8_t hashed;
  unsigned char *data;
} Bytes;

static inline bool val_is_bytes_like(Value v) {
  return v.tag == V_OBJ && (v.u.o->kind == K_BYTES || v.u.o->kind == K_BYTEARRAY);
}
static inline Bytes *as_bytes(Value v) { return (Bytes *)v.u.o; }
Value bytes_new(const void *data, size_t len, bool mutable_);  /* data may be NULL for zero fill */

/* ---- big integers: only values outside the int64 range (see bigint.c) ---- */

typedef struct BigInt {
  Obj base;
  bool neg;
  size_t n;        /* limbs in d, no leading zero limb */
  uint32_t d[];    /* magnitude, little-endian */
} BigInt;

static inline BigInt *as_big(Value v) { return (BigInt *)v.u.o; }

/* ---- tuples and lists ---- */

Sub *obj_sub(Value v);  /* the subclass slot of a tuple/list/dict/set (or of a subclassed str/bytes/bytearray), else NULL */
Value obj_as_subclass(Value v, struct Class *cls);
/* The result of a built-in __new__(cls, ...) called for a user subclass: a copy that remembers cls (str/bytes/bytearray). */
Value new_for_class(const struct CallArgs *a, Value r, struct Class *base);  /* takes v; a str/bytes/bytearray comes back as a copy that remembers cls */
Value tuple_new(size_t n);  /* items zero-initialised to None: fill with tuple_set_item */
static inline Tuple *as_tuple(Value v) { return (Tuple *)v.u.o; }
Value list_new(size_t capacity);
static inline List *as_list(Value v) { return (List *)v.u.o; }
void list_clear(List *l);                                  /* empties first, then releases the items */
void list_delete_stride(List *l, size_t from, size_t step, size_t count);  /* same, for del l[a::step] */
void release_values(Value *v, size_t n);                  /* releases n references and frees the array */
int list_append(List *l, Value v);  /* steals v; -1 on out-of-memory (no exception set) */

/* ---- dict and set ---- */

Value dict_new(void);
Value set_new(void);
static inline Dict *as_dict(Value v) { return (Dict *)v.u.o; }
/* Lookup by an already-hashed key. Returns the entry or NULL; -1 equality errors are reported via *err. */
DictEntry *dict_find(VM *vm, Dict *d, Value key, int64_t hash, bool *err);
Value dict_get(VM *vm, Dict *d, Value key);  /* borrowed result; V_ERR with no pending exception if missing */
int dict_set(VM *vm, Dict *d, Value key, Value value);  /* borrows key/value (increfs); -1 on error */
int dict_del(VM *vm, Dict *d, Value key);  /* 0 deleted, 1 missing, -1 error */
/* Fast path for string keys (names, attributes). Borrowed result or V_ERR when missing. */
Value dict_get_str(Dict *d, Str *key);
Value dict_get_cstr(Dict *d, const char *key);  /* borrowed; V_ERR when missing */
int dict_set_str(Dict *d, Str *key, Value value);  /* borrows */
void dict_clear(Dict *d);
extern uint64_t class_epoch;  /* grows whenever a class namespace changes */
/* The safe way to walk a dict or set while calling into Cpy2 code (which may change it): returns the next entry with
 * new references to key and value, both of which the caller releases. */
bool dict_next_held(const Dict *d, size_t *pos, Value *key, Value *value, int64_t *hash);

/* ---- classes, instances, functions ---- */

Value builtin_new(const char *name, NativeFn fn);
Value cell_new(Value initial);
Value bound_new(Value self, Value func);  /* borrows both */
Value instance_new(Class *cls);
Value module_new(Str *name);
Value slice_new(Value start, Value stop, Value step);  /* borrows */
Value range_new(int64_t start, int64_t stop, int64_t step);
Value iter_new(Value (*next)(struct VM *, Iter *), Value src, Value aux);  /* borrows src/aux */

#endif
