/* parser.c - statements and the public entry points of the parser.
 *
 * Recursive descent over the token vector produced by the lexer.  Errors are raised with
 * parser_fail, which longjmps back to the entry point; every AST byte lives in the arena, so
 * an error leaks nothing. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "parse.h"

/* ---------- infrastructure ---------- */

void vec_push(Arena *a, Vec *v, const void *item, size_t size) {
  if (v->n == v->cap) {
    size_t cap = v->cap ? v->cap * 2 : 4;
    void *data = arena_alloc(a, cap * size);
    if (v->n) memcpy(data, v->data, v->n * size);
    v->data = data;
    v->cap = cap;
  }
  memcpy((char *)v->data + v->n * size, item, size);
  v->n++;
}

void buf_add(Arena *a, ByteBuf *b, const char *s, size_t n) {
  if (b->n + n + 1 > b->cap) {
    size_t cap = b->cap ? b->cap : 32;
    while (cap < b->n + n + 1) cap *= 2;
    char *d = arena_alloc(a, cap);
    if (b->n) memcpy(d, b->d, b->n);
    b->d = d;
    b->cap = cap;
  }
  if (n) memcpy(b->d + b->n, s, n);
  b->n += n;
  b->d[b->n] = '\0';
}

NodeList vec_nodes(const Vec *v) {
  NodeList l;
  l.v = v->data;
  l.n = v->n;
  return l;
}

Node *node_new(Parser *p, NodeKind kind, int line, int col) {
  Node *n = arena_alloc(p->arena, sizeof *n);
  n->kind = kind;
  n->line = line;
  n->col = col;
  return n;
}

/* A bracket that is never closed makes every later error a consequence of it: report the bracket instead
 * (like CPython), unless the failure happened before the bracket was opened. */
static void prefer_unclosed_bracket(Parser *p, int line, int col) {
  for (const Token *t = &p->toks[p->pos]; t->kind != TK_EOF; t++) {
    if (t->kind != TK_ERROR) continue;
    size_t n = strlen(t->u.err.msg);
    static const char tail[] = "was never closed";
    if (n >= sizeof tail - 1 && !strcmp(t->u.err.msg + n - (sizeof tail - 1), tail) && (t->line < line || (t->line == line && t->col < col))) {
      p->err->kind = t->u.err.kind;
      p->err->line = t->line;
      p->err->col = t->col;
      snprintf(p->err->message, sizeof p->err->message, "%s", t->u.err.msg);
    }
    return;
  }
}

_Noreturn void parser_fail(Parser *p, const char *kind, int line, int col, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(p->err->message, sizeof p->err->message, fmt, ap);
  va_end(ap);
  p->err->kind = kind;
  p->err->line = line;
  p->err->col = col;
  if (!strcmp(kind, "SyntaxError") && !strncmp(p->err->message, "invalid syntax", 14)) prefer_unclosed_bracket(p, line, col);
  longjmp(p->jb, 1);
}

/* Describes a token for "unexpected X" messages. */
static void describe_token(const Token *t, char *out, size_t cap) {
  switch (t->kind) {
    case TK_NEWLINE: snprintf(out, cap, "end of line"); return;
    case TK_EOF: snprintf(out, cap, "end of input"); return;
    case TK_INDENT: snprintf(out, cap, "indent"); return;
    case TK_DEDENT: snprintf(out, cap, "dedent"); return;
    default: break;
  }
  size_t n = t->len < 24 ? t->len : 24;
  snprintf(out, cap, "'%.*s%s'", (int)n, t->start, t->len > n ? "..." : "");
}

static const char *expected_name(TokKind k) {
  switch (k) {
    case TK_RPAR: return "')'";
    case TK_RSQB: return "']'";
    case TK_RBRACE: return "'}'";
    case TK_LPAR: return "'('";
    case TK_COLON: return "':'";
    case TK_COMMA: return "','";
    case TK_NAME: return "a name";
    case KW_FOR: return "'for'";
    case KW_IN: return "'in'";
    default: return NULL;
  }
}

static bool ends_expression(TokKind k) {
  switch (k) {
    case TK_NAME: case TK_INT: case TK_FLOAT: case TK_IMAG: case TK_STRING: case TK_RPAR: case TK_RSQB:
    case TK_RBRACE: case TK_ELLIPSIS: case KW_NONE: case KW_TRUE: case KW_FALSE:
      return true;
    default:
      return false;
  }
}

/* "invalid syntax" says what was found and, when known, what was required instead. */
static _Noreturn void fail_at_token_expecting(Parser *p, const Token *t, const char *msg, TokKind wanted) {
  if (strcmp(msg, "invalid syntax")) fail_at_token(p, t, msg);
  char found[48];
  describe_token(t, found, sizeof found);
  const char *want = expected_name(wanted);
  bool closing = wanted == TK_RPAR || wanted == TK_RSQB || wanted == TK_RBRACE;
  if (closing && p->pos > 0 && ends_expression(p->toks[p->pos - 1].kind) && tok_starts_expr(t->kind)) {
    parser_fail(p, "SyntaxError", t->line, t->col, "invalid syntax. Perhaps you forgot a comma?");
  }
  if (want) parser_fail(p, "SyntaxError", t->line, t->col, "invalid syntax: expected %s, found %s", want, found);
  parser_fail(p, "SyntaxError", t->line, t->col, "invalid syntax: unexpected %s", found);
}

_Noreturn void fail_at_token(Parser *p, const Token *t, const char *msg) {
  if (!strcmp(msg, "invalid syntax")) {
    char found[48];
    describe_token(t, found, sizeof found);
    parser_fail(p, "SyntaxError", t->line, t->col, "invalid syntax: unexpected %s", found);
  }
  parser_fail(p, "SyntaxError", t->line, t->col, "%s", msg);
}

const Token *tok(Parser *p) {
  const Token *t = &p->toks[p->pos];
  if (t->kind == TK_ERROR) parser_fail(p, t->u.err.kind, t->line, t->col, "%s", t->u.err.msg);
  return t;
}

/* Looks `ahead` tokens past the current one without moving; never runs past TK_EOF. */
const Token *tok_at(Parser *p, size_t ahead) {
  size_t i = p->pos;
  while (ahead > 0 && p->toks[i].kind != TK_EOF && p->toks[i].kind != TK_ERROR) {
    i++;
    ahead--;
  }
  return &p->toks[i];
}

const Token *advance(Parser *p) {
  const Token *t = tok(p);
  if (t->kind != TK_EOF) p->pos++;
  return t;
}

bool parser_accept(Parser *p, TokKind kind) {
  if (tok(p)->kind != kind) return false;
  p->pos++;
  return true;
}

const Token *expect(Parser *p, TokKind kind, const char *msg) {
  const Token *t = tok(p);
  if (t->kind != kind) fail_at_token_expecting(p, t, msg, kind);
  return advance(p);
}

void parser_enter(Parser *p) {
  if (++p->depth > MAX_NESTING) {
    const Token *t = tok(p);
    parser_fail(p, "SyntaxError", t->line, t->col, "too many levels of nesting");
  }
}

void parser_leave(Parser *p) { p->depth--; }

bool tok_starts_expr(TokKind k) {
  switch (k) {
    case TK_NAME: case TK_INT: case TK_FLOAT: case TK_IMAG: case TK_STRING:
    case TK_LPAR: case TK_LSQB: case TK_LBRACE: case TK_PLUS: case TK_MINUS: case TK_TILDE:
    case TK_STAR: case TK_ELLIPSIS: case KW_NOT: case KW_LAMBDA: case KW_AWAIT:
    case KW_NONE: case KW_TRUE: case KW_FALSE:
      return true;
    default:
      return false;
  }
}

static const char *name_text(Parser *p, const Token *t) { return parser_ident(p, t); }

const char *parser_ident(Parser *p, const Token *t) {
  const char *s = t->start;
  size_t n = t->len;
  const char *cls = p->class_name;
  while (cls && *cls == '_') cls++;
  if (!cls || !*cls || n < 3 || s[0] != '_' || s[1] != '_' || (s[n - 1] == '_' && s[n - 2] == '_')) {
    return arena_strndup(p->arena, s, n);
  }
  size_t c = strlen(cls);
  char *out = arena_alloc(p->arena, c + n + 2);
  out[0] = '_';
  memcpy(out + 1, cls, c);
  memcpy(out + 1 + c, s, n);
  out[1 + c + n] = '\0';
  return out;
}

static const Token *expect_name(Parser *p) { return expect(p, TK_NAME, "invalid syntax"); }

static NodeList single(Parser *p, Node *n) {
  NodeList l;
  l.v = arena_alloc(p->arena, sizeof(Node *));
  l.v[0] = n;
  l.n = 1;
  return l;
}

/* ---------- blocks ---------- */

static void parse_statement(Parser *p, Vec *out);
static void parse_simple_stmts(Parser *p, Vec *out);

/* block: NEWLINE INDENT statement+ DEDENT | simple_stmts */
static NodeList parse_block(Parser *p) {
  Vec stmts;
  memset(&stmts, 0, sizeof stmts);
  if (tok(p)->kind == TK_NEWLINE) {
    advance(p);
    const Token *t = tok(p);
    if (t->kind != TK_INDENT) parser_fail(p, "IndentationError", t->line, t->col, "expected an indented block");
    advance(p);
    while (tok(p)->kind != TK_DEDENT && tok(p)->kind != TK_EOF) parse_statement(p, &stmts);
    parser_accept(p, TK_DEDENT);
  } else {
    parse_simple_stmts(p, &stmts);
  }
  return vec_nodes(&stmts);
}

/* ':' block */
NodeList parse_colon_block(Parser *p) {
  expect(p, TK_COLON, "expected ':'");
  return parse_block(p);
}

/* [else ':' block] shared by if, while, for and try */
static NodeList parse_optional_else(Parser *p) {
  NodeList none = {NULL, 0};
  if (!parser_accept(p, KW_ELSE)) return none;
  return parse_colon_block(p);
}

/* ---------- simple statements ---------- */

static Node *parse_simple_keyword(Parser *p, NodeKind kind) {
  const Token *t = advance(p);
  return node_new(p, kind, t->line, t->col);
}

/* return_stmt: 'return' [star_expressions] */
static Node *parse_return(Parser *p) {
  const Token *t = advance(p);
  Node *n = node_new(p, S_RETURN, t->line, t->col);
  if (tok_starts_expr(tok(p)->kind)) n->u.child = parse_star_exprs(p, false);
  return n;
}

/* raise_stmt: 'raise' [expression ['from' expression]] */
static Node *parse_raise(Parser *p) {
  const Token *t = advance(p);
  Node *n = node_new(p, S_RAISE, t->line, t->col);
  if (tok_starts_expr(tok(p)->kind)) {
    n->u.raise.exc = parse_expr(p);
    if (parser_accept(p, KW_FROM)) n->u.raise.cause = parse_expr(p);
  }
  return n;
}

/* global_stmt: ('global' | 'nonlocal') NAME (',' NAME)* */
static Node *parse_scope_decl(Parser *p) {
  const Token *t = advance(p);
  Node *n = node_new(p, t->kind == KW_GLOBAL ? S_GLOBAL : S_NONLOCAL, t->line, t->col);
  Vec names;
  memset(&names, 0, sizeof names);
  do {
    const char *name = name_text(p, expect_name(p));
    vec_push(p->arena, &names, &name, sizeof name);
  } while (parser_accept(p, TK_COMMA));
  n->u.names.v = names.data;
  n->u.names.n = names.n;
  return n;
}

/* del_stmt: 'del' target (',' target)* [','] */
static Node *parse_del(Parser *p) {
  const Token *t = advance(p);
  Node *n = node_new(p, S_DEL, t->line, t->col);
  Vec targets;
  memset(&targets, 0, sizeof targets);
  do {
    Node *target = parse_bitor(p);
    check_target(p, target, TARGET_DEL);
    vec_push(p->arena, &targets, &target, sizeof target);
  } while (parser_accept(p, TK_COMMA) && tok_starts_expr(tok(p)->kind));
  n->u.elts = vec_nodes(&targets);
  return n;
}

/* assert_stmt: 'assert' expression [',' expression] */
static Node *parse_assert(Parser *p) {
  const Token *t = advance(p);
  Node *n = node_new(p, S_ASSERT, t->line, t->col);
  n->u.assert_.test = parse_expr(p);
  if (parser_accept(p, TK_COMMA)) n->u.assert_.msg = parse_expr(p);
  return n;
}

/* dotted_name: NAME ('.' NAME)* */
static const char *parse_dotted_name(Parser *p) {
  ByteBuf buf;
  memset(&buf, 0, sizeof buf);
  const Token *t = expect_name(p);
  buf_add(p->arena, &buf, t->start, t->len);
  while (parser_accept(p, TK_DOT)) {
    t = expect_name(p);
    buf_add(p->arena, &buf, ".", 1);
    buf_add(p->arena, &buf, t->start, t->len);
  }
  return buf.d;
}

static const char *parse_optional_as(Parser *p) {
  if (!parser_accept(p, KW_AS)) return NULL;
  return name_text(p, expect_name(p));
}

/* import_stmt: 'import' dotted_name ['as' NAME] (',' dotted_name ['as' NAME])* */
static Node *parse_import(Parser *p) {
  const Token *t = advance(p);
  Node *n = node_new(p, S_IMPORT, t->line, t->col);
  Vec names;
  memset(&names, 0, sizeof names);
  do {
    Alias a;
    a.name = parse_dotted_name(p);
    a.asname = parse_optional_as(p);
    vec_push(p->arena, &names, &a, sizeof a);
  } while (parser_accept(p, TK_COMMA));
  n->u.import.names = names.data;
  n->u.import.n = names.n;
  return n;
}

/* import_names: NAME ['as' NAME] (',' NAME ['as' NAME])* [','] (the trailing comma needs parentheses) */
static void parse_import_names(Parser *p, Vec *names, bool parenthesized) {
  for (;;) {
    Alias a;
    a.name = name_text(p, expect_name(p));
    a.asname = parse_optional_as(p);
    vec_push(p->arena, names, &a, sizeof a);
    if (!parser_accept(p, TK_COMMA)) return;
    if (parenthesized && tok(p)->kind == TK_RPAR) return;
  }
}

/* from_stmt: 'from' ('.' | '...')* [dotted_name] 'import' ('*' | NAME ... | '(' NAME ... ')') */
static Node *parse_from(Parser *p) {
  const Token *t = advance(p);
  Node *n = node_new(p, S_IMPORTFROM, t->line, t->col);
  while (tok(p)->kind == TK_DOT || tok(p)->kind == TK_ELLIPSIS) {
    n->u.importfrom.level += advance(p)->kind == TK_DOT ? 1 : 3;
  }
  if (tok(p)->kind == TK_NAME) n->u.importfrom.module = parse_dotted_name(p);
  else if (n->u.importfrom.level == 0) fail_at_token(p, tok(p), "invalid syntax");
  expect(p, KW_IMPORT, "invalid syntax");
  Vec names;
  memset(&names, 0, sizeof names);
  if (tok(p)->kind == TK_STAR) {
    Alias a;
    advance(p);
    a.name = "*";
    a.asname = NULL;
    vec_push(p->arena, &names, &a, sizeof a);
  } else if (parser_accept(p, TK_LPAR)) {
    parse_import_names(p, &names, true);
    expect(p, TK_RPAR, "invalid syntax");
  } else {
    parse_import_names(p, &names, false);
  }
  n->u.importfrom.names = names.data;
  n->u.importfrom.n = names.n;
  return n;
}

static void check_aug_target(Parser *p, const Node *n) {
  if (n->kind == E_NAME || n->kind == E_ATTR || n->kind == E_SUBSCRIPT) return;
  parser_fail(p, "SyntaxError", n->line, n->col, "'%s' is an illegal expression for augmented assignment", describe_node(n));
}

static Node *parse_assigned_value(Parser *p) {
  if (tok(p)->kind == KW_YIELD) return parse_yield(p);
  return parse_star_exprs(p, false);
}

/* annotated assignment: target ':' expression ['=' (yield_expr | star_expressions)] */
static Node *parse_annassign(Parser *p, Node *target) {
  if (target->kind == E_TUPLE || target->kind == E_LIST) {
    parser_fail(p, "SyntaxError", target->line, target->col, "only single target (not %s) can be annotated",
                target->kind == E_TUPLE ? "tuple" : "list");
  }
  if (target->kind != E_NAME && target->kind != E_ATTR && target->kind != E_SUBSCRIPT) {
    parser_fail(p, "SyntaxError", target->line, target->col, "illegal target for annotation");
  }
  advance(p);
  Node *n = node_new(p, S_ANNASSIGN, target->line, target->col);
  n->u.annassign.target = target;
  n->u.annassign.annotation = parse_expr(p);
  if (parser_accept(p, TK_ASSIGN)) n->u.annassign.value = parse_assigned_value(p);
  return n;
}

/* assignment: (star_targets '=')+ (yield_expr | star_expressions) */
static Node *parse_assign_chain(Parser *p, Node *first) {
  Node *n = node_new(p, S_ASSIGN, first->line, first->col);
  Vec targets;
  memset(&targets, 0, sizeof targets);
  Node *cur = first;
  while (parser_accept(p, TK_ASSIGN)) {
    if (cur->kind == E_STARRED) {
      parser_fail(p, "SyntaxError", cur->line, cur->col, "starred assignment target must be in a list or tuple");
    }
    check_target(p, cur, TARGET_STORE);
    vec_push(p->arena, &targets, &cur, sizeof cur);
    cur = tok(p)->kind == KW_YIELD ? parse_yield(p) : parse_star_exprs(p, true);
  }
  if (cur->kind == E_STARRED) parser_fail(p, "SyntaxError", cur->line, cur->col, "can't use starred expression here");
  n->u.assign.targets = vec_nodes(&targets);
  n->u.assign.value = cur;
  return n;
}

/* expression statement, assignment, augmented and annotated assignment */
static Node *parse_expr_stmt(Parser *p) {
  Node *first = tok(p)->kind == KW_YIELD ? parse_yield(p) : parse_star_exprs(p, true);
  TokKind k = tok(p)->kind;
  if (k == TK_ASSIGN) return parse_assign_chain(p, first);
  if (k == TK_AUGASSIGN) {
    check_aug_target(p, first);
    const Token *op = advance(p);
    Node *n = node_new(p, S_AUGASSIGN, first->line, first->col);
    n->u.augassign.target = first;
    n->u.augassign.op = op->u.aug;
    n->u.augassign.value = parse_assigned_value(p);
    return n;
  }
  if (k == TK_COLON) return parse_annassign(p, first);
  if (first->kind == E_STARRED) parser_fail(p, "SyntaxError", first->line, first->col, "can't use starred expression here");
  Node *n = node_new(p, S_EXPR, first->line, first->col);
  n->u.child = first;
  return n;
}

static Node *parse_simple_stmt(Parser *p) {
  switch (tok(p)->kind) {
    case KW_PASS: return parse_simple_keyword(p, S_PASS);
    case KW_BREAK: case KW_CONTINUE: case KW_RETURN:
      if (tok(p)->kind == KW_RETURN ? p->in_star : p->in_star_loop) {
        fail_at_token(p, tok(p), "'break', 'continue' and 'return' cannot appear in an except* block");
      }
      if (tok(p)->kind == KW_RETURN) return parse_return(p);
      return parse_simple_keyword(p, tok(p)->kind == KW_BREAK ? S_BREAK : S_CONTINUE);
    case KW_RAISE: return parse_raise(p);
    case KW_GLOBAL: case KW_NONLOCAL: return parse_scope_decl(p);
    case KW_DEL: return parse_del(p);
    case KW_ASSERT: return parse_assert(p);
    case KW_IMPORT: return parse_import(p);
    case KW_FROM: return parse_from(p);
    default: return parse_expr_stmt(p);
  }
}

/* simple_stmts: simple_stmt (';' simple_stmt)* [';'] NEWLINE */
static void parse_simple_stmts(Parser *p, Vec *out) {
  for (;;) {
    Node *n = parse_simple_stmt(p);
    vec_push(p->arena, out, &n, sizeof n);
    if (!parser_accept(p, TK_SEMI)) break;
    if (tok(p)->kind == TK_NEWLINE) break;
  }
  expect(p, TK_NEWLINE, "invalid syntax");
}

/* ---------- compound statements ---------- */

/* if_stmt: 'if' named_expression ':' block ('elif' named_expression ':' block)* ['else' ':' block] */
static Node *parse_if(Parser *p) {
  Node *head = NULL;
  Node *tail = NULL;
  for (;;) {
    const Token *t = advance(p);
    Node *n = node_new(p, S_IF, t->line, t->col);
    n->u.if_.test = parse_named_expr(p);
    n->u.if_.body = parse_colon_block(p);
    if (tail) tail->u.if_.orelse = single(p, n);
    else head = n;
    tail = n;
    if (tok(p)->kind != KW_ELIF) break;
  }
  tail->u.if_.orelse = parse_optional_else(p);
  /* the else belongs to the last `if`/`elif`; the loop above already linked the chain */
  return head;
}

/* while_stmt: 'while' named_expression ':' block ['else' ':' block] */
static Node *parse_while(Parser *p) {
  const Token *t = advance(p);
  Node *n = node_new(p, S_WHILE, t->line, t->col);
  n->u.while_.test = parse_named_expr(p);
  bool star_loop = p->in_star_loop;
  p->in_star_loop = false;
  n->u.while_.body = parse_colon_block(p);
  p->in_star_loop = star_loop;
  n->u.while_.orelse = parse_optional_else(p);
  return n;
}

/* for_stmt: 'for' star_targets 'in' star_expressions ':' block ['else' ':' block] */
static Node *parse_for_loop(Parser *p, const Token *start, bool is_async);

static Node *parse_for(Parser *p, const Token *start, bool is_async) {
  bool star_loop = p->in_star_loop;
  p->in_star_loop = false;
  Node *n = parse_for_loop(p, start, is_async);
  p->in_star_loop = star_loop;
  return n;
}

static Node *parse_for_loop(Parser *p, const Token *start, bool is_async) {
  Node *n = node_new(p, S_FOR, start->line, start->col);
  advance(p);
  n->u.for_.is_async = is_async;
  n->u.for_.target = parse_target_list(p);
  expect(p, KW_IN, "invalid syntax");
  n->u.for_.iter = parse_star_exprs(p, false);
  n->u.for_.body = parse_colon_block(p);
  n->u.for_.orelse = parse_optional_else(p);
  return n;
}

/* ---- except* ----
 * `except*` is rewritten into ordinary statements around lib/_exceptiongroup.cpi's Star:
 *
 *   except BaseException as .excN:
 *       .stN = __except_star__(.excN)
 *       .mN = .stN.match(T)                       # per clause
 *       if .mN:
 *           try:
 *               try: raise .mN                   # so that a bare `raise` re-raises the matched part
 *               except BaseException as name: body
 *           except BaseException as .rN:
 *               .stN.raised(.rN)
 *       .stN.finish()
 * The names start with a dot, so no program can clash with them. */
static Node *mk_name(Parser *p, const Node *at, const char *id) {
  Node *n = node_new(p, E_NAME, at->line, at->col);
  n->u.name = id;
  return n;
}

static Node *mk_method_call(Parser *p, const Node *at, const char *object, const char *method, Node *arg) {
  Node *func = node_new(p, E_ATTR, at->line, at->col);
  func->u.attr.value = mk_name(p, at, object);
  func->u.attr.attr = method;
  Node *call = node_new(p, E_CALL, at->line, at->col);
  call->u.call.func = method ? func : mk_name(p, at, object);
  if (arg) call->u.call.args = single(p, arg);
  return call;
}

static Node *mk_assign(Parser *p, const Node *at, const char *name, Node *value) {
  Node *n = node_new(p, S_ASSIGN, at->line, at->col);
  n->u.assign.targets = single(p, mk_name(p, at, name));
  n->u.assign.value = value;
  return n;
}

static Node *mk_expr(Parser *p, const Node *at, Node *value) {
  Node *n = node_new(p, S_EXPR, at->line, at->col);
  n->u.child = value;
  return n;
}

/* try: <body>  except BaseException as name: <handler> */
static Node *mk_try(Parser *p, const Node *at, NodeList body, const char *name, NodeList handler) {
  Node *n = node_new(p, S_TRY, at->line, at->col);
  ExceptHandler *h = arena_alloc(p->arena, sizeof *h);
  memset(h, 0, sizeof *h);
  h->type = mk_name(p, at, "BaseException");
  h->name = name;
  h->body = handler;
  h->line = at->line;
  h->col = at->col;
  n->u.try_.body = body;
  n->u.try_.handlers = h;
  n->u.try_.nhandlers = 1;
  return n;
}

static const char *hidden_name(Parser *p, const char *stem, int id) {
  char buf[32];
  int len = snprintf(buf, sizeof buf, ".%s%d", stem, id);
  return arena_strndup(p->arena, buf, (size_t)len);
}

static void parse_except_star(Parser *p, Node *n) {
  int id = p->star_tries++;
  const char *exc = hidden_name(p, "exc", id), *st = hidden_name(p, "st", id), *m = hidden_name(p, "m", id),
             *r = hidden_name(p, "r", id);
  Vec out;
  memset(&out, 0, sizeof out);
  Node *first = mk_assign(p, n, st, mk_method_call(p, n, "__except_star__", NULL, mk_name(p, n, exc)));
  vec_push(p->arena, &out, &first, sizeof first);
  while (tok(p)->kind == KW_EXCEPT) {
    const Token *et = advance(p);
    if (!parser_accept(p, TK_STAR)) parser_fail(p, "SyntaxError", et->line, et->col, "cannot have both 'except' and 'except*' on the same 'try'");
    if (tok(p)->kind == TK_COLON) fail_at_token(p, tok(p), "expected one or more exception types");
    Node *at = node_new(p, S_PASS, et->line, et->col);
    Node *type = parse_expr(p);
    const char *name = parse_optional_as(p);
    bool outer = p->in_star, outer_loop = p->in_star_loop;
    p->in_star = p->in_star_loop = true;
    NodeList body = parse_colon_block(p);
    p->in_star = outer;
    p->in_star_loop = outer_loop;
    Node *match = mk_assign(p, at, m, mk_method_call(p, at, st, "match", type));
    Node *again = node_new(p, S_RAISE, et->line, et->col);
    again->u.raise.exc = mk_name(p, at, m);
    Node *inner = mk_try(p, at, single(p, again), name ? name : hidden_name(p, "e", id), body);
    Node *note = mk_expr(p, at, mk_method_call(p, at, st, "raised", mk_name(p, at, r)));
    Node *guard = mk_try(p, at, single(p, inner), r, single(p, note));
    Node *when = node_new(p, S_IF, et->line, et->col);
    when->u.if_.test = mk_name(p, at, m);
    when->u.if_.body = single(p, guard);
    vec_push(p->arena, &out, &match, sizeof match);
    vec_push(p->arena, &out, &when, sizeof when);
  }
  Node *finish = mk_expr(p, n, mk_method_call(p, n, st, "finish", NULL));
  vec_push(p->arena, &out, &finish, sizeof finish);
  Node *catch_all = mk_try(p, n, n->u.try_.body, exc, vec_nodes(&out));
  n->u.try_.handlers = catch_all->u.try_.handlers;
  n->u.try_.nhandlers = 1;
}

/* try_stmt: 'try' ':' block (except_clause+ ['else' ':' block] ['finally' ':' block] | 'finally' ':' block) */
static Node *parse_try(Parser *p) {
  const Token *t = advance(p);
  Node *n = node_new(p, S_TRY, t->line, t->col);
  n->u.try_.body = parse_colon_block(p);
  Vec handlers;
  memset(&handlers, 0, sizeof handlers);
  bool star = tok(p)->kind == KW_EXCEPT && p->toks[p->pos + 1].kind == TK_STAR;
  if (star) parse_except_star(p, n);
  while (!star && tok(p)->kind == KW_EXCEPT) {
    const Token *et = advance(p);
    if (tok(p)->kind == TK_STAR) parser_fail(p, "SyntaxError", et->line, et->col, "cannot have both 'except' and 'except*' on the same 'try'");
    ExceptHandler h;
    memset(&h, 0, sizeof h);
    h.line = et->line;
    h.col = et->col;
    if (tok(p)->kind != TK_COLON) {
      h.type = parse_expr(p);
      h.name = parse_optional_as(p);
    }
    h.body = parse_colon_block(p);
    vec_push(p->arena, &handlers, &h, sizeof h);
  }
  if (!star) {
    n->u.try_.handlers = handlers.data;
    n->u.try_.nhandlers = handlers.n;
  }
  if (n->u.try_.nhandlers > 0) n->u.try_.orelse = parse_optional_else(p);
  if (parser_accept(p, KW_FINALLY)) {
    n->u.try_.finalbody = parse_colon_block(p);
  } else if (n->u.try_.nhandlers == 0) {
    fail_at_token(p, tok(p), "expected 'except' or 'finally' block");
  }
  return n;
}

/* True if the '(' at the current token opens a parenthesised list of with items:
 * the matching ')' is followed by ':' and the parentheses hold a top-level 'as' or ','. */
static bool with_is_parenthesized(Parser *p) {
  size_t i = p->pos;
  int depth = 0;
  bool has_sep = false;
  for (;; i++) {
    TokKind k = p->toks[i].kind;
    if (k == TK_EOF || k == TK_ERROR) return false;
    if (k == TK_LPAR || k == TK_LSQB || k == TK_LBRACE) depth++;
    if (k == TK_RPAR || k == TK_RSQB || k == TK_RBRACE) depth--;
    if (depth == 1 && (k == KW_AS || k == TK_COMMA)) has_sep = true;
    if (depth == 0) return has_sep && p->toks[i + 1].kind == TK_COLON;
  }
}

/* with_item: expression ['as' star_target] */
static void parse_with_item(Parser *p, Vec *items) {
  WithItem item;
  memset(&item, 0, sizeof item);
  item.context = parse_expr(p);
  if (parser_accept(p, KW_AS)) {
    item.vars = parse_star_target(p);
    check_target(p, item.vars, TARGET_STORE);
  }
  vec_push(p->arena, items, &item, sizeof item);
}

/* with_stmt: 'with' ('(' with_item (',' with_item)* [','] ')' | with_item (',' with_item)*) ':' block */
static Node *parse_with(Parser *p, const Token *start, bool is_async) {
  Node *n = node_new(p, S_WITH, start->line, start->col);
  advance(p);
  n->u.with.is_async = is_async;
  Vec items;
  memset(&items, 0, sizeof items);
  bool paren = tok(p)->kind == TK_LPAR && with_is_parenthesized(p);
  if (paren) advance(p);
  for (;;) {
    parse_with_item(p, &items);
    if (!parser_accept(p, TK_COMMA)) break;
    if (paren && tok(p)->kind == TK_RPAR) break;
  }
  if (paren) expect(p, TK_RPAR, "invalid syntax");
  n->u.with.items = items.data;
  n->u.with.n = items.n;
  n->u.with.body = parse_colon_block(p);
  return n;
}

/* funcdef: ['async'] 'def' NAME '(' params ')' ['->' expression] ':' block */
static Node *parse_funcdef(Parser *p, const Token *start, bool is_async, NodeList decorators) {
  Node *n = node_new(p, S_FUNCDEF, start->line, start->col);
  advance(p);
  n->u.funcdef.is_async = is_async;
  n->u.funcdef.decorators = decorators;
  const Token *named = expect_name(p);
  n->u.funcdef.name = name_text(p, named);
  n->u.funcdef.display = arena_strndup(p->arena, named->start, named->len);
  expect(p, TK_LPAR, "expected '('");
  parse_params(p, &n->u.funcdef.params, false);
  expect(p, TK_RPAR, "invalid syntax");
  if (parser_accept(p, TK_ARROW)) n->u.funcdef.returns = parse_expr(p);
  bool star = p->in_star, star_loop = p->in_star_loop;
  p->in_star = p->in_star_loop = false;
  n->u.funcdef.body = parse_colon_block(p);
  p->in_star = star;
  p->in_star_loop = star_loop;
  return n;
}

/* classdef: 'class' NAME ['(' [arguments] ')'] ':' block */
static Node *parse_classdef(Parser *p, NodeList decorators) {
  const Token *t = advance(p);
  Node *n = node_new(p, S_CLASSDEF, t->line, t->col);
  n->u.classdef.decorators = decorators;
  const Token *named = expect_name(p);
  n->u.classdef.name = name_text(p, named);
  n->u.classdef.display = arena_strndup(p->arena, named->start, named->len);
  if (parser_accept(p, TK_LPAR)) {
    parse_call_args(p, &n->u.classdef.bases, &n->u.classdef.keywords, &n->u.classdef.nkeywords);
  }
  const char *outer = p->class_name;
  p->class_name = n->u.classdef.name;
  n->u.classdef.body = parse_colon_block(p);
  p->class_name = outer;
  return n;
}

/* async_stmt: 'async' (funcdef | for_stmt | with_stmt) */
static Node *parse_async(Parser *p, NodeList decorators) {
  const Token *start = advance(p);
  switch (tok(p)->kind) {
    case KW_DEF: return parse_funcdef(p, start, true, decorators);
    case KW_FOR: return parse_for(p, start, true);
    case KW_WITH: return parse_with(p, start, true);
    default: fail_at_token(p, tok(p), "invalid syntax");
  }
}

/* decorated: ('@' named_expression NEWLINE)+ (funcdef | classdef) */
static Node *parse_decorated(Parser *p) {
  Vec decos;
  memset(&decos, 0, sizeof decos);
  while (parser_accept(p, TK_AT)) {
    Node *d = parse_named_expr(p);
    vec_push(p->arena, &decos, &d, sizeof d);
    expect(p, TK_NEWLINE, "invalid syntax");
  }
  NodeList list = vec_nodes(&decos);
  switch (tok(p)->kind) {
    case KW_DEF: return parse_funcdef(p, tok(p), false, list);
    case KW_CLASS: return parse_classdef(p, list);
    case KW_ASYNC:
      if (tok_at(p, 1)->kind == KW_DEF) return parse_async(p, list);
      fail_at_token(p, tok_at(p, 1), "invalid syntax");
    default: fail_at_token(p, tok(p), "invalid syntax");
  }
}

static void parse_statement(Parser *p, Vec *out) {
  const Token *t = tok(p);
  if (t->kind == TK_INDENT) parser_fail(p, "IndentationError", t->line, t->col, "unexpected indent");
  parser_enter(p);
  NodeList none = {NULL, 0};
  Node *n = NULL;
  switch (t->kind) {
    case KW_IF: n = parse_if(p); break;
    case KW_WHILE: n = parse_while(p); break;
    case KW_FOR: n = parse_for(p, t, false); break;
    case KW_TRY: n = parse_try(p); break;
    case KW_WITH: n = parse_with(p, t, false); break;
    case KW_DEF: n = parse_funcdef(p, t, false, none); break;
    case KW_CLASS: n = parse_classdef(p, none); break;
    case KW_ASYNC: n = parse_async(p, none); break;
    case TK_AT: n = parse_decorated(p); break;
    case TK_NAME: n = parse_match(p); break;
    default: break;
  }
  if (n) vec_push(p->arena, out, &n, sizeof n);
  else parse_simple_stmts(p, out);
  parser_leave(p);
}

/* ---------- entry points ---------- */

static void parse_file(Parser *p, Module *out) {
  Vec body;
  memset(&body, 0, sizeof body);
  while (tok(p)->kind != TK_EOF) parse_statement(p, &body);
  out->body = vec_nodes(&body);
}

static bool run_module(Parser *p, Module *out) {
  if (setjmp(p->jb)) return false;
  parse_file(p, out);
  return true;
}

static Node *run_expression(Parser *p) {
  if (setjmp(p->jb)) return NULL;
  Node *n = parse_star_exprs(p, false);
  if (tok(p)->kind != TK_EOF) fail_at_token(p, tok(p), "invalid syntax");
  return n;
}

static void fail_utf8(const char *src, size_t bad, ParseError *err) {
  int line = 1;
  size_t line_start = 0;
  for (size_t i = 0; i < bad; i++) {
    if (src[i] == '\n') {
      line++;
      line_start = i + 1;
    }
  }
  snprintf(err->message, sizeof err->message, "invalid UTF-8 byte sequence");
  err->kind = "SyntaxError";
  err->line = line;
  err->col = (int)(bad - line_start);
}

bool parse_module(Arena *arena, const char *src, Module *out, ParseError *err) {
  memset(out, 0, sizeof *out);
  memset(err, 0, sizeof *err);
  if ((unsigned char)src[0] == 0xEF && (unsigned char)src[1] == 0xBB && (unsigned char)src[2] == 0xBF) src += 3;
  size_t bad = 0;
  if (!utf8_valid(src, &bad)) {
    fail_utf8(src, bad, err);
    return false;
  }
  TokenVec tv;
  memset(&tv, 0, sizeof tv);
  lex_source(arena, src, 1, 0, false, &tv);
  Parser p;
  memset(&p, 0, sizeof p);
  p.arena = arena;
  p.toks = tv.v;
  p.err = err;
  bool ok = run_module(&p, out);
  tokenvec_free(&tv);
  if (!ok) memset(out, 0, sizeof *out);
  return ok;
}

/* Parses `text` (a lexer-joined expression, newlines are whitespace) with its first character at line:col. */
static Node *parse_text_expression(Arena *arena, const char *text, int line, int col, int depth, const char *class_name,
                                   ParseError *err) {
  TokenVec tv;
  memset(&tv, 0, sizeof tv);
  lex_source(arena, text, line, col, true, &tv);
  Parser p;
  memset(&p, 0, sizeof p);
  p.arena = arena;
  p.toks = tv.v;
  p.depth = depth;
  p.class_name = class_name;
  p.err = err;
  Node *n = run_expression(&p);
  tokenvec_free(&tv);
  return n;
}

Node *parse_expression(Arena *arena, const char *src, ParseError *err) {
  memset(err, 0, sizeof *err);
  size_t bad = 0;
  if (!utf8_valid(src, &bad)) {
    fail_utf8(src, bad, err);
    return NULL;
  }
  return parse_text_expression(arena, src, 1, 0, 0, NULL, err);
}

/* Parses an expression embedded in the text of the enclosing source (an f-string field). */
Node *parse_expr_source(Parser *parent, const char *text, size_t len, int line, int col) {
  char *src = arena_strndup(parent->arena, text, len);
  ParseError err;
  Node *n = parse_text_expression(parent->arena, src, line, col, parent->depth, parent->class_name, &err);
  if (!n) parser_fail(parent, err.kind, err.line, err.col, "%s", err.message);
  return n;
}
