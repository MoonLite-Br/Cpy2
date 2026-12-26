/* thread.h - OS threads under one global interpreter lock (the GIL).
 *
 * Only the thread holding the GIL touches interpreter objects. The fields of VM that describe "where this thread is"
 * (frame, pending and handled exception, depths) are saved into the thread's ThreadState when it lets the GIL go and
 * restored when it takes it back. Until the first thread is started none of this does anything. */
#ifndef CPY2_THREAD_H
#define CPY2_THREAD_H

#include <stdatomic.h>

#include "vm.h"

extern atomic_bool gil_drop_request;  /* a waiting thread has asked the holder to yield; checked at safe points */

void thread_yield(VM *vm);            /* at a safe point: hand the GIL over and take it back */
void thread_allow_begin(VM *vm);      /* around a C call that may block; keeps errno */
void thread_allow_end(VM *vm);
bool thread_is_main(void);
int thread_running_count(void);       /* threads started and not yet finished, not counting the main one */

/* A lock is one byte of a bytearray: 0 free, 1 held. Returns 1 acquired, 0 not, -1 with an exception pending.
 * timeout < 0 waits for ever. */
int thread_lock_acquire(VM *vm, uint8_t *flag, double timeout);
bool thread_lock_release(uint8_t *flag);   /* false if it was not held */

void thread_import_lock(VM *vm);      /* one thread imports at a time; re-entrant */
void thread_import_unlock(void);

Value mod_thread_init(VM *vm);        /* the _thread module */

#endif
