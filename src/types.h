/* types.h - internal interfaces between the built-in type implementations. */
#ifndef CPY2_TYPES_H
#define CPY2_TYPES_H

#include "vm.h"

typedef struct MethodDef {
  const char *name;
  NativeFn fn;
} MethodDef;

void register_methods(VM *vm, Class *cls, const MethodDef *defs, size_t n);
void register_classmethod(VM *vm, Class *cls, const char *name);

/* Registration of each group of built-in types and functions (one init per source file). */
void types_str_init(VM *vm);
void types_seq_init(VM *vm);
void types_num_init(VM *vm);
void types_object_init(VM *vm);
void types_generic_dunders_init(VM *vm);
void types_gen_init(VM *vm);
void types_io_init(VM *vm);
void types_bytes_init(VM *vm);
void types_descr_init(VM *vm);

/* descriptors (descr.c): staticmethod, classmethod, property */
enum { DESCR_STATIC, DESCR_CLASS, DESCR_PROPERTY };
bool descr_is(VM *vm, Value v, int which);
/* Result of reading `attr` (found on a class) through obj (VAL_ERR for access through the class itself). */
Value descr_get(VM *vm, Value attr, Value obj, Class *cls);
int descr_set(VM *vm, Value attr, Value obj, Value v, bool del);

/* ---- files and errors ---- */
Value vm_raise_oserror(VM *vm, int err, const char *filename);  /* raises the OSError subclass matching errno */
Value builtin_open(VM *vm, const CallArgs *a);
Value io_std_stream(VM *vm, int fd);                            /* file object around stdin/stdout/stderr */
FILE *io_file_handle(Value v, bool *closed);                    /* the FILE* of a file object, else NULL */

/* ---- modules (modules.c) ---- */
Value mod_create(VM *vm, const char *name);                       /* a new module with __name__ set */
void mod_set(VM *vm, Value mod, const char *name, Value v);       /* steals v */
void mod_def(VM *vm, Value mod, const char *name, NativeFn fn);
Value mod_math_init(VM *vm);
Value mod_builtins_init(VM *vm);
Value mod_sys_init(VM *vm);
Value mod_posix_init(VM *vm);
void posix_proc_init(VM *vm, Value m);
Value mod_time_init(VM *vm);
Value mod_random_init(VM *vm);
Value mod_re_init(VM *vm);
Value object_new_fn(VM *vm, const CallArgs *a);
Value mod_fp_init(VM *vm);
Value mod_hashlib_init(VM *vm);
Value mod_zlib_init(VM *vm);
Value mod_weakref_init(VM *vm);
Value mod_ssl_init(VM *vm);
Value mod_signal_init(VM *vm);
Value mod_select_init(VM *vm);
Value mod_pwd_init(VM *vm);
Value mod_gc_init(VM *vm);
Value mod_dictparts_init(VM *vm);
Value dict_snapshot(const Dict *d, int mode);  /* list of keys (0), values (1) or items (2) */
Value mod_socket_init(VM *vm);
Value mod_grp_init(VM *vm);
void builtins_funcs_init(VM *vm);

/* format.c */
Value str_percent(VM *vm, Str *fmt, Value args);
Value str_format_map(VM *vm, Str *fmt, Value mapping);
Value str_format_method(VM *vm, Str *fmt, Value *args, size_t nargs, Str **kwn, Value *kwv, size_t nkw);
Value int_to_base(VM *vm, int64_t v, int base, const char *prefix, bool upper);
size_t utf8_count_chars(const char *s, size_t len);
int u8_encode(uint32_t cp, char out[4]);
/* Decodes the code point starting at s[*i] and advances *i. */
uint32_t u8_decode(const char *s, size_t len, size_t *i);

/* seq helpers */
int list_sort(VM *vm, List *l, Value key, bool reverse);
Value set_combine(VM *vm, Value left, Value right, int op);  /* 0 union, 1 intersection, 2 difference, 3 symmetric difference */
int dict_update_from(VM *vm, Dict *self, Value src);  /* dict.update(src) semantics; -1 on error */
int check_args(VM *vm, const CallArgs *a, const char *name, size_t min, size_t max);  /* counts exclude self */

/* argument helpers for native functions */
Str *arg_str(VM *vm, Value v, const char *fname);   /* TypeError and NULL when v is not a str */

/* conversions */
Value int_from_str(VM *vm, Str *s, int base);
Value float_from_str(VM *vm, Str *s);

#endif
