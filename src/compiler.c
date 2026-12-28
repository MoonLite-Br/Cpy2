/* compiler.c - turns the AST into bytecode: code objects, exception tables and closures. */
#include <stdlib.h>
#include <string.h>

#include "bigint.h"
#include "code.h"
#include "opcode.h"
#include "scope.h"
#include "vm.h"

typedef struct Range2 {
  uint32_t start, end;
} Range2;

typedef enum FBKind {
  FB_WHILE,      /* while loop */
  FB_FOR,        /* for loop: the iterator lives on the stack */
  FB_FINALLY,    /* try body whose finally clause runs on the normal path */
  FB_FINALLY_EXC,/* finally clause running while an exception is being handled: [prev exc] on the stack */
  FB_HANDLER,    /* body of an except clause: [prev] on the stack */
  FB_WITH        /* with body: the bound __exit__ is on the stack */
} FBKind;

typedef struct FBlock {
  FBKind kind;
  uint32_t continue_target;
  size_t *breaks;
  size_t nbreaks, capbreaks;
  const NodeList *final;  /* FB_FINALLY */
  const char *name;       /* FB_HANDLER: the `as` name, or NULL */
  uint32_t range_start;   /* start of the currently protected range */
  Range2 *ranges;         /* protected ranges closed so far (FB_FINALLY and FB_HANDLER) */
  size_t nranges, capranges;
} FBlock;

typedef struct Unit {
  struct Unit *parent;
  Scope *scope;
  uint32_t *instrs, *lines;
  size_t n, cap;
  Value consts;     /* list */
  Value const_idx;  /* dict: str/int constant -> index */
  Value names;      /* list of Str */
  Value name_idx;   /* dict: Str -> index */
  ExcEntry *exc;
  size_t nexc, capexc;
  FBlock *fb;
  size_t nfb, capfb;
  int depth, maxdepth;
  int line;
  long none_const;
  char *qual;  /* qualified name of the function or class compiled in this unit; NULL for the module */
} Unit;

typedef struct Compiler {
  VM *vm;
  SymTable *st;
  CompileError *err;
  const char *filename;
  Value filename_str;
  bool failed;
  Unit *unit;
} Compiler;

static void cfail(Compiler *c, int line, const char *msg) {
  if (c->failed) return;
  c->failed = true;
  snprintf(c->err->message, sizeof c->err->message, "%s", msg);
  c->err->line = line;
}

/* ---- unit management ---- */

/* __qualname__ of something named `name` defined inside the current unit. */
static char *make_qual(const Compiler *c, const char *name) {
  const Unit *o = c->unit;
  const char *mid = "";
  if (o && o->qual) mid = o->scope->kind == SC_FUNCTION ? ".<locals>." : ".";
  size_t n = strlen(name) + strlen(mid) + (o && o->qual ? strlen(o->qual) : 0) + 1;
  char *q = xmalloc(n);
  snprintf(q, n, "%s%s%s", o && o->qual ? o->qual : "", mid, name);
  return q;
}

static Unit *unit_new(Compiler *c, Scope *scope) {
  Unit *u = xcalloc(sizeof *u);
  u->parent = c->unit;
  u->scope = scope;
  u->consts = list_new(8);
  u->const_idx = dict_new();
  u->names = list_new(8);
  u->name_idx = dict_new();
  u->none_const = -1;
  c->unit = u;
  return u;
}

static void fblock_free(FBlock *f) {
  free(f->breaks);
  free(f->ranges);
}

static void unit_free(Compiler *c, Unit *u) {
  c->unit = u->parent;
  free(u->qual);
  val_decref(u->consts);
  val_decref(u->const_idx);
  val_decref(u->names);
  val_decref(u->name_idx);
  for (size_t i = 0; i < u->capfb; i++) fblock_free(&u->fb[i]);
  free(u->fb);
  free(u->instrs);
  free(u->lines);
  free(u->exc);
  free(u);
}

static int stack_effect(Opcode op, uint32_t arg) {
  switch (op) {
    case OP_YIELD_VALUE: case OP_SEND:
    case OP_NOP: case OP_SWAP: case OP_DELETE_FAST: case OP_DELETE_NAME: case OP_DELETE_GLOBAL: case OP_DELETE_DEREF:
    case OP_LOAD_ATTR: case OP_UNARY_OP: case OP_LIST_TO_TUPLE: case OP_GET_ITER: case OP_GET_AWAITABLE: case OP_GET_AITER: case OP_END_ASYNC_FOR: case OP_JUMP: case OP_CHECK_EXC_MATCH:
      return 0;
    case OP_POP_TOP: case OP_STORE_FAST: case OP_STORE_NAME: case OP_STORE_GLOBAL: case OP_STORE_DEREF:
    case OP_DELETE_ATTR: case OP_BINARY_OP: case OP_INPLACE_OP: case OP_COMPARE_OP: case OP_BINARY_SUBSCR:
    case OP_LIST_APPEND: case OP_SET_ADD: case OP_LIST_EXTEND: case OP_SET_UPDATE: case OP_DICT_UPDATE:
    case OP_POP_JUMP_IF_FALSE: case OP_POP_JUMP_IF_TRUE: case OP_JUMP_IF_FALSE_OR_POP: case OP_JUMP_IF_TRUE_OR_POP:
    case OP_RETURN_VALUE: case OP_RERAISE: case OP_POP_EXCEPT:
    case OP_IMPORT_NAME: case OP_IMPORT_STAR:
      return -1;
    case OP_WITH_EXIT: return arg ? 0 : -1;
    case OP_GET_ANEXT:
    case OP_COPY: case OP_LOAD_CONST: case OP_LOAD_FAST: case OP_LOAD_NAME: case OP_LOAD_GLOBAL: case OP_LOAD_DEREF:
    case OP_IMPORT_FROM: case OP_BEFORE_WITH: case OP_WITH_EXCEPT_START:
    case OP_LOAD_CLOSURE: case OP_LOAD_METHOD: case OP_FOR_ITER: case OP_PUSH_EXC_INFO: case OP_LOAD_BUILD_CLASS:
      return 1;
    case OP_STORE_ATTR: case OP_DELETE_SUBSCR: case OP_MAP_ADD: case OP_RERAISE_FINALLY:
      return -2;
    case OP_STORE_SUBSCR: return -3;
    case OP_BUILD_SLICE: case OP_BUILD_LIST: case OP_BUILD_TUPLE: case OP_BUILD_SET: case OP_BUILD_STRING:
      return 1 - (int)arg;
    case OP_BUILD_MAP: return 1 - 2 * (int)arg;
    case OP_FORMAT_VALUE: return (arg & 4) ? -1 : 0;
    case OP_UNPACK_SEQUENCE: return (int)arg - 1;
    case OP_UNPACK_EX: return (int)((arg & 0xff) + (arg >> 8));
    case OP_MAKE_FUNCTION: return -(int)((arg & 1) + ((arg >> 1) & 1) + ((arg >> 3) & 1));
    case OP_CALL: return -(int)arg;
    case OP_CALL_KW: return -(int)arg - 1;
    case OP_CALL_METHOD: return -(int)arg - 1;
    case OP_CALL_EX: return -1 - (int)(arg & 1);
    case OP_RAISE_VARARGS: return -(int)arg;
    case OP_COUNT: break;
  }
  return 0;
}

static size_t emit(Compiler *c, Opcode op, uint32_t arg) {
  Unit *u = c->unit;
  if (arg > OPARG_MAX) {
    cfail(c, u->line, "too many names or constants in one code object");
    arg = 0;
  }
  if (u->n == u->cap) {
    u->cap = u->cap ? u->cap * 2 : 64;
    u->instrs = xrealloc(u->instrs, u->cap * sizeof *u->instrs);
    u->lines = xrealloc(u->lines, u->cap * sizeof *u->lines);
  }
  u->instrs[u->n] = INSTR(op, arg);
  u->lines[u->n] = (uint32_t)u->line;
  u->depth += stack_effect(op, arg);
  if (u->depth > u->maxdepth) u->maxdepth = u->depth;
  return u->n++;
}

static uint32_t here(Compiler *c) { return (uint32_t)c->unit->n; }

static size_t emit_jump(Compiler *c, Opcode op) { return emit(c, op, 0); }

static void patch(Compiler *c, size_t at) { c->unit->instrs[at] = INSTR(INSTR_OP(c->unit->instrs[at]), here(c)); }

static void add_exc_entry(Compiler *c, uint32_t start, uint32_t end, uint32_t target, int depth) {
  Unit *u = c->unit;
  if (start >= end) return;
  if (u->nexc == u->capexc) {
    u->capexc = u->capexc ? u->capexc * 2 : 8;
    u->exc = xrealloc(u->exc, u->capexc * sizeof *u->exc);
  }
  u->exc[u->nexc++] = (ExcEntry){start, end, target, (uint32_t)depth};
  if (depth + 1 > u->maxdepth) u->maxdepth = depth + 1;
}

static uint32_t add_const(Compiler *c, Value v, bool dedupe) {
  Unit *u = c->unit;
  if (dedupe) {
    Value found = dict_get(c->vm, as_dict(u->const_idx), v);
    if (!val_is_err(found)) return (uint32_t)found.u.i;
  }
  uint32_t idx = (uint32_t)as_list(u->consts)->n;
  list_append(as_list(u->consts), val_incref(v));
  if (dedupe) dict_set(c->vm, as_dict(u->const_idx), v, val_int((int64_t)idx));
  return idx;
}

static void emit_const(Compiler *c, Value v, bool dedupe) { emit(c, OP_LOAD_CONST, add_const(c, v, dedupe)); }

static void emit_none(Compiler *c) {
  Unit *u = c->unit;
  if (u->none_const < 0) u->none_const = (long)add_const(c, VAL_NONE, false);
  emit(c, OP_LOAD_CONST, (uint32_t)u->none_const);
}

static void emit_str_const(Compiler *c, const char *s, size_t len) {
  Value v = str_new(s, len);
  emit_const(c, v, true);
  val_decref(v);
}

static uint32_t name_index(Compiler *c, const char *name) {
  Unit *u = c->unit;
  Value key = str_from_cstr(name);
  Value found = dict_get(c->vm, as_dict(u->name_idx), key);
  uint32_t idx;
  if (!val_is_err(found)) {
    idx = (uint32_t)found.u.i;
  } else {
    idx = (uint32_t)as_list(u->names)->n;
    list_append(as_list(u->names), val_incref(key));
    dict_set(c->vm, as_dict(u->name_idx), key, val_int((int64_t)idx));
  }
  val_decref(key);
  return idx;
}

static void set_line(Compiler *c, const Node *n) { c->unit->line = n->line; }

/* ---- names ---- */

typedef enum NameAction { NA_LOAD, NA_STORE, NA_DELETE } NameAction;

static uint32_t deref_slot(const Scope *s, const Sym *y) {
  if (y->kind == SYM_CELL) return (uint32_t)(s->nvar + y->cell_index);
  return (uint32_t)(s->nvar + s->ncell + y->cell_index);
}

static void name_op(Compiler *c, const char *name, NameAction act) {
  Scope *s = c->unit->scope;
  Sym *y = scope_lookup(s, name);
  SymKind kind = y ? y->kind : (s->kind == SC_FUNCTION ? SYM_GLOBAL : SYM_NAME);
  static const Opcode fast[] = {OP_LOAD_FAST, OP_STORE_FAST, OP_DELETE_FAST};
  static const Opcode nm[] = {OP_LOAD_NAME, OP_STORE_NAME, OP_DELETE_NAME};
  static const Opcode gl[] = {OP_LOAD_GLOBAL, OP_STORE_GLOBAL, OP_DELETE_GLOBAL};
  static const Opcode dr[] = {OP_LOAD_DEREF, OP_STORE_DEREF, OP_DELETE_DEREF};
  switch (kind) {
    case SYM_LOCAL: emit(c, fast[act], y->local_index); break;
    case SYM_CELL: case SYM_FREE: emit(c, dr[act], deref_slot(s, y)); break;
    case SYM_GLOBAL: emit(c, gl[act], name_index(c, name)); break;
    case SYM_NAME: emit(c, nm[act], name_index(c, name)); break;
  }
}

/* ---- forward declarations ---- */

static void compile_expr(Compiler *c, const Node *n);
static void compile_stmts(Compiler *c, NodeList l);
static void compile_stmt(Compiler *c, const Node *n);
static void compile_store(Compiler *c, const Node *target);

/* ---- expressions ---- */

static void compile_call(Compiler *c, const Node *n);
static void compile_function_value(Compiler *c, const Node *node, const Params *params, const NodeList *body,
                                   const Node *expr_body, const char *name);

static void compile_const_int(Compiler *c, const Node *n) {
  Value v = n->u.num.big ? big_from_digits(n->u.num.big, strlen(n->u.num.big), 10, false) : val_int(n->u.num.i);
  emit_const(c, v, true);
  val_decref(v);
}

static void compile_fstring(Compiler *c, const Node *n) {
  size_t cnt = n->u.fstring.n;
  for (size_t i = 0; i < cnt; i++) {
    const Node *p = n->u.fstring.v[i];
    if (p->kind == E_STR) {
      emit_str_const(c, p->u.str.data, p->u.str.len);
    } else {
      compile_expr(c, p->u.formatted.expr);
      uint32_t flags = 0;
      switch (p->u.formatted.conversion) {
        case 's': flags = 1; break;
        case 'r': flags = 2; break;
        case 'a': flags = 3; break;
        default: break;
      }
      if (p->u.formatted.spec) {
        compile_fstring(c, p->u.formatted.spec);
        flags |= 4;
      }
      emit(c, OP_FORMAT_VALUE, flags);
    }
  }
  if (cnt == 0) emit_str_const(c, "", 0);
  else emit(c, OP_BUILD_STRING, (uint32_t)cnt);
}

static bool has_starred(NodeList l) {
  for (size_t i = 0; i < l.n; i++) {
    if (l.v[i]->kind == E_STARRED) return true;
  }
  return false;
}

/* Builds a list (also the first step for tuples and sets) from elements that may be starred. */
static void compile_elements(Compiler *c, NodeList l, Opcode build, Opcode add, Opcode extend) {
  if (!has_starred(l)) {
    for (size_t i = 0; i < l.n; i++) compile_expr(c, l.v[i]);
    emit(c, build, (uint32_t)l.n);
    return;
  }
  emit(c, build, 0);
  for (size_t i = 0; i < l.n; i++) {
    if (l.v[i]->kind == E_STARRED) {
      compile_expr(c, l.v[i]->u.child);
      emit(c, extend, 1);
    } else {
      compile_expr(c, l.v[i]);
      emit(c, add, 1);
    }
  }
}

static void compile_dict(Compiler *c, const Node *n) {
  bool spread = false;
  for (size_t i = 0; i < n->u.dict.n; i++) {
    if (!n->u.dict.keys[i]) spread = true;
  }
  if (!spread) {
    for (size_t i = 0; i < n->u.dict.n; i++) {
      compile_expr(c, n->u.dict.keys[i]);
      compile_expr(c, n->u.dict.values[i]);
    }
    emit(c, OP_BUILD_MAP, (uint32_t)n->u.dict.n);
    return;
  }
  emit(c, OP_BUILD_MAP, 0);
  for (size_t i = 0; i < n->u.dict.n; i++) {
    if (n->u.dict.keys[i]) {
      compile_expr(c, n->u.dict.keys[i]);
      compile_expr(c, n->u.dict.values[i]);
      emit(c, OP_MAP_ADD, 1);
    } else {
      compile_expr(c, n->u.dict.values[i]);
      emit(c, OP_DICT_UPDATE, 1);
    }
  }
}

static void compile_slice(Compiler *c, const Node *n) {
  const Node *parts[3] = {n->u.slice.lower, n->u.slice.upper, n->u.slice.step};
  for (int i = 0; i < 3; i++) {
    if (parts[i]) compile_expr(c, parts[i]);
    else emit_none(c);
  }
  emit(c, OP_BUILD_SLICE, 3);
}

static void compile_compare(Compiler *c, const Node *n) {
  compile_expr(c, n->u.compare.left);
  size_t cnt = n->u.compare.n;
  if (cnt == 1) {
    compile_expr(c, n->u.compare.comparators[0]);
    emit(c, OP_COMPARE_OP, (uint32_t)n->u.compare.ops[0]);
    return;
  }
  size_t *cleanup = xmalloc(cnt * sizeof *cleanup);
  size_t ncleanup = 0;
  for (size_t i = 0; i < cnt; i++) {
    compile_expr(c, n->u.compare.comparators[i]);
    if (i + 1 < cnt) {
      emit(c, OP_COPY, 1);
      emit(c, OP_SWAP, 3);
      emit(c, OP_SWAP, 2);
      emit(c, OP_COMPARE_OP, (uint32_t)n->u.compare.ops[i]);
      cleanup[ncleanup++] = emit_jump(c, OP_JUMP_IF_FALSE_OR_POP);
    } else {
      emit(c, OP_COMPARE_OP, (uint32_t)n->u.compare.ops[i]);
    }
  }
  size_t done = emit_jump(c, OP_JUMP);
  int depth_here = c->unit->depth;
  for (size_t i = 0; i < ncleanup; i++) patch(c, cleanup[i]);
  c->unit->depth = depth_here + 1;  /* [b, False] */
  emit(c, OP_SWAP, 2);
  emit(c, OP_POP_TOP, 0);
  patch(c, done);
  c->unit->depth = depth_here;
  free(cleanup);
}

static void emit_await(Compiler *c);

static void compile_comprehension(Compiler *c, const Node *n) {
  const CompInfo *ci = &n->u.comp;
  Scope *cs = symtable_scope(c->st, n);
  Unit *outer = c->unit;
  Unit *u = unit_new(c, cs);
  u->line = n->line;
  bool is_dict = n->kind == E_DICTCOMP;
  bool is_set = n->kind == E_SETCOMP;
  bool is_gen = n->kind == E_GENEXP;
  if (!is_gen) emit(c, is_dict ? OP_BUILD_MAP : (is_set ? OP_BUILD_SET : OP_BUILD_LIST), 0);
  size_t ngens = ci->ngens;
  uint32_t *loops = xmalloc(ngens * sizeof *loops);
  size_t *exits = xmalloc(ngens * sizeof *exits);
  int *depths = xmalloc(ngens * sizeof *depths);
  uint32_t *aends = xmalloc(ngens * sizeof *aends);
  for (size_t g = 0; g < ngens; g++) {
    const Comprehension *cg = &ci->gens[g];
    if (g == 0) {
      emit(c, OP_LOAD_FAST, 0);
    } else {
      compile_expr(c, cg->iter);
      emit(c, cg->is_async ? OP_GET_AITER : OP_GET_ITER, 0);
    }
    loops[g] = here(c);
    depths[g] = c->unit->depth;
    if (cg->is_async) {
      emit(c, OP_GET_ANEXT, 0);
      emit_await(c);
      aends[g] = here(c);
    } else {
      exits[g] = emit_jump(c, OP_FOR_ITER);
    }
    compile_store(c, cg->target);
    for (size_t k = 0; k < cg->ifs.n; k++) {
      compile_expr(c, cg->ifs.v[k]);
      emit(c, OP_POP_JUMP_IF_FALSE, loops[g]);
    }
  }
  if (is_dict) {
    compile_expr(c, ci->key);
    compile_expr(c, ci->elt);
    emit(c, OP_MAP_ADD, (uint32_t)ngens + 1);
  } else if (is_gen) {
    compile_expr(c, ci->elt);
    emit(c, OP_YIELD_VALUE, 0);
    emit(c, OP_POP_TOP, 0);
  } else {
    compile_expr(c, ci->elt);
    emit(c, is_set ? OP_SET_ADD : OP_LIST_APPEND, (uint32_t)ngens + 1);
  }
  for (size_t g = ngens; g-- > 0;) {
    emit(c, OP_JUMP, loops[g]);
    if (ci->gens[g].is_async) {  /* StopAsyncIteration from __anext__() ends this level */
      uint32_t handler = here(c);
      c->unit->depth = depths[g] + 1;
      add_exc_entry(c, loops[g], aends[g], handler, depths[g]);
      exits[g] = emit_jump(c, OP_END_ASYNC_FOR);
      patch(c, exits[g]);
      c->unit->depth = depths[g] - 1;
    } else {
      patch(c, exits[g]);
      c->unit->depth -= 1;  /* the exhausted iterator is popped by FOR_ITER */
    }
  }
  if (is_gen) emit_none(c);
  emit(c, OP_RETURN_VALUE, 0);
  free(loops);
  free(exits);
  free(depths);
  free(aends);
  (void)outer;
  /* finish below by the caller of finish_code */
}

static Value finish_code(Compiler *c, Unit *u, const Params *params, uint32_t flags, const char *name, int firstline);

static void push_closure(Compiler *c, const Scope *inner, const Node *at) {
  (void)at;
  Scope *s = c->unit->scope;
  for (size_t i = 0; i < inner->nfree; i++) {
    Sym *y = scope_lookup(s, inner->freenames[i]->name);
    if (!y || (y->kind != SYM_CELL && y->kind != SYM_FREE)) {
      cfail(c, c->unit->line, "internal error: closure variable not found");
      return;
    }
    emit(c, OP_LOAD_CLOSURE, deref_slot(s, y));
  }
  emit(c, OP_BUILD_TUPLE, (uint32_t)inner->nfree);
}

static void compile_comp_expr(Compiler *c, const Node *n) {
  const CompInfo *ci = &n->u.comp;
  Scope *cs = symtable_scope(c->st, n);
  Unit *outer = c->unit;
  bool cs_async = cs->is_async;  /* list/set/dict comprehension inside an async def: runs as a coroutine that is awaited at once */
  compile_comprehension(c, n);
  Unit *inner = c->unit;
  Value code = finish_code(c, inner, NULL, CO_FUNCTION | (n->kind == E_GENEXP ? CO_GENERATOR : cs_async ? CO_COROUTINE : 0),
                          n->kind == E_GENEXP ? "<genexpr>" : "<comprehension>", n->line);
  ((Code *)code.u.o)->argcount = 1;
  unit_free(c, inner);
  c->unit = outer;
  uint32_t flags = 0;
  if (cs->nfree) {
    push_closure(c, cs, n);
    flags |= 8;
  }
  uint32_t k = add_const(c, code, false);
  val_decref(code);
  emit(c, OP_LOAD_CONST, k);
  emit(c, OP_MAKE_FUNCTION, flags);
  compile_expr(c, ci->gens[0].iter);
  emit(c, ci->gens[0].is_async ? OP_GET_AITER : OP_GET_ITER, 0);
  emit(c, OP_CALL, 1);
  if (cs_async) emit_await(c);
}

static void compile_unary_or_binary(Compiler *c, const Node *n) {
  if (n->kind == E_UNARY) {
    compile_expr(c, n->u.unary.operand);
    emit(c, OP_UNARY_OP, (uint32_t)n->u.unary.op);
  } else {
    compile_expr(c, n->u.binary.left);
    compile_expr(c, n->u.binary.right);
    emit(c, OP_BINARY_OP, (uint32_t)n->u.binary.op);
  }
}

/* [awaitable] -> [result]: drives the awaitable like `yield from`. */
static void emit_await(Compiler *c) {
  emit(c, OP_GET_AWAITABLE, 0);
  emit_none(c);
  uint32_t top = here(c);
  size_t send = emit_jump(c, OP_SEND);
  emit(c, OP_YIELD_VALUE, 0);
  emit(c, OP_JUMP, top);
  patch(c, send);
  c->unit->depth -= 1;
}

static void compile_expr(Compiler *c, const Node *n) {
  if (c->failed) return;
  set_line(c, n);
  switch (n->kind) {
    case E_NONE: emit_none(c); break;
    case E_TRUE: emit_const(c, val_bool(true), false); break;
    case E_FALSE: emit_const(c, val_bool(false), false); break;
    case E_INT: compile_const_int(c, n); break;
    case E_FLOAT: emit_const(c, val_float(n->u.num.f), false); break;
    case E_STR: emit_str_const(c, n->u.str.data, n->u.str.len); break;
    case E_FSTRING: compile_fstring(c, n); break;
    case E_NAME: name_op(c, n->u.name, NA_LOAD); break;
    case E_ATTR:
      compile_expr(c, n->u.attr.value);
      set_line(c, n);
      emit(c, OP_LOAD_ATTR, name_index(c, n->u.attr.attr));
      break;
    case E_SUBSCRIPT:
      compile_expr(c, n->u.subscript.value);
      compile_expr(c, n->u.subscript.index);
      set_line(c, n);
      emit(c, OP_BINARY_SUBSCR, 0);
      break;
    case E_SLICE: compile_slice(c, n); break;
    case E_CALL: compile_call(c, n); break;
    case E_UNARY: case E_BINARY:
      compile_unary_or_binary(c, n);
      break;
    case E_BOOLOP: {
      size_t cnt = n->u.boolop.values.n;
      size_t *jumps = xmalloc(cnt * sizeof *jumps);
      for (size_t i = 0; i < cnt; i++) {
        compile_expr(c, n->u.boolop.values.v[i]);
        if (i + 1 < cnt) jumps[i] = emit_jump(c, n->u.boolop.is_and ? OP_JUMP_IF_FALSE_OR_POP : OP_JUMP_IF_TRUE_OR_POP);
      }
      for (size_t i = 0; i + 1 < cnt; i++) patch(c, jumps[i]);
      free(jumps);
      break;
    }
    case E_COMPARE: compile_compare(c, n); break;
    case E_IFEXP: {
      compile_expr(c, n->u.ifexp.test);
      size_t to_else = emit_jump(c, OP_POP_JUMP_IF_FALSE);
      compile_expr(c, n->u.ifexp.body);
      size_t to_end = emit_jump(c, OP_JUMP);
      c->unit->depth--;
      patch(c, to_else);
      compile_expr(c, n->u.ifexp.orelse);
      patch(c, to_end);
      break;
    }
    case E_LAMBDA:
      compile_function_value(c, n, &n->u.lambda.params, NULL, n->u.lambda.body, "<lambda>");
      break;
    case E_LIST: compile_elements(c, n->u.elts, OP_BUILD_LIST, OP_LIST_APPEND, OP_LIST_EXTEND); break;
    case E_TUPLE:
      if (has_starred(n->u.elts)) {
        compile_elements(c, n->u.elts, OP_BUILD_LIST, OP_LIST_APPEND, OP_LIST_EXTEND);
        emit(c, OP_LIST_TO_TUPLE, 0);
      } else {
        compile_elements(c, n->u.elts, OP_BUILD_TUPLE, OP_LIST_APPEND, OP_LIST_EXTEND);
      }
      break;
    case E_SET: compile_elements(c, n->u.elts, OP_BUILD_SET, OP_SET_ADD, OP_SET_UPDATE); break;
    case E_DICT: compile_dict(c, n); break;
    case E_LISTCOMP: case E_SETCOMP: case E_GENEXP: case E_DICTCOMP: compile_comp_expr(c, n); break;
    case E_WALRUS:
      compile_expr(c, n->u.walrus.value);
      emit(c, OP_COPY, 1);
      name_op(c, n->u.walrus.name, NA_STORE);
      break;
    case E_STARRED: cfail(c, n->line, "can't use starred expression here"); break;
    case E_ELLIPSIS: emit_const(c, c->vm->ellipsis, false); break;
    case E_IMAG:  /* 3j is complex(0.0, 3.0), built by the lazily loaded _complex module */
      emit(c, OP_LOAD_GLOBAL, name_index(c, "__imag__"));
      emit_const(c, val_float(n->u.num.f), false);
      emit(c, OP_CALL, 1);
      break;
    case E_BYTES: {
      Value v = bytes_new(n->u.str.data, n->u.str.len, false);
      emit_const(c, v, true);
      val_decref(v);
      break;
    }
    case E_YIELD:
      if (c->unit->scope->is_async) name_op(c, "_AsyncGenWrapped", NA_LOAD);  /* async generator: tag the value as a real yield */
      if (n->u.child) compile_expr(c, n->u.child);
      else emit_none(c);
      if (c->unit->scope->is_async) emit(c, OP_CALL, 1);
      emit(c, OP_YIELD_VALUE, 0);
      break;
    case E_YIELD_FROM: {
      if (c->unit->scope->is_async) {
        cfail(c, n->line, "'yield from' inside async function");
        break;
      }
      compile_expr(c, n->u.child);
      emit(c, OP_GET_ITER, 0);
      emit_none(c);
      uint32_t top = here(c);
      size_t send = emit_jump(c, OP_SEND);
      emit(c, OP_YIELD_VALUE, 0);
      emit(c, OP_JUMP, top);
      patch(c, send);
      c->unit->depth -= 1;  /* iterator and sent value collapse into the result */
      break;
    }
    case E_AWAIT:
      if (!c->unit->scope->is_async) {
        cfail(c, n->line, "'await' outside async function");
        break;
      }
      compile_expr(c, n->u.child);
      emit_await(c);
      break;
    default: cfail(c, n->line, "internal error: unexpected expression node"); break;
  }
}

static void compile_call(Compiler *c, const Node *n) {
  const Node *fn = n->u.call.func;
  size_t nargs = n->u.call.args.n;
  size_t nkw = n->u.call.nkeywords;
  bool spread = has_starred(n->u.call.args);
  for (size_t i = 0; i < nkw; i++) {
    if (!n->u.call.keywords[i].name) spread = true;
  }
  if (spread) {
    compile_expr(c, fn);
    NodeList args = n->u.call.args;
    compile_elements(c, args, OP_BUILD_LIST, OP_LIST_APPEND, OP_LIST_EXTEND);
    emit(c, OP_LIST_TO_TUPLE, 0);
    if (nkw) {
      emit(c, OP_BUILD_MAP, 0);
      for (size_t i = 0; i < nkw; i++) {
        const Keyword *k = &n->u.call.keywords[i];
        if (k->name) {
          emit(c, OP_BUILD_MAP, 0);
          emit_str_const(c, k->name, strlen(k->name));
          compile_expr(c, k->value);
          emit(c, OP_MAP_ADD, 1);
        } else {
          compile_expr(c, k->value);
        }
        emit(c, OP_DICT_UPDATE, 1 | DICT_UPDATE_UNIQUE);
      }
    }
    set_line(c, n);
    emit(c, OP_CALL_EX, nkw ? 1 : 0);
    return;
  }
  if (fn->kind == E_ATTR && nkw == 0) {
    compile_expr(c, fn->u.attr.value);
    emit(c, OP_LOAD_METHOD, name_index(c, fn->u.attr.attr));
    for (size_t i = 0; i < nargs; i++) compile_expr(c, n->u.call.args.v[i]);
    set_line(c, n);
    emit(c, OP_CALL_METHOD, (uint32_t)nargs);
    return;
  }
  compile_expr(c, fn);
  for (size_t i = 0; i < nargs; i++) compile_expr(c, n->u.call.args.v[i]);
  if (nkw == 0) {
    set_line(c, n);
    emit(c, OP_CALL, (uint32_t)nargs);
    return;
  }
  Value names = tuple_new(nkw);
  for (size_t i = 0; i < nkw; i++) {
    const Keyword *k = &n->u.call.keywords[i];
    compile_expr(c, k->value);
    as_tuple(names)->items[i] = str_from_cstr(k->name);
  }
  uint32_t idx = add_const(c, names, false);
  val_decref(names);
  emit(c, OP_LOAD_CONST, idx);
  set_line(c, n);
  emit(c, OP_CALL_KW, (uint32_t)(nargs + nkw));
}

/* ---- stores ---- */

static void compile_store(Compiler *c, const Node *t) {
  if (c->failed) return;
  switch (t->kind) {
    case E_NAME: name_op(c, t->u.name, NA_STORE); break;
    case E_ATTR:
      compile_expr(c, t->u.attr.value);
      set_line(c, t);
      emit(c, OP_STORE_ATTR, name_index(c, t->u.attr.attr));
      break;
    case E_SUBSCRIPT:
      compile_expr(c, t->u.subscript.value);
      compile_expr(c, t->u.subscript.index);
      set_line(c, t);
      emit(c, OP_STORE_SUBSCR, 0);
      break;
    case E_TUPLE: case E_LIST: {
      size_t cnt = t->u.elts.n;
      size_t star = cnt;
      for (size_t i = 0; i < cnt; i++) {
        if (t->u.elts.v[i]->kind == E_STARRED) {
          if (star != cnt) {
            cfail(c, t->line, "multiple starred expressions in assignment");
            return;
          }
          star = i;
        }
      }
      if (star == cnt) {
        emit(c, OP_UNPACK_SEQUENCE, (uint32_t)cnt);
      } else {
        if (star > 255 || cnt - star - 1 > 0xffff) {
          cfail(c, t->line, "too many expressions in star-unpacking assignment");
          return;
        }
        emit(c, OP_UNPACK_EX, (uint32_t)star | ((uint32_t)(cnt - star - 1) << 8));
      }
      for (size_t i = 0; i < cnt; i++) {
        const Node *e = t->u.elts.v[i];
        compile_store(c, e->kind == E_STARRED ? e->u.child : e);
      }
      break;
    }
    default: cfail(c, t->line, "cannot assign to expression"); break;
  }
}

static void compile_delete(Compiler *c, const Node *t) {
  if (c->failed) return;
  set_line(c, t);
  switch (t->kind) {
    case E_NAME: name_op(c, t->u.name, NA_DELETE); break;
    case E_ATTR:
      compile_expr(c, t->u.attr.value);
      emit(c, OP_DELETE_ATTR, name_index(c, t->u.attr.attr));
      break;
    case E_SUBSCRIPT:
      compile_expr(c, t->u.subscript.value);
      compile_expr(c, t->u.subscript.index);
      emit(c, OP_DELETE_SUBSCR, 0);
      break;
    case E_TUPLE: case E_LIST:
      for (size_t i = 0; i < t->u.elts.n; i++) compile_delete(c, t->u.elts.v[i]);
      break;
    default: cfail(c, t->line, "cannot delete expression"); break;
  }
}

/* ---- frame blocks: break / continue / return unwinding ---- */

static FBlock *push_fblock(Compiler *c, FBKind kind) {
  Unit *u = c->unit;
  if (u->nfb == u->capfb) {
    size_t ncap = u->capfb ? u->capfb * 2 : 8;
    u->fb = xrealloc(u->fb, ncap * sizeof *u->fb);
    memset(u->fb + u->capfb, 0, (ncap - u->capfb) * sizeof *u->fb);
    u->capfb = ncap;
  }
  FBlock *f = &u->fb[u->nfb++];
  free(f->breaks);
  free(f->ranges);
  memset(f, 0, sizeof *f);
  f->kind = kind;
  f->range_start = here(c);
  return f;
}

static void close_range(FBlock *f, uint32_t end) {
  if (f->range_start >= end) return;
  if (f->nranges == f->capranges) {
    f->capranges = f->capranges ? f->capranges * 2 : 4;
    f->ranges = xrealloc(f->ranges, f->capranges * sizeof *f->ranges);
  }
  f->ranges[f->nranges++] = (Range2){f->range_start, end};
}

static void pop_fblock(Compiler *c) { c->unit->nfb--; }

static void exit_handler_name(Compiler *c, const char *name) {
  if (!name) return;
  emit_none(c);
  name_op(c, name, NA_STORE);
  name_op(c, name, NA_DELETE);
}

/* Emits the code that leaves the blocks above index `stop` (exclusive), for break/continue/return.
 * `has_value` means a return value sits on top of the stack. */
static void unwind(Compiler *c, size_t stop, bool has_value) {
  Unit *u = c->unit;
  size_t total = u->nfb;
  for (size_t i = total; i-- > stop + 1;) {
    FBlock *f = &u->fb[i];
    switch (f->kind) {
      case FB_WHILE: break;
      case FB_FOR:
        if (has_value) emit(c, OP_SWAP, 2);
        emit(c, OP_POP_TOP, 0);
        break;
      case FB_FINALLY: {
        close_range(f, here(c));
        size_t keep = total - i;
        FBlock *saved = xmalloc(keep * sizeof *saved);
        memcpy(saved, &u->fb[i], keep * sizeof *saved);
        const NodeList *body = f->final;
        memset(&u->fb[i], 0, keep * sizeof *saved);  /* ownership of the arrays moves to `saved` */
        u->nfb = i;
        compile_stmts(c, *body);
        u = c->unit;
        for (size_t j = i; j < u->capfb && j < total; j++) fblock_free(&u->fb[j]);
        memcpy(&u->fb[i], saved, keep * sizeof *saved);
        u->nfb = total;
        free(saved);
        break;
      }
      case FB_FINALLY_EXC:
        if (has_value) {
          emit(c, OP_SWAP, 2);
          emit(c, OP_POP_TOP, 0);
          emit(c, OP_SWAP, 2);
        } else {
          emit(c, OP_POP_TOP, 0);
        }
        if (has_value) emit(c, OP_SWAP, 2);
        emit(c, OP_POP_EXCEPT, 0);
        break;
      case FB_WITH:
        close_range(f, here(c));
        if (has_value) emit(c, OP_SWAP, 2);
        emit(c, OP_WITH_EXIT, 0);
        break;
      case FB_HANDLER:
        close_range(f, here(c));
        exit_handler_name(c, f->name);
        if (has_value) emit(c, OP_SWAP, 2);
        emit(c, OP_POP_EXCEPT, 0);
        break;
    }
  }
}

/* After the jump or return that ends an unwinding sequence: the protected ranges resume. */
static void unwind_resume(Compiler *c, size_t stop) {
  Unit *u = c->unit;
  for (size_t i = u->nfb; i-- > stop + 1;) u->fb[i].range_start = here(c);
}

static long find_loop(Compiler *c) {
  Unit *u = c->unit;
  for (size_t i = u->nfb; i-- > 0;) {
    if (u->fb[i].kind == FB_WHILE || u->fb[i].kind == FB_FOR) return (long)i;
  }
  return -1;
}

/* ---- statements ---- */

static void compile_if(Compiler *c, const Node *n) {
  compile_expr(c, n->u.if_.test);
  size_t to_else = emit_jump(c, OP_POP_JUMP_IF_FALSE);
  compile_stmts(c, n->u.if_.body);
  if (n->u.if_.orelse.n) {
    size_t to_end = emit_jump(c, OP_JUMP);
    patch(c, to_else);
    compile_stmts(c, n->u.if_.orelse);
    patch(c, to_end);
  } else {
    patch(c, to_else);
  }
}

/* Compiles the else clause of a loop (the loop's frame block is already gone: break, continue and return in it
 * belong to the enclosing blocks) and then lands the loop's own breaks after it. */
static void compile_loop_else(Compiler *c, size_t idx, NodeList orelse) {
  FBlock *f = &c->unit->fb[idx];
  size_t *breaks = f->breaks;
  size_t nbreaks = f->nbreaks;
  f->breaks = NULL;
  f->nbreaks = f->capbreaks = 0;
  pop_fblock(c);
  compile_stmts(c, orelse);
  for (size_t i = 0; i < nbreaks; i++) patch(c, breaks[i]);
  free(breaks);
}

static void compile_while(Compiler *c, const Node *n) {
  uint32_t top = here(c);
  compile_expr(c, n->u.while_.test);
  size_t to_else = emit_jump(c, OP_POP_JUMP_IF_FALSE);
  size_t idx = c->unit->nfb;
  FBlock *f = push_fblock(c, FB_WHILE);
  f->continue_target = top;
  compile_stmts(c, n->u.while_.body);
  emit(c, OP_JUMP, top);
  patch(c, to_else);
  compile_loop_else(c, idx, n->u.while_.orelse);
}

static void compile_async_for(Compiler *c, const Node *n) {
  if (!c->unit->scope->is_async) {
    cfail(c, n->line, "'async for' outside async function");
    return;
  }
  int base = c->unit->depth;
  compile_expr(c, n->u.for_.iter);
  emit(c, OP_GET_AITER, 0);
  uint32_t top = here(c);
  uint32_t start = top;
  emit(c, OP_GET_ANEXT, 0);
  emit_await(c);
  uint32_t end = here(c);
  size_t idx = c->unit->nfb;
  FBlock *f = push_fblock(c, FB_FOR);
  f->continue_target = top;
  compile_store(c, n->u.for_.target);
  compile_stmts(c, n->u.for_.body);
  emit(c, OP_JUMP, top);
  /* StopAsyncIteration raised while awaiting __anext__() ends the loop */
  uint32_t handler = here(c);
  c->unit->depth = base + 2;
  add_exc_entry(c, start, end, handler, base + 1);
  size_t to_else = emit_jump(c, OP_END_ASYNC_FOR);
  c->unit->depth = base;
  patch(c, to_else);
  compile_loop_else(c, idx, n->u.for_.orelse);
}

static void compile_for(Compiler *c, const Node *n) {
  if (n->u.for_.is_async) {
    compile_async_for(c, n);
    return;
  }
  compile_expr(c, n->u.for_.iter);
  emit(c, OP_GET_ITER, 0);
  uint32_t top = here(c);
  size_t to_else = emit_jump(c, OP_FOR_ITER);
  size_t idx = c->unit->nfb;
  FBlock *f = push_fblock(c, FB_FOR);
  f->continue_target = top;
  compile_store(c, n->u.for_.target);
  compile_stmts(c, n->u.for_.body);
  emit(c, OP_JUMP, top);
  c->unit->depth -= 1;  /* FOR_ITER's exit path pops the iterator */
  patch(c, to_else);
  compile_loop_else(c, idx, n->u.for_.orelse);
}

static void compile_try_except(Compiler *c, const Node *n) {
  Unit *u = c->unit;
  int base = u->depth;
  uint32_t start = here(c);
  compile_stmts(c, n->u.try_.body);
  uint32_t end = here(c);
  compile_stmts(c, n->u.try_.orelse);
  size_t cap = n->u.try_.nhandlers + 1;
  size_t *to_end = xmalloc(cap * sizeof *to_end);
  size_t nto_end = 0;
  to_end[nto_end++] = emit_jump(c, OP_JUMP);
  uint32_t handler = here(c);
  c->unit->depth = base + 1;
  add_exc_entry(c, start, end, handler, base);
  emit(c, OP_PUSH_EXC_INFO, 0);  /* [prev exc] */
  for (size_t i = 0; i < n->u.try_.nhandlers; i++) {
    const ExceptHandler *h = &n->u.try_.handlers[i];
    c->unit->line = h->line;
    size_t next = 0;
    bool has_next = false;
    if (h->type) {
      compile_expr(c, h->type);
      emit(c, OP_CHECK_EXC_MATCH, 0);
      next = emit_jump(c, OP_POP_JUMP_IF_FALSE);
      has_next = true;
    }
    if (h->name) name_op(c, h->name, NA_STORE);
    else emit(c, OP_POP_TOP, 0);
    size_t idx = c->unit->nfb;
    FBlock *f = push_fblock(c, FB_HANDLER);
    f->name = h->name;
    compile_stmts(c, h->body);
    f = &c->unit->fb[idx];
    close_range(f, here(c));
    exit_handler_name(c, h->name);
    emit(c, OP_POP_EXCEPT, 0);
    to_end[nto_end++] = emit_jump(c, OP_JUMP);
    /* an exception escaping the handler body: drop the name, restore the previous handled exception, re-raise */
    uint32_t cleanup = here(c);
    c->unit->depth = base + 2;
    for (size_t k = 0; k < f->nranges; k++) add_exc_entry(c, f->ranges[k].start, f->ranges[k].end, cleanup, base + 1);
    f->nranges = 0;
    pop_fblock(c);
    exit_handler_name(c, h->name);
    emit(c, OP_SWAP, 2);
    emit(c, OP_POP_EXCEPT, 0);
    emit(c, OP_RERAISE, 0);
    c->unit->depth = base + 2;
    if (has_next) patch(c, next);
  }
  emit(c, OP_RERAISE_FINALLY, 0);
  c->unit->depth = base;
  for (size_t i = 0; i < nto_end; i++) patch(c, to_end[i]);
  free(to_end);
}

static void compile_try_finally(Compiler *c, const Node *n) {
  Unit *u = c->unit;
  int base = u->depth;
  size_t idx = u->nfb;
  FBlock *f = push_fblock(c, FB_FINALLY);
  f->final = &n->u.try_.finalbody;
  if (n->u.try_.nhandlers) {
    compile_try_except(c, n);
  } else {
    compile_stmts(c, n->u.try_.body);
  }
  f = &c->unit->fb[idx];
  close_range(f, here(c));
  compile_stmts(c, n->u.try_.finalbody);
  size_t to_end = emit_jump(c, OP_JUMP);
  uint32_t handler = here(c);
  c->unit->depth = base + 1;
  f = &c->unit->fb[idx];
  for (size_t k = 0; k < f->nranges; k++) add_exc_entry(c, f->ranges[k].start, f->ranges[k].end, handler, base);
  f->nranges = 0;
  pop_fblock(c);
  emit(c, OP_PUSH_EXC_INFO, 0);  /* [prev exc] */
  uint32_t body_start = here(c);
  push_fblock(c, FB_FINALLY_EXC);
  compile_stmts(c, n->u.try_.finalbody);
  pop_fblock(c);
  uint32_t body_end = here(c);
  emit(c, OP_RERAISE_FINALLY, 0);
  uint32_t cleanup = here(c);
  c->unit->depth = base + 2;
  add_exc_entry(c, body_start, body_end, cleanup, base + 1);
  emit(c, OP_SWAP, 2);
  emit(c, OP_POP_EXCEPT, 0);
  emit(c, OP_RERAISE, 0);
  c->unit->depth = base;
  patch(c, to_end);
}

static void compile_with_items(Compiler *c, const Node *n, size_t item) {
  if (item == n->u.with.n) {
    compile_stmts(c, n->u.with.body);
    return;
  }
  const WithItem *wi = &n->u.with.items[item];
  int base = c->unit->depth;
  compile_expr(c, wi->context);
  set_line(c, n);
  bool is_async = n->u.with.is_async;
  if (is_async && !c->unit->scope->is_async) cfail(c, n->line, "'async with' outside async function");
  emit(c, OP_BEFORE_WITH, is_async ? 1 : 0);  /* [exit enter_result] */
  if (is_async) emit_await(c);
  if (wi->vars) compile_store(c, wi->vars);
  else emit(c, OP_POP_TOP, 0);
  size_t idx = c->unit->nfb;
  push_fblock(c, FB_WITH);
  compile_with_items(c, n, item + 1);
  FBlock *f = &c->unit->fb[idx];
  close_range(f, here(c));
  emit(c, OP_WITH_EXIT, is_async ? 1 : 0);
  if (is_async) {
    emit_await(c);
    emit(c, OP_POP_TOP, 0);
  }
  size_t to_end = emit_jump(c, OP_JUMP);
  uint32_t handler = here(c);
  c->unit->depth = base + 2;  /* [exit exc] */
  for (size_t k = 0; k < f->nranges; k++) add_exc_entry(c, f->ranges[k].start, f->ranges[k].end, handler, base + 1);
  f->nranges = 0;
  pop_fblock(c);
  emit(c, OP_PUSH_EXC_INFO, 0);  /* [exit prev exc] */
  uint32_t call_start = here(c);
  emit(c, OP_WITH_EXCEPT_START, 0);
  if (is_async) emit_await(c);
  size_t swallow = emit_jump(c, OP_POP_JUMP_IF_TRUE);
  uint32_t call_end = here(c);
  emit(c, OP_RERAISE_FINALLY, 0);
  /* exit() itself raised: restore the previous handled exception and propagate */
  uint32_t cleanup = here(c);
  c->unit->depth = base + 3;
  add_exc_entry(c, call_start, call_end, cleanup, base + 2);
  emit(c, OP_SWAP, 2);
  emit(c, OP_POP_EXCEPT, 0);
  emit(c, OP_RERAISE, 0);
  /* exit() returned true: the exception is swallowed */
  patch(c, swallow);
  c->unit->depth = base + 3;
  emit(c, OP_POP_TOP, 0);
  emit(c, OP_POP_EXCEPT, 0);
  emit(c, OP_POP_TOP, 0);
  patch(c, to_end);
  c->unit->depth = base;
}

static void compile_import(Compiler *c, const Node *n) {
  if (n->kind == S_IMPORT) {
    for (size_t i = 0; i < n->u.import.n; i++) {
      const Alias *a = &n->u.import.names[i];
      emit_const(c, val_int(0), false);
      emit_none(c);
      emit(c, OP_IMPORT_NAME, name_index(c, a->name));
      if (a->asname) {
        /* `import a.b.c as x` binds the leaf: walk down from the top-level package */
        const char *p = strchr(a->name, '.');
        while (p) {
          p++;
          const char *end = strchr(p, '.');
          char *part = xmalloc(strlen(p) + 1);
          size_t len = end ? (size_t)(end - p) : strlen(p);
          memcpy(part, p, len);
          part[len] = '\0';
          emit(c, OP_IMPORT_FROM, name_index(c, part));
          free(part);
          emit(c, OP_SWAP, 2);
          emit(c, OP_POP_TOP, 0);
          p = end;
        }
        name_op(c, a->asname, NA_STORE);
      } else {
        size_t len = strcspn(a->name, ".");
        char *first = xmalloc(len + 1);
        memcpy(first, a->name, len);
        first[len] = '\0';
        name_op(c, first, NA_STORE);
        free(first);
      }
    }
    return;
  }
  bool star = n->u.importfrom.n == 1 && strcmp(n->u.importfrom.names[0].name, "*") == 0;
  if (star && c->unit->scope->kind != SC_MODULE) {
    cfail(c, n->line, "import * only allowed at module level");
    return;
  }
  emit_const(c, val_int(n->u.importfrom.level), false);
  Value names = tuple_new(n->u.importfrom.n);
  for (size_t i = 0; i < n->u.importfrom.n; i++) as_tuple(names)->items[i] = str_from_cstr(n->u.importfrom.names[i].name);
  emit_const(c, names, false);
  val_decref(names);
  emit(c, OP_IMPORT_NAME, name_index(c, n->u.importfrom.module ? n->u.importfrom.module : ""));
  if (star) {
    emit(c, OP_IMPORT_STAR, 0);
    return;
  }
  for (size_t i = 0; i < n->u.importfrom.n; i++) {
    emit(c, OP_IMPORT_FROM, name_index(c, n->u.importfrom.names[i].name));
    name_op(c, n->u.importfrom.names[i].asname ? n->u.importfrom.names[i].asname : n->u.importfrom.names[i].name, NA_STORE);
  }
  emit(c, OP_POP_TOP, 0);
}

static void compile_return(Compiler *c, const Node *n) {
  if (c->unit->scope->kind != SC_FUNCTION) {
    cfail(c, n->line, "'return' outside function");
    return;
  }
  int base = c->unit->depth;
  if (n->u.child) compile_expr(c, n->u.child);
  else emit_none(c);
  set_line(c, n);
  unwind(c, (size_t)-1, true);
  emit(c, OP_RETURN_VALUE, 0);
  unwind_resume(c, (size_t)-1);
  c->unit->depth = base;
}

static void compile_loop_jump(Compiler *c, const Node *n) {
  long li = find_loop(c);
  if (li < 0) {
    cfail(c, n->line, n->kind == S_BREAK ? "'break' outside loop" : "'continue' outside loop");
    return;
  }
  size_t loop = (size_t)li;
  int base = c->unit->depth;
  unwind(c, loop, false);
  FBlock *f = &c->unit->fb[loop];
  if (n->kind == S_BREAK) {
    if (f->kind == FB_FOR) emit(c, OP_POP_TOP, 0);
    if (f->nbreaks == f->capbreaks) {
      f->capbreaks = f->capbreaks ? f->capbreaks * 2 : 4;
      f->breaks = xrealloc(f->breaks, f->capbreaks * sizeof *f->breaks);
    }
    f->breaks[f->nbreaks++] = emit_jump(c, OP_JUMP);
  } else {
    emit(c, OP_JUMP, f->continue_target);
  }
  unwind_resume(c, loop);
  c->unit->depth = base;
}

static void compile_augassign(Compiler *c, const Node *n) {
  const Node *t = n->u.augassign.target;
  uint32_t op = (uint32_t)n->u.augassign.op;
  switch (t->kind) {
    case E_NAME:
      name_op(c, t->u.name, NA_LOAD);
      compile_expr(c, n->u.augassign.value);
      emit(c, OP_INPLACE_OP, op);
      name_op(c, t->u.name, NA_STORE);
      break;
    case E_ATTR:
      compile_expr(c, t->u.attr.value);
      emit(c, OP_COPY, 1);
      emit(c, OP_LOAD_ATTR, name_index(c, t->u.attr.attr));
      compile_expr(c, n->u.augassign.value);
      emit(c, OP_INPLACE_OP, op);
      emit(c, OP_SWAP, 2);
      emit(c, OP_STORE_ATTR, name_index(c, t->u.attr.attr));
      break;
    case E_SUBSCRIPT:
      compile_expr(c, t->u.subscript.value);
      compile_expr(c, t->u.subscript.index);
      emit(c, OP_COPY, 2);
      emit(c, OP_COPY, 2);
      emit(c, OP_BINARY_SUBSCR, 0);
      compile_expr(c, n->u.augassign.value);
      emit(c, OP_INPLACE_OP, op);
      emit(c, OP_SWAP, 3);
      emit(c, OP_SWAP, 2);
      emit(c, OP_STORE_SUBSCR, 0);
      break;
    default: cfail(c, n->line, "illegal expression for augmented assignment"); break;
  }
}

static void compile_assert(Compiler *c, const Node *n) {
  compile_expr(c, n->u.assert_.test);
  size_t ok = emit_jump(c, OP_POP_JUMP_IF_TRUE);
  emit(c, OP_LOAD_GLOBAL, name_index(c, "AssertionError"));
  if (n->u.assert_.msg) {
    compile_expr(c, n->u.assert_.msg);
    emit(c, OP_CALL, 1);
  }
  set_line(c, n);
  emit(c, OP_RAISE_VARARGS, 1);
  patch(c, ok);
}

/* ---- match statement ----
 * The subject stays on the stack while the cases are tried.  A pattern is compiled against a value on top of the stack
 * and consumes it.  When it fails it jumps to a stub that pops whatever the pattern still had on the stack above
 * `base`; the stubs of a case sit after its body. */

typedef struct Fail {
  int base;  /* stack depth the failure paths end up at */
  size_t *sites;
  int *extra;  /* items above base to pop for each site */
  size_t n, cap;
  int maxextra;
} Fail;

typedef struct PatNames {
  const char **v;
  size_t n, cap;
} PatNames;

static void fail_init(Compiler *c, Fail *f) {
  memset(f, 0, sizeof *f);
  f->base = c->unit->depth;
}

static void fail_jump(Compiler *c, Fail *f, Opcode op) {
  size_t at = emit_jump(c, op);
  int extra = c->unit->depth - f->base;
  if (f->n == f->cap) {
    f->cap = f->cap ? f->cap * 2 : 8;
    f->sites = xrealloc(f->sites, f->cap * sizeof *f->sites);
    f->extra = xrealloc(f->extra, f->cap * sizeof *f->extra);
  }
  f->sites[f->n] = at;
  f->extra[f->n++] = extra;
  if (extra > f->maxextra) f->maxextra = extra;
}

/* Emits the pop stubs; the code after them runs with the stack at f->base. */
static void fail_land(Compiler *c, Fail *f) {
  c->unit->depth = f->base + f->maxextra;
  for (int d = f->maxextra; d >= 0; d--) {
    for (size_t i = 0; i < f->n; i++) {
      if (f->extra[i] == d) patch(c, f->sites[i]);
    }
    if (d > 0) emit(c, OP_POP_TOP, 0);
  }
  free(f->sites);
  free(f->extra);
}

static void emit_int_const(Compiler *c, size_t i) { emit_const(c, val_int((int64_t)i), false); }

/* [x] -> [x] after jumping to failure when TOS is None; TOS is kept */
static void fail_if_none(Compiler *c, Fail *f) {
  emit(c, OP_COPY, 1);
  emit_none(c);
  emit(c, OP_COMPARE_OP, (uint32_t)C_IS);
  fail_jump(c, f, OP_POP_JUMP_IF_TRUE);
}

static void pat_bind(Compiler *c, PatNames *nm, const char *name, int line) {
  for (size_t i = 0; i < nm->n; i++) {
    if (strcmp(nm->v[i], name) == 0) {
      char msg[200];
      snprintf(msg, sizeof msg, "multiple assignments to name '%s' in pattern", name);
      cfail(c, line, msg);
      return;
    }
  }
  if (nm->n == nm->cap) {
    nm->cap = nm->cap ? nm->cap * 2 : 8;
    nm->v = xrealloc(nm->v, nm->cap * sizeof *nm->v);
  }
  nm->v[nm->n++] = name;
  name_op(c, name, NA_STORE);
}

static bool pat_irrefutable(const Node *n) {
  switch (n->kind) {
    case P_CAPTURE: return true;
    case P_AS: return pat_irrefutable(n->u.pat_as.pattern);
    case P_OR:
      for (size_t i = 0; i < n->u.elts.n; i++) {
        if (pat_irrefutable(n->u.elts.v[i])) return true;
      }
      return false;
    default: return false;
  }
}

static void compile_pattern(Compiler *c, const Node *p, Fail *f, PatNames *nm);

/* [list] -> [list]: matches list[idx] against `sub` (a wildcard needs no code) */
static void compile_item_pattern(Compiler *c, const Node *sub, size_t idx, Fail *f, PatNames *nm) {
  if (sub->kind == P_CAPTURE && !sub->u.name) return;
  if (sub->kind == P_STAR && !sub->u.name) return;
  emit(c, OP_COPY, 1);
  emit_int_const(c, idx);
  emit(c, OP_BINARY_SUBSCR, 0);
  if (sub->kind == P_STAR) pat_bind(c, nm, sub->u.name, sub->line);
  else compile_pattern(c, sub, f, nm);
}

static void compile_seq_pattern(Compiler *c, const Node *p, Fail *f, PatNames *nm) {
  size_t cnt = p->u.elts.n, star = cnt;
  for (size_t i = 0; i < cnt; i++) {
    if (p->u.elts.v[i]->kind != P_STAR) continue;
    if (star != cnt) {
      cfail(c, p->line, "multiple starred names in sequence pattern");
      return;
    }
    star = i;
  }
  bool has_star = star != cnt;
  emit(c, OP_LOAD_GLOBAL, name_index(c, "__match_seq__"));
  emit(c, OP_SWAP, 2);
  emit_int_const(c, has_star ? star : cnt);
  emit_int_const(c, has_star ? cnt - star - 1 : 0);
  emit_const(c, val_bool(has_star), false);
  emit(c, OP_CALL, 4);
  fail_if_none(c, f);
  for (size_t i = 0; i < cnt; i++) compile_item_pattern(c, p->u.elts.v[i], i, f, nm);
  emit(c, OP_POP_TOP, 0);
}

static void compile_mapping_pattern(Compiler *c, const Node *p, Fail *f, PatNames *nm) {
  size_t cnt = p->u.pat_map.n;
  emit(c, OP_COPY, 1);
  emit(c, OP_LOAD_GLOBAL, name_index(c, "__match_keys__"));
  emit(c, OP_SWAP, 2);
  for (size_t i = 0; i < cnt; i++) compile_expr(c, p->u.pat_map.keys[i]);
  emit(c, OP_BUILD_TUPLE, (uint32_t)cnt);
  emit_const(c, val_bool(p->u.pat_map.rest != NULL), false);
  emit(c, OP_CALL, 3);
  fail_if_none(c, f);
  for (size_t i = 0; i < cnt; i++) compile_item_pattern(c, p->u.pat_map.pats[i], i, f, nm);
  if (p->u.pat_map.rest) {
    emit(c, OP_COPY, 1);
    emit_int_const(c, cnt);
    emit(c, OP_BINARY_SUBSCR, 0);
    pat_bind(c, nm, p->u.pat_map.rest, p->line);
  }
  emit(c, OP_POP_TOP, 0);  /* the values */
  emit(c, OP_POP_TOP, 0);  /* the subject */
}

static void compile_class_pattern(Compiler *c, const Node *p, Fail *f, PatNames *nm) {
  size_t npos = p->u.pat_cls.args.n, nkw = p->u.pat_cls.nkw;
  emit(c, OP_COPY, 1);
  emit(c, OP_LOAD_GLOBAL, name_index(c, "__match_cls__"));
  emit(c, OP_SWAP, 2);
  compile_expr(c, p->u.pat_cls.cls);
  emit_int_const(c, npos);
  Value names = tuple_new(nkw);
  for (size_t i = 0; i < nkw; i++) as_tuple(names)->items[i] = str_from_cstr(p->u.pat_cls.kwnames[i]);
  uint32_t idx = add_const(c, names, false);
  val_decref(names);
  emit(c, OP_LOAD_CONST, idx);
  set_line(c, p);
  emit(c, OP_CALL, 4);
  fail_if_none(c, f);
  for (size_t i = 0; i < npos; i++) compile_item_pattern(c, p->u.pat_cls.args.v[i], i, f, nm);
  for (size_t i = 0; i < nkw; i++) compile_item_pattern(c, p->u.pat_cls.kwpats[i], npos + i, f, nm);
  emit(c, OP_POP_TOP, 0);  /* the attributes */
  emit(c, OP_POP_TOP, 0);  /* the subject */
}

static void compile_or_pattern(Compiler *c, const Node *p, Fail *f, PatNames *nm) {
  size_t cnt = p->u.elts.n;
  size_t start = nm->n;
  const char **first = NULL;
  size_t nfirst = 0;
  size_t *to_ok = xmalloc(cnt * sizeof *to_ok);
  size_t nok = 0;
  for (size_t i = 0; i < cnt && !c->failed; i++) {
    const Node *alt = p->u.elts.v[i];
    if (i + 1 == cnt) {
      compile_pattern(c, alt, f, nm);
    } else {
      Fail inner;
      fail_init(c, &inner);
      emit(c, OP_COPY, 1);
      compile_pattern(c, alt, &inner, nm);
      emit(c, OP_POP_TOP, 0);
      to_ok[nok++] = emit_jump(c, OP_JUMP);
      fail_land(c, &inner);
    }
    if (i == 0) {
      nfirst = nm->n - start;
      first = xmalloc((nfirst + 1) * sizeof *first);
      if (nfirst) memcpy(first, nm->v + start, nfirst * sizeof *first);
    } else {
      bool same = nm->n - start == nfirst;
      for (size_t k = 0; same && k < nfirst; k++) {
        bool found = false;
        for (size_t j = start; j < nm->n; j++) found = found || strcmp(nm->v[j], first[k]) == 0;
        same = found;
      }
      if (!same) cfail(c, alt->line, "alternative patterns bind different names");
    }
    nm->n = start;  /* each alternative is checked on its own; the names are restored below */
  }
  for (size_t k = 0; k < nfirst; k++) {
    if (nm->n == nm->cap) {
      nm->cap = nm->cap ? nm->cap * 2 : 8;
      nm->v = xrealloc(nm->v, nm->cap * sizeof *nm->v);
    }
    nm->v[nm->n++] = first[k];
  }
  for (size_t i = 0; i < nok; i++) patch(c, to_ok[i]);
  free(first);
  free(to_ok);
}

static void compile_pattern(Compiler *c, const Node *p, Fail *f, PatNames *nm) {
  if (c->failed) return;
  set_line(c, p);
  switch (p->kind) {
    case P_CAPTURE:
      if (p->u.name) pat_bind(c, nm, p->u.name, p->line);
      else emit(c, OP_POP_TOP, 0);
      break;
    case P_VALUE: {
      const Node *e = p->u.child;
      compile_expr(c, e);
      bool singleton = e->kind == E_NONE || e->kind == E_TRUE || e->kind == E_FALSE;
      emit(c, OP_COMPARE_OP, (uint32_t)(singleton ? C_IS : C_EQ));
      fail_jump(c, f, OP_POP_JUMP_IF_FALSE);
      break;
    }
    case P_AS:
      emit(c, OP_COPY, 1);
      compile_pattern(c, p->u.pat_as.pattern, f, nm);
      pat_bind(c, nm, p->u.pat_as.name, p->line);
      break;
    case P_OR: compile_or_pattern(c, p, f, nm); break;
    case P_SEQ: compile_seq_pattern(c, p, f, nm); break;
    case P_MAPPING: compile_mapping_pattern(c, p, f, nm); break;
    case P_CLASS: compile_class_pattern(c, p, f, nm); break;
    default: cfail(c, p->line, "internal error: unexpected pattern node"); break;
  }
}

static void compile_match(Compiler *c, const Node *n) {
  compile_expr(c, n->u.match.subject);
  size_t *to_end = xmalloc((n->u.match.n + 1) * sizeof *to_end);
  size_t nend = 0;
  for (size_t i = 0; i < n->u.match.n && !c->failed; i++) {
    const MatchCase *mc = &n->u.match.cases[i];
    if (i + 1 < n->u.match.n && !mc->guard && pat_irrefutable(mc->pattern)) {
      const Node *pn = mc->pattern;
      while (pn->kind == P_AS) pn = pn->u.pat_as.pattern;
      if (pn->kind == P_CAPTURE && pn->u.name) {
        char msg[200];
        snprintf(msg, sizeof msg, "name capture '%s' makes remaining patterns unreachable", pn->u.name);
        cfail(c, mc->pattern->line, msg);
      } else {
        cfail(c, mc->pattern->line, "wildcard makes remaining patterns unreachable");
      }
      break;
    }
    Fail f;
    PatNames nm;
    memset(&nm, 0, sizeof nm);
    fail_init(c, &f);
    emit(c, OP_COPY, 1);
    compile_pattern(c, mc->pattern, &f, &nm);
    free(nm.v);
    if (mc->guard) {
      compile_expr(c, mc->guard);
      fail_jump(c, &f, OP_POP_JUMP_IF_FALSE);
    }
    emit(c, OP_POP_TOP, 0);
    compile_stmts(c, mc->body);
    to_end[nend++] = emit_jump(c, OP_JUMP);
    fail_land(c, &f);
  }
  emit(c, OP_POP_TOP, 0);
  for (size_t i = 0; i < nend; i++) patch(c, to_end[i]);
  free(to_end);
}

static void compile_classdef(Compiler *c, const Node *n);
static void compile_funcdef(Compiler *c, const Node *n);

static void compile_stmt(Compiler *c, const Node *n) {
  if (c->failed) return;
  set_line(c, n);
  int base = c->unit->depth;
  switch (n->kind) {
    case S_EXPR:
      compile_expr(c, n->u.child);
      emit(c, OP_POP_TOP, 0);
      break;
    case S_ASSIGN:
      compile_expr(c, n->u.assign.value);
      for (size_t i = 0; i < n->u.assign.targets.n; i++) {
        if (i + 1 < n->u.assign.targets.n) emit(c, OP_COPY, 1);
        compile_store(c, n->u.assign.targets.v[i]);
      }
      break;
    case S_AUGASSIGN: compile_augassign(c, n); break;
    case S_ANNASSIGN:
      if ((c->unit->scope->kind == SC_CLASS || c->unit->scope->kind == SC_MODULE) && n->u.annassign.target->kind == E_NAME) {
        const Node *t = n->u.annassign.target;
        compile_expr(c, n->u.annassign.annotation);
        name_op(c, "__annotations__", NA_LOAD);
        emit_str_const(c, t->u.name, strlen(t->u.name));
        emit(c, OP_STORE_SUBSCR, 0);
      }
      if (n->u.annassign.value) {
        compile_expr(c, n->u.annassign.value);
        compile_store(c, n->u.annassign.target);
      }
      break;
    case S_DEL:
      for (size_t i = 0; i < n->u.elts.n; i++) compile_delete(c, n->u.elts.v[i]);
      break;
    case S_PASS: case S_GLOBAL: case S_NONLOCAL: break;
    case S_BREAK: case S_CONTINUE: compile_loop_jump(c, n); break;
    case S_RETURN: compile_return(c, n); break;
    case S_RAISE:
      if (n->u.raise.exc) {
        compile_expr(c, n->u.raise.exc);
        if (n->u.raise.cause) compile_expr(c, n->u.raise.cause);
        set_line(c, n);
        emit(c, OP_RAISE_VARARGS, n->u.raise.cause ? 2 : 1);
      } else {
        emit(c, OP_RAISE_VARARGS, 0);
      }
      break;
    case S_ASSERT: compile_assert(c, n); break;
    case S_IF: compile_if(c, n); break;
    case S_WHILE: compile_while(c, n); break;
    case S_FOR: compile_for(c, n); break;
    case S_TRY:
      if (n->u.try_.finalbody.n) compile_try_finally(c, n);
      else compile_try_except(c, n);
      break;
    case S_FUNCDEF: compile_funcdef(c, n); break;
    case S_CLASSDEF: compile_classdef(c, n); break;
    case S_IMPORT: case S_IMPORTFROM: compile_import(c, n); break;
    case S_WITH:
      compile_with_items(c, n, 0);
      break;
    case S_MATCH: compile_match(c, n); break;
    default: cfail(c, n->line, "internal error: unexpected statement node"); break;
  }
  c->unit->depth = base;
}

static void compile_stmts(Compiler *c, NodeList l) {
  for (size_t i = 0; i < l.n && !c->failed; i++) compile_stmt(c, l.v[i]);
}

/* ---- code object assembly ---- */

static Value names_tuple_from(Sym **syms, size_t n) {
  Value t = tuple_new(n);
  for (size_t i = 0; i < n; i++) as_tuple(t)->items[i] = str_from_cstr(syms[i]->name);
  return t;
}

static Value list_to_tuple(Value list) {
  List *l = as_list(list);
  Value t = tuple_new(l->n);
  for (size_t i = 0; i < l->n; i++) as_tuple(t)->items[i] = val_incref(l->items[i]);
  return t;
}

static Value finish_code(Compiler *c, Unit *u, const Params *params, uint32_t flags, const char *name, int firstline) {
  Code *co = obj_alloc(sizeof(Code), K_CODE);
  co->instrs = u->instrs;
  co->lines = u->lines;
  co->ninstr = u->n;
  u->instrs = NULL;
  u->lines = NULL;
  co->consts = as_tuple(list_to_tuple(u->consts));
  co->names = as_tuple(list_to_tuple(u->names));
  Scope *s = u->scope;
  co->varnames = as_tuple(names_tuple_from(s->varnames, s->nvar));
  co->cellnames = as_tuple(names_tuple_from(s->cellnames, s->ncell));
  co->freenames = as_tuple(names_tuple_from(s->freenames, s->nfree));
  if (params) {
    co->argcount = params->npos;
    co->posonlycount = params->nposonly;
    co->kwonlycount = params->nkwonly;
    if (params->vararg) flags |= CO_VARARGS;
    if (params->kwarg) flags |= CO_VARKEYWORDS;
  }
  for (size_t i = 0; i < s->ncell; i++) {
    Sym *y = s->cellnames[i];
    if (y->has_local) {
      co->arg_cells = xrealloc(co->arg_cells, (co->narg_cells + 2) * sizeof *co->arg_cells);
      co->arg_cells[co->narg_cells++] = y->local_index;
      co->arg_cells[co->narg_cells++] = (uint32_t)(s->nvar + y->cell_index);
    }
  }
  co->exctab = u->exc;
  co->nexc = u->nexc;
  u->exc = NULL;
  co->stacksize = (size_t)u->maxdepth + 4;
  co->flags = flags;
  co->name = (Str *)str_from_cstr(name).u.o;
  co->qualname = (Str *)str_from_cstr(u->qual ? u->qual : name).u.o;
  co->filename = (Str *)val_incref(c->filename_str).u.o;
  co->firstline = firstline;
  return val_obj(co);
}

/* Compiles a function, lambda or class-free body and leaves the function object on the stack. */
/* The docstring of a body: its first statement when that is a plain string literal. */
static const Node *docstring_node(const NodeList *body) {
  if (!body || body->n == 0) return NULL;
  const Node *s = body->v[0];
  return s->kind == S_EXPR && s->u.child->kind == E_STR ? s->u.child : NULL;
}

/* Class and module bodies keep their docstring in __doc__. */
static void emit_doc_store(Compiler *c, const NodeList *body) {
  const Node *d = docstring_node(body);
  if (d) emit_str_const(c, d->u.str.data, d->u.str.len);
  else emit_none(c);
  name_op(c, "__doc__", NA_STORE);
}

static void compile_function_value(Compiler *c, const Node *node, const Params *params, const NodeList *body,
                                   const Node *expr_body, const char *name) {
  Scope *fs = symtable_scope(c->st, node);
  uint32_t mf = 0;
  /* defaults are evaluated in the enclosing scope */
  size_t ndef = 0;
  for (size_t i = 0; i < params->npos; i++) {
    if (params->pos[i].default_) ndef++;
  }
  if (ndef) {
    for (size_t i = 0; i < params->npos; i++) {
      if (params->pos[i].default_) compile_expr(c, params->pos[i].default_);
    }
    emit(c, OP_BUILD_TUPLE, (uint32_t)ndef);
    mf |= 1;
  }
  size_t nkwdef = 0;
  for (size_t i = 0; i < params->nkwonly; i++) {
    if (params->kwonly[i].default_) {
      emit_str_const(c, params->kwonly[i].name, strlen(params->kwonly[i].name));
      compile_expr(c, params->kwonly[i].default_);
      nkwdef++;
    }
  }
  if (nkwdef) {
    emit(c, OP_BUILD_MAP, (uint32_t)nkwdef);
    mf |= 2;
  }
  if (fs->nfree) {
    push_closure(c, fs, node);
    mf |= 8;
  }
  Unit *outer = c->unit;
  char *qual = make_qual(c, name);
  Unit *u = unit_new(c, fs);
  u->qual = qual;
  u->line = node->line;
  if (body) {
    compile_stmts(c, *body);
    emit_none(c);
    emit(c, OP_RETURN_VALUE, 0);
  } else {
    compile_expr(c, expr_body);
    emit(c, OP_RETURN_VALUE, 0);
  }
  uint32_t kind = fs->is_async ? (fs->is_generator ? CO_GENERATOR | CO_ASYNC_GEN : CO_COROUTINE) : fs->is_generator ? CO_GENERATOR : 0;
  Value code = finish_code(c, u, params, CO_FUNCTION | kind, name, node->line);
  const Node *doc = docstring_node(body);
  if (doc) as_code(code)->doc = (Str *)str_new(doc->u.str.data, doc->u.str.len).u.o;
  unit_free(c, u);
  c->unit = outer;
  uint32_t k = add_const(c, code, false);
  val_decref(code);
  emit(c, OP_LOAD_CONST, k);
  emit(c, OP_MAKE_FUNCTION, mf);
  /* annotations become f.__annotations__ (evaluated eagerly, like CPython without `from __future__ import annotations`) */
  size_t nann = 0;
  for (size_t i = 0; i < params->npos; i++) nann += params->pos[i].annotation != NULL;
  for (size_t i = 0; i < params->nkwonly; i++) nann += params->kwonly[i].annotation != NULL;
  const Node *ret = node->kind == S_FUNCDEF ? node->u.funcdef.returns : NULL;
  if (ret) nann++;
  if (nann) {
    emit(c, OP_COPY, 1);
    for (size_t i = 0; i < params->npos; i++) {
      if (!params->pos[i].annotation) continue;
      emit_str_const(c, params->pos[i].name, strlen(params->pos[i].name));
      compile_expr(c, params->pos[i].annotation);
    }
    for (size_t i = 0; i < params->nkwonly; i++) {
      if (!params->kwonly[i].annotation) continue;
      emit_str_const(c, params->kwonly[i].name, strlen(params->kwonly[i].name));
      compile_expr(c, params->kwonly[i].annotation);
    }
    if (ret) {
      emit_str_const(c, "return", 6);
      compile_expr(c, ret);
    }
    emit(c, OP_BUILD_MAP, (uint32_t)nann);
    emit(c, OP_SWAP, 2);
    emit(c, OP_STORE_ATTR, name_index(c, "__annotations__"));
  }
}

static void compile_funcdef(Compiler *c, const Node *n) {
  for (size_t i = 0; i < n->u.funcdef.decorators.n; i++) compile_expr(c, n->u.funcdef.decorators.v[i]);
  compile_function_value(c, n, &n->u.funcdef.params, &n->u.funcdef.body, NULL, n->u.funcdef.display);
  for (size_t i = 0; i < n->u.funcdef.decorators.n; i++) emit(c, OP_CALL, 1);
  name_op(c, n->u.funcdef.name, NA_STORE);
}

static void compile_classdef(Compiler *c, const Node *n) {
  Scope *cs = symtable_scope(c->st, n);
  for (size_t i = 0; i < n->u.classdef.decorators.n; i++) compile_expr(c, n->u.classdef.decorators.v[i]);
  emit(c, OP_LOAD_BUILD_CLASS, 0);
  uint32_t mf = 0;
  if (cs->nfree) {
    push_closure(c, cs, n);
    mf |= 8;
  }
  Unit *outer = c->unit;
  char *qual = make_qual(c, n->u.classdef.display);
  Unit *u = unit_new(c, cs);
  u->qual = qual;
  u->line = n->line;
  name_op(c, "__name__", NA_LOAD);
  name_op(c, "__module__", NA_STORE);
  emit(c, OP_BUILD_MAP, 0);
  name_op(c, "__annotations__", NA_STORE);
  emit_str_const(c, qual, strlen(qual));
  name_op(c, "__qualname__", NA_STORE);
  emit_doc_store(c, &n->u.classdef.body);
  compile_stmts(c, n->u.classdef.body);
  Sym *cell = scope_lookup(cs, "__class__");
  if (cell && cell->kind == SYM_CELL) emit(c, OP_LOAD_CLOSURE, deref_slot(cs, cell));
  else emit_none(c);
  emit(c, OP_RETURN_VALUE, 0);
  Value code = finish_code(c, u, NULL, CO_CLASS, n->u.classdef.display, n->line);
  unit_free(c, u);
  c->unit = outer;
  uint32_t k = add_const(c, code, false);
  val_decref(code);
  emit(c, OP_LOAD_CONST, k);
  emit(c, OP_MAKE_FUNCTION, mf);
  emit_str_const(c, n->u.classdef.display, strlen(n->u.classdef.display));
  size_t nb = n->u.classdef.bases.n;
  size_t nkw = n->u.classdef.nkeywords;
  bool spread = has_starred(n->u.classdef.bases);
  for (size_t i = 0; i < nkw; i++) {
    if (!n->u.classdef.keywords[i].name) spread = true;
  }
  if (spread) {
    cfail(c, n->line, "starred class bases are not supported yet");
    return;
  }
  for (size_t i = 0; i < nb; i++) compile_expr(c, n->u.classdef.bases.v[i]);
  if (nkw == 0) {
    set_line(c, n);
    emit(c, OP_CALL, (uint32_t)(2 + nb));
  } else {
    Value names = tuple_new(nkw);
    for (size_t i = 0; i < nkw; i++) {
      compile_expr(c, n->u.classdef.keywords[i].value);
      as_tuple(names)->items[i] = str_from_cstr(n->u.classdef.keywords[i].name);
    }
    uint32_t idx = add_const(c, names, false);
    val_decref(names);
    emit(c, OP_LOAD_CONST, idx);
    emit(c, OP_CALL_KW, (uint32_t)(2 + nb + nkw));
  }
  for (size_t i = 0; i < n->u.classdef.decorators.n; i++) emit(c, OP_CALL, 1);
  name_op(c, n->u.classdef.name, NA_STORE);
}

/* ---- entry point ---- */

Value compile_module(VM *vm, const Module *m, const char *filename, CompileError *err) {
  Arena *scratch = arena_new();
  Compiler c = {0};
  c.vm = vm;
  c.err = err;
  c.filename = filename;
  c.filename_str = str_from_cstr(filename);
  c.st = symtable_build(m, scratch, err);
  Value result = VAL_ERR;
  if (c.st) {
    Unit *u = unit_new(&c, symtable_module(c.st));
    u->line = 1;
    emit_doc_store(&c, &m->body);
    if (symtable_module(c.st)->has_annotations) {
      emit(&c, OP_BUILD_MAP, 0);
      name_op(&c, "__annotations__", NA_STORE);
    }
    compile_stmts(&c, m->body);
    emit_none(&c);
    emit(&c, OP_RETURN_VALUE, 0);
    if (!c.failed) result = finish_code(&c, u, NULL, 0, "<module>", 1);
    unit_free(&c, u);
    symtable_free(c.st);
  }
  val_decref(c.filename_str);
  arena_free(scratch);
  return result;
}
