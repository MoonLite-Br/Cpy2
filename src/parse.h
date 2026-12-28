/* parse.h - internal declarations shared by the parser sources (parser.c, parse_expr.c,
 * parse_params.c, strlit.c).  Not part of the public interface (that is ast.h). */
#ifndef CPY2_PARSE_H
#define CPY2_PARSE_H

#include <setjmp.h>

#include "ast.h"
#include "lexer.h"

#define MAX_NESTING 200

typedef struct Parser {
  Arena *arena;
  const Token *toks;
  size_t pos;
  int depth;
  jmp_buf jb;
  ParseError *err;
  const char *class_name;  /* of the innermost class being parsed, else NULL: private names are mangled with it */
  int star_tries;          /* except* statements seen, to give their hidden names a suffix */
  bool in_star;            /* directly inside an except* block: no return */
  bool in_star_loop;       /* ... nor break or continue, unless a loop inside the block takes them */
} Parser;

/* The text of a name token; `__x` inside class C becomes `_C__x`, as in Python. */
const char *parser_ident(Parser *p, const Token *t);

/* Growable array of fixed-size items living in the arena. */
typedef struct Vec {
  void *data;
  size_t n;
  size_t cap;
} Vec;

typedef struct ByteBuf {
  char *d;
  size_t n;
  size_t cap;
} ByteBuf;

typedef enum TargetCtx { TARGET_STORE, TARGET_DEL } TargetCtx;

/* ----- parser.c ----- */
void vec_push(Arena *a, Vec *v, const void *item, size_t size);
void buf_add(Arena *a, ByteBuf *b, const char *s, size_t n);
NodeList vec_nodes(const Vec *v);
Node *node_new(Parser *p, NodeKind kind, int line, int col);
const Token *tok(Parser *p);
const Token *tok_at(Parser *p, size_t ahead);
const Token *advance(Parser *p);
bool parser_accept(Parser *p, TokKind kind);
const Token *expect(Parser *p, TokKind kind, const char *msg);
_Noreturn void parser_fail(Parser *p, const char *kind, int line, int col, const char *fmt, ...);
_Noreturn void fail_at_token(Parser *p, const Token *t, const char *msg);
void parser_enter(Parser *p);
void parser_leave(Parser *p);
Node *parse_expr_source(Parser *parent, const char *text, size_t len, int line, int col);
bool tok_starts_expr(TokKind k);
NodeList parse_colon_block(Parser *p);  /* ':' block */

/* ----- parse_expr.c ----- */
Node *parse_expr(Parser *p);          /* expression */
Node *parse_named_expr(Parser *p);    /* named_expression */
Node *parse_arith(Parser *p);         /* sum level (+ -): literal patterns */
Node *parse_bitor(Parser *p);         /* bitwise_or: the level used for assignment targets */
Node *parse_disjunction(Parser *p);   /* or_test */
Node *parse_star_exprs(Parser *p, bool allow_bare_star);  /* star_expressions */
Node *parse_yield(Parser *p);
Node *parse_star_target(Parser *p);
Node *parse_target_list(Parser *p);   /* star_targets, validated as store targets */
void parse_call_args(Parser *p, NodeList *args, Keyword **kws, size_t *nkw);  /* after '(' up to and including ')' */
void check_target(Parser *p, Node *n, TargetCtx ctx);
const char *describe_node(const Node *n);

/* ----- parse_match.c ----- */
Node *parse_match(Parser *p);         /* the soft keyword `match`: NULL when the line is not a match statement */

/* ----- parse_params.c ----- */
void parse_params(Parser *p, Params *out, bool lambda);

/* ----- strlit.c ----- */
Node *parse_strings(Parser *p);

#endif
