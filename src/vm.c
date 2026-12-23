/* vm.c - interpreter state, exceptions and tracebacks, and the bytecode loop. */
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "opcode.h"
#include "vm_internal.h"

/* ---- construction ---- */

static Class *make_class(VM *vm, const char *name, Class *base) {
  Value nm = str_from_cstr(name);
  Value bases = tuple_new(base ? 1 : 0);
  if (base) as_tuple(bases)->items[0] = val_incref(val_obj(base));
  Class *c = class_new(vm, as_str(nm), as_tuple(bases), NULL);
  val_decref(nm);
  val_decref(bases);
  return c;
}

static void define_builtin_name(VM *vm, const char *name, Value v) {
  Value key = str_from_cstr(name);
  dict_set(vm, vm->builtins, key, v);
  val_decref(key);
}

VM *vm_new(void) {
  VM *vm = xcalloc(sizeof *vm);
  vm->exc = VAL_ERR;
  vm->handled = VAL_NONE;
  vm->max_depth = 1000;
#define X(id, text) vm->names[N_##id] = as_str(str_from_cstr(text));
  NAME_LIST(X)
#undef X
  static const char *const op_names[13] = {"add", "sub", "mul", "truediv", "floordiv", "mod", "pow",
                                           "matmul", "lshift", "rshift", "or", "xor", "and"};
  for (int i = 0; i < 13; i++) {
    char buf[32];
    snprintf(buf, sizeof buf, "__%s__", op_names[i]);
    vm->binop_names[i] = as_str(str_from_cstr(buf));
    snprintf(buf, sizeof buf, "__r%s__", op_names[i]);
    vm->rbinop_names[i] = as_str(str_from_cstr(buf));
    snprintf(buf, sizeof buf, "__i%s__", op_names[i]);
    vm->ibinop_names[i] = as_str(str_from_cstr(buf));
  }
  static const char *const cmp_names[6] = {"__eq__", "__ne__", "__lt__", "__le__", "__gt__", "__ge__"};
  for (int i = 0; i < 6; i++) vm->cmp_names[i] = as_str(str_from_cstr(cmp_names[i]));

  vm->builtins = as_dict(dict_new());
  vm->modules = as_dict(dict_new());
  vm->path_list = list_new(4);
  vm->argv_list = list_new(1);
  vm->object_class = make_class(vm, "object", NULL);
  Class *obj = vm->object_class;
  vm->type_class = make_class(vm, "type", obj);
  vm->int_class = make_class(vm, "int", obj);
  vm->bool_class = make_class(vm, "bool", vm->int_class);
  vm->float_class = make_class(vm, "float", obj);
  vm->str_class = make_class(vm, "str", obj);
  vm->list_class = make_class(vm, "list", obj);
  vm->tuple_class = make_class(vm, "tuple", obj);
  vm->dict_class = make_class(vm, "dict", obj);
  vm->set_class = make_class(vm, "set", obj);
  vm->none_class = make_class(vm, "NoneType", obj);
  vm->range_class = make_class(vm, "range", obj);
  vm->slice_class = make_class(vm, "slice", obj);
  vm->function_class = make_class(vm, "function", obj);
  vm->builtin_class = make_class(vm, "builtin_function_or_method", obj);
  vm->method_class = make_class(vm, "method", obj);
  vm->cell_class = make_class(vm, "cell", obj);
  vm->code_class = make_class(vm, "code", obj);
  vm->module_class = make_class(vm, "module", obj);
  vm->iterator_class = make_class(vm, "iterator", obj);
  vm->super_class = make_class(vm, "super", obj);
  vm->generator_class = make_class(vm, "generator", obj);
  vm->coroutine_class = make_class(vm, "coroutine", obj);
  vm->re_compiled_class = make_class(vm, "Pattern", obj);
  vm->asyncgen_wrapped_class = make_class(vm, "_AsyncGenWrapped", obj);
  vm->file_class = make_class(vm, "TextIOWrapper", obj);
  vm->bytes_class = make_class(vm, "bytes", obj);
  vm->bytearray_class = make_class(vm, "bytearray", obj);
  vm->staticmethod_class = make_class(vm, "staticmethod", obj);
  vm->classmethod_class = make_class(vm, "classmethod", obj);
  vm->property_class = make_class(vm, "property", obj);
  vm->frozenset_class = make_class(vm, "frozenset", obj);
  Class *nit = make_class(vm, "NotImplementedType", obj);
  vm->not_implemented = instance_new(nit);
  val_decref(val_obj(nit));
  Class *eit = make_class(vm, "ellipsis", obj);
  vm->ellipsis = instance_new(eit);
  val_decref(val_obj(eit));

  int idx = 0;
#define X(en, ep)                                                                              \
  {                                                                                            \
    Class *par = obj;                                                                          \
    for (int k = 0; k < idx; k++) {                                                            \
      if (strcmp(vm->exc_class[k]->name->data, #ep) == 0) par = vm->exc_class[k];          \
    }                                                                                          \
    vm->exc_class[idx] = make_class(vm, #en, par);                                           \
    idx++;                                                                                     \
  }
  EXC_LIST(X)
#undef X

  Class *classes[] = {vm->object_class, vm->type_class, vm->int_class, vm->bool_class, vm->float_class,
                      vm->str_class, vm->list_class, vm->tuple_class, vm->dict_class, vm->set_class,
                      vm->range_class, vm->slice_class, vm->super_class, vm->bytes_class, vm->bytearray_class,
                      vm->staticmethod_class, vm->classmethod_class, vm->property_class, vm->frozenset_class, vm->asyncgen_wrapped_class, vm->re_compiled_class};
  for (size_t i = 0; i < sizeof classes / sizeof *classes; i++) define_builtin_name(vm, classes[i]->name->data, val_obj(classes[i]));
  for (int i = 0; i < EXC_COUNT; i++) define_builtin_name(vm, vm->exc_class[i]->name->data, val_obj(vm->exc_class[i]));
  define_builtin_name(vm, "NotImplemented", vm->not_implemented);
  define_builtin_name(vm, "Ellipsis", vm->ellipsis);
  types_init(vm);
  builtins_init(vm);
  obj_vm = vm;
  return vm;
}

VM *obj_vm;

void vm_free(VM *vm) {
  /* The process is about to exit: the interpreter state is intentionally released by the OS, but the
   * pending-error state is cleared so leak checkers see a clean shutdown of the user-visible objects. */
  vm->closing = true;
  obj_vm = NULL;
  vm_clear_error(vm);
  val_decref(vm->handled);
  tb_clear(vm);
  for (size_t i = 0; i < N_COUNT; i++) val_decref(val_obj(vm->names[i]));
  for (int i = 0; i < 13; i++) {
    val_decref(val_obj(vm->binop_names[i]));
    val_decref(val_obj(vm->rbinop_names[i]));
    val_decref(val_obj(vm->ibinop_names[i]));
  }
  for (int i = 0; i < 6; i++) val_decref(val_obj(vm->cmp_names[i]));
  val_decref(val_obj(vm->builtins));
  val_decref(val_obj(vm->modules));
  val_decref(vm->path_list);
  val_decref(vm->argv_list);
  free(vm->tb);
  weakref_shutdown();
  free(vm);
}

/* ---- exceptions ---- */

Value vm_raise_stop_iteration(VM *vm) {
  Value args = tuple_new(0);
  Value exc = exc_new(vm, vm->exc_class[EXC_StopIteration], args);
  val_decref(args);
  vm_raise_obj(vm, exc);
  val_decref(exc);
  return VAL_ERR;
}

Value exc_new(VM *vm, Class *cls, Value args_tuple) {
  (void)vm;
  Value inst = instance_new(cls);
  dict_set_str(((Instance *)inst.u.o)->dict, vm->names[N_args], args_tuple);
  if (class_is_subclass(cls, vm->exc_class[EXC_StopIteration])) {
    Value key = str_from_cstr("value");
    Tuple *t = as_tuple(args_tuple);
    dict_set_str(((Instance *)inst.u.o)->dict, as_str(key), t->n ? t->items[0] : VAL_NONE);
    val_decref(key);
  }
  return inst;
}

void tb_clear(VM *vm) {
  for (size_t i = 0; i < vm->ntb; i++) {
    val_decref(val_obj(vm->tb[i].filename));
    val_decref(val_obj(vm->tb[i].funcname));
  }
  vm->ntb = 0;
}

void tb_record(VM *vm, Frame *f, size_t pc) {
  if (vm->ntb > 0 && vm->tb[vm->ntb - 1].frame == f) return;
  if (vm->ntb == vm->tbcap) {
    vm->tbcap = vm->tbcap ? vm->tbcap * 2 : 16;
    vm->tb = xrealloc(vm->tb, vm->tbcap * sizeof *vm->tb);
  }
  TbEntry *e = &vm->tb[vm->ntb++];
  e->filename = (Str *)val_incref(val_obj(f->code->filename)).u.o;
  e->funcname = (Str *)val_incref(val_obj(f->code->name)).u.o;
  e->line = pc > 0 && pc <= f->code->ninstr ? (int)f->code->lines[pc - 1] : f->code->firstline;
  e->frame = f;
}

static void set_pending(VM *vm, Value exc) {
  val_set(&vm->exc, exc);
}

static Value exc_attr(Value exc, Str *name) {
  Value v = val_is_obj(exc, K_INSTANCE) ? dict_get_str(((Instance *)exc.u.o)->dict, name) : VAL_ERR;
  return val_is_err(v) ? VAL_NONE : v;  /* borrowed */
}

/* A new exception raised while another one is being handled remembers it as __context__ (PEP 3134). */
static void link_context(VM *vm, Value exc) {
  Value handled = vm->handled;
  if (!val_is_obj(handled, K_INSTANCE) || !val_is_obj(exc, K_INSTANCE) || handled.u.o == exc.u.o) return;
  /* keep the chain acyclic: if exc already appears in handled's context chain, cut it there */
  for (Value o = handled; val_is_obj(o, K_INSTANCE);) {
    Value ctx = exc_attr(o, vm->names[N_context]);
    if (val_is_obj(ctx, K_INSTANCE) && ctx.u.o == exc.u.o) {
      dict_set_str(((Instance *)o.u.o)->dict, vm->names[N_context], VAL_NONE);
      break;
    }
    o = ctx;
  }
  dict_set_str(((Instance *)exc.u.o)->dict, vm->names[N_context], handled);
}

/* Records vm->tb on the exception that is about to be handled, so a later exception chained to it can
 * still print where it came from. The stand-in for __traceback__ is a tuple of (file, function, line). */
static void snapshot_traceback(VM *vm, Value exc) {
  if (!val_is_obj(exc, K_INSTANCE) || vm->ntb == 0) return;
  Value t = tuple_new(vm->ntb);
  for (size_t i = 0; i < vm->ntb; i++) {
    Value e = tuple_new(3);
    as_tuple(e)->items[0] = val_incref(val_obj(vm->tb[i].filename));
    as_tuple(e)->items[1] = val_incref(val_obj(vm->tb[i].funcname));
    as_tuple(e)->items[2] = val_int(vm->tb[i].line);
    as_tuple(t)->items[i] = e;
  }
  dict_set_str(((Instance *)exc.u.o)->dict, vm->names[N_traceback], t);
  val_decref(t);
}

/* GCC (with -fsanitize=undefined) wrongly reports "null format string" for the fmt parameter of this
 * printf-style wrapper under -Wformat-truncation; the parameter is never null. Scoped to this function. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-truncation"
Value vm_raise(VM *vm, ExcId id, const char *fmt, ...) {
  char stackbuf[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(stackbuf, sizeof stackbuf, fmt, ap);
  va_end(ap);
  char *msg = stackbuf;
  if (n >= (int)sizeof stackbuf) {
    msg = xmalloc((size_t)n + 1);
    va_start(ap, fmt);
    vsnprintf(msg, (size_t)n + 1, fmt, ap);
    va_end(ap);
  }
  Value args = tuple_new(1);
  as_tuple(args)->items[0] = str_new(msg, (size_t)n);
  if (msg != stackbuf) free(msg);
  tb_clear(vm);
  Value inst = exc_new(vm, vm->exc_class[id], args);
  link_context(vm, inst);
  set_pending(vm, inst);
  val_decref(args);
  return VAL_ERR;
}
#pragma GCC diagnostic pop

Value vm_raise_key(VM *vm, Value key) {
  Value args = tuple_new(1);
  as_tuple(args)->items[0] = val_incref(key);
  Value exc = exc_new(vm, vm->exc_class[EXC_KeyError], args);
  val_decref(args);
  vm_raise_obj(vm, exc);
  val_decref(exc);
  return VAL_ERR;
}

Value vm_raise_obj(VM *vm, Value exc) {
  Value inst = VAL_ERR;
  if (val_is_obj(exc, K_CLASS) && class_is_subclass((Class *)exc.u.o, vm->exc_class[EXC_BaseException])) {
    inst = type_call(vm, (Class *)exc.u.o, NULL, 0, NULL, NULL, 0);
    if (val_is_err(inst)) return VAL_ERR;
  } else if (val_is_obj(exc, K_INSTANCE) &&
             class_is_subclass(((Instance *)exc.u.o)->cls, vm->exc_class[EXC_BaseException])) {
    inst = val_incref(exc);
  } else {
    return vm_raise(vm, EXC_TypeError, "exceptions must derive from BaseException");
  }
  tb_clear(vm);
  link_context(vm, inst);
  set_pending(vm, inst);
  return VAL_ERR;
}

bool vm_exc_matches(VM *vm, Value exc, Value cls) {
  if (val_is_obj(cls, K_TUPLE)) {
    for (size_t i = 0; i < as_tuple(cls)->n; i++) {
      if (vm_exc_matches(vm, exc, as_tuple(cls)->items[i])) return true;
    }
    return false;
  }
  if (!val_is_obj(cls, K_CLASS)) return false;
  return class_is_subclass(class_of(vm, exc), (Class *)cls.u.o);
}

void vm_clear_error(VM *vm) {
  val_set(&vm->exc, VAL_ERR);
  tb_clear(vm);
}

int vm_exc_message(VM *vm, Value exc, char **out) {
  Value s = val_str(vm, exc);
  const char *name = class_of(vm, exc)->name->data;
  if (val_is_err(s)) {
    vm_clear_error(vm);
    *out = xmalloc(strlen(name) + 1);
    strcpy(*out, name);
    return 0;
  }
  Str *m = as_str(s);
  *out = xmalloc(strlen(name) + m->len + 3);
  if (m->len) sprintf(*out, "%s: %s", name, m->data);
  else strcpy(*out, name);
  val_decref(s);
  return 0;
}

static bool source_line(const char *path, int line, char *buf, size_t cap) {
  FILE *fp = fopen(path, "r");
  if (!fp) return false;
  bool ok = false;
  for (int i = 1; fgets(buf, (int)cap, fp); i++) {
    if (i == line) {
      ok = true;
      break;
    }
  }
  fclose(fp);
  if (!ok) return false;
  size_t n = strlen(buf);
  while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
  return true;
}

static void print_tb_header(FILE *out, bool color) { fprintf(out, "%sTraceback (most recent call last):%s\n", color ? "\x1b[1m" : "", color ? "\x1b[0m" : ""); }

#define TB_SOURCE_MAX 200   /* longer source lines are cut (with "...") */
#define TB_MESSAGE_MAX 4000 /* longer exception messages are cut */
#define TB_REPEAT_SHOWN 3   /* identical consecutive frames shown before collapsing */

typedef struct TbLine {
  const char *file;
  int line;
  const char *func;
} TbLine;

static void print_tb_line(FILE *out, bool color, const TbLine *e) {
  fprintf(out, "  %sFile \"%s\", line %d, in %s%s\n", color ? "\x1b[36m" : "", e->file, e->line, e->func, color ? "\x1b[0m" : "");
  char buf[512];
  if (source_line(e->file, e->line, buf, sizeof buf)) {
    const char *p = buf;
    while (*p == ' ' || *p == '\t') p++;
    size_t n = strlen(p);
    if (n > TB_SOURCE_MAX) fprintf(out, "    %.*s...\n", TB_SOURCE_MAX, p);
    else fprintf(out, "    %s\n", p);
  }
}

/* Prints frames outermost first; runs of identical frames collapse like CPython's "[Previous line repeated N more times]". */
static void print_tb_entries(FILE *out, bool color, const TbLine *es, size_t n) {
  size_t run = 0;
  for (size_t i = 0; i < n; i++) {
    bool same = i && es[i].line == es[i - 1].line && !strcmp(es[i].file, es[i - 1].file) && !strcmp(es[i].func, es[i - 1].func);
    run = same ? run + 1 : 1;
    if (run <= TB_REPEAT_SHOWN) {
      print_tb_line(out, color, &es[i]);
    } else if (i + 1 == n || es[i + 1].line != es[i].line || strcmp(es[i + 1].file, es[i].file) || strcmp(es[i + 1].func, es[i].func)) {
      size_t extra = run - TB_REPEAT_SHOWN;
      fprintf(out, "  [Previous line repeated %zu more time%s]\n", extra, extra == 1 ? "" : "s");
    }
  }
}

/* Prints `exc` with the chain that led to it. `live_tb` selects vm->tb for the outermost exception;
 * chained ones use the traceback recorded when they were caught. */
static void print_exc(VM *vm, FILE *out, bool color, Value exc, bool live_tb, int depth) {
  if (depth < 32 && val_is_obj(exc, K_INSTANCE)) {
    Value cause = exc_attr(exc, vm->names[N_cause]);
    Value ctx = exc_attr(exc, vm->names[N_context]);
    Value suppress = exc_attr(exc, vm->names[N_suppress_context]);
    if (val_is_obj(cause, K_INSTANCE)) {
      print_exc(vm, out, color, cause, false, depth + 1);
      fprintf(out, "\nThe above exception was the direct cause of the following exception:\n\n");
    } else if (val_is_obj(ctx, K_INSTANCE) && !(suppress.tag == V_BOOL && suppress.u.i)) {
      print_exc(vm, out, color, ctx, false, depth + 1);
      fprintf(out, "\nDuring handling of the above exception, another exception occurred:\n\n");
    }
  }
  if (live_tb) {
    if (vm->ntb) {
      TbLine *es = xmalloc(vm->ntb * sizeof *es);
      for (size_t i = 0; i < vm->ntb; i++) es[i] = (TbLine){vm->tb[vm->ntb - 1 - i].filename->data, vm->tb[vm->ntb - 1 - i].line, vm->tb[vm->ntb - 1 - i].funcname->data};
      print_tb_header(out, color);
      print_tb_entries(out, color, es, vm->ntb);
      free(es);
    }
  } else {
    Value tb = exc_attr(exc, vm->names[N_traceback]);
    if (val_is_obj(tb, K_TUPLE) && as_tuple(tb)->n) {
      size_t n = as_tuple(tb)->n;
      TbLine *es = xmalloc(n * sizeof *es);
      for (size_t i = 0; i < n; i++) {
        Tuple *e = as_tuple(as_tuple(tb)->items[n - 1 - i]);
        es[i] = (TbLine){as_str(e->items[0])->data, (int)e->items[2].u.i, as_str(e->items[1])->data};
      }
      print_tb_header(out, color);
      print_tb_entries(out, color, es, n);
      free(es);
    }
  }
  char *msg = NULL;
  Value keep = val_incref(exc);
  Value saved = vm->exc;
  vm->exc = VAL_ERR;
  vm_exc_message(vm, keep, &msg);
  vm->exc = saved;
  size_t mlen = strlen(msg);
  if (mlen > TB_MESSAGE_MAX) fprintf(out, "%s%.*s... [%zu more characters]%s\n", color ? "\x1b[1;31m" : "", TB_MESSAGE_MAX, msg, mlen - TB_MESSAGE_MAX, color ? "\x1b[0m" : "");
  else fprintf(out, "%s%s%s\n", color ? "\x1b[1;31m" : "", msg, color ? "\x1b[0m" : "");
  free(msg);
  val_decref(keep);
}

void vm_print_traceback(VM *vm, FILE *out) {
  bool color = isatty(fileno(out));
  if (val_is_err(vm->exc)) {
    fprintf(out, "%sUnknown error%s\n", color ? "\x1b[1;31m" : "", color ? "\x1b[0m" : "");
    return;
  }
  print_exc(vm, out, color, vm->exc, true, 0);
}

/* ---- the interpreter loop ---- */

#define NAME_SHOWN_MAX 80 /* longer identifiers are cut in error messages */

static Value name_error(VM *vm, const char *fmt, const char *name, ExcId id) {
  if (strlen(name) <= NAME_SHOWN_MAX) return vm_raise(vm, id, fmt, name);
  char shown[NAME_SHOWN_MAX + 4];
  snprintf(shown, sizeof shown, "%.*s...", NAME_SHOWN_MAX, name);
  return vm_raise(vm, id, fmt, shown);
}

/* Names that live in Python modules of lib/ and become builtins on first use: `complex` and the helper behind the
 * literal 3j (_complex), and the helpers the compiler calls for the match statement (_match). */
typedef struct LazyName {
  const char *name, *module, *attr;
} LazyName;

static const LazyName lazy_names[] = {
  {"complex", "_complex", "complex"},          {"__imag__", "_complex", "imag_literal"},
  {"__match_seq__", "_match", "__match_seq__"},   {"__match_keys__", "_match", "__match_keys__"},
  {"__match_cls__", "_match", "__match_cls__"},
  {"__dict_keys__", "_dictviews", "dict_keys"},   {"__dict_values__", "_dictviews", "dict_values"},
  {"__dict_items__", "_dictviews", "dict_items"},  {"memoryview", "_memoryview", "memoryview"},
};

static Value lazy_builtin(VM *vm, Str *name) {
  const LazyName *want = NULL;
  for (size_t i = 0; i < sizeof lazy_names / sizeof lazy_names[0]; i++) {
    if (strcmp(name->data, lazy_names[i].name) == 0) want = &lazy_names[i];
  }
  if (!want) return VAL_ERR;
  Value m = import_name(vm, want->module, 0, VAL_NONE, NULL);
  if (val_is_err(m)) return VAL_ERR;
  Dict *d = ((ModuleObj *)m.u.o)->dict;
  for (size_t i = 0; i < sizeof lazy_names / sizeof lazy_names[0]; i++) {
    if (strcmp(lazy_names[i].module, want->module) != 0) continue;
    Value v = dict_get_cstr(d, lazy_names[i].attr);
    if (val_is_err(v)) continue;
    Value k = str_from_cstr(lazy_names[i].name);
    dict_set_str(vm->builtins, as_str(k), v);
    val_decref(k);
  }
  val_decref(m);
  Value found = dict_get_str(vm->builtins, name);
  if (!val_is_err(found) && strcmp(name->data, "memoryview") == 0 && val_is_obj(found, K_CLASS)) {
    vm->memoryview_class = (Class *)found.u.o;  /* kept alive by the builtins dict */
  }
  return found;
}

/* A borrowed builtin by name, loading it on first use when it is one of the lazy names. */
Value vm_lazy_name(VM *vm, const char *name) {
  Value v = dict_get_cstr(vm->builtins, name);
  if (!val_is_err(v)) return v;
  Value k = str_from_cstr(name);
  v = lazy_builtin(vm, as_str(k));
  val_decref(k);
  return v;
}

static Value lookup_global(VM *vm, Frame *f, Str *name) {
  Value v = dict_get_str(f->globals, name);
  if (!val_is_err(v)) return v;
  v = dict_get_str(vm->builtins, name);
  if (!val_is_err(v)) return v;
  return lazy_builtin(vm, name);
}

static Value make_function(Frame *f, Value code, Value defaults, Value kwdefaults, Value closure) {
  Func *fn = obj_alloc(sizeof(Func), K_FUNC);
  fn->code = (Code *)val_incref(code).u.o;
  fn->globals = (Dict *)val_incref(val_obj(f->globals)).u.o;
  fn->name = (Str *)val_incref(val_obj(as_code(code)->name)).u.o;
  fn->defaults = val_is_err(defaults) ? NULL : as_tuple(defaults);
  fn->kwdefaults = val_is_err(kwdefaults) ? NULL : as_dict(kwdefaults);
  fn->closure = val_is_err(closure) ? NULL : as_tuple(closure);
  return val_obj(fn);
}

static const char *deref_name(const Code *co, uint32_t slot) {
  size_t i = slot - co->varnames->n;
  if (i < co->cellnames->n) return as_str(co->cellnames->items[i])->data;
  return as_str(co->freenames->items[i - co->cellnames->n])->data;
}

static bool is_free_slot(const Code *co, uint32_t slot) { return slot - co->varnames->n >= co->cellnames->n; }

static int unpack_error(VM *vm, size_t expected, size_t got, bool too_many, bool at_least) {
  if (too_many) vm_raise(vm, EXC_ValueError, "too many values to unpack (expected %zu)", expected);
  else vm_raise(vm, EXC_ValueError, "not enough values to unpack (expected %s%zu, got %zu)", at_least ? "at least " : "", expected, got);
  return -1;
}

static int set_exc_cause(VM *vm, Value exc, Value cause) {
  if (cause.tag != V_NONE && !val_is_obj(cause, K_INSTANCE)) {
    vm_raise(vm, EXC_TypeError, "exception causes must derive from BaseException");
    return -1;
  }
  if (val_is_obj(exc, K_INSTANCE)) {
    dict_set_str(((Instance *)exc.u.o)->dict, vm->names[N_cause], cause);
    dict_set_str(((Instance *)exc.u.o)->dict, vm->names[N_suppress_context], val_bool(true));
  }
  return 0;
}

#define PUSH(v) (*sp++ = (v))
#define POP() (*--sp)
#define TOP() (sp[-1])
#define SAVE() (f->pc = pc, f->sp = sp)
#define RELOAD() \
  do { \
    f = vm->frame; \
    co = f->code; \
    instrs = co->instrs; \
    slots = f->slots; \
    sp = f->sp; \
    pc = f->pc; \
  } while (0)
#define FAIL() goto error
#define CONST(i) (co->consts->items[i])
#define NAMEOF(i) (as_str(co->names->items[i]))

/* Pops `count` values from the stack (releasing them). */
#define DROP(count) \
  do { \
    for (size_t drop_i = 0; drop_i < (size_t)(count); drop_i++) val_decref(*--sp); \
  } while (0)

static bool bool_of(VM *vm, Value v, int *out) {
  if (v.tag == V_BOOL) {
    *out = (int)v.u.i;
    return true;
  }
  int t = val_truthy(vm, v);
  if (t < 0) return false;
  *out = t;
  return true;
}

/* `s += t` / `s = s + t` where s lives in the variable the next instruction stores to: lift the variable's reference
 * so the string is owned only by the stack, then append in place.  Returns true with the result in sp[-2]. */
static bool str_concat_in_place(Frame *f, Code *co, Value *slots, Value *sp, uint32_t next) {
  Value a = sp[-2], b = sp[-1];
  if (!val_is_obj(a, K_STR) || !val_is_obj(b, K_STR) || a.u.o == b.u.o) return false;
  uint32_t narg = INSTR_ARG(next);
  if (a.u.o->rc == 2) {
    switch (INSTR_OP(next)) {
      case OP_STORE_FAST:
        if (!(slots[narg].tag == V_OBJ && slots[narg].u.o == a.u.o)) return false;
        val_set(&slots[narg], VAL_NONE);
        break;
      case OP_STORE_NAME:
      case OP_STORE_GLOBAL: {
        Dict *d = INSTR_OP(next) == OP_STORE_NAME ? f->locals : f->globals;
        Value cur = dict_get_str(d, as_str(co->names->items[narg]));
        if (!(val_is_obj(cur, K_STR) && cur.u.o == a.u.o)) return false;
        if (dict_set_str(d, as_str(co->names->items[narg]), VAL_NONE) < 0) return false;
        break;
      }
      default: return false;
    }
  }
  if (a.u.o->rc != 1) return false;
  str_append_owned(&sp[-2], as_str(b));
  return true;
}

Value vm_run(VM *vm, Frame *entry) {
  Frame *f;
  Code *co;
  uint32_t *instrs;
  Value *slots;
  Value *sp;
  size_t pc;
  (void)entry;
  RELOAD();
  if (vm->throw_in) {  /* a generator resumed by throw(): raise at the yield point */
    vm->throw_in = false;
    goto error;
  }
  for (;;) {
    uint32_t ins = instrs[pc++];
    uint32_t arg = INSTR_ARG(ins);
    switch (INSTR_OP(ins)) {
      case OP_NOP: break;
      case OP_POP_TOP: val_decref(POP()); break;
      case OP_COPY: {
        Value v = val_incref(sp[-(long)arg]);
        PUSH(v);
        break;
      }
      case OP_SWAP: {
        Value t = sp[-1];
        sp[-1] = sp[-(long)arg];
        sp[-(long)arg] = t;
        break;
      }
      case OP_LOAD_CONST: PUSH(val_incref(CONST(arg))); break;
      case OP_LOAD_FAST: {
        Value v = slots[arg];
        if (v.tag == V_ERR) {
          vm_raise(vm, EXC_UnboundLocalError, "cannot access local variable '%s' where it is not associated with a value",
                   as_str(co->varnames->items[arg])->data);
          FAIL();
        }
        PUSH(val_incref(v));
        break;
      }
      case OP_STORE_FAST: val_set(&slots[arg], POP()); break;
      case OP_DELETE_FAST:
        if (slots[arg].tag == V_ERR) {
          vm_raise(vm, EXC_UnboundLocalError, "cannot access local variable '%s' where it is not associated with a value",
                   as_str(co->varnames->items[arg])->data);
          FAIL();
        }
        val_set(&slots[arg], VAL_ERR);
        break;
      case OP_LOAD_NAME: {
        Str *name = NAMEOF(arg);
        Value v = f->locals ? dict_get_str(f->locals, name) : VAL_ERR;
        if (val_is_err(v)) v = lookup_global(vm, f, name);
        if (val_is_err(v)) {
          name_error(vm, "name '%s' is not defined", name->data, EXC_NameError);
          FAIL();
        }
        PUSH(val_incref(v));
        break;
      }
      case OP_STORE_NAME: {
        Value v = POP();
        int rc = dict_set_str(f->locals, NAMEOF(arg), v);
        val_decref(v);
        if (rc < 0) FAIL();
        break;
      }
      case OP_DELETE_NAME: {
        Value key = val_obj(NAMEOF(arg));
        int rc = dict_del(vm, f->locals, key);
        if (rc == 1) name_error(vm, "name '%s' is not defined", NAMEOF(arg)->data, EXC_NameError);
        if (rc != 0) FAIL();
        break;
      }
      case OP_LOAD_GLOBAL: {
        Str *name = NAMEOF(arg);
        Value v = lookup_global(vm, f, name);
        if (val_is_err(v)) {
          name_error(vm, "name '%s' is not defined", name->data, EXC_NameError);
          FAIL();
        }
        PUSH(val_incref(v));
        break;
      }
      case OP_STORE_GLOBAL: {
        Value v = POP();
        int rc = dict_set_str(f->globals, NAMEOF(arg), v);
        val_decref(v);
        if (rc < 0) FAIL();
        break;
      }
      case OP_DELETE_GLOBAL: {
        int rc = dict_del(vm, f->globals, val_obj(NAMEOF(arg)));
        if (rc == 1) name_error(vm, "name '%s' is not defined", NAMEOF(arg)->data, EXC_NameError);
        if (rc != 0) FAIL();
        break;
      }
      case OP_LOAD_DEREF: {
        Value v = ((Cell *)slots[arg].u.o)->value;
        if (v.tag == V_ERR) {
          if (is_free_slot(co, arg)) {
            vm_raise(vm, EXC_NameError, "cannot access free variable '%s' where it is not associated with a value in enclosing scope",
                     deref_name(co, arg));
          } else {
            vm_raise(vm, EXC_UnboundLocalError, "cannot access local variable '%s' where it is not associated with a value",
                     deref_name(co, arg));
          }
          FAIL();
        }
        PUSH(val_incref(v));
        break;
      }
      case OP_STORE_DEREF: val_set(&((Cell *)slots[arg].u.o)->value, POP()); break;
      case OP_DELETE_DEREF: {
        Cell *cell = (Cell *)slots[arg].u.o;
        if (cell->value.tag == V_ERR) {
          vm_raise(vm, EXC_NameError, "cannot access free variable '%s' where it is not associated with a value", deref_name(co, arg));
          FAIL();
        }
        val_set(&cell->value, VAL_ERR);
        break;
      }
      case OP_LOAD_CLOSURE: PUSH(val_incref(slots[arg])); break;
      case OP_LOAD_ATTR: {
        Value r = val_getattr(vm, TOP(), NAMEOF(arg));
        if (val_is_err(r)) FAIL();
        val_set(&sp[-1], r);
        break;
      }
      case OP_STORE_ATTR: {
        if (val_setattr(vm, sp[-1], NAMEOF(arg), sp[-2]) < 0) FAIL();
        DROP(2);
        break;
      }
      case OP_DELETE_ATTR: {
        if (val_delattr(vm, TOP(), NAMEOF(arg)) < 0) FAIL();
        DROP(1);
        break;
      }
      case OP_LOAD_METHOD: {
        Value obj = TOP();
        Str *name = NAMEOF(arg);
        Value m = VAL_ERR;
        if (obj.tag != V_OBJ || (obj.u.o->kind != K_CLASS && obj.u.o->kind != K_MODULE)) {
          bool shadowed = val_is_obj(obj, K_INSTANCE) && !val_is_err(dict_get_str(((Instance *)obj.u.o)->dict, name));
          if (!shadowed && class_of(vm, obj) != vm->super_class) m = class_lookup(class_of(vm, obj), name);
        }
        if (!val_is_err(m) && (val_is_obj(m, K_FUNC) || val_is_obj(m, K_BUILTIN))) {
          sp[-1] = val_incref(m);
          PUSH(obj);
        } else {
          Value r = val_getattr(vm, obj, name);
          if (val_is_err(r)) FAIL();
          val_decref(obj);
          sp[-1] = VAL_ERR;
          PUSH(r);
        }
        break;
      }
      case OP_BINARY_OP: {
        Value a = sp[-2], b = sp[-1];
        Value r;
        int64_t t;
        if (arg == B_ADD && a.tag == V_OBJ && str_concat_in_place(f, co, slots, sp, instrs[pc])) {
          val_decref(sp[-1]);
          sp--;
          break;
        }
        if (a.tag == V_INT && b.tag == V_INT && arg == B_ADD && !__builtin_add_overflow(a.u.i, b.u.i, &t)) r = val_int(t);
        else if (a.tag == V_INT && b.tag == V_INT && arg == B_SUB && !__builtin_sub_overflow(a.u.i, b.u.i, &t)) r = val_int(t);
        else r = val_binop(vm, (BinOp)arg, a, b, false);
        if (val_is_err(r)) FAIL();
        DROP(2);
        PUSH(r);
        break;
      }
      case OP_INPLACE_OP: {
        if (arg == B_ADD && sp[-2].tag == V_OBJ && str_concat_in_place(f, co, slots, sp, instrs[pc])) {
          val_decref(sp[-1]);
          sp--;
          break;
        }
        Value r = val_binop(vm, (BinOp)arg, sp[-2], sp[-1], true);
        if (val_is_err(r)) FAIL();
        DROP(2);
        PUSH(r);
        break;
      }
      case OP_UNARY_OP: {
        Value r = val_unop(vm, (UnOp)arg, TOP());
        if (val_is_err(r)) FAIL();
        val_set(&sp[-1], r);
        break;
      }
      case OP_COMPARE_OP: {
        Value a = sp[-2], b = sp[-1];
        Value r;
        if (a.tag == V_INT && b.tag == V_INT && arg <= C_GE) {
          int c = a.u.i < b.u.i ? -1 : (a.u.i > b.u.i ? 1 : 0);
          bool res;
          switch (arg) {
            case C_EQ: res = c == 0; break;
            case C_NE: res = c != 0; break;
            case C_LT: res = c < 0; break;
            case C_LE: res = c <= 0; break;
            case C_GT: res = c > 0; break;
            default: res = c >= 0; break;
          }
          r = val_bool(res);
        } else {
          r = val_compare(vm, a, b, (CmpOp)arg);
          if (val_is_err(r)) FAIL();
        }
        DROP(2);
        PUSH(r);
        break;
      }
      case OP_BINARY_SUBSCR: {
        Value r = val_getitem(vm, sp[-2], sp[-1]);
        if (val_is_err(r)) FAIL();
        DROP(2);
        PUSH(r);
        break;
      }
      case OP_STORE_SUBSCR: {
        if (val_setitem(vm, sp[-2], sp[-1], sp[-3]) < 0) FAIL();
        DROP(3);
        break;
      }
      case OP_DELETE_SUBSCR: {
        if (val_delitem(vm, sp[-2], sp[-1]) < 0) FAIL();
        DROP(2);
        break;
      }
      case OP_BUILD_SLICE: {
        Value s = slice_new(sp[-3], sp[-2], sp[-1]);
        DROP(3);
        PUSH(s);
        break;
      }
      case OP_BUILD_LIST: {
        Value l = list_new(arg);
        for (size_t i = 0; i < arg; i++) list_append(as_list(l), val_incref(sp[-(long)arg + (long)i]));
        DROP(arg);
        PUSH(l);
        break;
      }
      case OP_BUILD_TUPLE: {
        Value t = tuple_new(arg);
        for (size_t i = 0; i < arg; i++) as_tuple(t)->items[i] = sp[-(long)arg + (long)i];
        sp -= arg;
        PUSH(t);
        break;
      }
      case OP_BUILD_SET: {
        Value s = set_new();
        for (size_t i = 0; i < arg; i++) {
          if (dict_set(vm, as_dict(s), sp[-(long)arg + (long)i], VAL_NONE) < 0) {
            val_decref(s);
            FAIL();
          }
        }
        DROP(arg);
        PUSH(s);
        break;
      }
      case OP_BUILD_MAP: {
        Value d = dict_new();
        for (size_t i = 0; i < arg; i++) {
          if (dict_set(vm, as_dict(d), sp[-2 * (long)arg + 2 * (long)i], sp[-2 * (long)arg + 2 * (long)i + 1]) < 0) {
            val_decref(d);
            FAIL();
          }
        }
        DROP(2 * arg);
        PUSH(d);
        break;
      }
      case OP_BUILD_STRING: {
        size_t total = 0;
        for (size_t i = 0; i < arg; i++) total += as_str(sp[-(long)arg + (long)i])->len;
        char *buf = xmalloc(total + 1);
        size_t off = 0;
        for (size_t i = 0; i < arg; i++) {
          Str *s = as_str(sp[-(long)arg + (long)i]);
          memcpy(buf + off, s->data, s->len);
          off += s->len;
        }
        Value r = str_new(buf, total);
        free(buf);
        DROP(arg);
        PUSH(r);
        break;
      }
      case OP_LIST_APPEND: {
        Value v = POP();
        list_append(as_list(sp[-(long)arg]), v);
        break;
      }
      case OP_SET_ADD: {
        Value v = POP();
        int rc = dict_set(vm, as_dict(sp[-(long)arg]), v, VAL_NONE);
        val_decref(v);
        if (rc < 0) FAIL();
        break;
      }
      case OP_MAP_ADD: {
        Value v = sp[-1], k = sp[-2];
        int rc = dict_set(vm, as_dict(sp[-2 - (long)arg]), k, v);
        if (rc < 0) FAIL();
        DROP(2);
        break;
      }
      case OP_LIST_EXTEND: {
        if (list_extend(vm, as_list(sp[-1 - (long)arg]), sp[-1]) < 0) FAIL();
        DROP(1);
        break;
      }
      case OP_SET_UPDATE: {
        Value tmp = list_new(8);
        if (list_extend(vm, as_list(tmp), sp[-1]) < 0) {
          val_decref(tmp);
          FAIL();
        }
        for (size_t i = 0; i < as_list(tmp)->n; i++) {
          if (dict_set(vm, as_dict(sp[-1 - (long)arg]), as_list(tmp)->items[i], VAL_NONE) < 0) {
            val_decref(tmp);
            FAIL();
          }
        }
        val_decref(tmp);
        DROP(1);
        break;
      }
      case OP_DICT_UPDATE: {
        Value src = sp[-1];
        if (!val_is_obj(src, K_DICT)) {
          vm_raise(vm, EXC_TypeError, "'%s' object is not a mapping", val_type_name(vm, src));
          FAIL();
        }
        Dict *s = as_dict(src);
        for (size_t i = 0; i < s->nentries; i++) {
          if (s->entries[i].key.tag == V_ERR) continue;
          if (dict_set(vm, as_dict(sp[-1 - (long)arg]), s->entries[i].key, s->entries[i].value) < 0) FAIL();
        }
        DROP(1);
        break;
      }
      case OP_LIST_TO_TUPLE: {
        List *l = as_list(TOP());
        Value t = tuple_new(l->n);
        for (size_t i = 0; i < l->n; i++) as_tuple(t)->items[i] = val_incref(l->items[i]);
        val_set(&sp[-1], t);
        break;
      }
      case OP_FORMAT_VALUE: {
        bool has_spec = (arg & 4) != 0;
        Str *spec = has_spec ? as_str(sp[-1]) : NULL;
        Value v = sp[has_spec ? -2 : -1];
        Value r;
        switch (arg & 3) {
          case 1: r = val_str(vm, v); break;
          case 2: case 3: r = val_repr(vm, v); break;
          default: r = val_incref(v); break;
        }
        if (val_is_err(r)) FAIL();
        if (!(val_is_str(r) && (!spec || spec->len == 0))) {
          Value formatted = val_format(vm, r, spec);
          val_decref(r);
          if (val_is_err(formatted)) FAIL();
          r = formatted;
        }
        DROP(has_spec ? 2 : 1);
        PUSH(r);
        break;
      }
      case OP_UNPACK_SEQUENCE: {
        Value seq = TOP();
        Value *items = NULL;
        size_t n = 0;
        Value tmp = VAL_NONE;
        if (val_is_obj(seq, K_TUPLE)) {
          items = as_tuple(seq)->items;
          n = as_tuple(seq)->n;
        } else if (val_is_obj(seq, K_LIST)) {
          items = as_list(seq)->items;
          n = as_list(seq)->n;
        } else {
          if (!(seq.tag == V_OBJ && (seq.u.o->kind == K_STR || seq.u.o->kind == K_DICT || seq.u.o->kind == K_SET ||
                                       seq.u.o->kind == K_RANGE || seq.u.o->kind == K_BYTES || seq.u.o->kind == K_BYTEARRAY || seq.u.o->kind == K_ITER || seq.u.o->kind == K_INSTANCE))) {
            vm_raise(vm, EXC_TypeError, "cannot unpack non-iterable %s object", val_type_name(vm, seq));
            FAIL();
          }
          tmp = list_new(arg);
          if (list_extend(vm, as_list(tmp), seq) < 0) {
            val_decref(tmp);
            FAIL();
          }
          items = as_list(tmp)->items;
          n = as_list(tmp)->n;
        }
        if (n != arg) {
          unpack_error(vm, arg, n, n > arg, false);
          val_decref(tmp);
          FAIL();
        }
        Value *base = sp - 1;
        for (size_t i = 0; i < n; i++) base[i] = val_incref(items[n - 1 - i]);
        sp = base + n;
        val_decref(seq);
        val_decref(tmp);
        break;
      }
      case OP_UNPACK_EX: {
        size_t before = arg & 0xff, after = arg >> 8;
        Value seq = TOP();
        Value tmp = list_new(8);
        if (list_extend(vm, as_list(tmp), seq) < 0) {
          val_decref(tmp);
          FAIL();
        }
        List *l = as_list(tmp);
        if (l->n < before + after) {
          unpack_error(vm, before + after, l->n, false, true);
          val_decref(tmp);
          FAIL();
        }
        size_t mid = l->n - before - after;
        Value star = list_new(mid);
        for (size_t i = 0; i < mid; i++) list_append(as_list(star), val_incref(l->items[before + i]));
        Value *base = sp - 1;
        sp = base;
        for (size_t i = 0; i < after; i++) PUSH(val_incref(l->items[l->n - 1 - i]));
        PUSH(star);
        for (size_t i = before; i-- > 0;) PUSH(val_incref(l->items[i]));
        val_decref(seq);
        val_decref(tmp);
        break;
      }
      case OP_GET_AWAITABLE: {
        Value x = TOP();
        if (x.tag == V_OBJ && x.u.o->kind == K_ITER && ((Iter *)x.u.o)->cls == vm->coroutine_class) break;
        Value aw = x.tag == V_OBJ && x.u.o->kind == K_INSTANCE ? class_lookup(((Instance *)x.u.o)->cls, vm->names[N_await]) : VAL_ERR;
        if (val_is_err(aw)) {
          vm_raise(vm, EXC_TypeError, "object %s can't be used in 'await' expression", val_type_name(vm, x));
          FAIL();
        }
        Value r = vm_call1(vm, aw, x);
        if (val_is_err(r)) FAIL();
        Value it = val_iter(vm, r);
        val_decref(r);
        if (val_is_err(it)) FAIL();
        val_set(&sp[-1], it);
        break;
      }
      case OP_GET_AITER: {
        Value x = TOP();
        Class *cls = class_of(vm, x);
        if (val_is_err(class_lookup(cls, vm->names[N_aiter]))) {
          vm_raise(vm, EXC_TypeError, "'async for' requires an object with __aiter__ method, got %s", cls->name->data);
          FAIL();
        }
        SAVE();
        Value m = val_getattr(vm, x, vm->names[N_aiter]);
        if (val_is_err(m)) FAIL();
        Value it = vm_call(vm, m, NULL, 0, NULL, NULL, 0);
        val_decref(m);
        if (val_is_err(it)) FAIL();
        val_set(&sp[-1], it);
        break;
      }
      case OP_GET_ANEXT: {
        Value x = TOP();
        Class *cls = class_of(vm, x);
        if (val_is_err(class_lookup(cls, vm->names[N_anext]))) {
          vm_raise(vm, EXC_TypeError, "'async for' requires an iterator with __anext__ method, got %s", cls->name->data);
          FAIL();
        }
        SAVE();
        Value m = val_getattr(vm, x, vm->names[N_anext]);
        if (val_is_err(m)) FAIL();
        Value aw = vm_call(vm, m, NULL, 0, NULL, NULL, 0);
        val_decref(m);
        if (val_is_err(aw)) FAIL();
        PUSH(aw);
        break;
      }
      case OP_END_ASYNC_FOR: {  /* [aiter exc]: StopAsyncIteration ends the loop, anything else propagates */
        Value exc = TOP();
        if (val_isinstance(vm, exc, vm->exc_class[EXC_StopAsyncIteration])) {
          val_decref(POP());
          val_decref(POP());
          pc = arg;
          break;
        }
        Value e = POP();
        set_pending(vm, e);
        FAIL();
      }
      case OP_GET_ITER: {
        Value it = val_iter(vm, TOP());
        if (val_is_err(it)) FAIL();
        val_set(&sp[-1], it);
        break;
      }
      case OP_FOR_ITER: {
        if (signal_pending_flag && signal_dispatch(vm) < 0) FAIL();
        if (gc_pending) gc_collect();
        Value v = val_next(vm, TOP());
        if (val_is_err(v)) {
          if (!val_is_err(vm->exc)) FAIL();
          val_decref(POP());
          pc = arg;
        } else {
          PUSH(v);
        }
        break;
      }
      case OP_JUMP:
        if (signal_pending_flag && signal_dispatch(vm) < 0) FAIL();
        if (gc_pending) gc_collect();
        pc = arg;
        break;
      case OP_POP_JUMP_IF_FALSE: case OP_POP_JUMP_IF_TRUE: {
        int t;
        if (!bool_of(vm, TOP(), &t)) FAIL();
        val_decref(POP());
        if ((t != 0) == (INSTR_OP(ins) == OP_POP_JUMP_IF_TRUE)) pc = arg;
        break;
      }
      case OP_JUMP_IF_FALSE_OR_POP: case OP_JUMP_IF_TRUE_OR_POP: {
        int t;
        if (!bool_of(vm, TOP(), &t)) FAIL();
        if ((t != 0) == (INSTR_OP(ins) == OP_JUMP_IF_TRUE_OR_POP)) {
          pc = arg;
        } else {
          val_decref(POP());
        }
        break;
      }
      case OP_RETURN_VALUE: {
        Value ret = POP();
        f->sp = sp;
        bool was_entry = f->is_entry;
        Frame *back = f->back;
        vm->frame = back;
        vm->depth--;
        frame_free(f);
        if (was_entry) return ret;
        RELOAD();
        PUSH(ret);
        break;
      }
      case OP_MAKE_FUNCTION: {
        Value code = POP();
        Value closure = (arg & 8) ? POP() : VAL_ERR;
        Value kwdef = (arg & 2) ? POP() : VAL_ERR;
        Value defaults = (arg & 1) ? POP() : VAL_ERR;
        Value fn = make_function(f, code, defaults, kwdef, closure);
        val_decref(code);
        PUSH(fn);
        break;
      }
      case OP_CALL: case OP_CALL_METHOD: case OP_CALL_KW: case OP_CALL_EX: {
        if (signal_pending_flag && signal_dispatch(vm) < 0) FAIL();
        if (gc_pending) gc_collect();
        Value *base;
        Value fnv;
        Value *args;
        size_t nargs;
        Str *kwn_buf[16];
        Str **kwn = NULL;
        Value *kwv = NULL;
        size_t nkw = 0;
        Value *heap_kwv = NULL;
        Str **heap_kwn = NULL;
        uint32_t op = INSTR_OP(ins);
        if (op == OP_CALL) {
          base = sp - arg - 1;
          fnv = base[0];
          args = base + 1;
          nargs = arg;
        } else if (op == OP_CALL_METHOD) {
          base = sp - arg - 2;
          if (base[0].tag == V_ERR) {
            fnv = base[1];
            args = base + 2;
            nargs = arg;
          } else {
            fnv = base[0];
            args = base + 1;
            nargs = arg + 1;
          }
        } else if (op == OP_CALL_KW) {
          Tuple *names = as_tuple(sp[-1]);
          nkw = names->n;
          base = sp - arg - 2;
          fnv = base[0];
          args = base + 1;
          nargs = arg - nkw;
          kwv = args + nargs;
          kwn = nkw <= 16 ? kwn_buf : (heap_kwn = xmalloc(nkw * sizeof *kwn));
          for (size_t i = 0; i < nkw; i++) kwn[i] = as_str(names->items[i]);
        } else {
          Value kwargs = (arg & 1) ? sp[-1] : VAL_ERR;
          Value argt = sp[(arg & 1) ? -2 : -1];
          base = sp - ((arg & 1) ? 3 : 2);
          fnv = base[0];
          if (!val_is_obj(argt, K_TUPLE)) {
            vm_raise(vm, EXC_TypeError, "argument after * must be an iterable");
            FAIL();
          }
          args = as_tuple(argt)->items;
          nargs = as_tuple(argt)->n;
          if ((arg & 1) && as_dict(kwargs)->used) {
            Dict *d = as_dict(kwargs);
            nkw = d->used;
            heap_kwn = xmalloc(nkw * sizeof *heap_kwn);
            heap_kwv = xmalloc(nkw * sizeof *heap_kwv);
            size_t k = 0;
            bool bad = false;
            for (size_t i = 0; i < d->nentries; i++) {
              if (d->entries[i].key.tag == V_ERR) continue;
              if (!val_is_str(d->entries[i].key)) {
                bad = true;
                break;
              }
              heap_kwn[k] = as_str(d->entries[i].key);
              heap_kwv[k] = d->entries[i].value;
              k++;
            }
            if (bad) {
              free(heap_kwn);
              free(heap_kwv);
              vm_raise(vm, EXC_TypeError, "keywords must be strings");
              FAIL();
            }
            kwn = heap_kwn;
            kwv = heap_kwv;
          }
        }
        Value fnref = val_incref(fnv);
        Value out = VAL_ERR;
        f->pc = pc;
        InvokeResult r = invoke(vm, fnref, args, nargs, kwn, kwv, nkw, &out);
        val_decref(fnref);
        free(heap_kwn);
        free(heap_kwv);
        if (r == INV_ERROR) FAIL();
        /* the call is done with its arguments: release the call site's stack region */
        while (sp > base) val_decref(*--sp);
        if (r == INV_VALUE) {
          PUSH(out);
        } else {
          f->sp = sp;
          RELOAD();
        }
        break;
      }
      case OP_RAISE_VARARGS: {
        if (arg == 0) {
          if (vm->handled.tag == V_NONE) {
            vm_raise(vm, EXC_RuntimeError, "No active exception to reraise");
            FAIL();
          }
          set_pending(vm, val_incref(vm->handled));
          FAIL();
        }
        Value cause = arg == 2 ? sp[-1] : VAL_NONE;
        Value exc = arg == 2 ? sp[-2] : sp[-1];
        vm_raise_obj(vm, exc);
        if (arg == 2 && set_exc_cause(vm, vm->exc, cause) < 0) FAIL();
        FAIL();
      }
      case OP_RERAISE: {
        Value exc = POP();
        set_pending(vm, exc);
        FAIL();
      }
      case OP_RERAISE_FINALLY: {
        Value exc = POP();
        Value prev = POP();
        val_set(&vm->handled, prev);
        set_pending(vm, exc);
        FAIL();
      }
      case OP_PUSH_EXC_INFO: {
        Value exc = TOP();
        snapshot_traceback(vm, exc);
        Value prev = vm->handled;
        vm->handled = val_incref(exc);
        sp[0] = sp[-1];
        sp[-1] = prev;
        sp++;
        break;
      }
      case OP_POP_EXCEPT: val_set(&vm->handled, POP()); break;
      case OP_CHECK_EXC_MATCH: {
        Value type = sp[-1];
        bool valid = val_is_obj(type, K_CLASS);
        if (val_is_obj(type, K_TUPLE)) {
          valid = true;
          for (size_t i = 0; i < as_tuple(type)->n; i++) {
            if (!val_is_obj(as_tuple(type)->items[i], K_CLASS)) valid = false;
          }
        }
        if (!valid) {
          vm_raise(vm, EXC_TypeError, "catching classes that do not inherit from BaseException is not allowed");
          FAIL();
        }
        bool m = vm_exc_matches(vm, sp[-2], type);
        val_decref(POP());
        PUSH(val_bool(m));
        break;
      }
      case OP_IMPORT_NAME: {
        SAVE();
        Value m = import_name(vm, NAMEOF(arg)->data, sp[-2].u.i, sp[-1], f->globals);
        if (val_is_err(m)) FAIL();
        DROP(2);
        PUSH(m);
        break;
      }
      case OP_IMPORT_FROM: {
        SAVE();
        Value v = import_from(vm, TOP(), NAMEOF(arg));
        if (val_is_err(v)) FAIL();
        PUSH(v);
        break;
      }
      case OP_IMPORT_STAR: {
        Value m = POP();
        SAVE();
        int rc = import_star(vm, m, f->locals);
        val_decref(m);
        if (rc < 0) FAIL();
        break;
      }
      case OP_BEFORE_WITH: {
        Value mgr = TOP();
        Class *cls = class_of(vm, mgr);
        Str *n_enter = vm->names[arg ? N_aenter : N_enter], *n_exit = vm->names[arg ? N_aexit : N_exit];
        bool has_enter = !val_is_err(class_lookup(cls, n_enter));
        bool has_exit = !val_is_err(class_lookup(cls, n_exit));
        if (!has_enter || !has_exit) {
          vm_raise(vm, EXC_TypeError, "'%s' object does not support the %scontext manager protocol%s", cls->name->data,
                   arg ? "asynchronous " : "",
                   has_enter ? (arg ? " (missed __aexit__ method)" : " (missed __exit__ method)")
                             : (has_exit ? (arg ? " (missed __aenter__ method)" : " (missed __enter__ method)") : ""));
          FAIL();
        }
        SAVE();
        Value enter = val_getattr(vm, mgr, n_enter);
        if (val_is_err(enter)) FAIL();
        Value exitf = val_getattr(vm, mgr, n_exit);
        if (val_is_err(exitf)) {
          val_decref(enter);
          FAIL();
        }
        Value res = vm_call(vm, enter, NULL, 0, NULL, NULL, 0);
        val_decref(enter);
        if (val_is_err(res)) {
          val_decref(exitf);
          FAIL();
        }
        val_set(&sp[-1], exitf);
        PUSH(res);
        break;
      }
      case OP_WITH_EXIT: {
        Value exitf = POP();
        Value args[3] = {VAL_NONE, VAL_NONE, VAL_NONE};
        SAVE();
        Value r = vm_call(vm, exitf, args, 3, NULL, NULL, 0);
        val_decref(exitf);
        if (val_is_err(r)) FAIL();
        if (arg) PUSH(r);
        else val_decref(r);
        break;
      }
      case OP_WITH_EXCEPT_START: {
        Value exc = sp[-1];
        Value args[3] = {val_obj(class_of(vm, exc)), exc, VAL_NONE};
        SAVE();
        Value r = vm_call(vm, sp[-3], args, 3, NULL, NULL, 0);
        if (val_is_err(r)) FAIL();
        PUSH(r);
        break;
      }
      case OP_YIELD_VALUE: {
        Value v = POP();
        f->sp = sp;
        f->pc = pc;
        vm->frame = f->back;
        vm->depth--;
        vm->gen_yielded = true;
        return v;
      }
      case OP_SEND: {
        Value out = VAL_ERR;
        SAVE();
        int rc = iter_send(vm, sp[-2], sp[-1], &out);
        if (rc < 0) FAIL();
        if (rc > 0) {
          val_set(&sp[-1], out);
        } else {
          DROP(2);
          PUSH(out);
          pc = arg;
        }
        break;
      }
      case OP_LOAD_BUILD_CLASS: {
        Value b = dict_get_str(vm->builtins, vm->names[N_build_class]);
        if (val_is_err(b)) {
          vm_raise(vm, EXC_NameError, "__build_class__ not found");
          FAIL();
        }
        PUSH(val_incref(b));
        break;
      }
      default:
        vm_raise(vm, EXC_RuntimeError, "invalid opcode %u", INSTR_OP(ins));
        FAIL();
    }
    continue;

  error:
    for (;;) {
      tb_record(vm, f, pc);
      uint32_t fail = (uint32_t)(pc - 1);
      const ExcEntry *h = NULL;
      for (size_t i = 0; i < co->nexc; i++) {
        if (co->exctab[i].start <= fail && fail < co->exctab[i].end) {
          h = &co->exctab[i];
          break;
        }
      }
      if (h) {
        Value *keep = f->stack + h->depth;
        while (sp > keep) val_decref(*--sp);
        PUSH(vm->exc);
        vm->exc = VAL_ERR;
        pc = h->target;
        break;
      }
      f->sp = sp;
      bool was_entry = f->is_entry;
      Frame *back = f->back;
      vm->frame = back;
      vm->depth--;
      frame_free(f);
      if (was_entry) return VAL_ERR;
      RELOAD();
    }
  }
}

/* ---- running code ---- */

Value vm_run_code(VM *vm, Code *code, Dict *globals, Dict *locals) {
  Frame *f = frame_new_code(vm, code, globals, locals, NULL);
  return vm_run_frame(vm, f);
}

#define SYNTAX_SHOWN_MAX 120 /* columns of the offending line shown around the caret */

/* Renders one source line for display: control and invalid bytes become \xNN, so the terminal never sees them.
 * Returns the heap string; *caret receives the display column of byte offset `col` (or -1). */
static char *render_source_line(const char *p, size_t len, int col, int *caret) {
  char *out = xmalloc(len * 4 + 1);
  size_t o = 0;
  *caret = -1;
  for (size_t i = 0; i < len;) {
    if (col >= 0 && i == (size_t)col) *caret = (int)o;
    unsigned char c = (unsigned char)p[i];
    size_t step = 1;
    if (c == '\t') {
      out[o++] = ' ';
    } else if (c < 0x20 || c == 0x7f) {
      o += (size_t)sprintf(out + o, "\\x%02x", c);
    } else if (c < 0x80) {
      out[o++] = (char)c;
    } else {
      size_t need = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 0;
      bool ok = need && i + need <= len && c <= 0xf4;
      for (size_t k = 1; ok && k < need; k++) ok = ((unsigned char)p[i + k] & 0xc0) == 0x80;
      if (ok) {
        memcpy(out + o, p + i, need);
        o += need;
        step = need;
      } else {
        o += (size_t)sprintf(out + o, "\\x%02x", c);
      }
    }
    if (col >= 0 && (size_t)col > i && (size_t)col < i + step) *caret = (int)o;
    i += step;
  }
  if (col >= 0 && *caret < 0 && (size_t)col >= len) *caret = (int)o;
  out[o] = 0;
  return out;
}

/* Counts the display columns (code points) of a rendered string up to byte offset `upto`. */
static int display_cols(const char *s, size_t upto) {
  int n = 0;
  for (size_t i = 0; i < upto && s[i]; i++)
    if (((unsigned char)s[i] & 0xc0) != 0x80) n++;
  return n;
}

static void print_syntax_error(const char *kind, const char *filename, const char *src, int line, int col, const char *msg) {
  fprintf(stderr, "  File \"%s\", line %d\n", filename, line);
  const char *p = src;
  for (int i = 1; i < line && *p; i++) {
    const char *nl = strchr(p, '\n');
    if (!nl) {
      p = p + strlen(p);
      break;
    }
    p = nl + 1;
  }
  size_t len = strcspn(p, "\n");
  while (len && *p == ' ') {
    p++;
    len--;
    if (col > 0) col--;
  }
  if (len) {
    int caret_byte;
    char *shown = render_source_line(p, len, col, &caret_byte);
    int caret = caret_byte < 0 ? -1 : display_cols(shown, (size_t)caret_byte);
    const char *text = shown;
    const char *lead = "";
    int total = display_cols(shown, strlen(shown));
    int skip = 0;
    if (total > SYNTAX_SHOWN_MAX) {  /* window of SYNTAX_SHOWN_MAX columns around the caret */
      int start = caret > SYNTAX_SHOWN_MAX / 2 ? caret - SYNTAX_SHOWN_MAX / 2 : 0;
      if (start + SYNTAX_SHOWN_MAX > total) start = total - SYNTAX_SHOWN_MAX;
      skip = start;
      int seen = 0;
      while (*text && seen < start) {
        text++;
        if (((unsigned char)*text & 0xc0) != 0x80) seen++;
      }
      if (start) lead = "...";
    }
    int shown_cols = 0;
    const char *end = text;
    while (*end && shown_cols < SYNTAX_SHOWN_MAX) {
      end++;
      while (((unsigned char)*end & 0xc0) == 0x80) end++;
      shown_cols++;
    }
    bool more = *end != 0;
    fprintf(stderr, "    %s%.*s%s\n", lead, (int)(end - text), text, more ? "..." : "");
    if (caret >= 0) fprintf(stderr, "    %*s^\n", caret - skip + (int)strlen(lead), "");
    free(shown);
  }
  fprintf(stderr, "%s: %s\n", kind, msg);
}

void vm_set_argv(VM *vm, int argc, char **argv) {
  for (int i = 0; i < argc; i++) list_append(as_list(vm->argv_list), str_from_cstr(argv[i]));
}

/* Adds $CPY2PATH entries, then the standard library directory <exe dir>/../lib to sys.path. */
static void add_library_paths(VM *vm) {
  const char *env = getenv("CPY2PATH");
  while (env && *env) {
    const char *end = strchr(env, ':');
    size_t n = end ? (size_t)(end - env) : strlen(env);
    if (n) list_append(as_list(vm->path_list), str_new(env, n));
    env = end ? end + 1 : NULL;
  }
  char exe[4096];
  ssize_t len = readlink("/proc/self/exe", exe, sizeof exe - 1);
  if (len > 0) {
    exe[len] = 0;
  } else {
    return;
  }
  for (int up = 0; up < 2; up++) {  /* strip "/cpy2", then "/bin" */
    char *slash = strrchr(exe, '/');
    if (!slash) return;
    *slash = 0;
  }
  strncat(exe, "/lib", sizeof exe - strlen(exe) - 1);
  list_append(as_list(vm->path_list), str_from_cstr(exe));
}

int vm_run_source(VM *vm, const char *src, const char *filename) {
  {  /* the script's directory is searched first, as in CPython */
    const char *slash = strrchr(filename, '/');
    Value dir = slash ? str_new(filename, (size_t)(slash - filename)) : str_from_cstr("");
    list_append(as_list(vm->path_list), dir);
  }
  add_library_paths(vm);
  Arena *arena = arena_new();
  Module mod;
  ParseError perr;
  if (!parse_module(arena, src, &mod, &perr)) {
    print_syntax_error(perr.kind, filename, src, perr.line, perr.col, perr.message);
    arena_free(arena);
    return EXIT_SYNTAX;
  }
  CompileError cerr;
  Value code = compile_module(vm, &mod, filename, &cerr);
  arena_free(arena);
  if (val_is_err(code)) {
    print_syntax_error("SyntaxError", filename, src, cerr.line, -1, cerr.message);
    return EXIT_SYNTAX;
  }
  Value globals = dict_new();
  Value main_name = str_from_cstr("__main__");
  dict_set_str(as_dict(globals), vm->names[N_name], main_name);
  val_decref(main_name);
  Value file = str_from_cstr(filename);
  Value file_key = str_from_cstr("__file__");
  dict_set(vm, as_dict(globals), file_key, file);
  val_decref(file_key);
  val_decref(file);
  Value r = vm_run_code(vm, as_code(code), as_dict(globals), as_dict(globals));
  int status = EXIT_OK;
  if (val_is_err(r)) {
    Value exc = vm->exc;
    if (val_is_obj(exc, K_INSTANCE) && class_is_subclass(((Instance *)exc.u.o)->cls, vm->exc_class[EXC_SystemExit])) {
      Value args = dict_get_str(((Instance *)exc.u.o)->dict, vm->names[N_args]);
      status = 0;
      if (!val_is_err(args) && as_tuple(args)->n > 0) {
        Value code0 = as_tuple(args)->items[0];
        if (code0.tag == V_INT) {
          status = (int)code0.u.i;
        } else if (code0.tag != V_NONE) {
          Value s = val_str(vm, code0);
          if (!val_is_err(s)) fprintf(stderr, "%s\n", as_str(s)->data);
          val_decref(s);
          status = 1;
        }
      }
    } else {
      vm_print_traceback(vm, stderr);
      status = val_is_obj(exc, K_INSTANCE) && class_is_subclass(((Instance *)exc.u.o)->cls, vm->exc_class[EXC_KeyboardInterrupt]) ? EXIT_INTERRUPTED : EXIT_UNCAUGHT;
    }
    vm_clear_error(vm);
  } else {
    val_decref(r);
  }
  /* Like interpreter shutdown: empty the module namespace so objects it keeps alive (and suspended
   * generators, whose frames reference the namespace) are released while the VM is still intact. */
  dict_clear(as_dict(globals));
  val_decref(globals);
  val_decref(code);
  gc_collect();  /* cycles with __del__ that the namespace kept alive */
  return status;
}
