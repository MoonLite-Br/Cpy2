/* parse_match.c - the match statement and its patterns.  `match` and `case` are soft keywords: they are ordinary
 * names everywhere except at the start of a statement that has the shape of a match statement. */
#include <string.h>

#include "parse.h"

static bool is_word(const Token *t, const char *word) {
  size_t n = strlen(word);
  return t->kind == TK_NAME && t->len == n && memcmp(t->start, word, n) == 0;
}

static const char *name_text(Parser *p, const Token *t) { return arena_strndup(p->arena, t->start, t->len); }

/* The wildcard `_` binds nothing: it is a NULL name. */
static const char *bind_name(Parser *p, const Token *t) { return is_word(t, "_") ? NULL : name_text(p, t); }

static void push(Parser *p, Vec *v, Node *n) { vec_push(p->arena, v, &n, sizeof n); }

static Node *parse_pattern(Parser *p);
static Node *parse_maybe_star(Parser *p);

/* NAME ('.' NAME)* as an expression */
static Node *parse_dotted(Parser *p) {
  const Token *t = expect(p, TK_NAME, "invalid syntax");
  Node *n = node_new(p, E_NAME, t->line, t->col);
  n->u.name = name_text(p, t);
  while (tok(p)->kind == TK_DOT) {
    advance(p);
    const Token *a = expect(p, TK_NAME, "invalid syntax");
    Node *m = node_new(p, E_ATTR, t->line, t->col);
    m->u.attr.value = n;
    m->u.attr.attr = name_text(p, a);
    n = m;
  }
  return n;
}

static bool real_number(const Node *n) {
  if (n->kind == E_INT || n->kind == E_FLOAT) return true;
  return n->kind == E_UNARY && n->u.unary.op == U_NEG && (n->u.unary.operand->kind == E_INT || n->u.unary.operand->kind == E_FLOAT);
}

static bool imag_number(const Node *n) {
  if (n->kind == E_IMAG) return true;
  return n->kind == E_UNARY && n->u.unary.op == U_NEG && n->u.unary.operand->kind == E_IMAG;
}

/* signed_number | complex_number | strings, as an expression */
static Node *parse_literal_expr(Parser *p) {
  const Token *t = tok(p);
  Node *n = parse_arith(p);
  bool ok = false;
  switch (n->kind) {
    case E_STR: case E_BYTES: ok = true; break;
    case E_INT: case E_FLOAT: case E_IMAG: ok = true; break;
    case E_UNARY: ok = n->u.unary.op == U_NEG && (real_number(n) || imag_number(n)); break;
    case E_BINARY:
      ok = (n->u.binary.op == B_ADD || n->u.binary.op == B_SUB) && real_number(n->u.binary.left) && imag_number(n->u.binary.right);
      break;
    default: break;
  }
  if (!ok) fail_at_token(p, t, "patterns may only match literals and attribute lookups");
  return n;
}

/* A literal, None/True/False or a dotted name usable as a mapping key. */
static Node *parse_key_expr(Parser *p) {
  const Token *t = tok(p);
  switch (t->kind) {
    case KW_NONE: advance(p); return node_new(p, E_NONE, t->line, t->col);
    case KW_TRUE: advance(p); return node_new(p, E_TRUE, t->line, t->col);
    case KW_FALSE: advance(p); return node_new(p, E_FALSE, t->line, t->col);
    case TK_NAME: {
      Node *n = parse_dotted(p);
      if (n->kind != E_ATTR) fail_at_token(p, t, "mapping pattern keys may only match literals and attribute lookups");
      return n;
    }
    case TK_INT: case TK_FLOAT: case TK_IMAG: case TK_STRING: case TK_MINUS: return parse_literal_expr(p);
    default: fail_at_token(p, t, "invalid syntax");
  }
}

static Node *make_value(Parser *p, const Token *t, Node *expr) {
  Node *n = node_new(p, P_VALUE, t->line, t->col);
  n->u.child = expr;
  return n;
}

static Node *parse_sequence_items(Parser *p, const Token *start, TokKind close, Node *first) {
  Node *n = node_new(p, P_SEQ, start->line, start->col);
  Vec items;
  memset(&items, 0, sizeof items);
  if (first) {
    push(p, &items, first);
    if (!parser_accept(p, TK_COMMA)) goto done;
  }
  while (tok(p)->kind != close) {
    push(p, &items, parse_maybe_star(p));
    if (!parser_accept(p, TK_COMMA)) break;
  }
done:
  expect(p, close, close == TK_RPAR ? "invalid syntax: expected ')'" : "invalid syntax: expected ']'");
  n->u.elts = vec_nodes(&items);
  return n;
}

static Node *parse_mapping(Parser *p) {
  const Token *start = advance(p);
  Node *n = node_new(p, P_MAPPING, start->line, start->col);
  Vec keys, pats;
  memset(&keys, 0, sizeof keys);
  memset(&pats, 0, sizeof pats);
  while (tok(p)->kind != TK_RBRACE) {
    if (tok(p)->kind == TK_DSTAR) {
      advance(p);
      const Token *r = expect(p, TK_NAME, "invalid syntax");
      if (is_word(r, "_")) fail_at_token(p, r, "invalid syntax");
      n->u.pat_map.rest = name_text(p, r);
      parser_accept(p, TK_COMMA);
      break;
    }
    push(p, &keys, parse_key_expr(p));
    expect(p, TK_COLON, "invalid syntax: expected ':'");
    push(p, &pats, parse_pattern(p));
    if (!parser_accept(p, TK_COMMA)) break;
  }
  expect(p, TK_RBRACE, "invalid syntax: expected '}'");
  n->u.pat_map.keys = keys.data;
  n->u.pat_map.pats = pats.data;
  n->u.pat_map.n = keys.n;
  return n;
}

static Node *parse_class_pattern(Parser *p, const Token *start, Node *cls) {
  Node *n = node_new(p, P_CLASS, start->line, start->col);
  n->u.pat_cls.cls = cls;
  advance(p);  /* '(' */
  Vec args, kwnames, kwpats;
  memset(&args, 0, sizeof args);
  memset(&kwnames, 0, sizeof kwnames);
  memset(&kwpats, 0, sizeof kwpats);
  while (tok(p)->kind != TK_RPAR) {
    const Token *t = tok(p);
    if (t->kind == TK_NAME && tok_at(p, 1)->kind == TK_ASSIGN) {
      advance(p);
      advance(p);
      const char *kw = name_text(p, t);
      for (size_t i = 0; i < kwnames.n; i++) {
        if (strcmp(((const char **)kwnames.data)[i], kw) == 0) {
          parser_fail(p, "SyntaxError", t->line, t->col, "attribute name repeated in class pattern: %s", kw);
        }
      }
      vec_push(p->arena, &kwnames, &kw, sizeof kw);
      push(p, &kwpats, parse_pattern(p));
    } else {
      if (kwnames.n) fail_at_token(p, t, "positional patterns follow keyword patterns");
      push(p, &args, parse_pattern(p));
    }
    if (!parser_accept(p, TK_COMMA)) break;
  }
  expect(p, TK_RPAR, "invalid syntax: expected ')'");
  n->u.pat_cls.args = vec_nodes(&args);
  n->u.pat_cls.kwnames = kwnames.data;
  n->u.pat_cls.kwpats = kwpats.data;
  n->u.pat_cls.nkw = kwnames.n;
  return n;
}

static Node *parse_closed(Parser *p) {
  const Token *t = tok(p);
  switch (t->kind) {
    case TK_INT: case TK_FLOAT: case TK_IMAG: case TK_STRING: case TK_MINUS:
      return make_value(p, t, parse_literal_expr(p));
    case KW_NONE: case KW_TRUE: case KW_FALSE: return make_value(p, t, parse_key_expr(p));
    case TK_NAME: {
      if (tok_at(p, 1)->kind != TK_DOT && tok_at(p, 1)->kind != TK_LPAR) {
        advance(p);
        Node *n = node_new(p, P_CAPTURE, t->line, t->col);
        n->u.name = bind_name(p, t);
        return n;
      }
      Node *name = parse_dotted(p);
      if (tok(p)->kind == TK_LPAR) return parse_class_pattern(p, t, name);
      return make_value(p, t, name);
    }
    case TK_LPAR: {
      advance(p);
      if (tok(p)->kind == TK_RPAR) return parse_sequence_items(p, t, TK_RPAR, NULL);
      Node *first = parse_maybe_star(p);
      if (tok(p)->kind != TK_COMMA && first->kind != P_STAR) {
        expect(p, TK_RPAR, "invalid syntax: expected ')'");
        return first;
      }
      if (first->kind == P_STAR && tok(p)->kind != TK_COMMA) fail_at_token(p, tok(p), "invalid syntax: expected ','");
      return parse_sequence_items(p, t, TK_RPAR, first);
    }
    case TK_LSQB:
      advance(p);
      return parse_sequence_items(p, t, TK_RSQB, NULL);
    case TK_LBRACE: return parse_mapping(p);
    default: fail_at_token(p, t, "invalid syntax");
  }
}

static Node *parse_or_pattern(Parser *p) {
  const Token *t = tok(p);
  Node *first = parse_closed(p);
  if (tok(p)->kind != TK_PIPE) return first;
  Vec alts;
  memset(&alts, 0, sizeof alts);
  push(p, &alts, first);
  while (parser_accept(p, TK_PIPE)) push(p, &alts, parse_closed(p));
  Node *n = node_new(p, P_OR, t->line, t->col);
  n->u.elts = vec_nodes(&alts);
  return n;
}

/* pattern: or_pattern ['as' NAME] */
static Node *parse_pattern(Parser *p) {
  const Token *t = tok(p);
  Node *n = parse_or_pattern(p);
  if (!parser_accept(p, KW_AS)) return n;
  const Token *name = expect(p, TK_NAME, "invalid syntax");
  if (is_word(name, "_")) fail_at_token(p, name, "cannot use '_' as a target");
  Node *a = node_new(p, P_AS, t->line, t->col);
  a->u.pat_as.pattern = n;
  a->u.pat_as.name = name_text(p, name);
  return a;
}

static Node *parse_maybe_star(Parser *p) {
  const Token *t = tok(p);
  if (t->kind != TK_STAR) return parse_pattern(p);
  advance(p);
  const Token *name = expect(p, TK_NAME, "invalid syntax");
  Node *n = node_new(p, P_STAR, t->line, t->col);
  n->u.name = bind_name(p, name);
  return n;
}

/* patterns: open_sequence_pattern | pattern */
static Node *parse_patterns(Parser *p) {
  const Token *t = tok(p);
  Node *first = parse_maybe_star(p);
  if (tok(p)->kind != TK_COMMA) {
    if (first->kind == P_STAR) fail_at_token(p, tok(p), "invalid syntax: expected ','");
    return first;
  }
  Node *n = node_new(p, P_SEQ, t->line, t->col);
  Vec items;
  memset(&items, 0, sizeof items);
  push(p, &items, first);
  while (parser_accept(p, TK_COMMA)) {
    if (tok(p)->kind == TK_COLON || tok(p)->kind == KW_IF) break;
    push(p, &items, parse_maybe_star(p));
  }
  n->u.elts = vec_nodes(&items);
  return n;
}

/* Only a line of the form `match <expr>:` followed by an indented `case` is a match statement. */
static bool looks_like_match(Parser *p) {
  if (!is_word(tok(p), "match")) return false;
  size_t i = 1;
  while (tok_at(p, i)->kind != TK_NEWLINE && tok_at(p, i)->kind != TK_EOF && tok_at(p, i)->kind != TK_ERROR) i++;
  if (i < 2 || tok_at(p, i)->kind != TK_NEWLINE || tok_at(p, i - 1)->kind != TK_COLON) return false;
  return tok_at(p, i + 1)->kind == TK_INDENT && is_word(tok_at(p, i + 2), "case");
}

Node *parse_match(Parser *p) {
  if (!looks_like_match(p)) return NULL;
  const Token *start = advance(p);
  Node *n = node_new(p, S_MATCH, start->line, start->col);
  n->u.match.subject = parse_star_exprs(p, false);
  expect(p, TK_COLON, "expected ':'");
  expect(p, TK_NEWLINE, "invalid syntax");
  expect(p, TK_INDENT, "expected an indented block");
  Vec cases;
  memset(&cases, 0, sizeof cases);
  while (tok(p)->kind != TK_DEDENT && tok(p)->kind != TK_EOF) {
    if (!is_word(tok(p), "case")) fail_at_token(p, tok(p), "invalid syntax: expected 'case'");
    advance(p);
    MatchCase mc;
    memset(&mc, 0, sizeof mc);
    mc.pattern = parse_patterns(p);
    if (parser_accept(p, KW_IF)) mc.guard = parse_named_expr(p);
    mc.body = parse_colon_block(p);
    vec_push(p->arena, &cases, &mc, sizeof mc);
  }
  parser_accept(p, TK_DEDENT);
  n->u.match.cases = cases.data;
  n->u.match.n = cases.n;
  return n;
}
