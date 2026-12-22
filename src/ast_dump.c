/* ast_dump.c - stable S-expression dump of an AST, used by the parser tests. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ast.h"

static void dump_expr(FILE *out, const Node *n);
static void dump_stmt(FILE *out, const Node *n, int indent);

static const char *binop_text(BinOp op) {
  static const char *const names[] = {"+", "-", "*", "/", "//", "%", "**", "@", "<<", ">>", "|", "^", "&"};
  return names[op];
}

static const char *cmpop_text(CmpOp op) {
  static const char *const names[] = {"==", "!=", "<", "<=", ">", ">=", "is", "is-not", "in", "not-in"};
  return names[op];
}

static const char *unop_text(UnOp op) {
  static const char *const names[] = {"neg", "pos", "not", "invert"};
  return names[op];
}

static void dump_quoted(FILE *out, const char *s, size_t n) {
  fputc('"', out);
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c == '"' || c == '\\') fprintf(out, "\\%c", c);
    else if (c == '\n') fputs("\\n", out);
    else if (c == '\t') fputs("\\t", out);
    else if (c == '\r') fputs("\\r", out);
    else if (c < 0x20 || c >= 0x7F) fprintf(out, "\\x%02x", c);
    else fputc(c, out);
  }
  fputc('"', out);
}

/* Shortest %g form that reads back as the same double. */
static void dump_double(FILE *out, double f) {
  char buf[40];
  if (isinf(f)) {
    fputs(f < 0 ? "-inf" : "inf", out);
    return;
  }
  for (int prec = 1; prec <= 17; prec++) {
    snprintf(buf, sizeof buf, "%.*g", prec, f);
    if (strtod(buf, NULL) == f) break;
  }
  fputs(buf, out);
}

static void dump_opt(FILE *out, const Node *n) {
  if (n) dump_expr(out, n);
  else fputc('-', out);
}

static void dump_list(FILE *out, NodeList l) {
  for (size_t i = 0; i < l.n; i++) {
    fputc(' ', out);
    dump_expr(out, l.v[i]);
  }
}

static void dump_keywords(FILE *out, const Keyword *k, size_t n) {
  for (size_t i = 0; i < n; i++) {
    fprintf(out, " (kw %s ", k[i].name ? k[i].name : "**");
    dump_expr(out, k[i].value);
    fputc(')', out);
  }
}

static void dump_param(FILE *out, const char *prefix, const Param *p) {
  if (!p->annotation && !p->default_) {
    fprintf(out, " %s%s", prefix, p->name);
    return;
  }
  fprintf(out, " (%s%s", prefix, p->name);
  if (p->annotation) {
    fputs(" :ann ", out);
    dump_expr(out, p->annotation);
  }
  if (p->default_) {
    fputs(" :default ", out);
    dump_expr(out, p->default_);
  }
  fputc(')', out);
}

static void dump_params(FILE *out, const Params *ps) {
  fputs("(params", out);
  for (size_t i = 0; i < ps->npos; i++) {
    if (i == ps->nposonly && ps->nposonly > 0) fputs(" /", out);
    dump_param(out, "", &ps->pos[i]);
  }
  if (ps->nposonly == ps->npos && ps->nposonly > 0) fputs(" /", out);
  if (ps->vararg) dump_param(out, "*", ps->vararg);
  else if (ps->nkwonly > 0) fputs(" *", out);
  for (size_t i = 0; i < ps->nkwonly; i++) dump_param(out, "", &ps->kwonly[i]);
  if (ps->kwarg) dump_param(out, "**", ps->kwarg);
  fputc(')', out);
}

static void dump_comp(FILE *out, const Node *n) {
  const CompInfo *c = &n->u.comp;
  if (n->kind == E_DICTCOMP) {
    fputc(' ', out);
    dump_expr(out, c->key);
  }
  fputc(' ', out);
  dump_expr(out, c->elt);
  for (size_t i = 0; i < c->ngens; i++) {
    const Comprehension *g = &c->gens[i];
    fputs(g->is_async ? " (async-for " : " (for ", out);
    dump_expr(out, g->target);
    fputc(' ', out);
    dump_expr(out, g->iter);
    for (size_t k = 0; k < g->ifs.n; k++) {
      fputs(" (if ", out);
      dump_expr(out, g->ifs.v[k]);
      fputc(')', out);
    }
    fputc(')', out);
  }
}

static void dump_compare(FILE *out, const Node *n) {
  fputs("(compare ", out);
  dump_expr(out, n->u.compare.left);
  for (size_t i = 0; i < n->u.compare.n; i++) {
    fprintf(out, " %s ", cmpop_text(n->u.compare.ops[i]));
    dump_expr(out, n->u.compare.comparators[i]);
  }
  fputc(')', out);
}

static void dump_dict(FILE *out, const Node *n) {
  fputs("(dict", out);
  for (size_t i = 0; i < n->u.dict.n; i++) {
    fputs(" (", out);
    if (n->u.dict.keys[i]) dump_expr(out, n->u.dict.keys[i]);
    else fputs("**", out);
    fputc(' ', out);
    dump_expr(out, n->u.dict.values[i]);
    fputc(')', out);
  }
  fputc(')', out);
}

static void dump_formatted(FILE *out, const Node *n) {
  fputs("(formatted ", out);
  dump_expr(out, n->u.formatted.expr);
  if (n->u.formatted.conversion) fprintf(out, " !%c ", n->u.formatted.conversion);
  else fputs(" - ", out);
  dump_opt(out, n->u.formatted.spec);
  fputc(')', out);
}

static void dump_wrapped(FILE *out, const char *name, const Node *child) {
  fprintf(out, "(%s", name);
  if (child) {
    fputc(' ', out);
    dump_expr(out, child);
  }
  fputc(')', out);
}

static void dump_literal(FILE *out, const Node *n) {
  switch (n->kind) {
    case E_INT:
      if (n->u.num.big) fprintf(out, "(int %s)", n->u.num.big);
      else fprintf(out, "(int %lld)", (long long)n->u.num.i);
      break;
    case E_FLOAT: case E_IMAG:
      fputs(n->kind == E_FLOAT ? "(float " : "(imag ", out);
      dump_double(out, n->u.num.f);
      fputc(')', out);
      break;
    case E_STR: case E_BYTES:
      fputs(n->kind == E_STR ? "(str " : "(bytes ", out);
      dump_quoted(out, n->u.str.data, n->u.str.len);
      fputc(')', out);
      break;
    default: break;
  }
}

static void dump_call(FILE *out, const Node *n) {
  fputs("(call ", out);
  dump_expr(out, n->u.call.func);
  dump_list(out, n->u.call.args);
  dump_keywords(out, n->u.call.keywords, n->u.call.nkeywords);
  fputc(')', out);
}

static void dump_compound_expr(FILE *out, const Node *n) {
  switch (n->kind) {
    case E_FSTRING: fputs("(fstring", out); dump_list(out, n->u.fstring); fputc(')', out); break;
    case E_FORMATTED: dump_formatted(out, n); break;
    case E_ATTR: fputs("(attr ", out); dump_expr(out, n->u.attr.value); fprintf(out, " %s)", n->u.attr.attr); break;
    case E_SUBSCRIPT:
      fputs("(subscript ", out);
      dump_expr(out, n->u.subscript.value);
      fputc(' ', out);
      dump_expr(out, n->u.subscript.index);
      fputc(')', out);
      break;
    case E_SLICE:
      fputs("(slice ", out);
      dump_opt(out, n->u.slice.lower);
      fputc(' ', out);
      dump_opt(out, n->u.slice.upper);
      fputc(' ', out);
      dump_opt(out, n->u.slice.step);
      fputc(')', out);
      break;
    case E_CALL: dump_call(out, n); break;
    case E_UNARY: fprintf(out, "(unary %s ", unop_text(n->u.unary.op)); dump_expr(out, n->u.unary.operand); fputc(')', out); break;
    case E_BINARY:
      fprintf(out, "(binary %s ", binop_text(n->u.binary.op));
      dump_expr(out, n->u.binary.left);
      fputc(' ', out);
      dump_expr(out, n->u.binary.right);
      fputc(')', out);
      break;
    case E_BOOLOP: fputs(n->u.boolop.is_and ? "(and" : "(or", out); dump_list(out, n->u.boolop.values); fputc(')', out); break;
    case E_COMPARE: dump_compare(out, n); break;
    case E_IFEXP:
      fputs("(ifexp ", out);
      dump_expr(out, n->u.ifexp.test);
      fputc(' ', out);
      dump_expr(out, n->u.ifexp.body);
      fputc(' ', out);
      dump_expr(out, n->u.ifexp.orelse);
      fputc(')', out);
      break;
    case E_LAMBDA:
      fputs("(lambda ", out);
      dump_params(out, &n->u.lambda.params);
      fputc(' ', out);
      dump_expr(out, n->u.lambda.body);
      fputc(')', out);
      break;
    default: break;
  }
}

static void dump_pattern(FILE *out, const Node *n) {
  switch (n->kind) {
    case P_VALUE: dump_wrapped(out, "value", n->u.child); break;
    case P_CAPTURE: fprintf(out, "(capture %s)", n->u.name ? n->u.name : "_"); break;
    case P_STAR: fprintf(out, "(star %s)", n->u.name ? n->u.name : "_"); break;
    case P_SEQ: fputs("(seq", out); dump_list(out, n->u.elts); fputc(')', out); break;
    case P_OR: fputs("(or", out); dump_list(out, n->u.elts); fputc(')', out); break;
    case P_AS:
      fputs("(as ", out);
      dump_expr(out, n->u.pat_as.pattern);
      fprintf(out, " %s)", n->u.pat_as.name);
      break;
    case P_MAPPING:
      fputs("(mapping", out);
      for (size_t i = 0; i < n->u.pat_map.n; i++) {
        fputs(" (", out);
        dump_expr(out, n->u.pat_map.keys[i]);
        fputc(' ', out);
        dump_expr(out, n->u.pat_map.pats[i]);
        fputc(')', out);
      }
      if (n->u.pat_map.rest) fprintf(out, " (rest %s)", n->u.pat_map.rest);
      fputc(')', out);
      break;
    default:
      fputs("(class ", out);
      dump_expr(out, n->u.pat_cls.cls);
      dump_list(out, n->u.pat_cls.args);
      for (size_t i = 0; i < n->u.pat_cls.nkw; i++) {
        fprintf(out, " (%s ", n->u.pat_cls.kwnames[i]);
        dump_expr(out, n->u.pat_cls.kwpats[i]);
        fputc(')', out);
      }
      fputc(')', out);
      break;
  }
}

static void dump_expr(FILE *out, const Node *n) {
  switch (n->kind) {
    case P_VALUE: case P_CAPTURE: case P_STAR: case P_SEQ: case P_OR: case P_AS: case P_MAPPING: case P_CLASS:
      dump_pattern(out, n);
      return;
    default: break;
  }
  switch (n->kind) {
    case E_NONE: fputs("None", out); break;
    case E_TRUE: fputs("True", out); break;
    case E_FALSE: fputs("False", out); break;
    case E_ELLIPSIS: fputs("...", out); break;
    case E_INT: case E_FLOAT: case E_IMAG: case E_STR: case E_BYTES: dump_literal(out, n); break;
    case E_NAME: fprintf(out, "(name %s)", n->u.name); break;
    case E_LIST: fputs("(list", out); dump_list(out, n->u.elts); fputc(')', out); break;
    case E_TUPLE: fputs("(tuple", out); dump_list(out, n->u.elts); fputc(')', out); break;
    case E_SET: fputs("(set", out); dump_list(out, n->u.elts); fputc(')', out); break;
    case E_DICT: dump_dict(out, n); break;
    case E_LISTCOMP: fputs("(listcomp", out); dump_comp(out, n); fputc(')', out); break;
    case E_SETCOMP: fputs("(setcomp", out); dump_comp(out, n); fputc(')', out); break;
    case E_GENEXP: fputs("(genexp", out); dump_comp(out, n); fputc(')', out); break;
    case E_DICTCOMP: fputs("(dictcomp", out); dump_comp(out, n); fputc(')', out); break;
    case E_STARRED: dump_wrapped(out, "starred", n->u.child); break;
    case E_YIELD: dump_wrapped(out, "yield", n->u.child); break;
    case E_YIELD_FROM: dump_wrapped(out, "yield-from", n->u.child); break;
    case E_AWAIT: dump_wrapped(out, "await", n->u.child); break;
    case E_WALRUS:
      fprintf(out, "(walrus %s ", n->u.walrus.name);
      dump_expr(out, n->u.walrus.value);
      fputc(')', out);
      break;
    default: dump_compound_expr(out, n); break;
  }
}

/* ---------- statements ---------- */

static void newline(FILE *out, int indent) {
  fputc('\n', out);
  for (int i = 0; i < indent; i++) fputc(' ', out);
}

static void dump_block(FILE *out, const char *label, NodeList body, int indent) {
  newline(out, indent);
  fprintf(out, "(%s", label);
  for (size_t i = 0; i < body.n; i++) {
    newline(out, indent + 2);
    dump_stmt(out, body.v[i], indent + 2);
  }
  fputc(')', out);
}

static void dump_aliases(FILE *out, const Alias *a, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (a[i].asname) fprintf(out, " (%s as %s)", a[i].name, a[i].asname);
    else fprintf(out, " %s", a[i].name);
  }
}

static void dump_decorators(FILE *out, NodeList decos, int indent) {
  if (decos.n == 0) return;
  newline(out, indent);
  fputs("(decorators", out);
  dump_list(out, decos);
  fputc(')', out);
}

static void dump_funcdef(FILE *out, const Node *n, int indent) {
  const char *kind = n->u.funcdef.is_async ? "async-def" : "def";
  fprintf(out, "(%s@%d %s ", kind, n->line, n->u.funcdef.name);
  dump_params(out, &n->u.funcdef.params);
  if (n->u.funcdef.returns) {
    fputs(" (returns ", out);
    dump_expr(out, n->u.funcdef.returns);
    fputc(')', out);
  }
  dump_decorators(out, n->u.funcdef.decorators, indent + 2);
  dump_block(out, "body", n->u.funcdef.body, indent + 2);
  fputc(')', out);
}

static void dump_classdef(FILE *out, const Node *n, int indent) {
  fprintf(out, "(class@%d %s (bases", n->line, n->u.classdef.name);
  dump_list(out, n->u.classdef.bases);
  fputc(')', out);
  dump_keywords(out, n->u.classdef.keywords, n->u.classdef.nkeywords);
  dump_decorators(out, n->u.classdef.decorators, indent + 2);
  dump_block(out, "body", n->u.classdef.body, indent + 2);
  fputc(')', out);
}

static void dump_try(FILE *out, const Node *n, int indent) {
  fprintf(out, "(try@%d", n->line);
  dump_block(out, "body", n->u.try_.body, indent + 2);
  for (size_t i = 0; i < n->u.try_.nhandlers; i++) {
    const ExceptHandler *h = &n->u.try_.handlers[i];
    newline(out, indent + 2);
    fprintf(out, "(except@%d ", h->line);
    dump_opt(out, h->type);
    fprintf(out, " %s", h->name ? h->name : "-");
    dump_block(out, "body", h->body, indent + 4);
    fputc(')', out);
  }
  if (n->u.try_.orelse.n) dump_block(out, "orelse", n->u.try_.orelse, indent + 2);
  if (n->u.try_.finalbody.n) dump_block(out, "finally", n->u.try_.finalbody, indent + 2);
  fputc(')', out);
}

static void dump_with(FILE *out, const Node *n, int indent) {
  fprintf(out, "(%s@%d", n->u.with.is_async ? "async-with" : "with", n->line);
  for (size_t i = 0; i < n->u.with.n; i++) {
    fputs(" (item ", out);
    dump_expr(out, n->u.with.items[i].context);
    fputc(' ', out);
    dump_opt(out, n->u.with.items[i].vars);
    fputc(')', out);
  }
  dump_block(out, "body", n->u.with.body, indent + 2);
  fputc(')', out);
}

static void dump_branching(FILE *out, const Node *n, int indent) {
  switch (n->kind) {
    case S_IF:
      fprintf(out, "(if@%d ", n->line);
      dump_expr(out, n->u.if_.test);
      dump_block(out, "body", n->u.if_.body, indent + 2);
      if (n->u.if_.orelse.n) dump_block(out, "orelse", n->u.if_.orelse, indent + 2);
      break;
    case S_WHILE:
      fprintf(out, "(while@%d ", n->line);
      dump_expr(out, n->u.while_.test);
      dump_block(out, "body", n->u.while_.body, indent + 2);
      if (n->u.while_.orelse.n) dump_block(out, "orelse", n->u.while_.orelse, indent + 2);
      break;
    default:
      fprintf(out, "(%s@%d ", n->u.for_.is_async ? "async-for" : "for", n->line);
      dump_expr(out, n->u.for_.target);
      fputc(' ', out);
      dump_expr(out, n->u.for_.iter);
      dump_block(out, "body", n->u.for_.body, indent + 2);
      if (n->u.for_.orelse.n) dump_block(out, "orelse", n->u.for_.orelse, indent + 2);
      break;
  }
  fputc(')', out);
}

static void dump_match(FILE *out, const Node *n, int indent) {
  fprintf(out, "(match@%d ", n->line);
  dump_expr(out, n->u.match.subject);
  for (size_t i = 0; i < n->u.match.n; i++) {
    const MatchCase *c = &n->u.match.cases[i];
    newline(out, indent + 2);
    fputs("(case ", out);
    dump_opt(out, c->pattern);
    fputc(' ', out);
    dump_opt(out, c->guard);
    dump_block(out, "body", c->body, indent + 4);
    fputc(')', out);
  }
  fputc(')', out);
}

static void dump_simple(FILE *out, const Node *n) {
  switch (n->kind) {
    case S_EXPR: fprintf(out, "(expr@%d ", n->line); dump_expr(out, n->u.child); break;
    case S_ASSIGN:
      fprintf(out, "(assign@%d (targets", n->line);
      dump_list(out, n->u.assign.targets);
      fputs(") ", out);
      dump_expr(out, n->u.assign.value);
      break;
    case S_AUGASSIGN:
      fprintf(out, "(augassign@%d %s ", n->line, binop_text(n->u.augassign.op));
      dump_expr(out, n->u.augassign.target);
      fputc(' ', out);
      dump_expr(out, n->u.augassign.value);
      break;
    case S_ANNASSIGN:
      fprintf(out, "(annassign@%d ", n->line);
      dump_expr(out, n->u.annassign.target);
      fputc(' ', out);
      dump_expr(out, n->u.annassign.annotation);
      fputc(' ', out);
      dump_opt(out, n->u.annassign.value);
      break;
    case S_DEL: fprintf(out, "(del@%d", n->line); dump_list(out, n->u.elts); break;
    case S_PASS: fprintf(out, "(pass@%d", n->line); break;
    case S_BREAK: fprintf(out, "(break@%d", n->line); break;
    case S_CONTINUE: fprintf(out, "(continue@%d", n->line); break;
    case S_RETURN: fprintf(out, "(return@%d", n->line); if (n->u.child) { fputc(' ', out); dump_expr(out, n->u.child); } break;
    case S_RAISE:
      fprintf(out, "(raise@%d ", n->line);
      dump_opt(out, n->u.raise.exc);
      fputc(' ', out);
      dump_opt(out, n->u.raise.cause);
      break;
    case S_ASSERT:
      fprintf(out, "(assert@%d ", n->line);
      dump_expr(out, n->u.assert_.test);
      fputc(' ', out);
      dump_opt(out, n->u.assert_.msg);
      break;
    case S_IMPORT: fprintf(out, "(import@%d", n->line); dump_aliases(out, n->u.import.names, n->u.import.n); break;
    case S_IMPORTFROM:
      fprintf(out, "(from@%d %d %s", n->line, n->u.importfrom.level, n->u.importfrom.module ? n->u.importfrom.module : "-");
      dump_aliases(out, n->u.importfrom.names, n->u.importfrom.n);
      break;
    default:
      fprintf(out, "(%s@%d", n->kind == S_GLOBAL ? "global" : "nonlocal", n->line);
      for (size_t i = 0; i < n->u.names.n; i++) fprintf(out, " %s", n->u.names.v[i]);
      break;
  }
  fputc(')', out);
}

static void dump_stmt(FILE *out, const Node *n, int indent) {
  switch (n->kind) {
    case S_IF: case S_WHILE: case S_FOR: dump_branching(out, n, indent); break;
    case S_TRY: dump_try(out, n, indent); break;
    case S_WITH: dump_with(out, n, indent); break;
    case S_FUNCDEF: dump_funcdef(out, n, indent); break;
    case S_CLASSDEF: dump_classdef(out, n, indent); break;
    case S_MATCH: dump_match(out, n, indent); break;
    default: dump_simple(out, n); break;
  }
}

void ast_dump(const Module *m, FILE *out) {
  for (size_t i = 0; i < m->body.n; i++) {
    dump_stmt(out, m->body.v[i], 0);
    fputc('\n', out);
  }
}
