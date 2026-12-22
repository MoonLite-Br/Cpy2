/* parse_params.c - parameter lists of `def` and `lambda`. */
#include <string.h>

#include "parse.h"

typedef struct ParamState {
  Vec pos;
  Vec kwonly;
  Vec names;  /* const char * of every parameter seen, for duplicate detection */
  Param *vararg;
  Param *kwarg;
  bool seen_star;
  bool seen_slash;
  bool seen_default;
  size_t nposonly;
} ParamState;

static const char *dup_name(Parser *p, const Token *t) { return arena_strndup(p->arena, t->start, t->len); }

static void check_duplicate(Parser *p, ParamState *st, const Token *t, const char *name) {
  const char **seen = st->names.data;
  for (size_t i = 0; i < st->names.n; i++) {
    if (strcmp(seen[i], name) == 0) {
      parser_fail(p, "SyntaxError", t->line, t->col, "duplicate argument '%s' in function definition", name);
    }
  }
  vec_push(p->arena, &st->names, &name, sizeof name);
}

/* param: NAME [':' expression] ['=' expression]  (no annotation in lambdas) */
static Param parse_param(Parser *p, ParamState *st, bool lambda, bool allow_default) {
  Param prm;
  memset(&prm, 0, sizeof prm);
  const Token *t = expect(p, TK_NAME, "invalid syntax");
  prm.name = dup_name(p, t);
  check_duplicate(p, st, t, prm.name);
  if (!lambda && parser_accept(p, TK_COLON)) prm.annotation = parse_expr(p);
  if (allow_default && parser_accept(p, TK_ASSIGN)) prm.default_ = parse_expr(p);
  return prm;
}

static Param *copy_param(Parser *p, const Param *prm) {
  Param *copy = arena_alloc(p->arena, sizeof *copy);
  *copy = *prm;
  return copy;
}

static void parse_slash(Parser *p, ParamState *st) {
  const Token *t = advance(p);
  if (st->seen_slash) fail_at_token(p, t, "/ may appear only once");
  if (st->seen_star) fail_at_token(p, t, "/ must be ahead of *");
  if (st->pos.n == 0) fail_at_token(p, t, "at least one argument must precede /");
  st->seen_slash = true;
  st->nposonly = st->pos.n;
}

static void parse_star(Parser *p, ParamState *st, bool lambda) {
  const Token *t = advance(p);
  if (st->seen_star) fail_at_token(p, t, "* argument may appear only once");
  st->seen_star = true;
  if (tok(p)->kind == TK_NAME) {
    Param prm = parse_param(p, st, lambda, false);
    st->vararg = copy_param(p, &prm);
  } else if (tok(p)->kind != TK_COMMA) {
    fail_at_token(p, t, "named arguments must follow bare *");
  }
}

static void parse_named(Parser *p, ParamState *st, bool lambda) {
  const Token *t = tok(p);
  Param prm = parse_param(p, st, lambda, true);
  if (st->seen_star) {
    vec_push(p->arena, &st->kwonly, &prm, sizeof prm);
    return;
  }
  if (prm.default_) st->seen_default = true;
  else if (st->seen_default) fail_at_token(p, t, "non-default argument follows default argument");
  vec_push(p->arena, &st->pos, &prm, sizeof prm);
}

/* params: (NAME [= default] | '/' | '*' [NAME] | '**' NAME) separated by commas; the caller consumes the
 * brackets.  The list ends at ')' (def) or ':' (lambda). */
void parse_params(Parser *p, Params *out, bool lambda) {
  TokKind end = lambda ? TK_COLON : TK_RPAR;
  ParamState st;
  memset(&st, 0, sizeof st);
  const Token *bare_star = NULL;
  while (tok(p)->kind != end) {
    TokKind k = tok(p)->kind;
    if (k == TK_SLASH) {
      parse_slash(p, &st);
    } else if (k == TK_STAR) {
      bare_star = tok_at(p, 1)->kind == TK_NAME ? NULL : tok(p);
      parse_star(p, &st, lambda);
    } else if (k == TK_DSTAR) {
      advance(p);
      Param prm = parse_param(p, &st, lambda, false);
      st.kwarg = copy_param(p, &prm);
      parser_accept(p, TK_COMMA);
      if (tok(p)->kind != end) fail_at_token(p, tok(p), "arguments cannot follow var-keyword argument");
      break;
    } else {
      parse_named(p, &st, lambda);
    }
    if (!parser_accept(p, TK_COMMA)) break;
  }
  if (bare_star && !st.vararg && st.kwonly.n == 0) fail_at_token(p, bare_star, "named arguments must follow bare *");
  out->pos = st.pos.data;
  out->npos = st.pos.n;
  out->nposonly = st.nposonly;
  out->vararg = st.vararg;
  out->kwonly = st.kwonly.data;
  out->nkwonly = st.kwonly.n;
  out->kwarg = st.kwarg;
}
