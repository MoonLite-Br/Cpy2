/* mod_sys.c - the sys module and the stdout/stderr stream objects. */
#include <string.h>

#include "types.h"
#include "version.h"
#include "vm_internal.h"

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

Value mod_sys_init(VM *vm) {
  Value m = mod_create(vm, "sys");
  mod_set(vm, m, "argv", val_incref(vm->argv_list));
  mod_set(vm, m, "path", val_incref(vm->path_list));
  mod_set(vm, m, "modules", val_incref(val_obj(vm->modules)));
  mod_set(vm, m, "version", str_from_cstr("3.12.0 (Cpy2 " CPY2_VERSION ")"));
  mod_set(vm, m, "platform", str_from_cstr("linux"));
  mod_set(vm, m, "maxsize", val_int(INT64_MAX));
  mod_set(vm, m, "byteorder", str_from_cstr("little"));
  mod_def(vm, m, "getrecursionlimit", sys_getrecursionlimit);
  mod_def(vm, m, "setrecursionlimit", sys_setrecursionlimit);
  Value exit_fn = dict_get_cstr(vm->builtins, "exit");
  if (!val_is_err(exit_fn)) mod_set(vm, m, "exit", val_incref(exit_fn));

  mod_set(vm, m, "stdin", io_std_stream(vm, 0));
  mod_set(vm, m, "stdout", io_std_stream(vm, 1));
  mod_set(vm, m, "stderr", io_std_stream(vm, 2));
  return m;
}
