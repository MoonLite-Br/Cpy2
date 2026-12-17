/* bytes.h - helpers shared by bytes.c and types_bytes.c. */
#ifndef CPY2_BYTES_H
#define CPY2_BYTES_H

#include "value.h"

/* Replaces `del` bytes at `at` with the n bytes of ins (which must not alias b->data). */
void bytes_splice(Bytes *b, size_t at, size_t del, const unsigned char *ins, size_t n);
/* An int argument that must be a valid byte; ValueError otherwise. */
int bytes_byte_arg(VM *vm, Value v, int64_t *out);

#endif
