/* vm_internal.h - interfaces shared by vm.c (the interpreter loop) and call.c (frames and calling). */
#ifndef CPY2_VM_INTERNAL_H
#define CPY2_VM_INTERNAL_H

#include "vm.h"

typedef enum InvokeResult {
  INV_FRAME,  /* a Python frame was pushed on vm->frame; the caller must run it */
  INV_VALUE,  /* finished: *out holds a new reference */
  INV_ERROR   /* an exception is pending */
} InvokeResult;

size_t code_nslots(const Code *co);
Frame *frame_new_code(VM *vm, Code *co, Dict *globals, Dict *locals, Tuple *closure);
void frame_free(Frame *f);

/* Calls `fn`. Python functions get a new frame instead of running (INV_FRAME) so that the interpreter loop
 * can continue without C recursion; everything else is executed immediately. */
InvokeResult invoke(VM *vm, Value fn, Value *args, size_t n, Str **kwn, Value *kwv, size_t nkw, Value *out);

/* Runs the frame that invoke() pushed, or a freshly created module frame, until it returns. */
Value vm_run(VM *vm, Frame *entry);

Value vm_run_frame(VM *vm, Frame *f);   /* pushes f on vm->frame and runs it as an entry frame */
Value type_call(VM *vm, Class *cls, Value *args, size_t n, Str **kwn, Value *kwv, size_t nkw);
Class *class_pick_meta(VM *vm, Value explicit, Tuple *bases);
int class_finish(VM *vm, Class *cls, Str **kwn, Value *kwv, size_t nkw);
Value builtin_build_class(VM *vm, const CallArgs *a);

Value exc_new(VM *vm, Class *cls, Value args_tuple);   /* instance of an exception class with .args set */

/* Tracebacks (traceback.c). Every frame an exception leaves, or is caught in, gets a `traceback` node pushed in
 * front of exc.__traceback__ (tb_add); the node's frame object snapshots that frame's locals. */
void tb_init(VM *vm);
void tb_add(VM *vm, Frame *f, size_t pc);          /* vm->exc is passing through `f`, which failed at instruction pc - 1 */
void tb_unwind_reset(VM *vm);                       /* the current unwinding ended: forget the frame object linked next */

/* Code that runs Python from inside a release or finalizer must not disturb an exception that is unwinding:
 * vm_error_save sets it aside (leaving the VM with no pending error), vm_error_restore puts it back. */
typedef struct ErrorState {
  Value exc;
  Value unwind_frame;
  const Frame *unwind_caller;
} ErrorState;
void vm_error_save(VM *vm, ErrorState *st);
void vm_error_restore(VM *vm, const ErrorState *st);
Value exc_attr(Value exc, Str *name);               /* attribute of an exception instance's own dict; None when unset (borrowed) */

#define VM_CDEPTH_MAX 2500
/* Guard for C functions that recurse into user data (compare, hash, nested iterators...). Every successful enter needs
   one leave. On failure RecursionError is pending. */
static inline bool vm_enter_recursive(VM *vm, const char *where) {
  if (vm->cdepth >= VM_CDEPTH_MAX) {
    vm_raise(vm, EXC_RecursionError, "maximum recursion depth exceeded%s", where);
    return false;
  }
  vm->cdepth++;
  return true;
}
static inline void vm_leave_recursive(VM *vm) { vm->cdepth--; }


#endif
