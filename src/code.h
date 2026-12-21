/* code.h - compiled code objects and function objects. */
#ifndef CPY2_CODE_H
#define CPY2_CODE_H

#include "value.h"

/* One protected range of instructions: if an exception is raised at pc in [start, end), the value stack is
 * cut back to `depth` items, the exception is pushed and execution continues at `target`. */
typedef struct ExcEntry {
  uint32_t start;
  uint32_t end;
  uint32_t target;
  uint32_t depth;
} ExcEntry;

enum {
  CO_VARARGS = 1 << 0,
  CO_VARKEYWORDS = 1 << 1,
  CO_GENERATOR = 1 << 2,
  CO_COROUTINE = 1 << 3,
  CO_FUNCTION = 1 << 4,  /* fast locals; otherwise names live in a dict (module and class bodies) */
  CO_CLASS = 1 << 5,
  CO_ASYNC_GEN = 1 << 6  /* async def containing yield: wrapped by _asyncgen._AsyncGen when called */
};

/* Slot layout of a frame: [ locals | cell variables | free variables ]. */
typedef struct Code {
  Obj base;
  uint32_t *instrs;  /* opcode in the low 8 bits, argument in the high 24 */
  uint32_t *lines;   /* source line of each instruction */
  size_t ninstr;
  Tuple *consts;
  Tuple *names;          /* Str names used by *_NAME, *_GLOBAL and *_ATTR */
  Tuple *varnames;       /* local variable names; parameters come first */
  Tuple *cellnames;      /* names of cell variables */
  Tuple *freenames;      /* names of free variables */
  size_t argcount;       /* positional parameters, including positional-only */
  size_t posonlycount;
  size_t kwonlycount;
  uint32_t *arg_cells;   /* pairs (argument slot, cell slot) for parameters that are captured */
  size_t narg_cells;
  ExcEntry *exctab;
  size_t nexc;
  size_t stacksize;
  uint32_t flags;
  Str *name;
  Str *qualname;  /* dotted name, e.g. "Outer.method" or "f.<locals>.g" */
  Str *filename;
  Str *doc;       /* docstring of a function, or NULL */
  int firstline;
} Code;

typedef struct Func {
  GcObj gc;
  Code *code;
  Dict *globals;
  Tuple *defaults;  /* defaults of the last len(defaults) positional parameters, or NULL */
  Dict *kwdefaults; /* keyword-only defaults, or NULL */
  Tuple *closure;   /* cells, or NULL */
  Str *name;
  Dict *meta;       /* overridden __qualname__, __doc__, __module__, or NULL */
  Dict *attrs;      /* function attributes (f.x = 1, __wrapped__, ...), created on first write */
} Func;

static inline Code *as_code(Value v) { return (Code *)v.u.o; }
static inline Func *as_func(Value v) { return (Func *)v.u.o; }

#endif
