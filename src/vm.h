/* vm.h - interpreter state, errors, calls and the generic object protocol. */
#ifndef CPY2_VM_H
#define CPY2_VM_H

#include <signal.h>
#include <stdio.h>

#include "ast.h"
#include "code.h"
#include "value.h"

/* Built-in exception classes, in definition order (parents before children). */
#define EXC_LIST(X) \
  X(BaseException, object) \
  X(Exception, BaseException) \
  X(KeyboardInterrupt, BaseException) \
  X(GeneratorExit, BaseException) \
  X(SystemExit, BaseException) \
  X(StopIteration, Exception) \
  X(StopAsyncIteration, Exception) \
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
  X(EOFError, Exception) \
  X(UnboundLocalError, NameError) \
  X(OSError, Exception) \
  X(BlockingIOError, OSError) \
  X(ChildProcessError, OSError) \
  X(ConnectionError, OSError) \
  X(BrokenPipeError, ConnectionError) \
  X(ConnectionAbortedError, ConnectionError) \
  X(ConnectionRefusedError, ConnectionError) \
  X(ConnectionResetError, ConnectionError) \
  X(InterruptedError, OSError) \
  X(ProcessLookupError, OSError) \
  X(FileNotFoundError, OSError) \
  X(FileExistsError, OSError) \
  X(PermissionError, OSError) \
  X(TimeoutError, OSError) \
  X(IsADirectoryError, OSError) \
  X(NotADirectoryError, OSError) \
  X(RuntimeError, Exception) \
  X(NotImplementedError, RuntimeError) \
  X(RecursionError, RuntimeError) \
  X(ReferenceError, Exception) \
  X(SyntaxError, Exception) \
  X(IndentationError, SyntaxError) \
  X(TypeError, Exception) \
  X(ValueError, Exception) \
  X(UnicodeError, ValueError) \
  X(UnicodeDecodeError, UnicodeError) \
  X(UnicodeEncodeError, UnicodeError) \
  X(UnicodeTranslateError, UnicodeError) \
  X(BufferError, Exception) \
  X(FloatingPointError, ArithmeticError) \
  X(SystemError, Exception) \
  X(TabError, IndentationError) \
  X(PythonFinalizationError, RuntimeError) \
  X(Warning, Exception) \
  X(UserWarning, Warning) \
  X(DeprecationWarning, Warning) \
  X(PendingDeprecationWarning, Warning) \
  X(SyntaxWarning, Warning) \
  X(RuntimeWarning, Warning) \
  X(FutureWarning, Warning) \
  X(ImportWarning, Warning) \
  X(UnicodeWarning, Warning) \
  X(BytesWarning, Warning) \
  X(ResourceWarning, Warning) \
  X(EncodingWarning, Warning)

/* Interned special-method and attribute names. */
#define NAME_LIST(X) \
  X(init, "__init__") X(repr, "__repr__") X(str, "__str__") X(hash, "__hash__") X(len, "__len__") \
  X(getitem, "__getitem__") X(setitem, "__setitem__") X(delitem, "__delitem__") \
  X(contains, "__contains__") X(iter, "__iter__") X(next, "__next__") X(send, "send") X(close, "close") X(throw, "throw") X(call, "__call__") \
  X(bool, "__bool__") X(name, "__name__") X(class_, "__class__") X(args, "args") X(main, "__main__") \
  X(neg, "__neg__") X(pos, "__pos__") X(invert, "__invert__") X(getattr, "__getattr__") X(getattribute, "__getattribute__") \
  X(enter, "__enter__") X(exit, "__exit__") X(builtins, "__builtins__") X(doc, "__doc__") \
  X(self_, "self") X(build_class, "__build_class__") X(module, "__module__") X(qualname, "__qualname__") X(await, "__await__") X(aenter, "__aenter__") X(aexit, "__aexit__") X(aiter, "__aiter__") X(anext, "__anext__") X(asyncgen_ctor, "_AsyncGen") X(value, "value") \
  X(new, "__new__") X(dict_, "__dict__") X(cause, "__cause__") X(context, "__context__") X(suppress_context, "__suppress_context__") \
  X(traceback, "__traceback__") X(orig_bases, "__orig_bases__") \
  X(tb_frame, "tb_frame") X(tb_lineno, "tb_lineno") X(tb_lasti, "tb_lasti") X(tb_next, "tb_next") \
  X(f_code, "f_code") X(f_globals, "f_globals") X(f_locals, "f_locals") X(f_builtins, "f_builtins") \
  X(f_lineno, "f_lineno") X(f_lasti, "f_lasti") X(f_back, "f_back") \
  X(self_attr, "__self__") X(thisclass, "__thisclass__") \
  X(setattr_, "__setattr__") X(delattr_, "__delattr__") X(missing, "__missing__")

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
  Value unwind_frame;           /* frame object made for the frame an exception left last (owned), or None */
  const struct Frame *unwind_caller; /* the frame that called it; compared by identity only, never dereferenced */
  bool interrupted;  /* the program ended with an uncaught KeyboardInterrupt */
  int depth;
  int max_depth;
  int cdepth;       /* nested interpreter loops (C recursion) */
  bool closing;     /* vm_free is running: suspended generators are released without being closed */
  bool gen_yielded; /* set by YIELD_VALUE so the resumer can tell a yield from a return */
  bool throw_in;    /* the generator being resumed must raise vm->exc at its yield point */
  Dict *builtins;
  Dict *modules;
  Value path_list;   /* sys.path: list of directories searched by import */
  Value argv_list;   /* sys.argv */
  Class *object_class;
  Class *type_class;
  Class *int_class, *float_class, *bool_class, *str_class, *list_class, *tuple_class, *dict_class;
  Class *set_class, *none_class, *range_class, *slice_class, *function_class, *builtin_class;
  Class *file_class, *method_class, *cell_class, *code_class, *module_class, *iterator_class, *super_class, *generator_class, *bytes_class, *bytearray_class, *memoryview_class, *staticmethod_class, *classmethod_class, *property_class, *member_class, *frozenset_class, *coroutine_class, *asyncgen_wrapped_class, *re_compiled_class, *traceback_class, *frame_class;
  Class *exc_class[EXC_COUNT];
  Str *names[N_COUNT];
  Str *binop_names[13];   /* __add__ ... indexed by BinOp */
  Str *rbinop_names[13];  /* __radd__ ... */
  Str *ibinop_names[13];  /* __iadd__ ... */
  Str *cmp_names[6];      /* __eq__ __ne__ __lt__ __le__ __gt__ __ge__ indexed by CmpOp (C_EQ..C_GE) */
  Value not_implemented;
  Value ellipsis;
  const char *argv0;
};

VM *vm_new(void);
void vm_free(VM *vm);
void signal_install_default(VM *vm);
void attr_cache_clear(void); /* releases the names the attribute cache holds */
void io_flush_idle(void);    /* flushes stdout, stderr and every open file that no thread is blocked reading */
void vm_join_threads(VM *vm);  /* waits for the non-daemon threads started through threading */

/* ---- errors ---- */

/* Creates an exception of class `cls` with a formatted message and makes it the pending exception.
 * Always returns VAL_ERR so callers can write `return vm_raise(...)`. */
Value vm_raise(VM *vm, ExcId id, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
Value vm_raise_stop_iteration(VM *vm);          /* StopIteration() with no arguments */
Value vm_raise_key(VM *vm, Value key);        /* KeyError(key); borrows key */
Value vm_raise_obj(VM *vm, Value exc);        /* borrows exc; must be an exception instance or class */
bool vm_exc_matches(VM *vm, Value exc, Value cls);
void vm_print_traceback(VM *vm, FILE *out);
void vm_clear_error(VM *vm);                  /* drops the pending exception and its traceback */
int vm_exc_message(VM *vm, Value exc, char **out);  /* malloc'd "Type: message" text */

/* ---- calls ---- */

/* Calls any callable. kwn/kwv may be NULL when nkw == 0. */
/* Set by the C signal handler; the evaluation loop and interrupted blocking calls then run signal_dispatch. */
extern volatile sig_atomic_t signal_pending_flag;
int signal_dispatch(VM *vm);
Value vm_call(VM *vm, Value fn, Value *args, size_t nargs, Str **kwn, Value *kwv, size_t nkw);
Value vm_call0(VM *vm, Value fn);
Value vm_call1(VM *vm, Value fn, Value a);
Value vm_call2(VM *vm, Value fn, Value a, Value b);
Value vm_run_code(VM *vm, Code *code, Dict *globals, Dict *locals);

/* ---- generic object protocol (ops.c) ---- */

Class *class_of(VM *vm, Value v);                 /* borrowed */
int val_truthy(VM *vm, Value v);                  /* 0/1, -1 on error */
Value val_ascii(VM *vm, Value v);  /* repr with every non-ASCII character escaped */
Value val_repr(VM *vm, Value v);
Value val_repr_raw(VM *vm, Value v);  /* skips a user __repr__ on a container subclass */
Value val_str(VM *vm, Value v);
Value float_repr(double d);
int val_eq(VM *vm, Value a, Value b);             /* 0/1, -1 on error */
int val_hash(VM *vm, Value v, int64_t *out);      /* 0, -1 on error */
Value val_compare(VM *vm, Value a, Value b, CmpOp op);
Value val_binop(VM *vm, BinOp op, Value a, Value b, bool inplace);
Value val_unop(VM *vm, UnOp op, Value a);
Value val_getattr(VM *vm, Value obj, Str *name);
Str *attr_name_arg(VM *vm, Value v);                     /* a str attribute name, or NULL with TypeError set */
Value val_getattr_default(VM *vm, Value obj, Str *name);  /* object.__getattribute__: no user __getattribute__, no __getattr__ */
extern bool obj_getattribute_possible;                      /* some class defines __getattribute__ */
int val_setattr(VM *vm, Value obj, Str *name, Value v);
int val_delattr(VM *vm, Value obj, Str *name);
Value val_getitem(VM *vm, Value obj, Value key);
/* The *_raw variants skip user overrides on tuple/list/dict/set subclasses (what the native dunder methods call). */
Value val_getitem_raw(VM *vm, Value obj, Value key);
int val_setitem_raw(VM *vm, Value obj, Value key, Value v);
int val_delitem_raw(VM *vm, Value obj, Value key);
int val_contains_raw(VM *vm, Value container, Value item);
Value val_iter_raw(VM *vm, Value v);
int64_t val_len_raw(VM *vm, Value v);
/* A Python function defined on a builtin-container subclass under the given NAME_LIST id, else VAL_ERR. */
Value sub_hook(VM *vm, Value obj, int name_id);
/* bytes and bytearray (bytes.c) */
struct Buf;
int64_t bytes_hash(Bytes *b);
int bytes_cmp(const Bytes *a, const Bytes *b);
Value bytes_repr(const Bytes *b);
Value bytes_concat(VM *vm, Value a, Value b);
Value bytes_repeat(VM *vm, Value a, int64_t n);
void bytes_iadd(Value a, Value b);  /* bytearray += bytes-like, in place */
Value bytes_getitem(VM *vm, Value obj, Value key);
int bytes_setitem(VM *vm, Value obj, Value key, Value v);
int bytes_delitem(VM *vm, Value obj, Value key);
int bytes_contains(VM *vm, Value c, Value item);
Value bytes_iter(Value v);
bool bytes_iter_remaining(const Iter *it, int64_t *out);
bool iter_remaining(const Iter *it, int64_t *out);  /* items left in a builtin container iterator; false if unknown */
/* Appends the bytes of a bytes-like object or an iterable of ints to out; -1 with an exception on failure. */
int bytes_collect(VM *vm, Value src, struct Buf *out);
int val_setattr_raw(VM *vm, Value obj, Str *name, Value v);  /* skips a user __setattr__ */
/* __slots__ storage behind a member descriptor; member_set with VAL_ERR deletes. */
Value member_get(VM *vm, Value member, Value obj);
int member_set(VM *vm, Value member, Value obj, Value v);
Value instance_field(const Instance *inst, const char *name);  /* borrowed, from the dict or a slot; VAL_ERR if unset */
int val_delattr_raw(VM *vm, Value obj, Str *name);
int val_setitem(VM *vm, Value obj, Value key, Value v);
int val_delitem(VM *vm, Value obj, Value key);
int val_contains(VM *vm, Value container, Value item);  /* 0/1, -1 on error */
Value val_iter(VM *vm, Value v);
Value val_next(VM *vm, Value it);                 /* V_ERR with no pending exception when exhausted */
int64_t val_len(VM *vm, Value v);                 /* -1 on error */
bool val_isinstance(VM *vm, Value v, Class *cls);
const char *val_type_name(VM *vm, Value v);
Value val_format(VM *vm, Value v, Str *spec);     /* format(v, spec); spec may be NULL */

/* seq.c helpers shared with the built-in type methods. */
size_t str_offset(const Str *s, size_t idx);                 /* byte offset of code point idx */
Value str_substr(const Str *s, size_t start, size_t stop);   /* code-point range [start, stop) */
/* A start or end argument: any integer, clamped to a range that is safe to add a length to. */
int val_as_bound(VM *vm, Value v, int64_t *out);
int slice_resolve_live(VM *vm, const Slice *sl, const size_t *len, int64_t *start, int64_t *stop, int64_t *step,
                       int64_t *count);
int slice_resolve(VM *vm, const Slice *sl, int64_t n, int64_t *start, int64_t *stop, int64_t *step, int64_t *count);
int list_extend(VM *vm, List *out, Value src);               /* appends every item of an iterable; -1 on error */
Value list_from_iterable(VM *vm, Value src);
Value dict_iter_new(Value d, int mode);                      /* 0 keys, 1 values, 2 items */
Value range_iter_new(const Range *r);

/* Looks `name` up through the MRO; borrowed, V_ERR when absent. */
Value class_lookup(Class *cls, Str *name);
Value class_lookup_cstr(Class *cls, const char *name);  /* borrowed, like class_lookup */
bool class_is_subclass(Class *cls, Class *base);
Class *class_new(VM *vm, Str *name, Tuple *bases, Dict *dict);  /* steals nothing; copies refs */
int class_set_mro(VM *vm, Class *cls);  /* C3; -1 with TypeError on conflict */

/* ---- helpers for native functions ---- */

Value native_method(VM *vm, Class *cls, const char *name, NativeFn fn);
bool only_self(VM *vm, const CallArgs *a, const char *name);  /* for methods without parameters */
int check_kw(VM *vm, const CallArgs *a, const char *fname, const char *const *allowed, size_t nallowed);
int args_count(VM *vm, const CallArgs *a, const char *fname, size_t min, size_t max);
/* A method taking at most `max` positional arguments after self and only the listed keywords. */
int method_args(VM *vm, const CallArgs *a, const char *name, size_t max, const char *const *kw, size_t nkw);
int args_no_kw(VM *vm, const CallArgs *a, const char *fname);
/* Positional argument i, or the keyword argument called `name`; borrowed, V_ERR when absent. */
Value args_get(const CallArgs *a, size_t i, const char *name);
int val_as_index(VM *vm, Value v, int64_t *out);   /* int-like -> int64, TypeError otherwise */
int val_as_double(VM *vm, Value v, double *out);

/* Slot of the builtin classes and module-level setup, implemented by the builtins_* files. */
void builtins_init(VM *vm);

/* ---- imports (modules.c) ---- */
char *file_read_bytes(const char *path, size_t *len, int *err);  /* heap, NUL-terminated; NULL with *err set */
Value import_name(VM *vm, const char *name, int64_t level, Value fromlist, Dict *globals);
bool vm_is_memoryview(VM *vm, Value v);  /* an instance of the memoryview class (lib/_memoryview.cpi) */
Value vm_memoryview_bytes(VM *vm, Value v);  /* its content as a new bytes object */
Value vm_lazy_name(VM *vm, const char *name);  /* borrowed builtin, loading a lazy one on first use; VAL_ERR if unknown */
Value import_from(VM *vm, Value mod, Str *name);
int import_star(VM *vm, Value mod, Dict *into);
void vm_set_argv(VM *vm, int argc, char **argv);

/* ---- generators (gen.c) ---- */
Value gen_new(VM *vm, Frame *f);                /* wraps a bound, not yet started frame (steals it) */
Value gen_next(VM *vm, Iter *it);               /* the Iter.next of every generator */
const char *gen_name(const Iter *it);
/* Sends a value into an iterator: 1 = yielded (*out), 0 = finished (*out = return value), -1 = error. */
int iter_send(VM *vm, Value it, Value val, Value *out);
void types_init(VM *vm);

/* ---- compiler ---- */

typedef struct CompileError {
  char message[256];
  int line;
} CompileError;

/* Compiles a parsed module to a code object (new reference as Value) or returns VAL_ERR with err filled in. */
Value compile_module(VM *vm, const Module *m, const char *filename, CompileError *err);

/* Parses and runs source text in a fresh __main__ module. Returns the process exit status. */
/* exit statuses of the cpy2 command */
enum { EXIT_OK = 0, EXIT_UNCAUGHT = 1, EXIT_USAGE = 2, EXIT_SYNTAX = 3, EXIT_INTERRUPTED = 130 };

int vm_run_source(VM *vm, const char *src, const char *filename);  /* returns the exit status */

#endif
