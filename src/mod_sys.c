/* mod_sys.c - the sys module and the stdout/stderr stream objects. */
#include <string.h>
#include <unistd.h>

#include "types.h"
#include "version.h"
#include "vm_internal.h"

/* sys.exc_info() -> (type, value, traceback) of the exception being handled, or (None, None, None). */
static Value sys_exc_info(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "exc_info", 0, 0) < 0) return VAL_ERR;
  Value t = tuple_new(3);
  Value h = vm->handled;
  if (val_is_obj(h, K_INSTANCE)) {
    Instance *e = (Instance *)h.u.o;
    as_tuple(t)->items[0] = val_incref(val_obj(e->cls));
    as_tuple(t)->items[1] = val_incref(h);
    Value tb = dict_get_str(e->dict, vm->names[N_traceback]);
    as_tuple(t)->items[2] = val_is_err(tb) ? VAL_NONE : val_incref(tb);
  } else {
    for (int i = 0; i < 3; i++) as_tuple(t)->items[i] = VAL_NONE;
  }
  return t;
}

/* sys._callstack() -> tuple of (filename, funcname, lineno) for the live frames, innermost first. The caller
 * information of logging comes from here. */
static Value sys_callstack(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_callstack", 0, 0) < 0) return VAL_ERR;
  size_t n = 0;
  for (Frame *f = vm->frame; f; f = f->back) n++;
  Value t = tuple_new(n);
  size_t i = 0;
  for (Frame *f = vm->frame; f; f = f->back, i++) {
    Value e = tuple_new(3);
    size_t pc = f->pc;
    as_tuple(e)->items[0] = val_incref(val_obj(f->code->filename));
    as_tuple(e)->items[1] = val_incref(val_obj(f->code->name));
    as_tuple(e)->items[2] = val_int(pc > 0 && pc <= f->code->ninstr ? (int)f->code->lines[pc - 1] : f->code->firstline);
    as_tuple(t)->items[i] = e;
  }
  return t;
}

static Value sys_getrecursionlimit(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "getrecursionlimit", 0, 0) < 0) return VAL_ERR;
  return val_int(vm->max_depth);
}

static Value sys_setrecursionlimit(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "setrecursionlimit", 1, 1) < 0) return VAL_ERR;
  int64_t n;
  if (val_as_index(vm, a->pos[0], &n) < 0) return VAL_ERR;
  if (n < 1) return vm_raise(vm, EXC_ValueError, "recursion limit must be greater or equal than 1%s", "");
  if (n > 50000000) return vm_raise(vm, EXC_OverflowError, "recursion limit too large%s", "");
  if (n <= vm->depth) return vm_raise(vm, EXC_RecursionError, "cannot set the recursion limit to %lld at the recursion depth %d: the limit is too low", (long long)n, vm->depth);
  vm->max_depth = (int)n;
  return VAL_NONE;
}

/* sys.version_info, hexversion and implementation are built by lib/_sysinfo.cpi on first use (PEP 562). */
static Value sys_lazy(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "__getattr__", 1, 1) < 0) return VAL_ERR;
  Value name = a->pos[0];
  if (val_is_str(name) && (strcmp(as_str(name)->data, "version_info") == 0 || strcmp(as_str(name)->data, "hexversion") == 0 ||
                           strcmp(as_str(name)->data, "implementation") == 0)) {
    Value mod = import_name(vm, "_sysinfo", 0, VAL_NONE, NULL);
    if (val_is_err(mod)) return VAL_ERR;
    Value v = val_getattr(vm, mod, as_str(name));
    val_decref(mod);
    return v;
  }
  return vm_raise(vm, EXC_AttributeError, "module 'sys' has no attribute '%s'", val_is_str(name) ? as_str(name)->data : "?");
}

Value mod_sys_init(VM *vm) {
  Value m = mod_create(vm, "sys");
  mod_set(vm, m, "argv", val_incref(vm->argv_list));
  mod_set(vm, m, "path", val_incref(vm->path_list));
  mod_set(vm, m, "modules", val_incref(val_obj(vm->modules)));
  mod_set(vm, m, "version", str_from_cstr("3.12.0 (Cpy2 " CPY2_VERSION ")"));
  mod_set(vm, m, "platform", str_from_cstr("linux"));
  {
    char exe[4096];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);  /* Linux and Android; "" elsewhere, as when unknown */
    if (n > 0) exe[n] = '\0';
    else exe[0] = '\0';
    mod_set(vm, m, "executable", str_from_cstr(exe));
  }
  mod_set(vm, m, "maxsize", val_int(INT64_MAX));
  mod_set(vm, m, "byteorder", str_from_cstr("little"));
  mod_def(vm, m, "__getattr__", sys_lazy);
  mod_def(vm, m, "exc_info", sys_exc_info);
  mod_def(vm, m, "_callstack", sys_callstack);
  mod_def(vm, m, "getrecursionlimit", sys_getrecursionlimit);
  mod_def(vm, m, "setrecursionlimit", sys_setrecursionlimit);
  Value exit_fn = dict_get_cstr(vm->builtins, "exit");
  if (!val_is_err(exit_fn)) mod_set(vm, m, "exit", val_incref(exit_fn));

  mod_set(vm, m, "stdin", io_std_stream(vm, 0));
  mod_set(vm, m, "stdout", io_std_stream(vm, 1));
  mod_set(vm, m, "stderr", io_std_stream(vm, 2));
  return m;
}
