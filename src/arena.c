#include "arena.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHUNK_SIZE ((size_t)64 * 1024)

typedef struct Chunk {
  struct Chunk *next;
  size_t used;
  size_t cap;
  max_align_t align;  /* forces suitable alignment of data[] */
} Chunk;

struct Arena {
  Chunk *head;
};

static void *xcalloc(size_t n) {
  void *p = calloc(1, n);
  if (!p) {
    fputs("cpy2: out of memory\n", stderr);
    abort();
  }
  return p;
}

Arena *arena_new(void) { return xcalloc(sizeof(Arena)); }

void arena_free(Arena *a) {
  if (!a) return;
  for (Chunk *c = a->head; c;) {
    Chunk *next = c->next;
    free(c);
    c = next;
  }
  free(a);
}

void *arena_alloc(Arena *a, size_t size) {
  size_t aligned = (size + sizeof(max_align_t) - 1) & ~(sizeof(max_align_t) - 1);
  if (!a->head || a->head->cap - a->head->used < aligned) {
    size_t cap = aligned > CHUNK_SIZE ? aligned : CHUNK_SIZE;
    Chunk *c = xcalloc(sizeof(Chunk) + cap);
    c->cap = cap;
    c->next = a->head;
    a->head = c;
  }
  void *p = (char *)(a->head + 1) + a->head->used;
  a->head->used += aligned;
  return p;
}

char *arena_strndup(Arena *a, const char *s, size_t len) {
  char *d = arena_alloc(a, len + 1);
  memcpy(d, s, len);
  d[len] = '\0';
  return d;
}

char *arena_strdup(Arena *a, const char *s) { return arena_strndup(a, s, strlen(s)); }
