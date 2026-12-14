/* arena.h - bump allocator for compile-time data (AST, symbol tables); freed all at once. */
#ifndef CPY2_ARENA_H
#define CPY2_ARENA_H

#include <stddef.h>

typedef struct Arena Arena;

Arena *arena_new(void);
void arena_free(Arena *a);
/* Zero-filled memory; aborts the process on out-of-memory (compile-time data only). */
void *arena_alloc(Arena *a, size_t size);
char *arena_strndup(Arena *a, const char *s, size_t len);
char *arena_strdup(Arena *a, const char *s);

#endif
