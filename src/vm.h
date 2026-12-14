/* vm.h - interpreter state, errors, calls and the generic object protocol. */
#ifndef CPY2_VM_H
#define CPY2_VM_H

#include <stdio.h>

#include "ast.h"
#include "code.h"
#include "value.h"

/* Built-in exception classes, in definition order (parents before children). */
#define EXC_LIST(X) \
  X(BaseException, object) \
  X(Exception, BaseException) \
  X(KeyboardInterrupt, BaseException) \
  X(SystemExit, BaseException) \
  X(StopIteration, Exception) \
  X(ArithmeticError, Exception) \
  X(ZeroDivisionError, ArithmeticError) \
  X(OverflowError, ArithmeticError) \
  X(AssertionError, Exception) \
  X(AttributeError, Exception) \
  X(ImportError, Exception) \
  X(ModuleNotFoundError, ImportError) \
  X(LookupError, Exception) \
  X(IndexError, LookupError) \
  X(KeyError, LookupError) \
  X(MemoryError, Exception) \
  X(NameError, Exception) \
  X(UnboundLocalError, NameError) \
  X(OSError, Exception) \
  X(RuntimeError, Exception) \
  X(NotImplementedError, RuntimeError) \
  X(RecursionError, RuntimeError) \
  X(SyntaxError, Exception) \
  X(IndentationError, SyntaxError) \
  X(TypeError, Exception) \
  X(ValueError, Exception) \
  X(UnicodeError, ValueError)

/* Interned special-method and attribute names. */
#define NAME_LIST(X) \
  X(init, "__init__") X(repr, "__repr__") X(str, "__str__") X(hash, "__hash__") X(len, "__len__") \
  X(getitem, "__getitem__") X(setitem, "__setitem__") X(delitem, "__delitem__") \
  X(contains, "__contains__") X(iter, "__iter__") X(next, "__next__") X(call, "__call__") \
  X(bool, "__bool__") X(name, "__name__") X(class_, "__class__") X(args, "args") X(main, "__main__") \
  X(neg, "__neg__") X(pos, "__pos__") X(invert, "__invert__") X(getattr, "__getattr__") \
  X(enter, "__enter__") X(exit, "__exit__") X(builtins, "__builtins__") X(doc, "__doc__") \
  X(self_, "self") X(build_class, "__build_class__") X(module, "__module__") X(qualname, "__qualname__")

typedef enum NameId {
#define X(id, text) N_##id,
  NAME_LIST(X)
#undef X
  N_COUNT
} NameId;

typedef enum ExcId {
#define X(name, parent) EXC_##name,
  EXC_LIST(X)
#undef X
  EXC_COUNT
} ExcId;

/* One level of a traceback, recorded while an exception unwinds. */
typedef struct TbEntry {
  Str *filename;
  Str *funcname;
  int line;
} TbEntry;

typedef struct Frame {
  struct Frame *back;
  Func *func;           /* NULL for module-level code */
  Code *code;
  Dict *globals;
  Dict *locals;         /* names dict of module/class bodies; NULL in functions */
  Value *slots;         /* locals, then cells, then free variables */
  Value *stack;         /* base of the value stack */
  Value *sp;            /* next free stack slot */
  size_t pc;            /* index of the next instruction */
  bool is_entry;        /* vm_run returns when this frame returns */
  Value kwnames;        /* pending KW_NAMES tuple (None when unset) */
} Frame;

struct VM {
  Frame *frame;
  Value exc;       /* the exception being raised (V_ERR when none) */
  Value handled;   /* the exception being handled by an except block (None when none) */
  TbEntry *tb;
  size_t ntb, tbcap;
  int depth;
  int max_depth;
  Dict *builtins;
  Dict *modules;
  Class *object_class;
  Class *type_class;
  Class *int_class, *float_class, *bool_class, *str_class, *list_class, *tuple_class, *dict_class;
  Class *set_class, *none_class, *range_class, *slice_class, *function_class, *builtin_class;
  Class *method_class, *cell_class, *code_class, *module_class, *iterator_class;
  Class *exc_class[EXC_COUNT];
  Str *names[N_COUNT];
  Str *binop_names[13];   /* __add__ ... indexed by BinOp */
  Str *rbinop_names[13];  /* __radd__ ... */
  Str *ibinop_names[13];  /* __iadd__ ... */
  Str *cmp_names[6];      /* __eq__ __ne__ __lt__ __le__ __gt__ __ge__ indexed by CmpOp (C_EQ..C_GE) */
  Value not_implemented;
  const char *argv0;
};

VM *vm_new(void);
void vm_free(VM *vm);

/* ---- errors ---- */

/* Creates an exception of class `cls` with a formatted message and makes it the pending exception.
 * Always returns VAL_ERR so callers can write `return vm_raise(...)`. */
Value vm_raise(VM *vm, ExcId id, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
Value vm_raise_obj(VM *vm, Value exc);        /* borrows exc; must be an exception instance or class */
bool vm_exc_matches(VM *vm, Value exc, Value cls);
void vm_print_traceback(VM *vm, FILE *out);
void vm_clear_error(VM *vm);                  /* drops the pending exception and its traceback */
int vm_exc_message(VM *vm, Value exc, char **out);  /* malloc'd "Type: message" text */

/* ---- calls ---- */

/* Calls any callable. kwn/kwv may be NULL when nkw == 0. */
Value vm_call(VM *vm, Value fn, Value *args, size_t nargs, Str **kwn, Value *kwv, size_t nkw);
Value vm_call0(VM *vm, Value fn);
Value vm_call1(VM *vm, Value fn, Value a);
Value vm_call2(VM *vm, Value fn, Value a, Value b);
Value vm_run_code(VM *vm, Code *code, Dict *globals, Dict *locals);

/* ---- generic object protocol (ops.c) ---- */

Class *class_of(VM *vm, Value v);                 /* borrowed */
int val_truthy(VM *vm, Value v);                  /* 0/1, -1 on error */
Value val_repr(VM *vm, Value v);
Value val_str(VM *vm, Value v);
int val_eq(VM *vm, Value a, Value b);             /* 0/1, -1 on error */
int val_hash(VM *vm, Value v, int64_t *out);      /* 0, -1 on error */
Value val_compare(VM *vm, Value a, Value b, CmpOp op);
Value val_binop(VM *vm, BinOp op, Value a, Value b, bool inplace);
Value val_unop(VM *vm, UnOp op, Value a);
Value val_getattr(VM *vm, Value obj, Str *name);
int val_setattr(VM *vm, Value obj, Str *name, Value v);
int val_delattr(VM *vm, Value obj, Str *name);
Value val_getitem(VM *vm, Value obj, Value key);
int val_setitem(VM *vm, Value obj, Value key, Value v);
int val_delitem(VM *vm, Value obj, Value key);
int val_contains(VM *vm, Value container, Value item);  /* 0/1, -1 on error */
Value val_iter(VM *vm, Value v);
Value val_next(VM *vm, Value it);                 /* V_ERR with no pending exception when exhausted */
int64_t val_len(VM *vm, Value v);                 /* -1 on error */
bool val_isinstance(VM *vm, Value v, Class *cls);
const char *val_type_name(VM *vm, Value v);

/* Looks `name` up through the MRO; borrowed, V_ERR when absent. */
Value class_lookup(Class *cls, Str *name);
bool class_is_subclass(Class *cls, Class *base);
Class *class_new(VM *vm, Str *name, Tuple *bases, Dict *dict);  /* steals nothing; copies refs */
void class_set_mro(VM *vm, Class *cls);

/* ---- helpers for native functions ---- */

Value native_method(VM *vm, Class *cls, const char *name, NativeFn fn);
int args_count(VM *vm, const CallArgs *a, const char *fname, size_t min, size_t max);
int args_no_kw(VM *vm, const CallArgs *a, const char *fname);
/* Positional argument i, or the keyword argument called `name`; borrowed, V_ERR when absent. */
Value args_get(const CallArgs *a, size_t i, const char *name);
int val_as_index(VM *vm, Value v, int64_t *out);   /* int-like -> int64, TypeError otherwise */
int val_as_double(VM *vm, Value v, double *out);

/* Slot of the builtin classes and module-level setup, implemented by the builtins_* files. */
void builtins_init(VM *vm);
void types_init(VM *vm);

/* ---- compiler ---- */

typedef struct CompileError {
  char message[256];
  int line;
} CompileError;

/* Compiles a parsed module to a code object (new reference as Value) or returns VAL_ERR with err filled in. */
Value compile_module(VM *vm, const Module *m, const char *filename, CompileError *err);

/* Parses and runs source text in a fresh __main__ module. Returns the process exit status. */
int vm_run_source(VM *vm, const char *src, const char *filename);

#endif
