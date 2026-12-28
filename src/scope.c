/* scope.c - symbol table construction and name resolution (local / cell / free / global). */
#include <stdlib.h>
#include <string.h>

#include "scope.h"

struct SymTable {
  Scope *module;
  Scope **scopes;
  size_t nscopes, capscopes;
  const Node **keys;  /* node -> scope map, open addressing */
  Scope **vals;
  size_t mapcap, mapn;
  CompileError *err;
  Arena *arena;  /* owns derived name strings */
  bool failed;
  int depth;     /* of the tree walk: the compiler recurses over the same tree, so this bounds both */
};

#define MAX_TREE_DEPTH 10000

static void fail(SymTable *st, int line, const char *fmt, const char *name) {
  if (st->failed) return;
  st->failed = true;
  snprintf(st->err->message, sizeof st->err->message, fmt, name);
  st->err->line = line;
}

/* ---- scope and symbol storage ---- */

static uint32_t hash_name(const char *s) {
  uint32_t h = 2166136261u;
  for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
  return h;
}

static void tab_insert(Scope *s, Sym *sym) {
  size_t i = hash_name(sym->name) & (s->tabcap - 1);
  while (s->tab[i]) i = (i + 1) & (s->tabcap - 1);
  s->tab[i] = sym;
}

Sym *scope_lookup(const Scope *s, const char *name) {
  if (!s->tabcap) return NULL;
  size_t i = hash_name(name) & (s->tabcap - 1);
  while (s->tab[i]) {
    if (strcmp(s->tab[i]->name, name) == 0) return s->tab[i];
    i = (i + 1) & (s->tabcap - 1);
  }
  return NULL;
}

static Sym *scope_sym(Scope *s, const char *name) {
  Sym *sym = scope_lookup(s, name);
  if (sym) return sym;
  if (s->nsyms + 1 > s->tabcap / 2) {
    size_t ncap = s->tabcap ? s->tabcap * 2 : 16;
    free(s->tab);
    s->tab = xcalloc(ncap * sizeof *s->tab);
    s->tabcap = ncap;
    for (size_t i = 0; i < s->nsyms; i++) tab_insert(s, s->syms[i]);
  }
  if (s->nsyms == s->cap) {
    s->cap = s->cap ? s->cap * 2 : 8;
    s->syms = xrealloc(s->syms, s->cap * sizeof *s->syms);
  }
  sym = xcalloc(sizeof *sym);
  sym->name = name;
  s->syms[s->nsyms++] = sym;
  tab_insert(s, sym);
  return sym;
}

static Scope *scope_new(SymTable *st, ScopeKind kind, const char *name, Scope *parent, const Node *node, bool comp) {
  Scope *s = xcalloc(sizeof *s);
  s->kind = kind;
  s->name = name;
  s->parent = parent;
  s->is_comprehension = comp;
  if (st->nscopes == st->capscopes) {
    st->capscopes = st->capscopes ? st->capscopes * 2 : 16;
    st->scopes = xrealloc(st->scopes, st->capscopes * sizeof *st->scopes);
  }
  st->scopes[st->nscopes++] = s;
  if (parent) {
    if (parent->nchildren == parent->capchildren) {
      parent->capchildren = parent->capchildren ? parent->capchildren * 2 : 4;
      parent->children = xrealloc(parent->children, parent->capchildren * sizeof *parent->children);
    }
    parent->children[parent->nchildren++] = s;
  }
  if (node) {
    if ((st->mapn + 1) * 2 > st->mapcap) {
      size_t ocap = st->mapcap;
      const Node **ok = st->keys;
      Scope **ov = st->vals;
      st->mapcap = ocap ? ocap * 2 : 64;
      st->keys = xcalloc(st->mapcap * sizeof *st->keys);
      st->vals = xcalloc(st->mapcap * sizeof *st->vals);
      for (size_t i = 0; i < ocap; i++) {
        if (!ok[i]) continue;
        size_t j = ((uintptr_t)ok[i] >> 4) & (st->mapcap - 1);
        while (st->keys[j]) j = (j + 1) & (st->mapcap - 1);
        st->keys[j] = ok[i];
        st->vals[j] = ov[i];
      }
      free(ok);
      free(ov);
    }
    size_t j = ((uintptr_t)node >> 4) & (st->mapcap - 1);
    while (st->keys[j]) j = (j + 1) & (st->mapcap - 1);
    st->keys[j] = node;
    st->vals[j] = s;
    st->mapn++;
  }
  return s;
}

Scope *symtable_scope(SymTable *st, const Node *node) {
  if (!st->mapcap) return NULL;
  size_t j = ((uintptr_t)node >> 4) & (st->mapcap - 1);
  while (st->keys[j]) {
    if (st->keys[j] == node) return st->vals[j];
    j = (j + 1) & (st->mapcap - 1);
  }
  return NULL;
}

Scope *symtable_module(SymTable *st) { return st->module; }

void symtable_free(SymTable *st) {
  if (!st) return;
  for (size_t i = 0; i < st->nscopes; i++) {
    Scope *s = st->scopes[i];
    for (size_t k = 0; k < s->nsyms; k++) free(s->syms[k]);
    free(s->syms);
    free(s->varnames);
    free(s->cellnames);
    free(s->freenames);
    free(s->tab);
    free(s->children);
    free(s);
  }
  free(st->scopes);
  free(st->keys);
  free(st->vals);
  free(st);
}

/* ---- pass 1: collect bindings and uses ---- */

typedef struct Walker {
  SymTable *st;
  Scope *cur;
} Walker;

static void visit_expr(Walker *w, const Node *n);
static void visit_stmts(Walker *w, NodeList l);
static void visit_stmt(Walker *w, const Node *n);
static void visit_pattern(Walker *w, const Node *n);
static void visit_expr_node(Walker *w, const Node *n);
static void visit_stmt_node(Walker *w, const Node *n);
static void visit_pattern_node(Walker *w, const Node *n);

/* Every recursion in the walk goes through one of the three functions below. */
static bool enter(Walker *w, const Node *n) {
  if (w->st->failed) return false;
  if (w->st->depth >= MAX_TREE_DEPTH) {
    fail(w->st, n->line, "too deeply nested%s", "");
    return false;
  }
  w->st->depth++;
  return true;
}

static void bind(Walker *w, const char *name) { scope_sym(w->cur, name)->flags |= SF_ASSIGN; }

/* := inside a comprehension binds in the nearest enclosing function or module, not in the comprehension. */
static void bind_walrus(Walker *w, const char *name) {
  Scope *owner = w->cur;
  while (owner->is_comprehension) owner = owner->parent;
  if (owner == w->cur) {
    bind(w, name);
    return;
  }
  Sym *outer = scope_sym(owner, name);
  outer->flags |= SF_ASSIGN;
  bool global = owner->kind == SC_MODULE || (outer->flags & SF_GLOBAL);
  for (Scope *s = w->cur; s != owner; s = s->parent) scope_sym(s, name)->flags |= global ? SF_GLOBAL : SF_NONLOCAL;
}

static void visit_target(Walker *w, const Node *n) {
  switch (n->kind) {
    case E_NAME: bind(w, n->u.name); break;
    case E_TUPLE: case E_LIST:
      for (size_t i = 0; i < n->u.elts.n; i++) visit_target(w, n->u.elts.v[i]);
      break;
    case E_STARRED: visit_target(w, n->u.child); break;
    default: visit_expr(w, n); break;  /* attribute and subscript targets only read their parts */
  }
}

static void visit_params_defaults(Walker *w, const Params *p) {
  for (size_t i = 0; i < p->npos; i++) {
    if (p->pos[i].default_) visit_expr(w, p->pos[i].default_);
  }
  for (size_t i = 0; i < p->nkwonly; i++) {
    if (p->kwonly[i].default_) visit_expr(w, p->kwonly[i].default_);
  }
}

static void declare_params(Scope *s, const Params *p) {
  for (size_t i = 0; i < p->npos; i++) scope_sym(s, p->pos[i].name)->flags |= SF_ASSIGN | SF_PARAM;
  for (size_t i = 0; i < p->nkwonly; i++) scope_sym(s, p->kwonly[i].name)->flags |= SF_ASSIGN | SF_PARAM;
  if (p->vararg) scope_sym(s, p->vararg->name)->flags |= SF_ASSIGN | SF_PARAM;
  if (p->kwarg) scope_sym(s, p->kwarg->name)->flags |= SF_ASSIGN | SF_PARAM;
}

static void visit_comprehension(Walker *w, const Node *n) {
  const CompInfo *c = &n->u.comp;
  visit_expr(w, c->gens[0].iter);
  Scope *outer = w->cur;
  Scope *cs = scope_new(w->st, SC_FUNCTION, "<comprehension>", outer, n, true);
  scope_sym(cs, ".0")->flags |= SF_ASSIGN | SF_PARAM;
  cs->is_async = outer->is_async && n->kind != E_GENEXP;
  if (n->kind == E_GENEXP) {
    for (size_t i = 0; i < c->ngens; i++) {
      if (c->gens[i].is_async) fail(w->st, n->line, "asynchronous generator expressions are not supported%s", "");
    }
  }
  w->cur = cs;
  for (size_t i = 0; i < c->ngens; i++) {
    if (i > 0) visit_expr(w, c->gens[i].iter);
    visit_target(w, c->gens[i].target);
    for (size_t k = 0; k < c->gens[i].ifs.n; k++) visit_expr(w, c->gens[i].ifs.v[k]);
  }
  if (c->key) visit_expr(w, c->key);
  visit_expr(w, c->elt);
  w->cur = outer;
}

static void visit_expr_node(Walker *w, const Node *n) {
  if (!n) return;
  switch (n->kind) {
    case E_NONE: case E_TRUE: case E_FALSE: case E_ELLIPSIS: case E_INT: case E_FLOAT: case E_IMAG:
    case E_STR: case E_BYTES:
      break;
    case E_FSTRING:
      for (size_t i = 0; i < n->u.fstring.n; i++) visit_expr(w, n->u.fstring.v[i]);
      break;
    case E_FORMATTED:
      visit_expr(w, n->u.formatted.expr);
      visit_expr(w, n->u.formatted.spec);
      break;
    case E_NAME: {
      Sym *s = scope_sym(w->cur, n->u.name);
      s->flags |= SF_USE;
      if (strcmp(n->u.name, "super") == 0 && w->cur->kind == SC_FUNCTION) scope_sym(w->cur, "__class__")->flags |= SF_USE;
      break;
    }
    case E_ATTR: visit_expr(w, n->u.attr.value); break;
    case E_SUBSCRIPT:
      visit_expr(w, n->u.subscript.value);
      visit_expr(w, n->u.subscript.index);
      break;
    case E_SLICE:
      visit_expr(w, n->u.slice.lower);
      visit_expr(w, n->u.slice.upper);
      visit_expr(w, n->u.slice.step);
      break;
    case E_CALL:
      visit_expr(w, n->u.call.func);
      for (size_t i = 0; i < n->u.call.args.n; i++) visit_expr(w, n->u.call.args.v[i]);
      for (size_t i = 0; i < n->u.call.nkeywords; i++) visit_expr(w, n->u.call.keywords[i].value);
      break;
    case E_UNARY: visit_expr(w, n->u.unary.operand); break;
    case E_BINARY:
      visit_expr(w, n->u.binary.left);
      visit_expr(w, n->u.binary.right);
      break;
    case E_BOOLOP:
      for (size_t i = 0; i < n->u.boolop.values.n; i++) visit_expr(w, n->u.boolop.values.v[i]);
      break;
    case E_COMPARE:
      visit_expr(w, n->u.compare.left);
      for (size_t i = 0; i < n->u.compare.n; i++) visit_expr(w, n->u.compare.comparators[i]);
      break;
    case E_IFEXP:
      visit_expr(w, n->u.ifexp.test);
      visit_expr(w, n->u.ifexp.body);
      visit_expr(w, n->u.ifexp.orelse);
      break;
    case E_LAMBDA: {
      visit_params_defaults(w, &n->u.lambda.params);
      Scope *outer = w->cur;
      Scope *ls = scope_new(w->st, SC_FUNCTION, "<lambda>", outer, n, false);
      declare_params(ls, &n->u.lambda.params);
      w->cur = ls;
      visit_expr(w, n->u.lambda.body);
      w->cur = outer;
      break;
    }
    case E_LIST: case E_TUPLE: case E_SET:
      for (size_t i = 0; i < n->u.elts.n; i++) visit_expr(w, n->u.elts.v[i]);
      break;
    case E_DICT:
      for (size_t i = 0; i < n->u.dict.n; i++) {
        visit_expr(w, n->u.dict.keys[i]);
        visit_expr(w, n->u.dict.values[i]);
      }
      break;
    case E_LISTCOMP: case E_SETCOMP: case E_GENEXP: case E_DICTCOMP: visit_comprehension(w, n); break;
    case E_YIELD: case E_YIELD_FROM:
      if (w->cur->kind != SC_FUNCTION) fail(w->st, n->line, "'yield' outside function%s", "");
      else if (w->cur->is_comprehension) fail(w->st, n->line, "'yield' inside %s", "a comprehension");
      else w->cur->is_generator = true;
      if (n->u.child) visit_expr(w, n->u.child);
      break;
    case E_STARRED: case E_AWAIT: visit_expr(w, n->u.child); break;
    case E_WALRUS:
      visit_expr(w, n->u.walrus.value);
      bind_walrus(w, n->u.walrus.name);
      break;
    default: break;
  }
}

static void visit_pattern_node(Walker *w, const Node *n) {
  switch (n->kind) {
    case P_VALUE: visit_expr(w, n->u.child); break;
    case P_CAPTURE: case P_STAR:
      if (n->u.name) bind(w, n->u.name);
      break;
    case P_SEQ: case P_OR:
      for (size_t i = 0; i < n->u.elts.n; i++) visit_pattern(w, n->u.elts.v[i]);
      break;
    case P_AS:
      visit_pattern(w, n->u.pat_as.pattern);
      bind(w, n->u.pat_as.name);
      break;
    case P_MAPPING:
      for (size_t i = 0; i < n->u.pat_map.n; i++) {
        visit_expr(w, n->u.pat_map.keys[i]);
        visit_pattern(w, n->u.pat_map.pats[i]);
      }
      if (n->u.pat_map.rest) bind(w, n->u.pat_map.rest);
      break;
    default:
      visit_expr(w, n->u.pat_cls.cls);
      for (size_t i = 0; i < n->u.pat_cls.args.n; i++) visit_pattern(w, n->u.pat_cls.args.v[i]);
      for (size_t i = 0; i < n->u.pat_cls.nkw; i++) visit_pattern(w, n->u.pat_cls.kwpats[i]);
      break;
  }
}

static void visit_stmt_node(Walker *w, const Node *n) {
  switch (n->kind) {
    case S_EXPR: case S_RETURN: visit_expr(w, n->u.child); break;
    case S_ASSIGN:
      visit_expr(w, n->u.assign.value);
      for (size_t i = 0; i < n->u.assign.targets.n; i++) visit_target(w, n->u.assign.targets.v[i]);
      break;
    case S_AUGASSIGN:
      visit_expr(w, n->u.augassign.value);
      visit_expr(w, n->u.augassign.target);
      visit_target(w, n->u.augassign.target);
      break;
    case S_ANNASSIGN:
      if (w->cur->kind == SC_MODULE && n->u.annassign.target->kind == E_NAME) {
        w->cur->has_annotations = true;
        visit_expr(w, n->u.annassign.annotation);
        bind(w, "__annotations__");
      }
      visit_expr(w, n->u.annassign.value);
      visit_target(w, n->u.annassign.target);
      break;
    case S_DEL:
      for (size_t i = 0; i < n->u.elts.n; i++) visit_target(w, n->u.elts.v[i]);
      break;
    case S_RAISE:
      visit_expr(w, n->u.raise.exc);
      visit_expr(w, n->u.raise.cause);
      break;
    case S_ASSERT:
      visit_expr(w, n->u.assert_.test);
      visit_expr(w, n->u.assert_.msg);
      break;
    case S_IMPORT:
      for (size_t i = 0; i < n->u.import.n; i++) {
        const Alias *a = &n->u.import.names[i];
        if (a->asname) {
          bind(w, a->asname);
        } else {
          size_t len = strcspn(a->name, ".");
          char *first = arena_strndup(w->st->arena, a->name, len);
          bind(w, first);
        }
      }
      break;
    case S_IMPORTFROM:
      for (size_t i = 0; i < n->u.importfrom.n; i++) {
        const Alias *a = &n->u.importfrom.names[i];
        if (strcmp(a->name, "*") != 0) bind(w, a->asname ? a->asname : a->name);
      }
      break;
    case S_GLOBAL: case S_NONLOCAL:
      for (size_t i = 0; i < n->u.names.n; i++) {
        Sym *s = scope_sym(w->cur, n->u.names.v[i]);
        if (s->flags & SF_PARAM) {
          fail(w->st, n->line, n->kind == S_GLOBAL ? "name '%s' is parameter and global" : "name '%s' is parameter and nonlocal",
               n->u.names.v[i]);
        }
        if (n->kind == S_NONLOCAL && w->cur->kind == SC_MODULE) {
          fail(w->st, n->line, "nonlocal declaration not allowed at module level%s", "");
        }
        s->flags |= n->kind == S_GLOBAL ? SF_GLOBAL : SF_NONLOCAL;
        s->line = n->line;
      }
      break;
    case S_IF:
      visit_expr(w, n->u.if_.test);
      visit_stmts(w, n->u.if_.body);
      visit_stmts(w, n->u.if_.orelse);
      break;
    case S_WHILE:
      visit_expr(w, n->u.while_.test);
      visit_stmts(w, n->u.while_.body);
      visit_stmts(w, n->u.while_.orelse);
      break;
    case S_FOR:
      visit_expr(w, n->u.for_.iter);
      visit_target(w, n->u.for_.target);
      visit_stmts(w, n->u.for_.body);
      visit_stmts(w, n->u.for_.orelse);
      break;
    case S_TRY:
      visit_stmts(w, n->u.try_.body);
      for (size_t i = 0; i < n->u.try_.nhandlers; i++) {
        const ExceptHandler *h = &n->u.try_.handlers[i];
        visit_expr(w, h->type);
        if (h->name) bind(w, h->name);
        visit_stmts(w, h->body);
      }
      visit_stmts(w, n->u.try_.orelse);
      visit_stmts(w, n->u.try_.finalbody);
      break;
    case S_WITH:
      for (size_t i = 0; i < n->u.with.n; i++) {
        visit_expr(w, n->u.with.items[i].context);
        if (n->u.with.items[i].vars) visit_target(w, n->u.with.items[i].vars);
      }
      visit_stmts(w, n->u.with.body);
      break;
    case S_MATCH:
      visit_expr(w, n->u.match.subject);
      for (size_t i = 0; i < n->u.match.n; i++) {
        const MatchCase *mc = &n->u.match.cases[i];
        visit_pattern(w, mc->pattern);
        visit_expr(w, mc->guard);
        visit_stmts(w, mc->body);
      }
      break;
    case S_FUNCDEF: {
      for (size_t i = 0; i < n->u.funcdef.decorators.n; i++) visit_expr(w, n->u.funcdef.decorators.v[i]);
      visit_params_defaults(w, &n->u.funcdef.params);
      bind(w, n->u.funcdef.name);
      Scope *outer = w->cur;
      Scope *fs = scope_new(w->st, SC_FUNCTION, n->u.funcdef.name, outer, n, false);
      declare_params(fs, &n->u.funcdef.params);
      fs->is_async = n->u.funcdef.is_async;
      w->cur = fs;
      visit_stmts(w, n->u.funcdef.body);
      w->cur = outer;
      break;
    }
    case S_CLASSDEF: {
      for (size_t i = 0; i < n->u.classdef.decorators.n; i++) visit_expr(w, n->u.classdef.decorators.v[i]);
      for (size_t i = 0; i < n->u.classdef.bases.n; i++) visit_expr(w, n->u.classdef.bases.v[i]);
      for (size_t i = 0; i < n->u.classdef.nkeywords; i++) visit_expr(w, n->u.classdef.keywords[i].value);
      bind(w, n->u.classdef.name);
      Scope *outer = w->cur;
      Scope *cs = scope_new(w->st, SC_CLASS, n->u.classdef.name, outer, n, false);
      w->cur = cs;
      visit_stmts(w, n->u.classdef.body);
      w->cur = outer;
      break;
    }
    default: break;
  }
}

static void visit_expr(Walker *w, const Node *n) {
  if (!n || !enter(w, n)) return;
  visit_expr_node(w, n);
  w->st->depth--;
}

static void visit_pattern(Walker *w, const Node *n) {
  if (!n || !enter(w, n)) return;
  visit_pattern_node(w, n);
  w->st->depth--;
}

static void visit_stmt(Walker *w, const Node *n) {
  if (!n || !enter(w, n)) return;
  visit_stmt_node(w, n);
  w->st->depth--;
}

static void visit_stmts(Walker *w, NodeList l) {
  for (size_t i = 0; i < l.n; i++) visit_stmt(w, l.v[i]);
}

/* ---- pass 2: classify names ---- */

static bool is_binding(const Sym *s) { return (s->flags & (SF_ASSIGN | SF_PARAM)) && !(s->flags & (SF_GLOBAL | SF_NONLOCAL)); }

static void classify_defaults(Scope *s) {
  for (size_t i = 0; i < s->nsyms; i++) {
    Sym *y = s->syms[i];
    if (y->flags & SF_GLOBAL) {
      y->kind = SYM_GLOBAL;
      y->resolved = true;
    } else if (y->flags & SF_NONLOCAL) {
      y->kind = SYM_FREE;
    } else if (is_binding(y)) {
      y->kind = s->kind == SC_FUNCTION ? SYM_LOCAL : SYM_NAME;
      y->resolved = true;
    } else {
      y->kind = s->kind == SC_FUNCTION ? SYM_GLOBAL : SYM_NAME;
    }
  }
}

/* Finds the scope binding `name` for a use inside `s`, walking out through enclosing scopes.
 * Class scopes are skipped, except that they bind `__class__`. */
static Scope *find_binder(Scope *s, const char *name) {
  bool is_class_cell = strcmp(name, "__class__") == 0;
  for (Scope *p = s->parent; p; p = p->parent) {
    if (p->kind == SC_CLASS) {
      if (is_class_cell) return p;
      continue;
    }
    if (p->kind != SC_FUNCTION) return NULL;
    Sym *y = scope_lookup(p, name);
    if (!y) continue;
    if (y->flags & SF_GLOBAL) return NULL;
    if (is_binding(y)) return p;
  }
  return NULL;
}

static void mark_chain(Scope *s, const char *name, Scope *binder) {
  for (Scope *q = s->parent; q && q != binder; q = q->parent) {
    Sym *y = scope_sym(q, name);
    if (!y->resolved) {
      y->flags |= SF_USE;
      y->kind = SYM_FREE;
      y->resolved = true;
    }
  }
  Sym *b = scope_sym(binder, name);
  if (binder->kind == SC_CLASS) {
    b->kind = SYM_CELL;
  } else if (b->kind == SYM_LOCAL) {
    b->kind = SYM_CELL;
  }
  b->resolved = true;
}

static void resolve_scope(SymTable *st, Scope *s) {
  for (size_t i = 0; i < s->nsyms; i++) {
    Sym *y = s->syms[i];
    if (y->resolved) continue;
    bool nonlocal = (y->flags & SF_NONLOCAL) != 0;
    if (!nonlocal && s->kind == SC_MODULE) continue;
    Scope *binder = find_binder(s, y->name);
    if (binder) {
      y->kind = SYM_FREE;
      y->resolved = true;
      mark_chain(s, y->name, binder);
    } else if (nonlocal) {
      fail(st, y->line, "no binding for nonlocal '%s' found", y->name);
    } else {
      y->resolved = true;
    }
  }
  for (size_t i = 0; i < s->nchildren; i++) resolve_scope(st, s->children[i]);
}

static void assign_indexes(Scope *s) {
  for (size_t i = 0; i < s->nsyms; i++) {
    Sym *y = s->syms[i];
    if (s->kind == SC_FUNCTION && ((y->kind == SYM_LOCAL) || (y->kind == SYM_CELL && (y->flags & SF_PARAM)))) {
      y->has_local = true;
      y->local_index = (uint32_t)s->nvar++;
      s->varnames = xrealloc(s->varnames, s->nvar * sizeof *s->varnames);
      s->varnames[s->nvar - 1] = y;
    }
    if (y->kind == SYM_CELL) {
      y->cell_index = (uint32_t)s->ncell++;
      s->cellnames = xrealloc(s->cellnames, s->ncell * sizeof *s->cellnames);
      s->cellnames[s->ncell - 1] = y;
    } else if (y->kind == SYM_FREE) {
      y->cell_index = (uint32_t)s->nfree++;
      s->freenames = xrealloc(s->freenames, s->nfree * sizeof *s->freenames);
      s->freenames[s->nfree - 1] = y;
    }
  }
  for (size_t i = 0; i < s->nchildren; i++) assign_indexes(s->children[i]);
}

SymTable *symtable_build(const Module *m, Arena *scratch, CompileError *err) {
  SymTable *st = xcalloc(sizeof *st);
  st->err = err;
  st->arena = scratch;
  st->module = scope_new(st, SC_MODULE, "<module>", NULL, NULL, false);
  Walker w = {st, st->module};
  visit_stmts(&w, m->body);
  if (!st->failed) {
    for (size_t i = 0; i < st->nscopes; i++) classify_defaults(st->scopes[i]);
    resolve_scope(st, st->module);
  }
  if (!st->failed) assign_indexes(st->module);
  if (st->failed) {
    symtable_free(st);
    return NULL;
  }
  return st;
}
