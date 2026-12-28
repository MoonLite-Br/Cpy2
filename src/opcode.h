/* opcode.h - the bytecode instruction set. An instruction is 32 bits: opcode in the low 8, argument in the high 24.
 * Jump arguments are absolute instruction indices. "TOS" is the top of the value stack. */
#ifndef CPY2_OPCODE_H
#define CPY2_OPCODE_H

#include <stdint.h>

#define OPCODES(X) \
  X(NOP) \
  X(POP_TOP) \
  X(COPY)            /* push a copy of the n-th item (1 = TOS) */ \
  X(SWAP)            /* swap TOS with the n-th item */ \
  X(LOAD_CONST) \
  X(LOAD_FAST) X(STORE_FAST) X(DELETE_FAST) \
  X(LOAD_NAME) X(STORE_NAME) X(DELETE_NAME) \
  X(LOAD_GLOBAL) X(STORE_GLOBAL) X(DELETE_GLOBAL) \
  X(LOAD_DEREF) X(STORE_DEREF) X(DELETE_DEREF) \
  X(LOAD_CLOSURE)    /* push the cell object itself */ \
  X(LOAD_ATTR) X(STORE_ATTR) X(DELETE_ATTR) \
  X(LOAD_METHOD)     /* obj -> func self | ERR callable */ \
  X(BINARY_OP) X(INPLACE_OP) X(UNARY_OP) X(COMPARE_OP) \
  X(BINARY_SUBSCR) X(STORE_SUBSCR) X(DELETE_SUBSCR) \
  X(BUILD_SLICE) X(BUILD_LIST) X(BUILD_TUPLE) X(BUILD_SET) X(BUILD_MAP) X(BUILD_STRING) \
  X(LIST_APPEND) X(SET_ADD) X(MAP_ADD) X(LIST_EXTEND) X(SET_UPDATE) X(DICT_UPDATE) X(LIST_TO_TUPLE) \
  X(FORMAT_VALUE)    /* arg: conversion (bits 0-1: none, str, repr, ascii) | 4 if a format spec is on the stack */ \
  X(UNPACK_SEQUENCE) X(UNPACK_EX)  /* UNPACK_EX arg: items before | items after << 8 */ \
  X(GET_ITER) X(GET_AWAITABLE) X(GET_AITER) X(GET_ANEXT) X(END_ASYNC_FOR) X(FOR_ITER) \
  X(JUMP) X(POP_JUMP_IF_FALSE) X(POP_JUMP_IF_TRUE) X(JUMP_IF_FALSE_OR_POP) X(JUMP_IF_TRUE_OR_POP) \
  X(RETURN_VALUE) \
  X(MAKE_FUNCTION)   /* arg flags: 1 defaults tuple, 2 kwdefaults dict, 8 closure tuple (pushed in that order) below the code */ \
  X(CALL)            /* arg: positional count; stack: callable args... */ \
  X(CALL_KW)         /* arg: total argument count; stack: callable args... kwnames-tuple */ \
  X(CALL_METHOD)     /* arg: argument count after LOAD_METHOD */ \
  X(CALL_EX)         /* arg: 1 if a kwargs dict is on the stack; stack: callable args-tuple [kwargs] */ \
  X(RAISE_VARARGS)   /* arg: 0 re-raise handled exception, 1 raise TOS, 2 raise TOS1 from TOS */ \
  X(RERAISE)         /* raise TOS keeping its traceback */ \
  X(RERAISE_FINALLY) /* stack: prev exc -> restore handled exception and raise exc */ \
  X(PUSH_EXC_INFO)   /* exc -> prev exc, and exc becomes the handled exception */ \
  X(POP_EXCEPT)      /* pops the previous handled exception and restores it */ \
  X(CHECK_EXC_MATCH) /* exc type -> exc bool */ \
  X(LOAD_BUILD_CLASS) \
  X(IMPORT_NAME)     /* level fromlist -> module */ \
  X(IMPORT_FROM)     /* module -> module attr */ \
  X(IMPORT_STAR)     /* module -> (binds its public names) */ \
  X(BEFORE_WITH)     /* mgr -> exit enter_result; arg 1 (async with): enter_result is the awaitable from __aenter__() */ \
  X(WITH_EXIT)       /* exit -> (calls exit(None, None, None)); arg 1: pushes the awaitable result instead */ \
  X(WITH_EXCEPT_START) /* exit prev exc -> exit prev exc result (calls exit(type, exc, None)) */ \
  X(YIELD_VALUE)     /* suspends the generator yielding TOS; the sent value is pushed on resume */ \
  X(SEND)            /* iter value -> iter yielded (or result, jumping to arg when the iterator is exhausted) */

typedef enum Opcode {
#define X(name) OP_##name,
  OPCODES(X)
#undef X
  OP_COUNT
} Opcode;

#define INSTR(op, arg) ((uint32_t)(op) | ((uint32_t)(arg) << 8))
#define INSTR_OP(i) ((i) & 0xffu)
#define INSTR_ARG(i) ((i) >> 8)
#define OPARG_MAX 0xffffffu

#define DICT_UPDATE_UNIQUE 0x100u  /* OP_DICT_UPDATE argument flag: the ** of a call */

#endif
