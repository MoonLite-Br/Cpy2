/* regex.c - parser (mirrors CPython's re._parser, including its error messages), compiler and matcher. */
#include "regex.h"

#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unicode.h"

#define MAXREPEAT ((long)0xffffffffL)
#define MAXGROUPS 100000

/* ---------- memory: everything of one regex lives in one arena ---------- */

typedef struct Arena {
  void **v;
  size_t n, cap;
} Arena;

static void *aalloc(Arena *a, size_t sz) {
  void *p = calloc(1, sz ? sz : 1);
  if (!p) abort();
  if (a->n == a->cap) {
    a->cap = a->cap ? a->cap * 2 : 64;
    a->v = realloc(a->v, a->cap * sizeof *a->v);
    if (!a->v) abort();
  }
  a->v[a->n++] = p;
  return p;
}

static void *agrow(Arena *a, void *old, size_t oldsz, size_t newsz) {
  void *p = aalloc(a, newsz);
  if (old) memcpy(p, old, oldsz);
  return p;  /* the old block stays in the arena until the regex dies; sets and lists are small */
}

static void arena_free(Arena *a) {
  for (size_t i = 0; i < a->n; i++) free(a->v[i]);
  free(a->v);
  a->v = NULL;
  a->n = a->cap = 0;
}

/* ---------- character sets ---------- */

enum { SI_RANGE, SI_DIGIT, SI_NDIGIT, SI_SPACE, SI_NSPACE, SI_WORD, SI_NWORD };

typedef struct SetItem {
  int kind;
  uint32_t lo, hi;
} SetItem;

typedef struct Set {
  SetItem *items;
  size_t n, cap;
  bool neg;
} Set;

static void set_add(Arena *a, Set *s, int kind, uint32_t lo, uint32_t hi) {
  if (s->n == s->cap) {
    size_t nc = s->cap ? s->cap * 2 : 8;
    s->items = agrow(a, s->items, s->n * sizeof *s->items, nc * sizeof *s->items);
    s->cap = nc;
  }
  s->items[s->n++] = (SetItem){kind, lo, hi};
}

static bool is_word_cp(uint32_t c, bool ascii) {
  if (c < 128) return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
  return !ascii && (cp_is_alpha(c) || cp_is_digit(c));
}

static bool class_match(int kind, uint32_t c, bool ascii) {
  switch (kind) {
    case SI_DIGIT: return ascii ? (c >= '0' && c <= '9') : (c < 128 ? (c >= '0' && c <= '9') : cp_is_digit(c));
    case SI_NDIGIT: return !class_match(SI_DIGIT, c, ascii);
    case SI_SPACE: return c < 128 ? (c == ' ' || (c >= 9 && c <= 13) || (c >= 0x1c && c <= 0x1f && !ascii)) : (!ascii && cp_is_space(c));
    case SI_NSPACE: return !class_match(SI_SPACE, c, ascii);
    case SI_WORD: return is_word_cp(c, ascii);
    default: return !is_word_cp(c, ascii);
  }
}

static bool set_has(const Set *s, uint32_t c, bool ascii) {
  for (size_t i = 0; i < s->n; i++) {
    const SetItem *it = &s->items[i];
    if (it->kind == SI_RANGE) {
      if (c >= it->lo && c <= it->hi) return true;
    } else if (class_match(it->kind, c, ascii)) {
      return true;
    }
  }
  return false;
}

static uint32_t lower_cp(uint32_t c, bool ascii) {
  if (c < 128) return (c >= 'A' && c <= 'Z') ? c + 32 : c;
  return ascii ? c : cp_lower(c);
}

static uint32_t upper_cp(uint32_t c, bool ascii) {
  if (c < 128) return (c >= 'a' && c <= 'z') ? c - 32 : c;
  return ascii ? c : cp_upper(c);
}

static bool set_match(const Set *s, uint32_t c, bool icase, bool ascii) {
  bool hit = set_has(s, c, ascii);
  if (!hit && icase) {
    uint32_t lo = lower_cp(c, ascii), up = upper_cp(c, ascii);
    hit = (lo != c && set_has(s, lo, ascii)) || (up != c && set_has(s, up, ascii));
  }
  return hit != s->neg;
}

static bool char_eq(uint32_t c, uint32_t p, bool icase, bool ascii) {
  if (c == p) return true;
  if (!icase) return false;
  return lower_cp(c, ascii) == lower_cp(p, ascii) || upper_cp(c, ascii) == upper_cp(p, ascii);
}

/* ---------- syntax tree ---------- */

enum { A_EMPTY, A_CHAR, A_ANY, A_SET, A_AT, A_GROUP, A_CAT, A_ALT, A_REP, A_BACKREF, A_LOOK, A_ATOMIC, A_COND };
enum { AT_BOL, AT_EOL, AT_BOS, AT_EOS, AT_END, AT_WORDB, AT_NWORDB };
enum { REP_GREEDY, REP_LAZY, REP_POSSESSIVE };

typedef struct Ast Ast;
struct Ast {
  int kind;
  uint32_t c;
  int flags;  /* RE_I | RE_S | RE_A in force where the node was written (RE_A also for bytes patterns) */
  int at;
  int group;
  long min, max;
  int mode;
  bool behind, neg;
  Set *set;
  Ast *a, *b;
  Ast **kids;
  size_t nkids, capkids;
};

typedef struct GroupInfo {
  char *name;  /* UTF-8 */
  bool closed;
} GroupInfo;

typedef struct Parser {
  Arena *arena;
  const uint32_t *p;
  size_t n, i;
  int flags;
  bool bytes;
  int ngroups;  /* groups opened so far, counting group 0 */
  GroupInfo *groups;
  size_t capgroups;
  struct RefPos {
    int group;
    long pos;
  } *refpos;
  size_t nrefpos, caprefpos;
  ReError *err;
  struct Regex *R;  /* owner of the arena, freed when parsing fails */
  jmp_buf jb;
} Parser;

static Ast *ast_new(Parser *P, int kind) {
  Ast *a = aalloc(P->arena, sizeof *a);
  a->kind = kind;
  a->flags = P->flags & (RE_I | RE_S | RE_M | RE_A);
  if (P->bytes) a->flags |= RE_A;
  return a;
}

static void kid_add(Parser *P, Ast *parent, Ast *kid) {
  if (parent->nkids == parent->capkids) {
    size_t nc = parent->capkids ? parent->capkids * 2 : 4;
    parent->kids = agrow(P->arena, parent->kids, parent->nkids * sizeof *parent->kids, nc * sizeof *parent->kids);
    parent->capkids = nc;
  }
  parent->kids[parent->nkids++] = kid;
}

/* ---------- errors ---------- */

static void utf8_append(char *out, size_t cap, uint32_t c) {
  size_t len = strlen(out);
  if (len + 5 > cap) return;
  char *p = out + len;
  if (c < 0x80) {
    *p++ = (char)c;
  } else if (c < 0x800) {
    *p++ = (char)(0xC0 | (c >> 6));
    *p++ = (char)(0x80 | (c & 0x3F));
  } else if (c < 0x10000) {
    *p++ = (char)(0xE0 | (c >> 12));
    *p++ = (char)(0x80 | ((c >> 6) & 0x3F));
    *p++ = (char)(0x80 | (c & 0x3F));
  } else {
    *p++ = (char)(0xF0 | (c >> 18));
    *p++ = (char)(0x80 | ((c >> 12) & 0x3F));
    *p++ = (char)(0x80 | ((c >> 6) & 0x3F));
    *p++ = (char)(0x80 | (c & 0x3F));
  }
  *p = 0;
}

static char *cps_to_utf8(Arena *a, const uint32_t *s, size_t n) {
  char *out = aalloc(a, n * 4 + 1);
  for (size_t i = 0; i < n; i++) utf8_append(out, n * 4 + 1, s[i]);
  return out;
}

static void fail_at(Parser *P, long pos, const char *fmt, ...) __attribute__((noreturn, format(printf, 3, 4)));
static void fail_at(Parser *P, long pos, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(P->err->msg, sizeof P->err->msg, fmt, ap);
  va_end(ap);
  P->err->pos = pos;
  longjmp(P->jb, 1);
}

/* source.error(msg, offset): the position is tell() - offset; tell() is the number of consumed characters. */
#define FAIL(P, offset, ...) fail_at((P), (long)(P)->i - (long)(offset), __VA_ARGS__)

static bool is_ident_start(uint32_t c) { return c == '_' || (c < 128 ? ((c | 32) >= 'a' && (c | 32) <= 'z') : cp_is_alpha(c)); }
static bool is_ident_char(uint32_t c) { return is_ident_start(c) || (c < 128 ? (c >= '0' && c <= '9') : cp_is_digit(c)); }

static bool is_identifier(const uint32_t *s, size_t n) {
  if (n == 0 || !is_ident_start(s[0])) return false;
  for (size_t i = 1; i < n; i++) {
    if (!is_ident_char(s[i])) return false;
  }
  return true;
}

static bool is_digit_ascii(uint32_t c) { return c >= '0' && c <= '9'; }
static bool is_oct(uint32_t c) { return c >= '0' && c <= '7'; }
static bool is_hex(uint32_t c) { return is_digit_ascii(c) || ((c | 32) >= 'a' && (c | 32) <= 'f'); }
static bool is_ascii_letter(uint32_t c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; }
static uint32_t hexval(uint32_t c) { return is_digit_ascii(c) ? c - '0' : (c | 32) - 'a' + 10; }

/* ---------- parser ---------- */

static Ast *parse_sub(Parser *P, int nested);
static Ast *parse_seq(Parser *P, bool allow_global);

static bool at_end(const Parser *P) { return P->i >= P->n; }
static bool peek_is(const Parser *P, uint32_t c) { return P->i < P->n && P->p[P->i] == c; }
static bool match_ch(Parser *P, uint32_t c) {
  if (peek_is(P, c)) {
    P->i++;
    return true;
  }
  return false;
}

/* Reads a name up to the terminator, like Tokenizer.getuntil. Returns the name as UTF-8 and its length in chars. */
static char *get_until(Parser *P, uint32_t term, const char *what, size_t *outlen, const uint32_t **start) {
  size_t b = P->i;
  for (;;) {
    if (at_end(P)) {
      size_t len = P->i - b;
      P->i = P->n;
      if (len == 0) FAIL(P, 0, "missing %s", what);
      FAIL(P, len, "missing %c, unterminated name", (char)term);
    }
    uint32_t c = P->p[P->i++];
    if (c == term) {
      size_t len = P->i - 1 - b;
      if (len == 0) FAIL(P, 1, "missing %s", what);
      *outlen = len;
      *start = P->p + b;
      return cps_to_utf8(P->arena, P->p + b, len);
    }
  }
}

static int open_group(Parser *P, char *name, size_t namelen) {
  int gid = P->ngroups;
  if (gid >= MAXGROUPS) fail_at(P, -1, "too many groups");
  if (name) {
    for (int g = 1; g < P->ngroups; g++) {
      if (P->groups[g].name && strcmp(P->groups[g].name, name) == 0) {
        FAIL(P, namelen + 1, "redefinition of group name '%s' as group %d; was group %d", name, gid, g);
      }
    }
  }
  if ((size_t)gid >= P->capgroups) {
    size_t nc = P->capgroups ? P->capgroups * 2 : 8;
    P->groups = agrow(P->arena, P->groups, P->capgroups * sizeof *P->groups, nc * sizeof *P->groups);
    P->capgroups = nc;
  }
  P->groups[gid].name = name;
  P->groups[gid].closed = false;
  P->ngroups++;
  return gid;
}

static int find_group(const Parser *P, const char *name) {
  for (int g = 1; g < P->ngroups; g++) {
    if (P->groups[g].name && strcmp(P->groups[g].name, name) == 0) return g;
  }
  return -1;
}

static void note_refpos(Parser *P, int group, long pos) {
  for (size_t i = 0; i < P->nrefpos; i++) {
    if (P->refpos[i].group == group) return;
  }
  if (P->nrefpos == P->caprefpos) {
    size_t nc = P->caprefpos ? P->caprefpos * 2 : 4;
    P->refpos = agrow(P->arena, P->refpos, P->nrefpos * sizeof *P->refpos, nc * sizeof *P->refpos);
    P->caprefpos = nc;
  }
  P->refpos[P->nrefpos].group = group;
  P->refpos[P->nrefpos].pos = pos;
  P->nrefpos++;
}

/* Escape codes shared by escapes inside and outside sets. */
typedef struct Code {
  int kind;  /* 0 literal, 1 class (set item kind in `cls`), 2 position, 3 group reference */
  uint32_t c;
  int cls, at, group;
} Code;

static Code parse_escape(Parser *P, bool in_set) {
  size_t start = P->i;  /* at the backslash */
  if (P->i + 1 >= P->n) {
    P->i = P->n;
    fail_at(P, (long)P->n - 1, "bad escape (end of pattern)");
  }
  uint32_t c = P->p[P->i + 1];
  P->i += 2;
  Code r = {0, 0, 0, 0, 0};
#define ESC_LEN ((long)(P->i - start))
  switch (c) {
    case 'd': r.kind = 1; r.cls = SI_DIGIT; return r;
    case 'D': r.kind = 1; r.cls = SI_NDIGIT; return r;
    case 's': r.kind = 1; r.cls = SI_SPACE; return r;
    case 'S': r.kind = 1; r.cls = SI_NSPACE; return r;
    case 'w': r.kind = 1; r.cls = SI_WORD; return r;
    case 'W': r.kind = 1; r.cls = SI_NWORD; return r;
    case 'a': r.c = 7; return r;
    case 'f': r.c = 12; return r;
    case 'n': r.c = 10; return r;
    case 'r': r.c = 13; return r;
    case 't': r.c = 9; return r;
    case 'v': r.c = 11; return r;
    case '\\': r.c = '\\'; return r;
    case 'b':
      if (in_set) {
        r.c = 8;
        return r;
      }
      r.kind = 2;
      r.at = AT_WORDB;
      return r;
    case 'B':
    case 'A':
    case 'Z':
      if (!in_set) {
        r.kind = 2;
        r.at = c == 'B' ? AT_NWORDB : (c == 'A' ? AT_BOS : AT_EOS);
        return r;
      }
      break;
    case 'x':
    case 'u':
    case 'U': {
      if (c != 'x' && P->bytes) break;
      size_t want = c == 'x' ? 2 : (c == 'u' ? 4 : 8);
      uint32_t v = 0;
      size_t got = 0;
      while (got < want && P->i < P->n && is_hex(P->p[P->i])) {
        v = v * 16 + hexval(P->p[P->i]);
        P->i++;
        got++;
      }
      if (got != want) {
        char esc[16] = "\\";
        size_t l = 1;
        esc[l++] = (char)c;
        for (size_t k = 0; k < got; k++) esc[l++] = (char)P->p[start + 2 + k];
        esc[l] = 0;
        FAIL(P, ESC_LEN, "incomplete escape %s", esc);
      }
      if (v > 0x10ffff) {
        char esc[16] = "\\";
        size_t l = 1;
        esc[l++] = (char)c;
        for (size_t k = 0; k < got; k++) esc[l++] = (char)P->p[start + 2 + k];
        esc[l] = 0;
        FAIL(P, ESC_LEN, "bad escape %s", esc);
      }
      r.c = v;
      return r;
    }
    default: break;
  }
  if (c == '0' || (in_set && is_oct(c))) {
    uint32_t v = c - '0';
    size_t got = 0;
    while (got < 2 && P->i < P->n && is_oct(P->p[P->i])) {
      v = v * 8 + (P->p[P->i] - '0');
      P->i++;
      got++;
    }
    if (v > 0377) {
      char esc[8] = "";
      for (size_t k = start; k < P->i; k++) utf8_append(esc, sizeof esc, P->p[k]);
      FAIL(P, ESC_LEN, "octal escape value %s outside of range 0-0o377", esc);
    }
    r.c = v;
    return r;
  }
  if (is_digit_ascii(c) && !in_set) {
    /* octal escape or decimal group reference */
    char esc[8] = {(char)'\\', (char)c, 0};
    size_t l = 2;
    if (P->i < P->n && is_digit_ascii(P->p[P->i])) {
      uint32_t d = P->p[P->i++];
      esc[l++] = (char)d;
      if (is_oct(c) && is_oct(d) && P->i < P->n && is_oct(P->p[P->i])) {
        uint32_t e = P->p[P->i++];
        esc[l++] = (char)e;
        uint32_t v = ((c - '0') * 8 + (d - '0')) * 8 + (e - '0');
        if (v > 0377) FAIL(P, ESC_LEN, "octal escape value %s outside of range 0-0o377", esc);
        r.c = v;
        return r;
      }
    }
    int group = atoi(esc + 1);
    if (group < P->ngroups) {
      if (!P->groups[group].closed) FAIL(P, ESC_LEN, "cannot refer to an open group");
      r.kind = 3;
      r.group = group;
      return r;
    }
    FAIL(P, ESC_LEN - 1, "invalid group reference %d", group);
  }
  if (is_ascii_letter(c) || is_digit_ascii(c)) {
    char esc[8] = "\\";
    utf8_append(esc, sizeof esc, c);
    FAIL(P, ESC_LEN, "bad escape %s", esc);
  }
  r.c = c;
  return r;
#undef ESC_LEN
}

static Ast *parse_set(Parser *P) {
  size_t here = P->i - 1;  /* the '[' */
  Ast *a = ast_new(P, A_SET);
  Set *s = aalloc(P->arena, sizeof *s);
  a->set = s;
  s->neg = match_ch(P, '^');
  bool first = true;
  for (;;) {
    if (at_end(P)) FAIL(P, (long)P->i - (long)here, "unterminated character set");
    uint32_t this = P->p[P->i];
    size_t this_start = P->i;
    if (this == ']' && !first) {
      P->i++;
      break;
    }
    first = false;
    Code c1 = {0, 0, 0, 0, 0};
    if (this == '\\') {
      c1 = parse_escape(P, true);
    } else {
      P->i++;
      c1.c = this;
    }
    size_t this_len = P->i - this_start;
    if (peek_is(P, '-')) {
      P->i++;
      if (at_end(P)) FAIL(P, (long)P->i - (long)here, "unterminated character set");
      uint32_t that = P->p[P->i];
      size_t that_start = P->i;
      if (that == ']') {
        P->i++;
        if (c1.kind == 1) set_add(P->arena, s, c1.cls, 0, 0);
        else set_add(P->arena, s, SI_RANGE, c1.c, c1.c);
        set_add(P->arena, s, SI_RANGE, '-', '-');
        break;
      }
      Code c2 = {0, 0, 0, 0, 0};
      if (that == '\\') {
        c2 = parse_escape(P, true);
      } else {
        P->i++;
        c2.c = that;
      }
      size_t that_len = P->i - that_start;
      if (c1.kind != 0 || c2.kind != 0 || c2.c < c1.c) {
        char rng[40] = "";
        for (size_t k = this_start; k < this_start + this_len; k++) utf8_append(rng, sizeof rng, P->p[k]);
        utf8_append(rng, sizeof rng, '-');
        for (size_t k = that_start; k < that_start + that_len; k++) utf8_append(rng, sizeof rng, P->p[k]);
        FAIL(P, this_len + 1 + that_len, "bad character range %s", rng);
      }
      set_add(P->arena, s, SI_RANGE, c1.c, c2.c);
    } else if (c1.kind == 1) {
      set_add(P->arena, s, c1.cls, 0, 0);
    } else {
      set_add(P->arena, s, SI_RANGE, c1.c, c1.c);
    }
  }
  return a;
}

static const char *flag_chars = "iLmsxatu";

static int flag_value(uint32_t c) {
  switch (c) {
    case 'i': return RE_I;
    case 'L': return RE_L;
    case 'm': return RE_M;
    case 's': return RE_S;
    case 'x': return RE_X;
    case 'a': return RE_A;
    case 'u': return RE_U;
    case 't': return 1;  /* TEMPLATE: accepted and ignored */
    default: return 0;
  }
}

static bool is_flag_char(uint32_t c) { return c < 128 && c != 0 && strchr(flag_chars, (int)c) != NULL; }

#define TYPE_FLAGS (RE_A | RE_L | RE_U)

/* Parses inline flags after "(?". `c` is the first flag character (already consumed). Returns true for global flags
 * "(?i)", otherwise fills the add/del masks (the ':' has been consumed). */
static bool parse_flags(Parser *P, uint32_t c, int *add, int *del) {
  *add = 0;
  *del = 0;
  if (c != '-') {
    for (;;) {
      int flag = flag_value(c);
      if (!P->bytes && c == 'L') FAIL(P, 0, "bad inline flags: cannot use 'L' flag with a str pattern");
      if (P->bytes && c == 'u') FAIL(P, 0, "bad inline flags: cannot use 'u' flag with a bytes pattern");
      *add |= flag;
      if ((flag & TYPE_FLAGS) && (*add & TYPE_FLAGS) != flag) FAIL(P, 0, "bad inline flags: flags 'a', 'u' and 'L' are incompatible");
      if (at_end(P)) FAIL(P, 0, "missing -, : or )");
      c = P->p[P->i++];
      if (c == ')' || c == '-' || c == ':') break;
      if (!is_flag_char(c)) FAIL(P, 1, c < 128 && is_ascii_letter(c) ? "unknown flag" : "missing -, : or )");
    }
  }
  if (c == ')') {
    P->flags |= *add;
    return true;
  }
  if (c == '-') {
    if (at_end(P)) FAIL(P, 0, "missing flag");
    c = P->p[P->i++];
    if (!is_flag_char(c)) FAIL(P, 1, c >= 128 || is_ascii_letter(c) ? "unknown flag" : "missing flag");
    for (;;) {
      int flag = flag_value(c);
      if (flag & TYPE_FLAGS) FAIL(P, 0, "bad inline flags: cannot turn off flags 'a', 'u' and 'L'");
      *del |= flag;
      if (at_end(P)) FAIL(P, 0, "missing :");
      c = P->p[P->i++];
      if (c == ':') break;
      if (!is_flag_char(c)) FAIL(P, 1, c < 128 && is_ascii_letter(c) ? "unknown flag" : "missing :");
    }
  }
  if (*add & *del) FAIL(P, 1, "bad inline flags: flag turned on and off");
  return false;
}

static bool is_verbose_space(uint32_t c) { return c == ' ' || (c >= 9 && c <= 13); }

static Ast *parse_group(Parser *P, bool *continue_loop, Ast *seq, bool allow_global) {
  size_t start = P->i - 1;
  bool capture = true;
  bool atomic = false;
  char *name = NULL;
  size_t namelen = 0;
  int add_flags = 0, del_flags = 0;
  Ast *lookaround = NULL;
  *continue_loop = false;
  if (match_ch(P, '?')) {
    if (at_end(P)) fail_at(P, (long)P->i, "unexpected end of pattern");
    uint32_t ch = P->p[P->i++];
    if (ch == 'P') {
      if (match_ch(P, '<')) {
        const uint32_t *ns;
        name = get_until(P, '>', "group name", &namelen, &ns);
        if (!is_identifier(ns, namelen)) FAIL(P, namelen + 1, "bad character in group name '%s'", name);
      } else if (match_ch(P, '=')) {
        const uint32_t *ns;
        char *ref = get_until(P, ')', "group name", &namelen, &ns);
        if (!is_identifier(ns, namelen)) FAIL(P, namelen + 1, "bad character in group name '%s'", ref);
        int gid = find_group(P, ref);
        if (gid < 0) FAIL(P, namelen + 1, "unknown group name '%s'", ref);
        if (!P->groups[gid].closed) FAIL(P, namelen + 1, "cannot refer to an open group");
        Ast *br = ast_new(P, A_BACKREF);
        br->group = gid;
        kid_add(P, seq, br);
        *continue_loop = true;
        return NULL;
      } else {
        if (at_end(P)) fail_at(P, (long)P->i, "unexpected end of pattern");
        uint32_t c2 = P->p[P->i++];
        char tmp[8] = "";
        utf8_append(tmp, sizeof tmp, c2);
        FAIL(P, 2 + 1, "unknown extension ?P%s", tmp);
      }
    } else if (ch == ':') {
      capture = false;
    } else if (ch == '#') {
      for (;;) {
        if (at_end(P)) FAIL(P, (long)P->i - (long)start, "missing ), unterminated comment");
        if (P->p[P->i++] == ')') break;
      }
      *continue_loop = true;
      return NULL;
    } else if (ch == '=' || ch == '!' || ch == '<') {
      bool behind = false;
      if (ch == '<') {
        if (at_end(P)) fail_at(P, (long)P->i, "unexpected end of pattern");
        ch = P->p[P->i++];
        if (ch != '=' && ch != '!') {
          char tmp[8] = "";
          utf8_append(tmp, sizeof tmp, ch);
          FAIL(P, 1 + 2, "unknown extension ?<%s", tmp);
        }
        behind = true;
      }
      Ast *body = parse_sub(P, 1);
      if (!match_ch(P, ')')) FAIL(P, (long)P->i - (long)start, "missing ), unterminated subpattern");
      lookaround = ast_new(P, A_LOOK);
      lookaround->behind = behind;
      lookaround->neg = ch == '!';
      lookaround->a = body;
      kid_add(P, seq, lookaround);
      *continue_loop = true;
      return NULL;
    } else if (ch == '>') {
      capture = false;
      atomic = true;
    } else if (ch == '(') {
      const uint32_t *ns;
      char *cond = get_until(P, ')', "group name", &namelen, &ns);
      int condgroup;
      if (is_identifier(ns, namelen)) {
        condgroup = find_group(P, cond);
        if (condgroup < 0) FAIL(P, namelen + 1, "unknown group name '%s'", cond);
      } else {
        bool digits = true;
        for (size_t k = 0; k < namelen; k++) digits = digits && is_digit_ascii(ns[k]);
        if (!digits) FAIL(P, namelen + 1, "bad character in group name '%s'", cond);
        condgroup = namelen > 9 ? MAXGROUPS : atoi(cond);
        if (condgroup == 0) FAIL(P, namelen + 1, "bad group number");
        if (condgroup >= MAXGROUPS) FAIL(P, namelen + 1, "invalid group reference %d", condgroup);
        note_refpos(P, condgroup, (long)P->i - (long)namelen - 1);
      }
      Ast *cnd = ast_new(P, A_COND);
      cnd->group = condgroup;
      cnd->a = parse_sub(P, -1);  /* one branch only: stops at '|' */
      if (match_ch(P, '|')) {
        cnd->b = parse_sub(P, -1);
        if (peek_is(P, '|')) fail_at(P, (long)P->i, "conditional backref with more than two branches");
      }
      if (!match_ch(P, ')')) FAIL(P, (long)P->i - (long)start, "missing ), unterminated subpattern");
      kid_add(P, seq, cnd);
      *continue_loop = true;
      return NULL;
    } else if (is_flag_char(ch) || ch == '-') {
      if (parse_flags(P, ch, &add_flags, &del_flags)) {
        if (!allow_global || seq->nkids != 0) FAIL(P, (long)P->i - (long)start, "global flags not at the start of the expression");
        *continue_loop = true;
        return NULL;
      }
      capture = false;
    } else {
      char tmp[8] = "";
      utf8_append(tmp, sizeof tmp, ch);
      FAIL(P, 1 + 1, "unknown extension ?%s", tmp);
    }
  }
  int gid = 0;
  if (capture) gid = open_group(P, name, namelen);
  int saved = P->flags;
  if (add_flags || del_flags) {
    P->flags = (P->flags | add_flags) & ~del_flags;
  }
  Ast *body = parse_sub(P, 1);
  P->flags = saved;
  if (!match_ch(P, ')')) FAIL(P, (long)P->i - (long)start, "missing ), unterminated subpattern");
  Ast *g;
  if (capture) {
    P->groups[gid].closed = true;
    g = ast_new(P, A_GROUP);
    g->group = gid;
    g->a = body;
  } else if (atomic) {
    g = ast_new(P, A_ATOMIC);
    g->a = body;
  } else {
    g = body;  /* a quantifier after the group repeats the whole body */
  }
  return g;
}

static Ast *parse_seq(Parser *P, bool allow_global) {
  Ast *seq = ast_new(P, A_CAT);
  while (!at_end(P)) {
    uint32_t this = P->p[P->i];
    if (this == '|' || this == ')') break;
    P->i++;
    if (P->flags & RE_X) {
      if (is_verbose_space(this)) continue;
      if (this == '#') {
        while (!at_end(P)) {
          uint32_t d = P->p[P->i++];
          if (d == '\n') break;
        }
        continue;
      }
    }
    if (this == '\\') {
      P->i--;
      Code code = parse_escape(P, false);
      Ast *a;
      if (code.kind == 0) {
        a = ast_new(P, A_CHAR);
        a->c = code.c;
      } else if (code.kind == 1) {
        a = ast_new(P, A_SET);
        a->set = aalloc(P->arena, sizeof(Set));
        set_add(P->arena, a->set, code.cls, 0, 0);
      } else if (code.kind == 2) {
        a = ast_new(P, A_AT);
        a->at = code.at;
      } else {
        a = ast_new(P, A_BACKREF);
        a->group = code.group;
      }
      kid_add(P, seq, a);
      continue;
    }
    if (!(this == '.' || this == '[' || this == '{' || this == '(' || this == '*' || this == '+' || this == '?' || this == '^' ||
          this == '$')) {
      Ast *a = ast_new(P, A_CHAR);
      a->c = this;
      kid_add(P, seq, a);
      continue;
    }
    if (this == '[') {
      kid_add(P, seq, parse_set(P));
    } else if (this == '*' || this == '+' || this == '?' || this == '{') {
      size_t here = P->i;
      long min, max;
      if (this == '?') {
        min = 0;
        max = 1;
      } else if (this == '*') {
        min = 0;
        max = MAXREPEAT;
      } else if (this == '+') {
        min = 1;
        max = MAXREPEAT;
      } else {
        if (peek_is(P, '}')) {
          Ast *a = ast_new(P, A_CHAR);
          a->c = '{';
          kid_add(P, seq, a);
          continue;
        }
        min = 0;
        max = MAXREPEAT;
        size_t lo_b = P->i, lo_e, hi_b, hi_e;
        while (!at_end(P) && is_digit_ascii(P->p[P->i])) P->i++;
        lo_e = P->i;
        if (match_ch(P, ',')) {
          hi_b = P->i;
          while (!at_end(P) && is_digit_ascii(P->p[P->i])) P->i++;
          hi_e = P->i;
        } else {
          hi_b = lo_b;
          hi_e = lo_e;
        }
        if (!match_ch(P, '}')) {
          Ast *a = ast_new(P, A_CHAR);
          a->c = '{';
          kid_add(P, seq, a);
          P->i = here;
          continue;
        }
        if (lo_e > lo_b) {
          if (lo_e - lo_b > 10) {
            P->err->overflow = true;
            fail_at(P, -1, "the repetition number is too large");
          }
          min = 0;
          for (size_t k = lo_b; k < lo_e; k++) min = min * 10 + (long)(P->p[k] - '0');
          if (min >= MAXREPEAT) {
            P->err->overflow = true;
            fail_at(P, -1, "the repetition number is too large");
          }
        }
        if (hi_e > hi_b) {
          if (hi_e - hi_b > 10) {
            P->err->overflow = true;
            fail_at(P, -1, "the repetition number is too large");
          }
          max = 0;
          for (size_t k = hi_b; k < hi_e; k++) max = max * 10 + (long)(P->p[k] - '0');
          if (max >= MAXREPEAT) {
            P->err->overflow = true;
            fail_at(P, -1, "the repetition number is too large");
          }
          if (max < min) FAIL(P, (long)P->i - (long)here, "min repeat greater than max repeat");
        }
      }
      Ast *item = seq->nkids ? seq->kids[seq->nkids - 1] : NULL;
      if (!item || item->kind == A_AT) FAIL(P, (long)P->i - (long)here + 1, "nothing to repeat");
      if (item->kind == A_REP) FAIL(P, (long)P->i - (long)here + 1, "multiple repeat");
      Ast *rep = ast_new(P, A_REP);
      rep->min = min;
      rep->max = max;
      rep->mode = REP_GREEDY;
      if (match_ch(P, '?')) rep->mode = REP_LAZY;
      else if (match_ch(P, '+')) rep->mode = REP_POSSESSIVE;
      rep->a = item;
      seq->kids[seq->nkids - 1] = rep;
    } else if (this == '.') {
      kid_add(P, seq, ast_new(P, A_ANY));
    } else if (this == '(') {
      bool cont;
      Ast *g = parse_group(P, &cont, seq, allow_global);
      if (cont) continue;
      kid_add(P, seq, g);
    } else if (this == '^') {
      Ast *a = ast_new(P, A_AT);
      a->at = (P->flags & RE_M) ? AT_BOL : AT_BOS;
      kid_add(P, seq, a);
    } else {  /* '$' */
      Ast *a = ast_new(P, A_AT);
      a->at = (P->flags & RE_M) ? AT_EOL : AT_END;
      kid_add(P, seq, a);
    }
  }
  return seq;
}

/* nested: 0 top level, 1 inside a group, -1 inside a conditional (a single branch, '|' ends it) */
static Ast *parse_sub(Parser *P, int nested) {
  Ast *first = parse_seq(P, nested == 0);
  if (nested < 0 || !peek_is(P, '|')) return first;
  Ast *alt = ast_new(P, A_ALT);
  kid_add(P, alt, first);
  while (match_ch(P, '|')) kid_add(P, alt, parse_seq(P, false));
  return alt;
}

/* ---------- program ---------- */

enum {
  OP_CHAR, OP_ANY, OP_SET, OP_AT, OP_OPEN, OP_CLOSE, OP_ALT, OP_REP_SIMPLE, OP_REP, OP_REP_END, OP_BACKREF, OP_LOOK, OP_ATOMIC,
  OP_COND, OP_SUCCEED, OP_ACCEPT
};

typedef struct Node Node;
struct Node {
  uint8_t op;
  bool icase, ascii, dotall, behind, neg;
  int at, group, mode, id;
  uint32_t c;
  long min, max;
  Set *set;
  Node *next, *body, *alt2, *unit, *rep;
  Node **branches;
  size_t nb;
  size_t width;
};

struct Regex {
  Arena arena;
  Node *start;
  int ngroups;  /* excluding group 0 */
  int flags;
  GroupInfo *groups;
  int nrep;
  bool gen_failed;
  ReError *err;
  bool first_literal;
  uint32_t first_char;
};

static Node *node_new(Regex *R, int op) {
  Node *n = aalloc(&R->arena, sizeof *n);
  n->op = (uint8_t)op;
  return n;
}

static bool single_char(const Ast *a) { return a->kind == A_CHAR || a->kind == A_ANY || a->kind == A_SET; }

static const Ast *unwrap(const Ast *a) {
  while (a->kind == A_CAT && a->nkids == 1) a = a->kids[0];
  return a;
}

/* Width of a node in characters, or -1 when it varies (look-behind needs a fixed width). */
static long ast_width(const Ast *a) {
  switch (a->kind) {
    case A_EMPTY: case A_AT: case A_LOOK: return 0;
    case A_CHAR: case A_ANY: case A_SET: return 1;
    case A_CAT: {
      long t = 0;
      for (size_t i = 0; i < a->nkids; i++) {
        long w = ast_width(a->kids[i]);
        if (w < 0) return -1;
        t += w;
      }
      return t;
    }
    case A_ALT: {
      long w0 = -2;
      for (size_t i = 0; i < a->nkids; i++) {
        long w = ast_width(a->kids[i]);
        if (w < 0 || (w0 != -2 && w != w0)) return -1;
        w0 = w;
      }
      return w0 < 0 ? 0 : w0;
    }
    case A_REP: {
      long w = ast_width(a->a);
      if (w < 0 || a->min != a->max) return -1;
      return w * a->min;
    }
    case A_GROUP: case A_ATOMIC: return ast_width(a->a);
    default: return -1;
  }
}

static Node *gen(Regex *R, const Ast *a, Node *next);

static Node *gen_rep_general(Regex *R, const Ast *a, const Ast *ch, int mode, Node *next) {
  Node *rep = node_new(R, OP_REP);
  Node *end = node_new(R, OP_REP_END);
  rep->id = R->nrep++;
  rep->min = a->min;
  rep->max = a->max;
  rep->mode = mode;
  end->rep = rep;
  rep->body = gen(R, ch, end);
  rep->next = next;
  return rep;
}

static Node *gen(Regex *R, const Ast *a, Node *next) {
  bool icase = (a->flags & RE_I) != 0, ascii = (a->flags & RE_A) != 0;
  switch (a->kind) {
    case A_EMPTY: return next;
    case A_CHAR: {
      Node *n = node_new(R, OP_CHAR);
      n->c = a->c;
      n->icase = icase;
      n->ascii = ascii;
      n->next = next;
      return n;
    }
    case A_ANY: {
      Node *n = node_new(R, OP_ANY);
      n->dotall = (a->flags & RE_S) != 0;
      n->next = next;
      return n;
    }
    case A_SET: {
      Node *n = node_new(R, OP_SET);
      n->set = a->set;
      n->icase = icase;
      n->ascii = ascii;
      n->next = next;
      return n;
    }
    case A_AT: {
      Node *n = node_new(R, OP_AT);
      n->at = a->at;
      n->ascii = ascii;
      n->next = next;
      return n;
    }
    case A_GROUP: {
      Node *open = node_new(R, OP_OPEN), *close = node_new(R, OP_CLOSE);
      open->group = close->group = a->group;
      close->next = next;
      open->next = gen(R, a->a, close);
      return open;
    }
    case A_CAT: {
      Node *n = next;
      for (size_t i = a->nkids; i-- > 0;) n = gen(R, a->kids[i], n);
      return n;
    }
    case A_ALT: {
      Node *n = node_new(R, OP_ALT);
      n->nb = a->nkids;
      n->branches = aalloc(&R->arena, a->nkids * sizeof *n->branches);
      for (size_t i = 0; i < a->nkids; i++) n->branches[i] = gen(R, a->kids[i], next);
      return n;
    }
    case A_REP: {
      const Ast *ch = unwrap(a->a);
      if (a->max == 0) return next;
      if (single_char(ch)) {
        Node *n = node_new(R, OP_REP_SIMPLE);
        n->unit = gen(R, ch, NULL);
        n->min = a->min;
        n->max = a->max;
        n->mode = a->mode;
        n->next = next;
        return n;
      }
      if (a->mode == REP_POSSESSIVE) {
        Node *at = node_new(R, OP_ATOMIC);
        Node *succ = node_new(R, OP_SUCCEED);
        at->body = gen_rep_general(R, a, ch, REP_GREEDY, succ);
        at->next = next;
        return at;
      }
      return gen_rep_general(R, a, ch, a->mode, next);
    }
    case A_BACKREF: {
      Node *n = node_new(R, OP_BACKREF);
      n->group = a->group;
      n->icase = icase;
      n->ascii = ascii;
      n->next = next;
      return n;
    }
    case A_LOOK: {
      Node *n = node_new(R, OP_LOOK);
      n->behind = a->behind;
      n->neg = a->neg;
      if (a->behind) {
        long w = ast_width(a->a);
        if (w < 0) {
          snprintf(R->err->msg, sizeof R->err->msg, "look-behind requires fixed-width pattern");
          R->err->pos = -1;
          R->gen_failed = true;
          return next;
        }
        n->width = (size_t)w;
      }
      n->body = gen(R, a->a, node_new(R, OP_SUCCEED));
      n->next = next;
      return n;
    }
    case A_ATOMIC: {
      Node *n = node_new(R, OP_ATOMIC);
      n->body = gen(R, a->a, node_new(R, OP_SUCCEED));
      n->next = next;
      return n;
    }
    case A_COND: {
      Node *n = node_new(R, OP_COND);
      n->group = a->group;
      n->body = gen(R, a->a, next);
      n->alt2 = a->b ? gen(R, a->b, next) : next;
      return n;
    }
    default: return next;
  }
}

/* ---------- compile ---------- */

Regex *re_compile(const uint32_t *pat, size_t n, int flags, bool is_bytes, ReError *err) {
  Regex *R0 = calloc(1, sizeof *R0);
  if (!R0) abort();
  err->pos = -1;
  err->overflow = false;
  err->msg[0] = 0;
  Parser P;
  memset(&P, 0, sizeof P);
  P.R = R0;
  P.arena = &R0->arena;
  P.p = pat;
  P.n = n;
  P.bytes = is_bytes;
  P.err = err;
  P.flags = flags;
  if (!is_bytes && !(flags & (RE_A | RE_L))) P.flags |= RE_U;
  P.ngroups = 1;
  P.groups = aalloc(&R0->arena, 8 * sizeof *P.groups);
  P.capgroups = 8;
  P.groups[0].closed = true;
  if (setjmp(P.jb)) {
    arena_free(&P.R->arena);
    free(P.R);
    return NULL;
  }
  Regex *R = P.R;
  Ast *root = parse_sub(&P, 0);
  if (!at_end(&P)) fail_at(&P, (long)P.i, "unbalanced parenthesis");
  for (size_t i = 0; i < P.nrefpos; i++) {
    if (P.refpos[i].group >= P.ngroups) fail_at(&P, P.refpos[i].pos, "invalid group reference %d", P.refpos[i].group);
  }
  R->err = err;
  R->flags = P.flags;
  R->ngroups = P.ngroups - 1;
  R->groups = P.groups;
  Node *accept = node_new(R, OP_ACCEPT);
  R->start = gen(R, root, accept);
  if (R->gen_failed) {
    arena_free(&R->arena);
    free(R);
    return NULL;
  }
  R->err = NULL;
  if (R->start->op == OP_CHAR && !R->start->icase) {
    R->first_literal = true;
    R->first_char = R->start->c;
  }
  return R;
}

void re_free(Regex *re) {
  if (!re) return;
  arena_free(&re->arena);
  free(re);
}

int re_flags(const Regex *re) { return re->flags; }
int re_groups(const Regex *re) { return re->ngroups; }
const char *re_group_name(const Regex *re, int idx) { return idx >= 1 && idx <= re->ngroups ? re->groups[idx].name : NULL; }

/* ---------- matcher ---------- */

#define STACK_BUDGET ((size_t)3 << 20)

typedef struct Ctx {
  const Regex *re;
  const uint32_t *s;
  size_t n;
  long *caps;
  long *tmp;
  long *cnt, *last;
  bool fullmatch, must_advance;
  size_t mstart, end, subend;
  int lastindex;
  uintptr_t base;
  bool overflow;
} Ctx;

static bool unit_match(const Node *u, uint32_t ch) {
  switch (u->op) {
    case OP_CHAR: return char_eq(ch, u->c, u->icase, u->ascii);
    case OP_ANY: return u->dotall || ch != '\n';
    default: return set_match(u->set, ch, u->icase, u->ascii);
  }
}

static bool word_at(const Ctx *c, size_t pos, bool ascii) { return pos < c->n && is_word_cp(c->s[pos], ascii); }

static bool at_match(const Ctx *c, const Node *n, size_t pos) {
  switch (n->at) {
    case AT_BOL: return pos == 0 || c->s[pos - 1] == '\n';
    case AT_EOL: return pos == c->n || c->s[pos] == '\n';
    case AT_BOS: return pos == 0;
    case AT_EOS: return pos == c->n;
    case AT_END: return pos == c->n || (pos + 1 == c->n && c->s[pos] == '\n');
    case AT_WORDB: case AT_NWORDB: {
      bool before = pos > 0 && is_word_cp(c->s[pos - 1], n->ascii), after = word_at(c, pos, n->ascii);
      return (before != after) == (n->at == AT_WORDB);
    }
    default: return false;
  }
}

static int run(Ctx *c, const Node *n, size_t pos);

static int rep_step(Ctx *c, const Node *rep, size_t pos) {
  int id = rep->id;
  long count = c->cnt[id];
  if (count < rep->min) {
    long old = c->last[id];
    c->cnt[id] = count + 1;
    c->last[id] = (long)pos;
    int r = run(c, rep->body, pos);
    c->cnt[id] = count;
    c->last[id] = old;
    return r;
  }
  bool can_iter = count < rep->max && c->last[id] != (long)pos;
  if (rep->mode == REP_LAZY) {
    int r = run(c, rep->next, pos);
    if (r) return r;
  }
  if (can_iter) {
    long old = c->last[id];
    c->cnt[id] = count + 1;
    c->last[id] = (long)pos;
    int r = run(c, rep->body, pos);
    c->cnt[id] = count;
    c->last[id] = old;
    if (r) return r;
  }
  if (rep->mode != REP_LAZY) return run(c, rep->next, pos);
  return 0;
}

static long *snapshot(const Ctx *c) {
  size_t m = 2 * (size_t)(c->re->ngroups + 1);
  long *snap = malloc((m + 1) * sizeof *snap);
  if (!snap) abort();
  memcpy(snap, c->caps, m * sizeof *snap);
  snap[m] = c->lastindex;
  return snap;
}

static void restore(Ctx *c, long *snap) {
  size_t m = 2 * (size_t)(c->re->ngroups + 1);
  memcpy(c->caps, snap, m * sizeof *snap);
  c->lastindex = (int)snap[m];
  free(snap);
}

static int run(Ctx *c, const Node *n, size_t pos) {
  char probe;
  uintptr_t here = (uintptr_t)&probe;
  if ((here > c->base ? here - c->base : c->base - here) > STACK_BUDGET) {
    c->overflow = true;
    return -1;
  }
  for (;;) {
    switch (n->op) {
      case OP_CHAR:
        if (pos < c->n && char_eq(c->s[pos], n->c, n->icase, n->ascii)) {
          pos++;
          n = n->next;
          continue;
        }
        return 0;
      case OP_ANY:
        if (pos < c->n && (n->dotall || c->s[pos] != '\n')) {
          pos++;
          n = n->next;
          continue;
        }
        return 0;
      case OP_SET:
        if (pos < c->n && set_match(n->set, c->s[pos], n->icase, n->ascii)) {
          pos++;
          n = n->next;
          continue;
        }
        return 0;
      case OP_AT:
        if (!at_match(c, n, pos)) return 0;
        n = n->next;
        continue;
      case OP_OPEN: {
        long old = c->tmp[n->group];
        c->tmp[n->group] = (long)pos;
        int r = run(c, n->next, pos);
        if (!r) c->tmp[n->group] = old;
        return r;
      }
      case OP_CLOSE: {
        int g = n->group;
        long o0 = c->caps[2 * g], o1 = c->caps[2 * g + 1];
        int ol = c->lastindex;
        c->caps[2 * g] = c->tmp[g];
        c->caps[2 * g + 1] = (long)pos;
        c->lastindex = g;
        int r = run(c, n->next, pos);
        if (!r) {
          c->caps[2 * g] = o0;
          c->caps[2 * g + 1] = o1;
          c->lastindex = ol;
        }
        return r;
      }
      case OP_ALT:
        for (size_t i = 0; i + 1 < n->nb; i++) {
          int r = run(c, n->branches[i], pos);
          if (r) return r;
        }
        n = n->branches[n->nb - 1];
        continue;
      case OP_REP_SIMPLE: {
        const Node *u = n->unit;
        size_t maxc = n->max >= (long)0xffffffffL ? (size_t)-1 : (size_t)n->max, minc = (size_t)n->min;
        if (n->mode == REP_LAZY) {
          size_t k = 0;
          while (k < minc) {
            if (pos + k >= c->n || !unit_match(u, c->s[pos + k])) return 0;
            k++;
          }
          for (;;) {
            int r = run(c, n->next, pos + k);
            if (r) return r;
            if (k < maxc && pos + k < c->n && unit_match(u, c->s[pos + k])) k++;
            else return 0;
          }
        }
        size_t i = 0;
        while (i < maxc && pos + i < c->n && unit_match(u, c->s[pos + i])) i++;
        if (i < minc) return 0;
        if (n->mode == REP_POSSESSIVE) {
          pos += i;
          n = n->next;
          continue;
        }
        const Node *nx = n->next;
        bool lit = nx->op == OP_CHAR && !nx->icase;
        for (size_t k = i;; k--) {
          if (!lit || (pos + k < c->n && c->s[pos + k] == nx->c)) {
            int r = run(c, nx, pos + k);
            if (r) return r;
          }
          if (k == minc) break;
        }
        return 0;
      }
      case OP_REP: {
        int id = n->id;
        long oc = c->cnt[id], ol = c->last[id];
        c->cnt[id] = 0;
        c->last[id] = -1;
        int r = rep_step(c, n, pos);
        c->cnt[id] = oc;
        c->last[id] = ol;
        return r;
      }
      case OP_REP_END: return rep_step(c, n->rep, pos);
      case OP_BACKREF: {
        long s = c->caps[2 * n->group], e = c->caps[2 * n->group + 1];
        if (e < 0) return 0;
        size_t len = (size_t)(e - s);
        if (pos + len > c->n) return 0;
        for (size_t k = 0; k < len; k++) {
          if (!char_eq(c->s[pos + k], c->s[(size_t)s + k], n->icase, n->ascii)) return 0;
        }
        pos += len;
        n = n->next;
        continue;
      }
      case OP_LOOK: {
        long *snap = snapshot(c);
        int r;
        if (n->behind) r = pos < n->width ? 0 : run(c, n->body, pos - n->width);
        else r = run(c, n->body, pos);
        if (r < 0) {
          free(snap);
          return -1;
        }
        if (n->neg) {
          restore(c, snap);
          if (r) return 0;
          n = n->next;
          continue;
        }
        if (!r) {
          restore(c, snap);
          return 0;
        }
        r = run(c, n->next, pos);
        if (r == 1) free(snap);
        else restore(c, snap);
        return r;
      }
      case OP_ATOMIC: {
        long *snap = snapshot(c);
        int r = run(c, n->body, pos);
        if (r <= 0) {
          if (r == 0) restore(c, snap);
          else free(snap);
          return r;
        }
        r = run(c, n->next, c->subend);
        if (r == 1) free(snap);
        else restore(c, snap);
        return r;
      }
      case OP_COND:
        n = c->caps[2 * n->group + 1] >= 0 ? n->body : n->alt2;
        continue;
      case OP_SUCCEED:
        c->subend = pos;
        return 1;
      case OP_ACCEPT:
        if (c->fullmatch && pos != c->n) return 0;
        if (c->must_advance && pos == c->mstart) return 0;
        c->end = pos;
        return 1;
      default: return 0;
    }
  }
}

int re_exec(const Regex *re, const uint32_t *s, size_t pos, size_t endpos, int mode, bool must_advance, long *caps,
            int *lastindex) {
  int ng = re->ngroups;
  size_t ncap = 2 * (size_t)(ng + 1);
  Ctx c;
  memset(&c, 0, sizeof c);
  char local;
  c.re = re;
  c.s = s;
  c.n = endpos;
  c.caps = caps;
  c.tmp = calloc((size_t)ng + 1, sizeof *c.tmp);
  c.cnt = calloc((size_t)re->nrep + 1, sizeof *c.cnt);
  c.last = calloc((size_t)re->nrep + 1, sizeof *c.last);
  if (!c.tmp || !c.cnt || !c.last) abort();
  c.fullmatch = mode == RE_FULLMATCH;
  c.base = (uintptr_t)&local;
  c.mstart = pos;
  int result = 0;
  for (size_t start = pos; start <= endpos; start++) {
    if (mode == RE_SEARCH && re->first_literal) {
      while (start < endpos && s[start] != re->first_char) start++;
      if (start >= endpos) break;
    }
    for (size_t i = 0; i < ncap; i++) caps[i] = -1;
    c.lastindex = -1;
    c.must_advance = must_advance && start == pos;
    int r = run(&c, re->start, start);
    if (r < 0) {
      result = -1;
      break;
    }
    if (r) {
      caps[0] = (long)start;
      caps[1] = (long)c.end;
      *lastindex = c.lastindex;
      result = 1;
      break;
    }
    if (mode != RE_SEARCH) break;
  }
  free(c.tmp);
  free(c.cnt);
  free(c.last);
  return result;
}
