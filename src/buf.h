/* buf.h - growable byte buffer used to build strings. */
#ifndef CPY2_BUF_H
#define CPY2_BUF_H

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "value.h"

typedef struct Buf {
  char *p;
  size_t len, cap;
} Buf;

static inline void buf_add(Buf *b, const char *s, size_t n) {
  if (n >= SIZE_MAX / 4) abort();
  if (b->len >= SIZE_MAX / 4) abort();
  if (b->len + n + 1 > b->cap) {
    size_t cap = b->cap ? b->cap * 2 : 64;
    while (cap < b->len + n + 1) cap *= 2;
    b->p = xrealloc(b->p, cap);
    b->cap = cap;
  }
  memcpy(b->p + b->len, s, n);
  b->len += n;
  b->p[b->len] = '\0';
}

/* For loops whose output size the program controls: call before buf_add. False with MemoryError pending if the buffer
   cannot grow by `more` bytes. */
static inline bool buf_room(VM *vm, const Buf *b, size_t more) {
  if (b->len + more + 1 <= b->cap) return true;
  return mem_check(vm, 2 * (b->len + more + 1));
}

static inline void buf_cstr(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }
static inline void buf_putc(Buf *b, char c) { buf_add(b, &c, 1); }

static inline void buf_fill(Buf *b, char c, size_t n) {
  for (size_t i = 0; i < n; i++) buf_putc(b, c);
}

/* GCC (with -fsanitize=undefined) wrongly reports "null format string" for the fmt parameter of this
 * printf-style wrapper under -Wformat-truncation; the parameter is never null. Scoped to this function. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-truncation"
static inline void buf_printf(Buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static inline void buf_printf(Buf *b, const char *fmt, ...) {
  char tmp[128];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
  va_end(ap);
  if (n < (int)sizeof tmp) {
    buf_add(b, tmp, (size_t)n);
    return;
  }
  char *big = xmalloc((size_t)n + 1);
  va_start(ap, fmt);
  vsnprintf(big, (size_t)n + 1, fmt, ap);
  va_end(ap);
  buf_add(b, big, (size_t)n);
  free(big);
}
#pragma GCC diagnostic pop

/* Converts to a str object and releases the buffer. The bytes must be valid UTF-8. */
static inline Value buf_to_str(Buf *b) {
  Value v = str_new(b->p ? b->p : "", b->len);
  free(b->p);
  b->p = NULL;
  b->len = b->cap = 0;
  return v;
}

static inline void buf_free(Buf *b) {
  free(b->p);
  b->p = NULL;
  b->len = b->cap = 0;
}

#endif
