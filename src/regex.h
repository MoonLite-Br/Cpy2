/* regex.h - backtracking regular-expression engine with the syntax and semantics of CPython's re module.
 * It works on arrays of code points (str) or byte values (bytes) and knows nothing about the VM. */
#ifndef CPY2_REGEX_H
#define CPY2_REGEX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
  RE_I = 2,    /* IGNORECASE */
  RE_L = 4,    /* LOCALE (accepted for bytes patterns, behaves like ASCII) */
  RE_M = 8,    /* MULTILINE */
  RE_S = 16,   /* DOTALL */
  RE_U = 32,   /* UNICODE */
  RE_X = 64,   /* VERBOSE */
  RE_A = 256   /* ASCII */
};

enum { RE_MATCH = 0, RE_FULLMATCH = 1, RE_SEARCH = 2 };

typedef struct Regex Regex;

typedef struct ReError {
  char msg[200];  /* UTF-8 */
  long pos;       /* offset in the pattern, or -1 when the message has no position */
  bool overflow;  /* OverflowError rather than re.error */
} ReError;

/* Compiles pat (n elements). Returns NULL and fills *err on a syntax error. The flags in the result include
 * inline (?aiLmsux) flags and the default RE_U for str patterns. */
Regex *re_compile(const uint32_t *pat, size_t n, int flags, bool is_bytes, ReError *err);
void re_free(Regex *re);

int re_flags(const Regex *re);
int re_groups(const Regex *re);                        /* number of capturing groups, excluding group 0 */
const char *re_group_name(const Regex *re, int idx);   /* UTF-8 name of group idx (1-based) or NULL */

/* Matches s[0..endpos) beginning at pos. mode: RE_MATCH, RE_FULLMATCH or RE_SEARCH. With must_advance an empty
 * match at pos itself is rejected (used between consecutive matches of finditer/sub). caps receives 2*(groups+1)
 * offsets, -1 for groups that did not take part. Returns 1 on a match, 0 on none, -1 when the match needs more
 * stack than allowed. */
int re_exec(const Regex *re, const uint32_t *s, size_t pos, size_t endpos, int mode, bool must_advance, long *caps,
            int *lastindex);

#endif
