/* ast.h - abstract syntax tree produced by the parser and consumed by the compiler.
 * All nodes and strings live in the Arena given to the parser. */
#ifndef CPY2_AST_H
#define CPY2_AST_H

#include <stdbool.h>
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>

#include "arena.h"

typedef struct Node Node;

typedef struct NodeList {
  Node **v;
  size_t n;
} NodeList;

/* A string literal after escape processing: raw bytes (UTF-8 for str, arbitrary for bytes). */
typedef struct StrLit {
  char *data;
  size_t len;
} StrLit;

typedef enum BinOp {
  B_ADD, B_SUB, B_MUL, B_DIV, B_FLOORDIV, B_MOD, B_POW, B_MATMUL,
  B_LSHIFT, B_RSHIFT, B_BITOR, B_BITXOR, B_BITAND
} BinOp;

typedef enum UnOp { U_NEG, U_POS, U_NOT, U_INVERT } UnOp;

typedef enum CmpOp {
  C_EQ, C_NE, C_LT, C_LE, C_GT, C_GE, C_IS, C_ISNOT, C_IN, C_NOTIN
} CmpOp;

typedef enum NodeKind {
  /* expressions */
  E_NONE, E_TRUE, E_FALSE, E_ELLIPSIS,
  E_INT,        /* .num */
  E_FLOAT,      /* .num.f */
  E_IMAG,       /* .num.f is the imaginary part */
  E_STR,        /* .str */
  E_BYTES,      /* .str */
  E_FSTRING,    /* .fstring: parts are E_STR and E_FORMATTED nodes */
  E_FORMATTED,  /* .formatted: one {expr!conv:spec} field of an f-string */
  E_NAME,       /* .name */
  E_ATTR,       /* .attr */
  E_SUBSCRIPT,  /* .subscript */
  E_SLICE,      /* .slice (each part may be NULL) */
  E_CALL,       /* .call */
  E_UNARY,      /* .unary */
  E_BINARY,     /* .binary */
  E_BOOLOP,     /* .boolop: `and` / `or` over 2+ operands */
  E_COMPARE,    /* .compare: a < b <= c ... */
  E_IFEXP,      /* .ifexp: body if test else orelse */
  E_LAMBDA,     /* .lambda */
  E_LIST, E_TUPLE, E_SET,  /* .elts */
  E_DICT,       /* .dict (a NULL key means `**value`) */
  E_LISTCOMP, E_SETCOMP, E_GENEXP,  /* .comp, .comp.elt */
  E_DICTCOMP,   /* .comp, .comp.key / .comp.elt = value */
  E_STARRED,    /* .child: `*x` in calls, displays and assignment targets */
  E_YIELD,      /* .child (may be NULL) */
  E_YIELD_FROM, /* .child */
  E_AWAIT,      /* .child */
  E_WALRUS,     /* .walrus: name := value */
  /* statements */
  S_EXPR,       /* .child */
  S_ASSIGN,     /* .assign */
  S_AUGASSIGN,  /* .augassign */
  S_ANNASSIGN,  /* .annassign */
  S_DEL,        /* .elts: targets */
  S_PASS, S_BREAK, S_CONTINUE,
  S_RETURN,     /* .child (may be NULL) */
  S_RAISE,      /* .raise */
  S_ASSERT,     /* .assert_ */
  S_IMPORT,     /* .import */
  S_IMPORTFROM, /* .importfrom */
  S_GLOBAL, S_NONLOCAL,  /* .names */
  S_IF,         /* .if_ */
  S_WHILE,      /* .while_ */
  S_FOR,        /* .for_ */
  S_TRY,        /* .try_ */
  S_WITH,       /* .with */
  S_FUNCDEF,    /* .funcdef */
  S_CLASSDEF,   /* .classdef */
  S_MATCH,      /* .match */
  /* patterns of the match statement */
  P_VALUE,      /* .child: a literal or dotted name, compared with == (None/True/False with is) */
  P_CAPTURE,    /* .name: binds the subject; NULL is the wildcard `_` */
  P_STAR,       /* .name: `*name` / `*_` inside a sequence pattern */
  P_SEQ,        /* .elts */
  P_OR,         /* .elts: two or more alternatives */
  P_AS,         /* .pat_as: pattern as name */
  P_MAPPING,    /* .pat_map */
  P_CLASS       /* .pat_cls */
} NodeKind;

typedef struct Param {
  const char *name;
  Node *annotation;  /* may be NULL */
  Node *default_;    /* may be NULL */
} Param;

typedef struct Params {
  Param *pos;          /* positional parameters, positional-only ones first */
  size_t npos;
  size_t nposonly;     /* how many of `pos` come before `/` */
  Param *vararg;       /* *args, or NULL */
  Param *kwonly;
  size_t nkwonly;
  Param *kwarg;        /* **kwargs, or NULL */
} Params;

typedef struct Keyword {
  const char *name;  /* NULL means `**value` */
  Node *value;
} Keyword;

typedef struct Comprehension {
  Node *target;
  Node *iter;
  NodeList ifs;
  bool is_async;
} Comprehension;

typedef struct CompInfo {
  Node *elt;   /* element, or the value of a dict comprehension */
  Node *key;   /* dict comprehension only */
  Comprehension *gens;
  size_t ngens;
} CompInfo;

typedef struct Alias {
  const char *name;    /* dotted module name or imported name; "*" in `from x import *` */
  const char *asname;  /* may be NULL */
} Alias;

typedef struct ExceptHandler {
  Node *type;        /* may be NULL (bare except) */
  const char *name;  /* `as name`, may be NULL */
  NodeList body;
  int line, col;
} ExceptHandler;

typedef struct WithItem {
  Node *context;
  Node *vars;  /* may be NULL */
} WithItem;

typedef struct MatchCase {
  Node *pattern;  /* a P_* node */
  Node *guard;
  NodeList body;
} MatchCase;

struct Node {
  NodeKind kind;
  int line;  /* 1-based */
  int col;   /* 0-based byte offset in the line */
  union {
    Node *child;       /* S_EXPR, S_RETURN, E_STARRED, E_YIELD, E_YIELD_FROM, E_AWAIT */
    NodeList elts;     /* E_LIST, E_TUPLE, E_SET, S_DEL */
    const char *name;  /* E_NAME */
    struct { int64_t i; const char *big; double f; } num;  /* big != NULL: decimal digits of an int that overflows int64 */
    StrLit str;
    NodeList fstring;
    struct { Node *expr; char conversion; Node *spec; } formatted;  /* conversion: 0, 'r', 's' or 'a'; spec: E_FSTRING or NULL */
    struct { Node *value; const char *attr; } attr;
    struct { Node *value; Node *index; } subscript;  /* index may be E_TUPLE or E_SLICE */
    struct { Node *lower, *upper, *step; } slice;
    struct { Node *func; NodeList args; Keyword *keywords; size_t nkeywords; } call;
    struct { UnOp op; Node *operand; } unary;
    struct { BinOp op; Node *left, *right; } binary;
    struct { bool is_and; NodeList values; } boolop;
    struct { Node *left; CmpOp *ops; Node **comparators; size_t n; } compare;
    struct { Node *test, *body, *orelse; } ifexp;
    struct { Params params; Node *body; } lambda;
    struct { Node **keys; Node **values; size_t n; } dict;
    CompInfo comp;
    struct { const char *name; Node *value; } walrus;
    struct { NodeList targets; Node *value; } assign;  /* a = b = value */
    struct { Node *target; BinOp op; Node *value; } augassign;
    struct { Node *target; Node *annotation; Node *value; } annassign;  /* value may be NULL */
    struct { Node *exc; Node *cause; } raise;
    struct { Node *test; Node *msg; } assert_;
    struct { Alias *names; size_t n; } import;
    struct { const char *module; int level; Alias *names; size_t n; } importfrom;  /* module may be NULL; level = leading dots */
    struct { const char **v; size_t n; } names;
    struct { Node *test; NodeList body; NodeList orelse; } if_;
    struct { Node *test; NodeList body; NodeList orelse; } while_;
    struct { Node *target; Node *iter; NodeList body; NodeList orelse; bool is_async; } for_;
    struct { NodeList body; ExceptHandler *handlers; size_t nhandlers; NodeList orelse; NodeList finalbody; } try_;
    struct { WithItem *items; size_t n; NodeList body; bool is_async; } with;
    struct {
      const char *display;  /* the name as written, before private-name mangling */
      const char *name; Params params; NodeList body; NodeList decorators;
      Node *returns; bool is_async;
    } funcdef;
    struct {
      const char *display;  /* the name as written, before private-name mangling */
      const char *name; NodeList bases; Keyword *keywords; size_t nkeywords;
      NodeList body; NodeList decorators;
    } classdef;
    struct { Node *subject; MatchCase *cases; size_t n; } match;
    struct { Node *pattern; const char *name; } pat_as;
    struct { Node **keys; Node **pats; size_t n; const char *rest; } pat_map;  /* rest may be NULL */
    struct { Node *cls; NodeList args; const char **kwnames; Node **kwpats; size_t nkw; } pat_cls;
  } u;
};

/* A parsed module. */
typedef struct Module {
  NodeList body;
} Module;

typedef struct ParseError {
  char message[256];  /* e.g. "invalid syntax", "unexpected indent" */
  const char *kind;   /* "SyntaxError" or "IndentationError" */
  int line;
  int col;
} ParseError;

/* Parses `src` (NUL-terminated UTF-8). Returns true and fills *out on success; on failure fills *err. */
bool parse_module(Arena *arena, const char *src, Module *out, ParseError *err);

/* Parses one expression (used for `eval` and for fields inside f-strings). */
Node *parse_expression(Arena *arena, const char *src, ParseError *err);

/* Prints a stable S-expression form of the tree (used by the parser tests). */
void ast_dump(const Module *m, FILE *out);

#endif
