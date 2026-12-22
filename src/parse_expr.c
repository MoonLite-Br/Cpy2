/* parse_expr.c - expressions, comprehensions, calls and assignment-target validation. */
#include <string.h>

#include "parse.h"

static Node *parse_atom(Parser *p);
static Node *parse_star_named(Parser *p);

/* ---------- helpers ---------- */

static const char *name_of(Parser *p, const Token *t) { return arena_strndup(p->arena, t->start, t->len); }

static void push_node(Parser *p, Vec *v, Node *n) { vec_push(p->arena, v, &n, sizeof n); }

static Node *new_at_node(Parser *p, NodeKind kind, const Node *at) { return node_new(p, kind, at->line, at->col); }

static Node *new_at_token(Parser *p, NodeKind kind, const Token *t) { return node_new(p, kind, t->line, t->col); }

static Node *make_starred(Parser *p, const Token *star, Node *value) {
  Node *n = new_at_token(p, E_STARRED, star);
  n->u.child = value;
  return n;
}

/* ---------- expression (conditional expressions and lambda) ---------- */

/* lambdef: 'lambda' [params] ':' expression */
static Node *parse_lambda(Parser *p) {
  const Token *t = advance(p);
  Node *n = new_at_token(p, E_LAMBDA, t);
  parser_enter(p);
  parse_params(p, &n->u.lambda.params, true);
  expect(p, TK_COLON, "expected ':'");
  n->u.lambda.body = parse_expr(p);
  parser_leave(p);
  return n;
}

/* expression: disjunction ['if' disjunction 'else' expression] | lambdef */
Node *parse_expr(Parser *p) {
  if (tok(p)->kind == KW_LAMBDA) return parse_lambda(p);
  parser_enter(p);
  Node *body = parse_disjunction(p);
  if (parser_accept(p, KW_IF)) {
    Node *n = new_at_node(p, E_IFEXP, body);
    n->u.ifexp.body = body;
    n->u.ifexp.test = parse_disjunction(p);
    expect(p, KW_ELSE, "expected 'else' after 'if' expression");
    n->u.ifexp.orelse = parse_expr(p);
    body = n;
  }
  parser_leave(p);
  return body;
}

/* named_expression: NAME ':=' expression | expression */
Node *parse_named_expr(Parser *p) {
  Node *e = parse_expr(p);
  if (tok(p)->kind != TK_WALRUS) return e;
  if (e->kind != E_NAME) {
    parser_fail(p, "SyntaxError", e->line, e->col, "cannot use assignment expressions with %s", describe_node(e));
  }
  advance(p);
  Node *n = new_at_node(p, E_WALRUS, e);
  n->u.walrus.name = e->u.name;
  n->u.walrus.value = parse_expr(p);
  return n;
}

/* star_named_expression: '*' bitwise_or | named_expression */
static Node *parse_star_named(Parser *p) {
  if (tok(p)->kind != TK_STAR) return parse_named_expr(p);
  const Token *star = advance(p);
  return make_starred(p, star, parse_bitor(p));
}

/* star_expressions: star_expression (',' star_expression)* [','] -> a tuple if there is a comma */
Node *parse_star_exprs(Parser *p, bool allow_bare_star) {
  Node *first;
  if (tok(p)->kind == TK_STAR) {
    const Token *star = advance(p);
    first = make_starred(p, star, parse_bitor(p));
  } else {
    first = parse_expr(p);
  }
  if (tok(p)->kind != TK_COMMA) {
    if (first->kind == E_STARRED && !allow_bare_star) {
      parser_fail(p, "SyntaxError", first->line, first->col, "can't use starred expression here");
    }
    return first;
  }
  Vec elts;
  memset(&elts, 0, sizeof elts);
  push_node(p, &elts, first);
  while (parser_accept(p, TK_COMMA) && tok_starts_expr(tok(p)->kind)) {
    if (tok(p)->kind == TK_STAR) {
      const Token *star = advance(p);
      push_node(p, &elts, make_starred(p, star, parse_bitor(p)));
    } else {
      push_node(p, &elts, parse_expr(p));
    }
  }
  Node *n = new_at_node(p, E_TUPLE, first);
  n->u.elts = vec_nodes(&elts);
  return n;
}

/* yield_expr: 'yield' 'from' expression | 'yield' [star_expressions] */
Node *parse_yield(Parser *p) {
  const Token *t = advance(p);
  if (parser_accept(p, KW_FROM)) {
    Node *n = new_at_token(p, E_YIELD_FROM, t);
    n->u.child = parse_expr(p);
    return n;
  }
  Node *n = new_at_token(p, E_YIELD, t);
  if (tok_starts_expr(tok(p)->kind)) n->u.child = parse_star_exprs(p, false);
  return n;
}

/* ---------- boolean and comparison operators ---------- */

static Node *parse_boolop_chain(Parser *p, Node *(*operand)(Parser *), TokKind op, bool is_and) {
  Node *first = operand(p);
  if (tok(p)->kind != op) return first;
  Vec values;
  memset(&values, 0, sizeof values);
  push_node(p, &values, first);
  while (parser_accept(p, op)) push_node(p, &values, operand(p));
  Node *n = new_at_node(p, E_BOOLOP, first);
  n->u.boolop.is_and = is_and;
  n->u.boolop.values = vec_nodes(&values);
  return n;
}

static Node *parse_inversion(Parser *p);

static Node *parse_comparison(Parser *p);

/* inversion: 'not' inversion | comparison */
static Node *parse_conjunction(Parser *p) { return parse_boolop_chain(p, parse_inversion, KW_AND, true); }

/* disjunction: conjunction ('or' conjunction)* ; conjunction: inversion ('and' inversion)* */
Node *parse_disjunction(Parser *p) { return parse_boolop_chain(p, parse_conjunction, KW_OR, false); }

static Node *parse_inversion(Parser *p) {
  const Token *t = tok(p);
  if (t->kind != KW_NOT) return parse_comparison(p);
  advance(p);
  parser_enter(p);
  Node *n = new_at_token(p, E_UNARY, t);
  n->u.unary.op = U_NOT;
  n->u.unary.operand = parse_inversion(p);
  parser_leave(p);
  return n;
}

/* Recognises a comparison operator at the current token and consumes it. */
static bool accept_compare_op(Parser *p, CmpOp *op) {
  switch (tok(p)->kind) {
    case TK_EQ: *op = C_EQ; break;
    case TK_NE: *op = C_NE; break;
    case TK_LT: *op = C_LT; break;
    case TK_LE: *op = C_LE; break;
    case TK_GT: *op = C_GT; break;
    case TK_GE: *op = C_GE; break;
    case KW_IN: *op = C_IN; break;
    case KW_IS:
      advance(p);
      *op = parser_accept(p, KW_NOT) ? C_ISNOT : C_IS;
      return true;
    case KW_NOT:
      if (tok_at(p, 1)->kind != KW_IN) return false;
      advance(p);
      *op = C_NOTIN;
      break;
    default: return false;
  }
  advance(p);
  return true;
}

/* comparison: bitwise_or (compare_op bitwise_or)* */
static Node *parse_comparison(Parser *p) {
  Node *left = parse_bitor(p);
  Vec ops;
  Vec rights;
  CmpOp op;
  memset(&ops, 0, sizeof ops);
  memset(&rights, 0, sizeof rights);
  while (accept_compare_op(p, &op)) {
    vec_push(p->arena, &ops, &op, sizeof op);
    push_node(p, &rights, parse_bitor(p));
  }
  if (ops.n == 0) return left;
  Node *n = new_at_node(p, E_COMPARE, left);
  n->u.compare.left = left;
  n->u.compare.ops = ops.data;
  n->u.compare.comparators = rights.data;
  n->u.compare.n = ops.n;
  return n;
}

/* ---------- arithmetic ---------- */

typedef struct BinInfo {
  BinOp op;
  int prec;
} BinInfo;

static bool bin_info(TokKind k, BinInfo *out) {
  switch (k) {
    case TK_PIPE: out->op = B_BITOR; out->prec = 1; return true;
    case TK_CARET: out->op = B_BITXOR; out->prec = 2; return true;
    case TK_AMP: out->op = B_BITAND; out->prec = 3; return true;
    case TK_LSHIFT: out->op = B_LSHIFT; out->prec = 4; return true;
    case TK_RSHIFT: out->op = B_RSHIFT; out->prec = 4; return true;
    case TK_PLUS: out->op = B_ADD; out->prec = 5; return true;
    case TK_MINUS: out->op = B_SUB; out->prec = 5; return true;
    case TK_STAR: out->op = B_MUL; out->prec = 6; return true;
    case TK_SLASH: out->op = B_DIV; out->prec = 6; return true;
    case TK_DSLASH: out->op = B_FLOORDIV; out->prec = 6; return true;
    case TK_PERCENT: out->op = B_MOD; out->prec = 6; return true;
    case TK_AT: out->op = B_MATMUL; out->prec = 6; return true;
    default: return false;
  }
}

static Node *make_binary(Parser *p, BinOp op, Node *left, Node *right) {
  Node *n = new_at_node(p, E_BINARY, left);
  n->u.binary.op = op;
  n->u.binary.left = left;
  n->u.binary.right = right;
  return n;
}

static Node *parse_factor(Parser *p);

/* Precedence climbing over | ^ & << >> + - * / // % @ (all left associative). */
static Node *parse_binary(Parser *p, int min_prec) {
  Node *left = parse_factor(p);
  for (;;) {
    BinInfo bi;
    if (!bin_info(tok(p)->kind, &bi) || bi.prec < min_prec) return left;
    advance(p);
    Node *right = parse_binary(p, bi.prec + 1);
    left = make_binary(p, bi.op, left, right);
  }
}

Node *parse_arith(Parser *p) { return parse_binary(p, 5); }

/* bitwise_or: the lowest binary level */
Node *parse_bitor(Parser *p) { return parse_binary(p, 1); }

/* await_primary: ['await'] primary */
static Node *parse_primary(Parser *p);

static Node *parse_await_primary(Parser *p) {
  const Token *t = tok(p);
  if (t->kind != KW_AWAIT) return parse_primary(p);
  advance(p);
  Node *n = new_at_token(p, E_AWAIT, t);
  n->u.child = parse_primary(p);
  return n;
}

/* power: await_primary ['**' factor]  (right associative, binds tighter than unary minus on its left) */
static Node *parse_power(Parser *p) {
  Node *base = parse_await_primary(p);
  if (tok(p)->kind != TK_DSTAR) return base;
  advance(p);
  parser_enter(p);
  Node *exp = parse_factor(p);
  parser_leave(p);
  return make_binary(p, B_POW, base, exp);
}

/* factor: ('+' | '-' | '~') factor | power */
static Node *parse_factor(Parser *p) {
  const Token *t = tok(p);
  UnOp op;
  if (t->kind == TK_MINUS) op = U_NEG;
  else if (t->kind == TK_PLUS) op = U_POS;
  else if (t->kind == TK_TILDE) op = U_INVERT;
  else return parse_power(p);
  advance(p);
  parser_enter(p);
  Node *n = new_at_token(p, E_UNARY, t);
  n->u.unary.op = op;
  n->u.unary.operand = parse_factor(p);
  parser_leave(p);
  return n;
}

/* ---------- calls and subscripts ---------- */

static void check_duplicate_keyword(Parser *p, const Vec *kws, const Node *name_node) {
  const Keyword *k = kws->data;
  for (size_t i = 0; i < kws->n; i++) {
    if (k[i].name && strcmp(k[i].name, name_node->u.name) == 0) {
      parser_fail(p, "SyntaxError", name_node->line, name_node->col, "keyword argument repeated: %s", name_node->u.name);
    }
  }
}

static Node *parse_comp_rest(Parser *p, NodeKind kind, Node *elt, Node *key, const Node *at);

static bool at_comp_for(Parser *p) {
  TokKind k = tok(p)->kind;
  return k == KW_FOR || (k == KW_ASYNC && tok_at(p, 1)->kind == KW_FOR);
}

/* Mutable state while collecting call arguments. */
typedef struct ArgState {
  Vec args;
  Vec kws;
  bool seen_kw;
  bool seen_kwunpack;
} ArgState;

static void parse_keyword_arg(Parser *p, ArgState *st, Node *name) {
  if (name->kind != E_NAME) {
    parser_fail(p, "SyntaxError", name->line, name->col, "expression cannot contain assignment, perhaps you meant \"==\"?");
  }
  advance(p);
  check_duplicate_keyword(p, &st->kws, name);
  Keyword k;
  k.name = name->u.name;
  k.value = parse_expr(p);
  vec_push(p->arena, &st->kws, &k, sizeof k);
  st->seen_kw = true;
}

static void parse_one_arg(Parser *p, ArgState *st) {
  if (tok(p)->kind == TK_STAR) {
    const Token *star = advance(p);
    push_node(p, &st->args, make_starred(p, star, parse_expr(p)));
    return;
  }
  if (tok(p)->kind == TK_DSTAR) {
    advance(p);
    Keyword k;
    k.name = NULL;
    k.value = parse_expr(p);
    vec_push(p->arena, &st->kws, &k, sizeof k);
    st->seen_kwunpack = true;
    return;
  }
  Node *e = parse_named_expr(p);
  if (tok(p)->kind == TK_ASSIGN) {
    parse_keyword_arg(p, st, e);
  } else if (at_comp_for(p)) {
    if (st->args.n > 0 || st->kws.n > 0) {
      parser_fail(p, "SyntaxError", e->line, e->col, "Generator expression must be parenthesized");
    }
    push_node(p, &st->args, parse_comp_rest(p, E_GENEXP, e, NULL, e));
  } else if (st->seen_kwunpack) {
    parser_fail(p, "SyntaxError", e->line, e->col, "positional argument follows keyword argument unpacking");
  } else if (st->seen_kw) {
    parser_fail(p, "SyntaxError", e->line, e->col, "positional argument follows keyword argument");
  } else {
    push_node(p, &st->args, e);
  }
}

/* arguments: (starred | named_expression | NAME '=' expression | '**' expression) ... ')'  ('(' already consumed) */
void parse_call_args(Parser *p, NodeList *args, Keyword **kws, size_t *nkw) {
  ArgState st;
  memset(&st, 0, sizeof st);
  while (tok(p)->kind != TK_RPAR) {
    parse_one_arg(p, &st);
    if (!parser_accept(p, TK_COMMA)) break;
  }
  expect(p, TK_RPAR, "invalid syntax");
  *args = vec_nodes(&st.args);
  *kws = st.kws.data;
  *nkw = st.kws.n;
}

/* One subscript item: named_expression | starred | [expression] ':' [expression] [':' [expression]] */
static bool slice_part_follows(Parser *p) {
  TokKind k = tok(p)->kind;
  return k != TK_COLON && k != TK_COMMA && k != TK_RSQB;
}

static Node *parse_slice_item(Parser *p) {
  const Token *start = tok(p);
  Node *lower = NULL;
  if (start->kind == TK_STAR) {
    advance(p);
    return make_starred(p, start, parse_bitor(p));
  }
  if (start->kind != TK_COLON) {
    lower = parse_named_expr(p);
    if (tok(p)->kind != TK_COLON) return lower;
  }
  const Token *colon = advance(p);
  Node *n = lower ? new_at_node(p, E_SLICE, lower) : new_at_token(p, E_SLICE, colon);
  n->u.slice.lower = lower;
  if (slice_part_follows(p)) n->u.slice.upper = parse_expr(p);
  if (parser_accept(p, TK_COLON) && slice_part_follows(p)) n->u.slice.step = parse_expr(p);
  return n;
}

/* slices: slice (',' slice)* [','] -> a tuple if there is a comma */
static Node *parse_subscript_index(Parser *p) {
  Node *first = parse_slice_item(p);
  if (tok(p)->kind != TK_COMMA) return first;
  Vec elts;
  memset(&elts, 0, sizeof elts);
  push_node(p, &elts, first);
  while (parser_accept(p, TK_COMMA) && tok(p)->kind != TK_RSQB) push_node(p, &elts, parse_slice_item(p));
  Node *n = new_at_node(p, E_TUPLE, first);
  n->u.elts = vec_nodes(&elts);
  return n;
}

/* primary: atom ('.' NAME | '(' arguments ')' | '[' slices ']')* */
static Node *parse_primary(Parser *p) {
  Node *n = parse_atom(p);
  for (;;) {
    TokKind k = tok(p)->kind;
    if (k == TK_DOT) {
      advance(p);
      const Token *name = expect(p, TK_NAME, "invalid syntax");
      Node *a = new_at_node(p, E_ATTR, n);
      a->u.attr.value = n;
      a->u.attr.attr = name_of(p, name);
      n = a;
    } else if (k == TK_LPAR) {
      advance(p);
      Node *c = new_at_node(p, E_CALL, n);
      c->u.call.func = n;
      parse_call_args(p, &c->u.call.args, &c->u.call.keywords, &c->u.call.nkeywords);
      n = c;
    } else if (k == TK_LSQB) {
      advance(p);
      Node *s = new_at_node(p, E_SUBSCRIPT, n);
      s->u.subscript.value = n;
      s->u.subscript.index = parse_subscript_index(p);
      expect(p, TK_RSQB, "invalid syntax");
      n = s;
    } else {
      return n;
    }
  }
}

/* ---------- comprehensions ---------- */

/* comp_for: ['async'] 'for' star_targets 'in' disjunction ('if' disjunction)* */
static Comprehension parse_comp_for(Parser *p) {
  Comprehension c;
  memset(&c, 0, sizeof c);
  c.is_async = parser_accept(p, KW_ASYNC);
  expect(p, KW_FOR, "invalid syntax");
  c.target = parse_target_list(p);
  expect(p, KW_IN, "invalid syntax");
  c.iter = parse_disjunction(p);
  Vec ifs;
  memset(&ifs, 0, sizeof ifs);
  while (parser_accept(p, KW_IF)) push_node(p, &ifs, parse_disjunction(p));
  c.ifs = vec_nodes(&ifs);
  return c;
}

/* Builds a comprehension node once its element (and key) has been parsed; the current token is 'for'. */
static Node *parse_comp_rest(Parser *p, NodeKind kind, Node *elt, Node *key, const Node *at) {
  Node *n = new_at_node(p, kind, at);
  Vec gens;
  memset(&gens, 0, sizeof gens);
  while (at_comp_for(p)) {
    Comprehension c = parse_comp_for(p);
    vec_push(p->arena, &gens, &c, sizeof c);
  }
  n->u.comp.elt = elt;
  n->u.comp.key = key;
  n->u.comp.gens = gens.data;
  n->u.comp.ngens = gens.n;
  return n;
}

/* ---------- displays ---------- */

static void reject_bare_star(Parser *p, const Node *e) {
  if (e->kind == E_STARRED) parser_fail(p, "SyntaxError", e->line, e->col, "iterable unpacking cannot be used in comprehension");
}

/* '(' ')' | '(' yield_expr ')' | '(' star_named ')' | '(' star_named ',' ... ')' | '(' named_expr comp_for ')' */
static Node *parse_paren(Parser *p) {
  const Token *open = advance(p);
  if (parser_accept(p, TK_RPAR)) {
    Node *n = new_at_token(p, E_TUPLE, open);
    return n;
  }
  if (tok(p)->kind == KW_YIELD) {
    Node *y = parse_yield(p);
    expect(p, TK_RPAR, "invalid syntax");
    return y;
  }
  Node *first = parse_star_named(p);
  if (at_comp_for(p)) {
    reject_bare_star(p, first);
    Node *g = parse_comp_rest(p, E_GENEXP, first, NULL, first);
    g->line = open->line;
    g->col = open->col;
    expect(p, TK_RPAR, "invalid syntax");
    return g;
  }
  if (tok(p)->kind != TK_COMMA) {
    if (first->kind == E_STARRED) parser_fail(p, "SyntaxError", first->line, first->col, "can't use starred expression here");
    expect(p, TK_RPAR, "invalid syntax");
    return first;
  }
  Vec elts;
  memset(&elts, 0, sizeof elts);
  push_node(p, &elts, first);
  while (parser_accept(p, TK_COMMA) && tok(p)->kind != TK_RPAR) push_node(p, &elts, parse_star_named(p));
  expect(p, TK_RPAR, "invalid syntax");
  Node *n = new_at_token(p, E_TUPLE, open);
  n->u.elts = vec_nodes(&elts);
  return n;
}

/* list display or comprehension */
static Node *parse_list(Parser *p) {
  const Token *open = advance(p);
  Node *n = new_at_token(p, E_LIST, open);
  if (parser_accept(p, TK_RSQB)) return n;
  Node *first = parse_star_named(p);
  if (at_comp_for(p)) {
    reject_bare_star(p, first);
    Node *c = parse_comp_rest(p, E_LISTCOMP, first, NULL, first);
    c->line = open->line;
    c->col = open->col;
    expect(p, TK_RSQB, "invalid syntax");
    return c;
  }
  Vec elts;
  memset(&elts, 0, sizeof elts);
  push_node(p, &elts, first);
  while (parser_accept(p, TK_COMMA) && tok(p)->kind != TK_RSQB) push_node(p, &elts, parse_star_named(p));
  expect(p, TK_RSQB, "invalid syntax");
  n->u.elts = vec_nodes(&elts);
  return n;
}

/* dict_item (after the first): expression ':' expression | '**' bitwise_or */
static void parse_dict_item(Parser *p, Vec *keys, Vec *values) {
  Node *key = NULL;
  if (parser_accept(p, TK_DSTAR)) {
    push_node(p, values, parse_bitor(p));
  } else {
    key = parse_expr(p);
    expect(p, TK_COLON, "invalid syntax");
    push_node(p, values, parse_expr(p));
  }
  push_node(p, keys, key);
}

/* Parses the remaining dict items and the closing brace; `keys`/`values` may hold a first pair. */
static Node *finish_dict(Parser *p, const Token *open, Vec *keys, Vec *values) {
  if (keys->n == 0 && tok(p)->kind != TK_RBRACE) parse_dict_item(p, keys, values);
  while (parser_accept(p, TK_COMMA) && tok(p)->kind != TK_RBRACE) parse_dict_item(p, keys, values);
  expect(p, TK_RBRACE, "invalid syntax");
  Node *n = new_at_token(p, E_DICT, open);
  n->u.dict.keys = keys->data;
  n->u.dict.values = values->data;
  n->u.dict.n = keys->n;
  return n;
}

/* set display or comprehension; `first` was parsed already */
static Node *finish_set(Parser *p, const Token *open, Node *first) {
  Node *n;
  if (at_comp_for(p)) {
    reject_bare_star(p, first);
    n = parse_comp_rest(p, E_SETCOMP, first, NULL, first);
  } else {
    Vec elts;
    memset(&elts, 0, sizeof elts);
    push_node(p, &elts, first);
    while (parser_accept(p, TK_COMMA) && tok(p)->kind != TK_RBRACE) push_node(p, &elts, parse_star_named(p));
    n = new_at_token(p, E_SET, open);
    n->u.elts = vec_nodes(&elts);
  }
  n->line = open->line;
  n->col = open->col;
  expect(p, TK_RBRACE, "invalid syntax");
  return n;
}

/* '{' '}' | dict display | dict comprehension | set display | set comprehension */
static Node *parse_brace(Parser *p) {
  const Token *open = advance(p);
  Vec keys;
  Vec values;
  memset(&keys, 0, sizeof keys);
  memset(&values, 0, sizeof values);
  if (tok(p)->kind == TK_RBRACE || tok(p)->kind == TK_DSTAR) return finish_dict(p, open, &keys, &values);
  Node *first = parse_star_named(p);
  if (tok(p)->kind != TK_COLON) return finish_set(p, open, first);
  reject_bare_star(p, first);
  advance(p);
  Node *value = parse_expr(p);
  if (at_comp_for(p)) {
    Node *c = parse_comp_rest(p, E_DICTCOMP, value, first, first);
    c->line = open->line;
    c->col = open->col;
    expect(p, TK_RBRACE, "invalid syntax");
    return c;
  }
  push_node(p, &keys, first);
  push_node(p, &values, value);
  return finish_dict(p, open, &keys, &values);
}

/* ---------- atoms ---------- */

static Node *parse_number(Parser *p) {
  const Token *t = advance(p);
  NodeKind kind = t->kind == TK_INT ? E_INT : t->kind == TK_FLOAT ? E_FLOAT : E_IMAG;
  Node *n = new_at_token(p, kind, t);
  n->u.num.i = t->u.num.i;
  n->u.num.f = t->u.num.f;
  n->u.num.big = t->u.num.big;
  return n;
}

/* atom: NAME | NUMBER | STRING+ | None | True | False | '...' | group | list | dict/set */
static Node *parse_atom(Parser *p) {
  const Token *t = tok(p);
  switch (t->kind) {
    case TK_NAME: {
      advance(p);
      Node *n = new_at_token(p, E_NAME, t);
      n->u.name = name_of(p, t);
      return n;
    }
    case TK_INT: case TK_FLOAT: case TK_IMAG: return parse_number(p);
    case TK_STRING: return parse_strings(p);
    case KW_NONE: advance(p); return new_at_token(p, E_NONE, t);
    case KW_TRUE: advance(p); return new_at_token(p, E_TRUE, t);
    case KW_FALSE: advance(p); return new_at_token(p, E_FALSE, t);
    case TK_ELLIPSIS: advance(p); return new_at_token(p, E_ELLIPSIS, t);
    case TK_LPAR: return parse_paren(p);
    case TK_LSQB: return parse_list(p);
    case TK_LBRACE: return parse_brace(p);
    default: fail_at_token(p, t, "invalid syntax");
  }
}

/* ---------- assignment targets ---------- */

const char *describe_node(const Node *n) {
  switch (n->kind) {
    case E_CALL: return "function call";
    case E_INT: case E_FLOAT: case E_IMAG: case E_STR: case E_BYTES: return "literal";
    case E_ELLIPSIS: return "ellipsis";
    case E_NONE: return "None";
    case E_TRUE: return "True";
    case E_FALSE: return "False";
    case E_FSTRING: return "f-string expression";
    case E_COMPARE: return "comparison";
    case E_IFEXP: return "conditional expression";
    case E_LAMBDA: return "lambda";
    case E_LISTCOMP: return "list comprehension";
    case E_SETCOMP: return "set comprehension";
    case E_DICTCOMP: return "dict comprehension";
    case E_GENEXP: return "generator expression";
    case E_DICT: return "dict literal";
    case E_SET: return "set display";
    case E_AWAIT: return "await expression";
    case E_YIELD: case E_YIELD_FROM: return "yield expression";
    case E_WALRUS: return "named expression";
    case E_ATTR: return "attribute";
    case E_SUBSCRIPT: return "subscript";
    case E_STARRED: return "starred";
    case E_TUPLE: return "tuple";
    case E_LIST: return "list";
    default: return "expression";
  }
}

static void check_elements(Parser *p, const Node *n, TargetCtx ctx) {
  int stars = 0;
  for (size_t i = 0; i < n->u.elts.n; i++) {
    Node *e = n->u.elts.v[i];
    if (e->kind == E_STARRED && ++stars > 1) {
      parser_fail(p, "SyntaxError", e->line, e->col, "multiple starred expressions in assignment");
    }
    check_target(p, e, ctx);
  }
}

/* Validates an assignment (or del) target, raising "cannot assign to ..." for anything else. */
void check_target(Parser *p, Node *n, TargetCtx ctx) {
  const char *verb = ctx == TARGET_STORE ? "assign to" : "delete";
  switch (n->kind) {
    case E_NAME: case E_ATTR: case E_SUBSCRIPT:
      return;
    case E_TUPLE: case E_LIST:
      check_elements(p, n, ctx);
      return;
    case E_STARRED:
      if (ctx == TARGET_DEL) parser_fail(p, "SyntaxError", n->line, n->col, "cannot delete starred");
      check_target(p, n->u.child, ctx);
      return;
    default:
      parser_fail(p, "SyntaxError", n->line, n->col, "cannot %s %s", verb, describe_node(n));
  }
}

/* star_target: '*' bitwise_or | bitwise_or */
Node *parse_star_target(Parser *p) {
  if (tok(p)->kind != TK_STAR) return parse_bitor(p);
  const Token *star = advance(p);
  return make_starred(p, star, parse_bitor(p));
}

/* star_targets: star_target (',' star_target)* [','] ; validated; a lone '*x' is rejected */
Node *parse_target_list(Parser *p) {
  Node *first = parse_star_target(p);
  Node *result = first;
  if (tok(p)->kind == TK_COMMA) {
    Vec elts;
    memset(&elts, 0, sizeof elts);
    push_node(p, &elts, first);
    while (parser_accept(p, TK_COMMA) && tok_starts_expr(tok(p)->kind)) push_node(p, &elts, parse_star_target(p));
    result = new_at_node(p, E_TUPLE, first);
    result->u.elts = vec_nodes(&elts);
  } else if (first->kind == E_STARRED) {
    parser_fail(p, "SyntaxError", first->line, first->col, "starred assignment target must be in a list or tuple");
  }
  check_target(p, result, TARGET_STORE);
  return result;
}
