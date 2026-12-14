/* lexer.c - tokenizer for Cpy2 source text; see lexer.h. */
#include "lexer.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_INDENT 100
#define MAX_BRACKETS 200
#define SMALL_NUMBER 64

typedef struct Bracket {
  char ch;
  int line;
  int col;
} Bracket;

typedef struct Lexer {
  Arena *arena;
  TokenVec *out;
  const char *p;           /* next unread byte */
  const char *line_start;  /* first byte of the current line */
  int line;
  int first_line;
  int col_base;            /* column offset of the first line (sub-lexers for f-string fields) */
  bool joined;             /* behave as if inside brackets */
  bool failed;
  bool at_line_start;
  int nindent;
  int indents[MAX_INDENT];
  int depth;               /* open brackets */
  Bracket brackets[MAX_BRACKETS];
} Lexer;

/* ---------- UTF-8 ---------- */

static bool is_cont(unsigned char c) { return (c & 0xC0) == 0x80; }

size_t utf8_seq_len(const char *str) {
  const unsigned char *s = (const unsigned char *)str;
  if (s[0] < 0x80) return 1;
  if (s[0] >= 0xC2 && s[0] <= 0xDF) return is_cont(s[1]) ? 2 : 0;
  if (s[0] >= 0xE0 && s[0] <= 0xEF) {
    unsigned char lo = s[0] == 0xE0 ? 0xA0 : 0x80;
    unsigned char hi = s[0] == 0xED ? 0x9F : 0xBF;
    return (s[1] >= lo && s[1] <= hi && is_cont(s[2])) ? 3 : 0;
  }
  if (s[0] >= 0xF0 && s[0] <= 0xF4) {
    unsigned char lo = s[0] == 0xF0 ? 0x90 : 0x80;
    unsigned char hi = s[0] == 0xF4 ? 0x8F : 0xBF;
    return (s[1] >= lo && s[1] <= hi && is_cont(s[2]) && is_cont(s[3])) ? 4 : 0;
  }
  return 0;
}

uint32_t utf8_codepoint(const char *str, size_t len) {
  const unsigned char *s = (const unsigned char *)str;
  if (len == 1) return s[0];
  if (len == 2) return ((uint32_t)(s[0] & 0x1F) << 6) | (uint32_t)(s[1] & 0x3F);
  if (len == 3) {
    return ((uint32_t)(s[0] & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (uint32_t)(s[2] & 0x3F);
  }
  return ((uint32_t)(s[0] & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) |
         ((uint32_t)(s[2] & 0x3F) << 6) | (uint32_t)(s[3] & 0x3F);
}

size_t utf8_encode(uint32_t cp, char *out) {
  if (cp < 0x80) {
    out[0] = (char)cp;
    return 1;
  }
  if (cp < 0x800) {
    out[0] = (char)(0xC0 | (cp >> 6));
    out[1] = (char)(0x80 | (cp & 0x3F));
    return 2;
  }
  if (cp < 0x10000) {
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
  }
  out[0] = (char)(0xF0 | (cp >> 18));
  out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
  out[3] = (char)(0x80 | (cp & 0x3F));
  return 4;
}

bool utf8_valid(const char *s, size_t *bad_offset) {
  const char *p = s;
  while (*p) {
    size_t n = utf8_seq_len(p);
    if (n == 0) {
      *bad_offset = (size_t)(p - s);
      return false;
    }
    p += n;
  }
  return true;
}

/* Approximation of XID_Continue for non-ASCII code points: everything except the common
 * punctuation, symbol, emoji and private-use blocks. */
static bool is_ident_cp(uint32_t cp) {
  static const uint32_t excluded[][2] = {
    {0x80, 0xA9}, {0xAB, 0xB4}, {0xB6, 0xB6}, {0xB8, 0xB9}, {0xBB, 0xBF}, {0xD7, 0xD7}, {0xF7, 0xF7},
    {0x2000, 0x206F}, {0x20A0, 0x20CF}, {0x2190, 0x2BFF}, {0x3000, 0x3004}, {0x3008, 0x3020},
    {0xE000, 0xF8FF}, {0xFE10, 0xFE1F}, {0xFE30, 0xFE4F}, {0xFF01, 0xFF0F}, {0xFF1A, 0xFF20},
    {0xFF3B, 0xFF3E}, {0xFF40, 0xFF40}, {0xFF5B, 0xFF65}, {0xFFF0, 0xFFFF}, {0x1F000, 0x1FAFF}
  };
  for (size_t i = 0; i < sizeof excluded / sizeof excluded[0]; i++) {
    if (cp >= excluded[i][0] && cp <= excluded[i][1]) return false;
  }
  return true;
}

static bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }

/* ---------- token vector ---------- */

void tokenvec_free(TokenVec *tv) {
  free(tv->v);
  tv->v = NULL;
  tv->n = 0;
  tv->cap = 0;
}

static Token *tokenvec_push(TokenVec *tv) {
  if (tv->n == tv->cap) {
    size_t cap = tv->cap ? tv->cap * 2 : 256;
    Token *nv = realloc(tv->v, cap * sizeof *nv);
    if (!nv) {
      fputs("cpy2: out of memory\n", stderr);
      abort();
    }
    tv->v = nv;
    tv->cap = cap;
  }
  Token *t = &tv->v[tv->n++];
  memset(t, 0, sizeof *t);
  return t;
}

/* ---------- lexer helpers ---------- */

static int lx_col(const Lexer *lx, const char *at) {
  int c = (int)(at - lx->line_start);
  return lx->line == lx->first_line ? c + lx->col_base : c;
}

static Token *lx_emit_at(Lexer *lx, TokKind kind, const char *start, int line, int col) {
  Token *t = tokenvec_push(lx->out);
  t->kind = kind;
  t->line = line;
  t->col = col;
  t->start = start;
  t->len = (size_t)(lx->p - start);
  return t;
}

static Token *lx_emit(Lexer *lx, TokKind kind, const char *start) {
  return lx_emit_at(lx, kind, start, lx->line, lx_col(lx, start));
}

static void lx_fail(Lexer *lx, const char *kind, int line, int col, const char *fmt, ...) {
  char *msg = arena_alloc(lx->arena, 160);
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, 160, fmt, ap);
  va_end(ap);
  Token *t = lx_emit_at(lx, TK_ERROR, lx->p, line, col);
  t->u.err.msg = msg;
  t->u.err.kind = kind;
  lx->failed = true;
}

static void lx_syntax_error(Lexer *lx, const char *at, const char *msg) {
  lx_fail(lx, "SyntaxError", lx->line, lx_col(lx, at), "%s", msg);
}

/* Consumes one line terminator (LF, CRLF or CR) at lx->p. */
static void lx_newline(Lexer *lx) {
  if (lx->p[0] == '\r' && lx->p[1] == '\n') lx->p++;
  lx->p++;
  lx->line++;
  lx->line_start = lx->p;
}

static bool at_newline(const char *p) { return *p == '\n' || *p == '\r'; }

/* ---------- indentation ---------- */

static void lx_dedent_to(Lexer *lx, int width, const char *at) {
  int col = lx_col(lx, at);
  while (lx->nindent > 0 && width < lx->indents[lx->nindent - 1]) {
    lx->nindent--;
    lx->p = at;
    lx_emit_at(lx, TK_DEDENT, at, lx->line, col)->len = 0;
  }
  int top = lx->nindent > 0 ? lx->indents[lx->nindent - 1] : 0;
  if (width != top) lx_fail(lx, "IndentationError", lx->line, col, "unindent does not match any outer indentation level");
}

static void lx_indent_to(Lexer *lx, int width, const char *at) {
  int top = lx->nindent > 0 ? lx->indents[lx->nindent - 1] : 0;
  if (width > top) {
    if (lx->nindent >= MAX_INDENT) {
      lx_fail(lx, "IndentationError", lx->line, lx_col(lx, at), "too many levels of indentation");
      return;
    }
    lx->indents[lx->nindent++] = width;
    lx->p = at;
    lx_emit(lx, TK_INDENT, at)->len = 0;
  } else if (width < top) {
    lx_dedent_to(lx, width, at);
  }
}

/* Processes the leading whitespace of a logical line; skips blank and comment-only lines. */
static void lex_line_start(Lexer *lx) {
  for (;;) {
    const char *q = lx->p;
    int width = 0;
    const char *tab = NULL;
    while (*q == ' ' || *q == '\t' || *q == '\f') {
      if (*q == ' ') width++;
      if (*q == '\t' && !tab) tab = q;
      q++;
    }
    if (*q == '#') {
      while (*q && !at_newline(q)) q++;
    }
    if (at_newline(q)) {
      lx->p = q;
      lx_newline(lx);
      continue;
    }
    if (*q == '\0') {
      lx->p = q;
      return;
    }
    if (tab) {
      lx->p = q;
      lx_syntax_error(lx, tab, "tabs are not allowed in indentation");
      return;
    }
    lx->at_line_start = false;
    lx_indent_to(lx, width, q);
    lx->p = q;
    return;
  }
}

/* ---------- numbers ---------- */

static bool digit_ok(char c, int radix) {
  if (radix == 16) return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
  if (radix == 8) return c >= '0' && c <= '7';
  if (radix == 2) return c == '0' || c == '1';
  return is_digit(c);
}

static int digit_value(char c) {
  if (is_digit(c)) return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return c - 'A' + 10;
}

/* Scans digits and single underscores between digits; sets *bad on a misplaced underscore. */
static const char *scan_digits(const char *q, int radix, bool *bad) {
  while (digit_ok(*q, radix) || *q == '_') {
    if (*q == '_' && !digit_ok(q[1], radix)) {
      *bad = true;
      return q;
    }
    q++;
  }
  return q;
}

static bool is_ident_start_byte(const char *q) {
  return is_alpha(*q) || is_digit(*q) || (unsigned char)*q >= 0x80;
}

/* Converts the digits [q, end) in `radix` to decimal text (used for ints beyond int64). */
static const char *radix_to_decimal(Arena *arena, const char *q, const char *end, int radix) {
  size_t ndigits = (size_t)(end - q);
  size_t cap = ndigits / 4 + 4;
  uint32_t *limbs = arena_alloc(arena, cap * sizeof *limbs);  /* base 10^9, little endian */
  size_t used = 0;
  for (; q < end; q++) {
    if (*q == '_') continue;
    uint64_t carry = (uint64_t)digit_value(*q);
    for (size_t i = 0; i < used; i++) {
      uint64_t cur = (uint64_t)limbs[i] * (uint64_t)radix + carry;
      limbs[i] = (uint32_t)(cur % 1000000000u);
      carry = cur / 1000000000u;
    }
    if (carry) limbs[used++] = (uint32_t)carry;
  }
  char *text = arena_alloc(arena, used * 9 + 2);
  size_t n = 0;
  n += (size_t)snprintf(text + n, 12, "%u", used ? limbs[used - 1] : 0u);
  for (size_t i = used > 1 ? used - 1 : 0; i > 0; i--) n += (size_t)snprintf(text + n, 12, "%09u", limbs[i - 1]);
  return text;
}

/* Strips underscores and leading zeros from the decimal digits [q, end). */
static const char *decimal_text(Arena *arena, const char *q, const char *end) {
  char *text = arena_alloc(arena, (size_t)(end - q) + 2);
  size_t n = 0;
  for (; q < end; q++) {
    if (*q == '_') continue;
    if (n == 0 && *q == '0') continue;
    text[n++] = *q;
  }
  if (n == 0) text[n++] = '0';
  return text;
}

/* Reads the digits [q, end) as an unsigned integer in `radix`; false on uint64 overflow. */
static bool accumulate(const char *q, const char *end, int radix, uint64_t *out) {
  uint64_t v = 0;
  for (; q < end; q++) {
    if (*q == '_') continue;
    uint64_t d = (uint64_t)digit_value(*q);
    if (v > (UINT64_MAX - d) / (uint64_t)radix) return false;
    v = v * (uint64_t)radix + d;
  }
  *out = v;
  return true;
}

static void emit_int(Lexer *lx, const char *start, const char *digits, const char *end, int radix) {
  uint64_t v = 0;
  Token *t;
  if (accumulate(digits, end, radix, &v) && v <= (uint64_t)INT64_MAX) {
    t = lx_emit(lx, TK_INT, start);
    t->u.num.i = (int64_t)v;
    return;
  }
  t = lx_emit(lx, TK_INT, start);
  t->u.num.big = radix == 10 ? decimal_text(lx->arena, digits, end) : radix_to_decimal(lx->arena, digits, end, radix);
}

static const char *radix_name(int radix) {
  return radix == 16 ? "hexadecimal" : radix == 8 ? "octal" : radix == 2 ? "binary" : "decimal";
}

static void lex_radix_number(Lexer *lx, int radix) {
  const char *start = lx->p;
  const char *digits = start + 2;
  bool bad = false;
  const char *q = scan_digits(digits, radix, &bad);
  if (q == digits || bad) {
    lx_fail(lx, "SyntaxError", lx->line, lx_col(lx, start), "invalid %s literal", radix_name(radix));
    return;
  }
  if (is_ident_start_byte(q)) {
    if (is_digit(*q)) {
      lx_fail(lx, "SyntaxError", lx->line, lx_col(lx, q), "invalid digit '%c' in %s literal", *q, radix_name(radix));
    } else {
      lx_fail(lx, "SyntaxError", lx->line, lx_col(lx, start), "invalid %s literal", radix_name(radix));
    }
    return;
  }
  lx->p = q;
  emit_int(lx, start, digits, q, radix);
}

/* Copies [start, end) without underscores into a NUL-terminated buffer (`small` if it fits). */
static const char *strip_underscores(Arena *arena, char *small, const char *start, const char *end) {
  size_t len = (size_t)(end - start);
  char *buf = len < SMALL_NUMBER ? small : arena_alloc(arena, len + 1);
  size_t n = 0;
  for (; start < end; start++) {
    if (*start != '_') buf[n++] = *start;
  }
  buf[n] = '\0';
  return buf;
}

static bool has_nonzero_digit(const char *q, const char *end) {
  for (; q < end; q++) {
    if (*q != '0' && *q != '_') return true;
  }
  return false;
}

/* decimal: digits ['.' digits] [exponent] ['j'] | '.' digits [exponent] ['j'] */
static void lex_decimal_number(Lexer *lx) {
  const char *start = lx->p;
  bool bad = false;
  const char *q = scan_digits(start, 10, &bad);
  const char *int_end = q;
  bool is_float = false;
  if (*q == '.') {
    is_float = true;
    q = scan_digits(q + 1, 10, &bad);
  }
  if (*q == 'e' || *q == 'E') {
    const char *r = q + 1;
    if (*r == '+' || *r == '-') r++;
    if (is_digit(*r)) {
      is_float = true;
      q = scan_digits(r, 10, &bad);
    }
  }
  const char *num_end = q;
  bool imag = *q == 'j' || *q == 'J';
  if (imag) q++;
  if (bad || is_ident_start_byte(q)) {
    lx_fail(lx, "SyntaxError", lx->line, lx_col(lx, start), "invalid decimal literal");
    return;
  }
  if (!is_float && !imag && start[0] == '0' && has_nonzero_digit(start, int_end)) {
    lx_syntax_error(lx, start, "leading zeros in decimal integer literals are not permitted; use an 0o prefix for octal integers");
    return;
  }
  lx->p = q;
  if (!is_float && !imag) {
    emit_int(lx, start, start, int_end, 10);
    return;
  }
  char small[SMALL_NUMBER];
  double f = strtod(strip_underscores(lx->arena, small, start, num_end), NULL);
  Token *t = lx_emit(lx, imag ? TK_IMAG : TK_FLOAT, start);
  t->u.num.f = f;
}

static void lex_number(Lexer *lx) {
  const char *p = lx->p;
  char c = (char)(p[1] | 0x20);
  if (p[0] == '0' && c == 'x') {
    lex_radix_number(lx, 16);
  } else if (p[0] == '0' && c == 'o') {
    lex_radix_number(lx, 8);
  } else if (p[0] == '0' && c == 'b') {
    lex_radix_number(lx, 2);
  } else {
    lex_decimal_number(lx);
  }
}

/* ---------- strings ---------- */

/* If a string prefix followed by a quote starts at p, returns the prefix length and sets *flags. */
static int string_prefix(const char *p, unsigned *flags) {
  unsigned f = 0;
  int n = 0;
  while (n < 3 && is_alpha(p[n]) && p[n] != '_') {
    char c = (char)(p[n] | 0x20);
    if (c == 'r') f |= STR_RAW;
    else if (c == 'b') f |= STR_BYTES;
    else if (c == 'f') f |= STR_FSTRING;
    else if (c == 'u') f |= 8;
    else return -1;
    n++;
  }
  if (n > 2 || (p[n] != '"' && p[n] != '\'')) return -1;
  if ((f & 8) && n > 1) return -1;
  if ((f & STR_BYTES) && (f & STR_FSTRING)) return -1;
  if (n == 2 && !(f & STR_RAW)) return -1;
  if (n == 2 && (f & 8)) return -1;
  *flags = f & 7u;
  return n;
}

/* Advances lx->p to just after the closing quote(s); returns false (after reporting) if unterminated. */
static bool scan_string_body(Lexer *lx, char quote, bool triple, int line, int col) {
  for (;;) {
    char c = *lx->p;
    if (c == '\0' || (!triple && at_newline(lx->p))) {
      lx_fail(lx, "SyntaxError", line, col, triple ? "unterminated triple-quoted string literal (detected at line %d)"
                                                   : "unterminated string literal (detected at line %d)", lx->line);
      return false;
    }
    if (c == '\\') {
      lx->p++;
      if (at_newline(lx->p)) lx_newline(lx);
      else if (*lx->p) lx->p++;
      continue;
    }
    if (at_newline(lx->p)) {
      lx_newline(lx);
      continue;
    }
    if (c == quote && (!triple || (lx->p[1] == quote && lx->p[2] == quote))) return true;
    lx->p++;
  }
}

static void lex_string(Lexer *lx, int prefix_len, unsigned flags) {
  const char *start = lx->p;
  int line = lx->line;
  int col = lx_col(lx, start);
  const char *q = start + prefix_len;
  char quote = *q;
  bool triple = q[1] == quote && q[2] == quote;
  size_t qlen = triple ? 3 : 1;
  lx->p = q + qlen;
  const char *body = lx->p;
  int body_line = lx->line;
  int body_col = lx_col(lx, body);
  if (!scan_string_body(lx, quote, triple, line, col)) return;
  size_t body_len = (size_t)(lx->p - body);
  lx->p += qlen;
  Token *t = lx_emit_at(lx, TK_STRING, start, line, col);
  t->u.str.body = body;
  t->u.str.body_len = body_len;
  t->u.str.flags = flags;
  t->u.str.body_line = body_line;
  t->u.str.body_col = body_col;
}

/* ---------- names and keywords ---------- */

static const struct { const char *text; TokKind kind; } keywords[] = {
  {"False", KW_FALSE}, {"None", KW_NONE}, {"True", KW_TRUE}, {"and", KW_AND}, {"as", KW_AS},
  {"assert", KW_ASSERT}, {"async", KW_ASYNC}, {"await", KW_AWAIT}, {"break", KW_BREAK},
  {"class", KW_CLASS}, {"continue", KW_CONTINUE}, {"def", KW_DEF}, {"del", KW_DEL},
  {"elif", KW_ELIF}, {"else", KW_ELSE}, {"except", KW_EXCEPT}, {"finally", KW_FINALLY},
  {"for", KW_FOR}, {"from", KW_FROM}, {"global", KW_GLOBAL}, {"if", KW_IF}, {"import", KW_IMPORT},
  {"in", KW_IN}, {"is", KW_IS}, {"lambda", KW_LAMBDA}, {"nonlocal", KW_NONLOCAL}, {"not", KW_NOT},
  {"or", KW_OR}, {"pass", KW_PASS}, {"raise", KW_RAISE}, {"return", KW_RETURN}, {"try", KW_TRY},
  {"while", KW_WHILE}, {"with", KW_WITH}, {"yield", KW_YIELD}
};

static TokKind keyword_kind(const char *text, size_t len) {
  size_t lo = 0;
  size_t hi = sizeof keywords / sizeof keywords[0];
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    int c = strncmp(text, keywords[mid].text, len);
    if (c == 0 && keywords[mid].text[len] != '\0') c = -1;
    if (c == 0) return keywords[mid].kind;
    if (c < 0) hi = mid;
    else lo = mid + 1;
  }
  return TK_NAME;
}

static void lex_name(Lexer *lx) {
  const char *start = lx->p;
  const char *q = start;
  for (;;) {
    if (is_alpha(*q) || is_digit(*q)) {
      q++;
    } else if ((unsigned char)*q >= 0x80) {
      size_t n = utf8_seq_len(q);
      if (n == 0 || !is_ident_cp(utf8_codepoint(q, n))) break;
      q += n;
    } else {
      break;
    }
  }
  if (q == start) {
    size_t n = utf8_seq_len(q);
    lx_fail(lx, "SyntaxError", lx->line, lx_col(lx, start), "invalid character '%.*s' (U+%04X)", (int)n, q,
            (unsigned)utf8_codepoint(q, n));
    return;
  }
  lx->p = q;
  lx_emit(lx, keyword_kind(start, (size_t)(q - start)), start);
}

/* ---------- operators ---------- */

typedef struct OpDef {
  const char *text;
  TokKind kind;
  BinOp aug;
} OpDef;

/* Longest operators first so that the first match is the longest. */
static const OpDef operators[] = {
  {"**=", TK_AUGASSIGN, B_POW}, {"//=", TK_AUGASSIGN, B_FLOORDIV}, {">>=", TK_AUGASSIGN, B_RSHIFT},
  {"<<=", TK_AUGASSIGN, B_LSHIFT}, {"...", TK_ELLIPSIS, B_ADD},
  {"+=", TK_AUGASSIGN, B_ADD}, {"-=", TK_AUGASSIGN, B_SUB}, {"*=", TK_AUGASSIGN, B_MUL},
  {"/=", TK_AUGASSIGN, B_DIV}, {"%=", TK_AUGASSIGN, B_MOD}, {"@=", TK_AUGASSIGN, B_MATMUL},
  {"&=", TK_AUGASSIGN, B_BITAND}, {"|=", TK_AUGASSIGN, B_BITOR}, {"^=", TK_AUGASSIGN, B_BITXOR},
  {"**", TK_DSTAR, B_ADD}, {"//", TK_DSLASH, B_ADD}, {"<<", TK_LSHIFT, B_ADD}, {">>", TK_RSHIFT, B_ADD},
  {"==", TK_EQ, B_ADD}, {"!=", TK_NE, B_ADD}, {"<=", TK_LE, B_ADD}, {">=", TK_GE, B_ADD},
  {"->", TK_ARROW, B_ADD}, {":=", TK_WALRUS, B_ADD},
  {",", TK_COMMA, B_ADD}, {":", TK_COLON, B_ADD}, {";", TK_SEMI, B_ADD}, {".", TK_DOT, B_ADD},
  {"+", TK_PLUS, B_ADD}, {"-", TK_MINUS, B_ADD}, {"*", TK_STAR, B_ADD}, {"/", TK_SLASH, B_ADD},
  {"%", TK_PERCENT, B_ADD}, {"@", TK_AT, B_ADD}, {"&", TK_AMP, B_ADD}, {"|", TK_PIPE, B_ADD},
  {"^", TK_CARET, B_ADD}, {"~", TK_TILDE, B_ADD}, {"<", TK_LT, B_ADD}, {">", TK_GT, B_ADD},
  {"=", TK_ASSIGN, B_ADD}
};

static void lex_operator(Lexer *lx) {
  const char *start = lx->p;
  for (size_t i = 0; i < sizeof operators / sizeof operators[0]; i++) {
    size_t n = strlen(operators[i].text);
    if (strncmp(start, operators[i].text, n) != 0) continue;
    lx->p += n;
    Token *t = lx_emit(lx, operators[i].kind, start);
    t->u.aug = operators[i].aug;
    return;
  }
  lx_syntax_error(lx, start, "invalid syntax");
}

static TokKind bracket_kind(char c) {
  switch (c) {
    case '(': return TK_LPAR;
    case ')': return TK_RPAR;
    case '[': return TK_LSQB;
    case ']': return TK_RSQB;
    case '{': return TK_LBRACE;
    default: return TK_RBRACE;
  }
}

static char closing_of(char open) { return open == '(' ? ')' : open == '[' ? ']' : '}'; }

static void lex_open_bracket(Lexer *lx) {
  const char *start = lx->p;
  if (lx->depth >= MAX_BRACKETS) {
    lx_syntax_error(lx, start, "too many nested parentheses");
    return;
  }
  Bracket *b = &lx->brackets[lx->depth++];
  b->ch = *start;
  b->line = lx->line;
  b->col = lx_col(lx, start);
  lx->p++;
  lx_emit(lx, bracket_kind(*start), start);
}

static void lex_close_bracket(Lexer *lx) {
  const char *start = lx->p;
  int col = lx_col(lx, start);
  if (lx->depth == 0) {
    lx_fail(lx, "SyntaxError", lx->line, col, "unmatched '%c'", *start);
    return;
  }
  const Bracket *b = &lx->brackets[lx->depth - 1];
  if (closing_of(b->ch) != *start) {
    if (b->line != lx->line) {
      lx_fail(lx, "SyntaxError", lx->line, col, "closing parenthesis '%c' does not match opening parenthesis '%c' on line %d",
              *start, b->ch, b->line);
    } else {
      lx_fail(lx, "SyntaxError", lx->line, col, "closing parenthesis '%c' does not match opening parenthesis '%c'", *start, b->ch);
    }
    return;
  }
  lx->depth--;
  lx->p++;
  lx_emit(lx, bracket_kind(*start), start);
}

/* ---------- main loop ---------- */

static void lex_continuation(Lexer *lx) {
  const char *start = lx->p;
  lx->p++;
  if (at_newline(lx->p)) {
    lx_newline(lx);
  } else if (*lx->p == '\0') {
    lx_syntax_error(lx, start, "unexpected EOF while parsing");
  } else {
    lx_syntax_error(lx, start, "unexpected character after line continuation character");
  }
}

static void lex_line_end(Lexer *lx) {
  const char *start = lx->p;
  Token *last = lx->out->n ? &lx->out->v[lx->out->n - 1] : NULL;
  bool emit = !lx->joined && lx->depth == 0 && last && last->kind != TK_NEWLINE;
  int line = lx->line;
  int col = lx_col(lx, start);
  lx_newline(lx);
  if (emit) {
    lx_emit_at(lx, TK_NEWLINE, start, line, col)->len = 0;
    lx->at_line_start = true;
  }
}

static void lex_token(Lexer *lx) {
  while (*lx->p == ' ' || *lx->p == '\t' || *lx->p == '\f') lx->p++;
  char c = *lx->p;
  unsigned prefix_flags = 0;
  int prefix_len;
  if (c == '\0') return;
  if (c == '#') {
    while (*lx->p && !at_newline(lx->p)) lx->p++;
  } else if (at_newline(lx->p)) {
    lex_line_end(lx);
  } else if (c == '\\') {
    lex_continuation(lx);
  } else if (is_digit(c) || (c == '.' && is_digit(lx->p[1]))) {
    lex_number(lx);
  } else if (c == '"' || c == '\'') {
    lex_string(lx, 0, 0);
  } else if ((prefix_len = string_prefix(lx->p, &prefix_flags)) > 0) {
    lex_string(lx, prefix_len, prefix_flags);
  } else if (is_alpha(c) || (unsigned char)c >= 0x80) {
    lex_name(lx);
  } else if (c == '(' || c == '[' || c == '{') {
    lex_open_bracket(lx);
  } else if (c == ')' || c == ']' || c == '}') {
    lex_close_bracket(lx);
  } else {
    lex_operator(lx);
  }
}

static void lex_finish(Lexer *lx) {
  if (lx->failed) {
    lx_emit(lx, TK_EOF, lx->p)->len = 0;
    return;
  }
  if (lx->depth > 0) {
    const Bracket *b = &lx->brackets[lx->depth - 1];
    lx_fail(lx, "SyntaxError", b->line, b->col, "'%c' was never closed", b->ch);
    lx_emit(lx, TK_EOF, lx->p)->len = 0;
    return;
  }
  if (!lx->joined) {
    const Token *last = lx->out->n ? &lx->out->v[lx->out->n - 1] : NULL;
    if (last && last->kind != TK_NEWLINE && last->kind != TK_DEDENT) lx_emit(lx, TK_NEWLINE, lx->p)->len = 0;
    while (lx->nindent > 0) {
      lx->nindent--;
      lx_emit(lx, TK_DEDENT, lx->p)->len = 0;
    }
  }
  lx_emit(lx, TK_EOF, lx->p)->len = 0;
}

void lex_source(Arena *arena, const char *src, int line, int col, bool joined, TokenVec *out) {
  Lexer lx;
  memset(&lx, 0, sizeof lx);
  lx.arena = arena;
  lx.out = out;
  lx.p = src;
  lx.line_start = src;
  lx.line = line;
  lx.first_line = line;
  lx.col_base = col;
  lx.joined = joined;
  lx.at_line_start = !joined;
  while (!lx.failed && *lx.p) {
    if (lx.at_line_start && lx.depth == 0 && !lx.joined) {
      lex_line_start(&lx);
      if (lx.failed || !*lx.p) break;
    }
    lex_token(&lx);
  }
  lex_finish(&lx);
}
