/* lexer.h - tokenizer for Cpy2 source text (internal API of the front end).
 *
 * The whole input is tokenized up front into a TokenVec.  A lexical error is not reported
 * immediately: it becomes a TK_ERROR token (followed by TK_EOF) so that the parser reports
 * errors in source order. */
#ifndef CPY2_LEXER_H
#define CPY2_LEXER_H

#include <stddef.h>
#include <stdint.h>

#include "ast.h"

typedef enum TokKind {
  TK_EOF, TK_NEWLINE, TK_INDENT, TK_DEDENT, TK_ERROR,
  TK_NAME, TK_INT, TK_FLOAT, TK_IMAG, TK_STRING,
  TK_LPAR, TK_RPAR, TK_LSQB, TK_RSQB, TK_LBRACE, TK_RBRACE,
  TK_COMMA, TK_COLON, TK_SEMI, TK_DOT, TK_ELLIPSIS, TK_ARROW, TK_AT,
  TK_ASSIGN, TK_WALRUS, TK_AUGASSIGN,
  TK_PLUS, TK_MINUS, TK_STAR, TK_DSTAR, TK_SLASH, TK_DSLASH, TK_PERCENT, TK_TILDE,
  TK_AMP, TK_PIPE, TK_CARET, TK_LSHIFT, TK_RSHIFT,
  TK_EQ, TK_NE, TK_LT, TK_LE, TK_GT, TK_GE,
  /* keywords, in the order of the table in lexer.c */
  KW_FALSE, KW_NONE, KW_TRUE, KW_AND, KW_AS, KW_ASSERT, KW_ASYNC, KW_AWAIT, KW_BREAK,
  KW_CLASS, KW_CONTINUE, KW_DEF, KW_DEL, KW_ELIF, KW_ELSE, KW_EXCEPT, KW_FINALLY, KW_FOR,
  KW_FROM, KW_GLOBAL, KW_IF, KW_IMPORT, KW_IN, KW_IS, KW_LAMBDA, KW_NONLOCAL, KW_NOT,
  KW_OR, KW_PASS, KW_RAISE, KW_RETURN, KW_TRY, KW_WHILE, KW_WITH, KW_YIELD
} TokKind;

/* Flags of a TK_STRING token. */
enum { STR_RAW = 1, STR_BYTES = 2, STR_FSTRING = 4 };

typedef struct Token {
  TokKind kind;
  int line;  /* 1-based */
  int col;   /* 0-based byte offset in the line */
  const char *start;  /* lexeme in the source text (not NUL-terminated) */
  size_t len;
  union {
    struct { int64_t i; double f; const char *big; } num;  /* TK_INT, TK_FLOAT, TK_IMAG */
    struct {
      const char *body;  /* text between the quotes, escapes not yet processed */
      size_t body_len;
      unsigned flags;    /* STR_* */
      int body_line, body_col;
    } str;
    BinOp aug;  /* TK_AUGASSIGN */
    struct { const char *msg; const char *kind; } err;  /* TK_ERROR */
  } u;
} Token;

typedef struct TokenVec {
  Token *v;
  size_t n;
  size_t cap;
} TokenVec;

/* Tokenizes the NUL-terminated, valid UTF-8 text `src` whose first character is at line `line`,
 * column `col`.  With `joined` set the text behaves as if inside brackets: no NEWLINE, INDENT
 * or DEDENT tokens (used for f-string fields and eval).  The vector always ends with TK_EOF. */
void lex_source(Arena *arena, const char *src, int line, int col, bool joined, TokenVec *out);
void tokenvec_free(TokenVec *tv);

/* UTF-8 helpers.  utf8_seq_len returns the length of the well-formed sequence at `s`, or 0. */
size_t utf8_seq_len(const char *s);
uint32_t utf8_codepoint(const char *s, size_t len);
size_t utf8_encode(uint32_t cp, char *out);
/* Returns true if the NUL-terminated text is valid UTF-8; otherwise stores the offset of the first bad byte. */
bool utf8_valid(const char *s, size_t *bad_offset);

#endif
