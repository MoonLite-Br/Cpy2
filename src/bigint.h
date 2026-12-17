/* bigint.h - arbitrary-precision integers.
 *
 * An int is a V_INT while it fits in int64 and a K_BIGINT object otherwise; every result is normalised, so
 * a K_BIGINT never holds a value that fits int64. The functions here accept any "int-like" value
 * (V_INT, V_BOOL or K_BIGINT) and return new references. */
#ifndef CPY2_BIGINT_H
#define CPY2_BIGINT_H

#include "vm.h"

static inline bool val_is_intlike(Value v) { return v.tag == V_INT || v.tag == V_BOOL || val_is_obj(v, K_BIGINT); }

Value big_binop(VM *vm, BinOp op, Value a, Value b);      /* all arithmetic and bitwise operators on ints */
Value big_neg(Value a);
Value big_abs(Value a);
Value big_invert(Value a);
int big_cmp(Value a, Value b);                            /* -1, 0, 1 */
int big_cmp_double(Value a, double d);                    /* -1, 0, 1, or 2 when d is NaN */
int big_to_double(VM *vm, Value a, double *out);          /* OverflowError (-1) when it does not fit */
Value big_from_double(double d);                          /* truncates; d must be finite */
Value big_from_digits(const char *digits, size_t n, int base, bool neg);  /* digits already validated */
char *big_digits(Value a, int base, bool upper, bool *neg, size_t *len);  /* malloc'd, no sign, NUL-terminated */
Value big_to_str(Value a, int base, const char *prefix, bool upper);
int64_t big_hash(Value a);
int64_t big_bit_length(Value a);
Value big_powmod(VM *vm, Value b, Value e, Value m);

#endif
