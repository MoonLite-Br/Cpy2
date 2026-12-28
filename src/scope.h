/* scope.h - symbol tables: which names are local, captured (cell/free), global or looked up by name. */
#ifndef CPY2_SCOPE_H
#define CPY2_SCOPE_H

#include "ast.h"
#include "vm.h"

typedef enum ScopeKind { SC_MODULE, SC_FUNCTION, SC_CLASS } ScopeKind;

/* How a name is accessed from the scope that owns it. */
typedef enum SymKind {
  SYM_LOCAL,   /* fast local slot */
  SYM_CELL,    /* local captured by an inner scope */
  SYM_FREE,    /* captured from an enclosing function */
  SYM_GLOBAL,  /* module global (function scopes) */
  SYM_NAME     /* dictionary lookup (module and class bodies) */
} SymKind;

enum { SF_ASSIGN = 1, SF_USE = 2, SF_GLOBAL = 4, SF_NONLOCAL = 8, SF_PARAM = 16 };

typedef struct Sym {
  const char *name;
  unsigned flags;
  SymKind kind;
  uint32_t local_index;  /* slot in varnames, valid for SYM_LOCAL and for captured parameters */
  uint32_t cell_index;   /* index in cellnames (SYM_CELL) or freenames (SYM_FREE) */
  bool has_local;        /* occupies a varnames slot */
  bool resolved;
  int line;              /* where a global/nonlocal declaration appeared */
} Sym;

typedef struct Scope {
  ScopeKind kind;
  const char *name;
  struct Scope *parent;
  bool is_comprehension;
  bool is_async;      /* an async def: await is allowed */
  bool is_generator;  /* the body contains yield */
  bool has_annotations;  /* module only: some `name: T` needs __annotations__ */
  Sym **syms;
  size_t nsyms, cap;
  Sym **varnames;   size_t nvar;
  Sym **cellnames;  size_t ncell;
  Sym **freenames;  size_t nfree;
  Sym **tab;        size_t tabcap;  /* name -> symbol hash table */
  struct Scope **children;  size_t nchildren, capchildren;
} Scope;

typedef struct SymTable SymTable;

/* Builds the symbol tables of a module. Returns NULL and fills *err on a scoping error. */
SymTable *symtable_build(const Module *m, Arena *scratch, CompileError *err);
Scope *symtable_module(SymTable *st);
Scope *symtable_scope(SymTable *st, const Node *node);  /* scope of a funcdef, lambda, classdef or comprehension node */
Sym *scope_lookup(const Scope *s, const char *name);
void symtable_free(SymTable *st);

#endif
