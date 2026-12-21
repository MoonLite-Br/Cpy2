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
void tb_clear(VM *vm);
void tb_record(VM *vm, Frame *f, size_t pc);

#define VM_CDEPTH_MAX 2500

#endif
