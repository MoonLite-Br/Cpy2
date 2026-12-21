/* oserror.c - raising OSError subclasses from errno values. */
#include <errno.h>
#include <string.h>

#include "types.h"
#include "vm_internal.h"

Value vm_raise_oserror(VM *vm, int err, const char *filename) {
  Class *cls;
  switch (err) {
    case ENOENT: cls = vm->exc_class[EXC_FileNotFoundError]; break;
    case EEXIST: cls = vm->exc_class[EXC_FileExistsError]; break;
    case EACCES: case EPERM: cls = vm->exc_class[EXC_PermissionError]; break;
    case EISDIR: cls = vm->exc_class[EXC_IsADirectoryError]; break;
    case ENOTDIR: cls = vm->exc_class[EXC_NotADirectoryError]; break;
    case ETIMEDOUT: cls = vm->exc_class[EXC_TimeoutError]; break;
    case EPIPE: cls = vm->exc_class[EXC_BrokenPipeError]; break;
    case ECONNABORTED: cls = vm->exc_class[EXC_ConnectionAbortedError]; break;
    case ECONNREFUSED: cls = vm->exc_class[EXC_ConnectionRefusedError]; break;
    case ECONNRESET: cls = vm->exc_class[EXC_ConnectionResetError]; break;
    case ECHILD: cls = vm->exc_class[EXC_ChildProcessError]; break;
    case EINTR: cls = vm->exc_class[EXC_InterruptedError]; break;
    case ESRCH: cls = vm->exc_class[EXC_ProcessLookupError]; break;
    case EAGAIN: case EALREADY: case EINPROGRESS: cls = vm->exc_class[EXC_BlockingIOError]; break;
    default: cls = vm->exc_class[EXC_OSError]; break;
  }
  Value args[3] = {val_int(err), str_from_cstr(strerror(err)), VAL_NONE};
  size_t n = 2;
  if (filename) {
    args[2] = str_from_cstr(filename);
    n = 3;
  }
  Value exc = type_call(vm, cls, args, n, NULL, NULL, 0);
  val_decref(args[1]);
  if (filename) val_decref(args[2]);
  if (val_is_err(exc)) return VAL_ERR;
  vm_raise_obj(vm, exc);
  val_decref(exc);
  return VAL_ERR;
}
