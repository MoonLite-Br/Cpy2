/* ops.c - truthiness, equality, hashing, comparison and arithmetic over all value types. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "bigint.h"
#include "vm_internal.h"
#include "types.h"
#include "vm.h"

static const char *const binop_symbols[] = {"+", "-", "*", "/", "//", "%", "**", "@", "<<", ">>", "|", "^", "&"};
static const char *const cmp_symbols[] = {"==", "!=", "<", "<=", ">", ">="};

static bool is_number(Value v) { return v.tag == V_BOOL || v.tag == V_INT || v.tag == V_FLOAT; }

static double as_double(Value v) { return v.tag == V_FLOAT ? v.u.d : (double)v.u.i; }

int val_as_double(VM *vm, Value v, double *out) {
  if (val_is_obj(v, K_BIGINT)) return big_to_double(vm, v, out);
  if (val_is_obj(v, K_INSTANCE)) {  /* objects with __float__ (Fraction, user number types), or else __index__ */
    Class *cls = ((Instance *)v.u.o)->cls;
    Value m = class_lookup_cstr(cls, "__float__");
    bool via_index = false;
    if (val_is_err(m)) {
      m = class_lookup_cstr(cls, "__index__");
      via_index = true;
    }
    if (!val_is_err(m)) {
      Value r = vm_call1(vm, m, v);
      if (val_is_err(r)) return -1;
      int rc = 0;
      if (!via_index && r.tag != V_FLOAT) {
        vm_raise(vm, EXC_TypeError, "%s.__float__ returned non-float (type %s)", cls->name->data, val_type_name(vm, r));
        rc = -1;
      } else if (via_index && r.tag != V_INT && r.tag != V_BOOL && !val_is_obj(r, K_BIGINT)) {
        vm_raise(vm, EXC_TypeError, "__index__ returned non-int (type %s)", val_type_name(vm, r));
        rc = -1;
      } else {
        rc = val_as_double(vm, r, out);
      }
      val_decref(r);
      return rc;
    }
  }
  if (!is_number(v)) {
    vm_raise(vm, EXC_TypeError, "must be real number, not %s", val_type_name(vm, v));
    return -1;
  }
  *out = as_double(v);
  return 0;
}

int val_as_index(VM *vm, Value v, int64_t *out) {
  if (v.tag == V_INT || v.tag == V_BOOL) {
    *out = v.u.i;
    return 0;
  }
  if (val_is_obj(v, K_BIGINT)) {
    vm_raise(vm, EXC_OverflowError, "cannot fit 'int' into an index-sized integer");
    return -1;
  }
  if (val_is_obj(v, K_INSTANCE)) {  /* objects with __index__ (IntEnum members, user integer types) */
    Value m = class_lookup_cstr(((Instance *)v.u.o)->cls, "__index__");
    if (!val_is_err(m)) {
      Value r = vm_call1(vm, m, v);
      if (val_is_err(r)) return -1;
      if (r.tag != V_INT && r.tag != V_BOOL) {
        vm_raise(vm, EXC_TypeError, "__index__ returned non-int (type %s)", val_type_name(vm, r));
        val_decref(r);
        return -1;
      }
      *out = r.u.i;
      return 0;
    }
  }
  vm_raise(vm, EXC_TypeError, "'%s' object cannot be interpreted as an integer", val_type_name(vm, v));
  return -1;
}

/* Calls a special method defined by a user class; V_ERR + *found = false when the class has none. */
static Value call_special(VM *vm, Value self, Str *name, Value *args, size_t nargs, bool *found) {
  *found = false;
  Value m;
  if (val_is_obj(self, K_INSTANCE)) {
    m = class_lookup(((Instance *)self.u.o)->cls, name);
  } else {
    Sub *sb = obj_sub(self);  /* an instance of a user subclass of a built-in type: only Python-defined methods count */
    if (!sb || !sb->cls) return VAL_ERR;
    m = class_lookup(sb->cls, name);
    if (!val_is_obj(m, K_FUNC)) return VAL_ERR;
  }
  if (val_is_err(m)) return VAL_ERR;
  *found = true;
  Value argv[3];
  argv[0] = self;
  for (size_t i = 0; i < nargs; i++) argv[i + 1] = args[i];
  return vm_call(vm, m, argv, nargs + 1, NULL, NULL, 0);
}

/* ---- truthiness ---- */

int val_truthy(VM *vm, Value v) {
  switch (v.tag) {
    case V_NONE: return 0;
    case V_BOOL: case V_INT: return v.u.i != 0;
    case V_FLOAT: return v.u.d != 0.0;
    case V_ERR: return -1;
    default: break;
  }
  {
    Value bh = sub_hook(vm, v, N_bool);
    if (!val_is_err(bh)) {
      Value r = vm_call1(vm, bh, v);
      if (val_is_err(r)) return -1;
      int t = r.tag == V_BOOL ? (int)r.u.i : 1;
      val_decref(r);
      return t;
    }
    Value lh = sub_hook(vm, v, N_len);
    if (!val_is_err(lh)) {
      int64_t n = val_len(vm, v);
      return n < 0 ? -1 : n != 0;
    }
  }
  switch (v.u.o->kind) {
    case K_STR: return as_str(v)->len != 0;
    case K_BYTES: case K_BYTEARRAY: return as_bytes(v)->len != 0;
    case K_TUPLE: return as_tuple(v)->n != 0;
    case K_LIST: return as_list(v)->n != 0;
    case K_DICT: case K_SET: return as_dict(v)->used != 0;
    case K_RANGE: {
      Range *r = (Range *)v.u.o;
      return r->step > 0 ? r->start < r->stop : r->start > r->stop;
    }
    case K_INSTANCE: {
      bool found;
      Value r = call_special(vm, v, vm->names[N_bool], NULL, 0, &found);
      if (found) {
        if (val_is_err(r)) return -1;
        int t = r.tag == V_BOOL ? (int)r.u.i : -2;
        val_decref(r);
        if (t == -2) {
          vm_raise(vm, EXC_TypeError, "__bool__ should return bool");
          return -1;
        }
        return t;
      }
      Value len = call_special(vm, v, vm->names[N_len], NULL, 0, &found);
      if (found) {
        if (val_is_err(len)) return -1;
        int t = len.tag == V_INT ? len.u.i != 0 : -2;
        val_decref(len);
        if (t == -2) {
          vm_raise(vm, EXC_TypeError, "__len__ should return an integer");
          return -1;
        }
        return t;
      }
      return 1;
    }
    default:
      return 1;
  }
}

/* ---- equality and comparison ---- */

static int seq_compare(VM *vm, Value a, Value b, CmpOp op);

/* Three-way comparison for ordering of numbers. */
static int num_cmp(Value a, Value b) {
  if (a.tag != V_FLOAT && b.tag != V_FLOAT) return a.u.i < b.u.i ? -1 : (a.u.i > b.u.i ? 1 : 0);
  double x = as_double(a), y = as_double(b);
  return x < y ? -1 : (x > y ? 1 : 0);
}

static bool cmp_result(int c, CmpOp op) {
  switch (op) {
    case C_EQ: return c == 0;
    case C_NE: return c != 0;
    case C_LT: return c < 0;
    case C_LE: return c <= 0;
    case C_GT: return c > 0;
    default: return c >= 0;
  }
}

static bool dict_equal_items(VM *vm, Dict *a, Dict *b, bool *err);

static bool dict_equal(VM *vm, Dict *a, Dict *b, bool *err) {
  if (!vm_enter_recursive(vm, " in comparison")) {
    *err = true;
    return false;
  }
  bool r = dict_equal_items(vm, a, b, err);
  vm_leave_recursive(vm);
  return r;
}

static bool dict_equal_items(VM *vm, Dict *a, Dict *b, bool *err) {
  *err = false;
  if (a->used != b->used) return false;
  size_t pos = 0;
  Value key, value;
  int64_t hash;
  bool equal = true;
  while (equal && dict_next_held(a, &pos, &key, &value, &hash)) {
    DictEntry *f = dict_find(vm, b, key, hash, err);
    if (*err || !f) {
      equal = false;
    } else if (a->gc.base.kind == K_DICT) {
      Value other = val_incref(f->value);
      int eq = val_eq(vm, value, other);
      val_decref(other);
      if (eq < 0) *err = true;
      equal = eq > 0;
    }
    val_decref(key);
    val_decref(value);
  }
  return equal;
}

/* Result of an equality/ordering test: 0/1, -1 error, or -2 when the types do not support the operation. */

static int compare_builtin(VM *vm, Value a, Value b, CmpOp op) {
  if (val_is_obj(a, K_BIGINT) || val_is_obj(b, K_BIGINT)) {
    bool fa = a.tag == V_FLOAT, fb = b.tag == V_FLOAT;
    if ((val_is_intlike(a) || fa) && (val_is_intlike(b) || fb)) {
      int c;
      if (fa) c = -big_cmp_double(b, a.u.d);
      else if (fb) c = big_cmp_double(a, b.u.d);
      else c = big_cmp(a, b);
      if (c == 2 || c == -2) return op == C_NE ? 1 : 0;  /* NaN */
      return cmp_result(c, op);
    }
  }
  if (is_number(a) && is_number(b)) {
    if ((a.tag == V_FLOAT && isnan(a.u.d)) || (b.tag == V_FLOAT && isnan(b.u.d))) return op == C_NE ? 1 : 0;
    return cmp_result(num_cmp(a, b), op);
  }
  if (val_is_obj(a, K_INSTANCE) || val_is_obj(b, K_INSTANCE)) {
    if (!(a.tag == V_OBJ && b.tag == V_OBJ)) return -2;  /* user __eq__/__lt__ may accept numbers and None */
  }
  if (a.tag == V_NONE || b.tag == V_NONE) {
    if (op == C_EQ) return a.tag == b.tag;
    if (op == C_NE) return a.tag != b.tag;
    return -2;
  }
  if (a.tag != V_OBJ || b.tag != V_OBJ) return op == C_EQ ? 0 : (op == C_NE ? 1 : -2);
  ObjKind ka = a.u.o->kind, kb = b.u.o->kind;
  if (ka == K_STR && kb == K_STR) return cmp_result(str_cmp(as_str(a), as_str(b)), op);
  if (val_is_bytes_like(a) && val_is_bytes_like(b)) return cmp_result(bytes_cmp(as_bytes(a), as_bytes(b)), op);
  if (ka == K_TUPLE && kb == K_TUPLE) {
    return seq_compare(vm, a, b, op);
  }
  if (ka == K_LIST && kb == K_LIST) {
    return seq_compare(vm, a, b, op);
  }
  if ((ka == K_DICT && kb == K_DICT) || (ka == K_SET && kb == K_SET)) {
    if (op != C_EQ && op != C_NE) {
      if (ka != K_SET) return -2;
      Dict *x = as_dict(a), *y = as_dict(b);
      bool lt = op == C_LT || op == C_LE;
      Dict *small = lt ? x : y, *big = lt ? y : x;  /* small must be contained in big */
      if (small->used > big->used || (small->used == big->used && (op == C_LT || op == C_GT))) return 0;
      bool err = false;
      size_t pos = 0;
      Value key, value;
      int64_t hash;
      while (dict_next_held(small, &pos, &key, &value, &hash)) {
        bool found = dict_find(vm, big, key, hash, &err) != NULL;
        val_decref(key);
        val_decref(value);
        if (err) return -1;
        if (!found) return 0;
      }
      return 1;
    }
    bool err;
    bool eq = dict_equal(vm, as_dict(a), as_dict(b), &err);
    if (err) return -1;
    return op == C_EQ ? eq : !eq;
  }
  if (ka == K_RANGE && kb == K_RANGE && (op == C_EQ || op == C_NE)) {
    Range *x = (Range *)a.u.o, *y = (Range *)b.u.o;
    bool eq = x->start == y->start && x->stop == y->stop && x->step == y->step;
    return op == C_EQ ? eq : !eq;
  }
  if (a.u.o == b.u.o && (op == C_EQ || op == C_LE || op == C_GE)) return 1;
  if (ka == K_INSTANCE || kb == K_INSTANCE) return -2;
  if (op == C_EQ) return a.u.o == b.u.o;
  if (op == C_NE) return a.u.o != b.u.o;
  return -2;
}

/* A list can change under an __eq__, so its size and storage are read again for every element. */
static size_t seq_view(Value s, Value **items) {
  if (s.u.o->kind == K_LIST) {
    *items = as_list(s)->items;
    return as_list(s)->n;
  }
  *items = as_tuple(s)->items;
  return as_tuple(s)->n;
}

/* Compares lists/tuples element by element (equality first, then the first differing pair). */
static int seq_compare_items(VM *vm, Value a, Value b, CmpOp op) {
  Value *x, *y;
  for (size_t i = 0;; i++) {
    size_t na = seq_view(a, &x), nb = seq_view(b, &y);
    if (i >= na || i >= nb) return cmp_result(na < nb ? -1 : (na > nb ? 1 : 0), op);
    Value p = val_incref(x[i]), q = val_incref(y[i]);
    int eq = val_eq(vm, p, q);
    int result = -2;  /* equal so far */
    if (eq < 0) result = -1;
    else if (!eq && (op == C_EQ || op == C_NE)) result = op == C_NE;
    else if (!eq) {
      Value r = val_compare(vm, p, q, op);
      result = val_is_err(r) ? -1 : r.tag == V_BOOL ? (int)r.u.i : val_truthy(vm, r);
      val_decref(r);
    }
    val_decref(p);
    val_decref(q);
    if (result != -2) return result;
  }
}

static int seq_compare(VM *vm, Value a, Value b, CmpOp op) {
  if (!vm_enter_recursive(vm, " in comparison")) return -1;
  int r = seq_compare_items(vm, a, b, op);
  vm_leave_recursive(vm);
  return r;
}

Value val_compare(VM *vm, Value a, Value b, CmpOp op) {
  if (op == C_IS) return val_bool(a.tag == b.tag && (a.tag == V_NONE || (a.tag == V_OBJ ? a.u.o == b.u.o : a.u.i == b.u.i)));
  if (op == C_ISNOT) return val_bool(!(a.tag == b.tag && (a.tag == V_NONE || (a.tag == V_OBJ ? a.u.o == b.u.o : a.u.i == b.u.i))));
  if (op == C_IN || op == C_NOTIN) {
    int r = val_contains(vm, b, a);
    if (r < 0) return VAL_ERR;
    return val_bool(op == C_IN ? r != 0 : r == 0);
  }
  if (obj_sub(a) || obj_sub(b)) {  /* a user-defined comparison on a tuple/list/dict/set subclass wins */
    Sub *sa = obj_sub(a), *sb = obj_sub(b);
    static const CmpOp refl[] = {C_EQ, C_NE, C_GT, C_GE, C_LT, C_LE};
    if (op <= C_GE && sa && sa->cls) {
      Value m = class_lookup(sa->cls, vm->cmp_names[op]);
      if (val_is_obj(m, K_FUNC)) {
        Value res = vm_call2(vm, m, a, b);
        if (val_is_err(res) || res.tag != V_OBJ || res.u.o != vm->not_implemented.u.o) return res;
        val_decref(res);
      }
    }
    if (op <= C_GE && sb && sb->cls) {
      Value m = class_lookup(sb->cls, vm->cmp_names[refl[op]]);
      if (val_is_obj(m, K_FUNC)) {
        Value res = vm_call2(vm, m, b, a);
        if (val_is_err(res) || res.tag != V_OBJ || res.u.o != vm->not_implemented.u.o) return res;
        val_decref(res);
      }
    }
  }
  int r = compare_builtin(vm, a, b, op);
  if (r == -1) return VAL_ERR;
  if (r >= 0) return val_bool(r != 0);
  /* user-defined methods: a.__op__(b), then the reflected b.__op__'(a) */
  static const CmpOp reflected[] = {C_EQ, C_NE, C_GT, C_GE, C_LT, C_LE};
  bool found;
  Value arg = b;
  Value res = call_special(vm, a, vm->cmp_names[op], &arg, 1, &found);
  if (found) {
    if (val_is_err(res)) return res;
    if (res.tag != V_OBJ || res.u.o != vm->not_implemented.u.o) return res;
    val_decref(res);
  }
  arg = a;
  res = call_special(vm, b, vm->cmp_names[reflected[op]], &arg, 1, &found);
  if (found) {
    if (val_is_err(res)) return res;
    if (res.tag != V_OBJ || res.u.o != vm->not_implemented.u.o) return res;
    val_decref(res);
  }
  if (op == C_EQ) return val_bool(a.tag == V_OBJ && b.tag == V_OBJ && a.u.o == b.u.o);
  if (op == C_NE) return val_bool(!(a.tag == V_OBJ && b.tag == V_OBJ && a.u.o == b.u.o));
  return vm_raise(vm, EXC_TypeError, "'%s' not supported between instances of '%s' and '%s'", cmp_symbols[op],
                  val_type_name(vm, a), val_type_name(vm, b));
}

int val_eq(VM *vm, Value a, Value b) {
  if (a.tag == V_OBJ && b.tag == V_OBJ && a.u.o == b.u.o && a.u.o->kind != K_INSTANCE) return 1;
  Value r = val_compare(vm, a, b, C_EQ);
  if (val_is_err(r)) return -1;
  int t = r.tag == V_BOOL ? (int)r.u.i : val_truthy(vm, r);
  val_decref(r);
  return t;
}

/* ---- hashing ---- */

#define HASH_MODULUS (((uint64_t)1 << 61) - 1)

/* The hash of an int: its value modulo 2**61 - 1 with the sign kept, and -1 mapped to -2, as in CPython, so that equal
 * numbers of every type (int, float, Fraction, Decimal) hash alike. */
static int64_t hash_small_int(int64_t i) {
  uint64_t m = i < 0 ? 0 - (uint64_t)i : (uint64_t)i;
  m %= HASH_MODULUS;
  int64_t h = i < 0 ? -(int64_t)m : (int64_t)m;
  return h == -1 ? -2 : h;
}

/* CPython's _Py_HashDouble: the float read as the rational m * 2**e, reduced modulo 2**61 - 1. */
static int64_t hash_double(double d) {
  if (isnan(d)) return 0;
  if (isinf(d)) return d > 0 ? 314159 : -314159;
  int e;
  double m = frexp(d, &e);
  int sign = 1;
  if (m < 0) {
    sign = -1;
    m = -m;
  }
  uint64_t x = 0;
  while (m != 0.0) {
    x = ((x << 28) & HASH_MODULUS) | (x >> (61 - 28));
    m *= 268435456.0;  /* 2**28 */
    e -= 28;
    uint64_t y = (uint64_t)m;
    m -= (double)y;
    x += y;
    if (x >= HASH_MODULUS) x -= HASH_MODULUS;
  }
  e = e >= 0 ? e % 61 : 61 - 1 - ((-1 - e) % 61);
  x = ((x << e) & HASH_MODULUS) | (x >> (61 - e));
  int64_t h = sign * (int64_t)x;
  return h == -1 ? -2 : h;
}

static int hash_from_method(VM *vm, Value m, Value v, int64_t *out) {
  Value r = vm_call1(vm, m, v);
  if (val_is_err(r)) return -1;
  bool ok = r.tag == V_INT || r.tag == V_BOOL;
  if (ok) *out = r.u.i == -1 ? -2 : r.u.i;
  else vm_raise(vm, EXC_TypeError, "__hash__ method should return an integer");
  val_decref(r);
  return ok ? 0 : -1;
}

int val_hash(VM *vm, Value v, int64_t *out) {
  switch (v.tag) {
    case V_NONE: *out = 0x2a5b3c; return 0;
    case V_BOOL: case V_INT: *out = hash_small_int(v.u.i); return 0;
    case V_FLOAT: *out = hash_double(v.u.d); return 0;
    case V_ERR: return -1;
    default: break;
  }
  switch (v.u.o->kind) {
    case K_STR: {
      Value hk = v.u.o->has_sub ? sub_hook(vm, v, N_hash) : VAL_ERR;
      if (!val_is_err(hk)) return hash_from_method(vm, hk, v, out);
      *out = str_hash(as_str(v));
      return 0;
    }
    case K_BIGINT:
      *out = big_hash(v);
      return 0;
    case K_BYTES: {
      Value hk = v.u.o->has_sub ? sub_hook(vm, v, N_hash) : VAL_ERR;
      if (!val_is_err(hk)) return hash_from_method(vm, hk, v, out);
      *out = bytes_hash(as_bytes(v));
      return 0;
    }
    case K_BYTEARRAY:
      vm_raise(vm, EXC_TypeError, "unhashable type: 'bytearray'");
      return -1;
    case K_TUPLE: {
      Value hk = sub_hook(vm, v, N_hash);
      if (!val_is_err(hk)) return hash_from_method(vm, hk, v, out);
      uint64_t h = 0x345678;
      for (size_t i = 0; i < as_tuple(v)->n; i++) {
        int64_t eh;
        if (!vm_enter_recursive(vm, " while hashing")) return -1;
        int rc = val_hash(vm, as_tuple(v)->items[i], &eh);
        vm_leave_recursive(vm);
        if (rc < 0) return -1;
        h = (h ^ (uint64_t)eh) * 1000003ULL;
      }
      *out = (int64_t)h == -1 ? -2 : (int64_t)h;
      return 0;
    }
    case K_RANGE: {
      Range *r = (Range *)v.u.o;
      *out = (r->start * 31 + r->stop) * 31 + r->step;
      return 0;
    }
    case K_LIST: case K_DICT: case K_SET: {
      Value hk = sub_hook(vm, v, N_hash);
      if (!val_is_err(hk)) return hash_from_method(vm, hk, v, out);
      if (v.u.o->kind == K_SET && val_isinstance(vm, v, vm->frozenset_class)) {  /* order-independent */
        uint64_t h = 0x9e3779b97f4a7c15ULL;
        Dict *d = as_dict(v);
        for (size_t i = 0; i < d->nentries; i++) {
          if (d->entries[i].key.tag == V_ERR) continue;
          uint64_t x = (uint64_t)d->entries[i].hash;
          x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
          x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
          h ^= x ^ (x >> 31);
        }
        *out = (int64_t)h == -1 ? -2 : (int64_t)h;
        return 0;
      }
      vm_raise(vm, EXC_TypeError, "unhashable type: '%s'", val_type_name(vm, v));
      return -1;
    }
    case K_INSTANCE: {
      Class *cls = ((Instance *)v.u.o)->cls;
      Value h = class_lookup(cls, vm->names[N_hash]);
      if (!val_is_err(h) && !val_is_obj(h, K_BUILTIN)) {
        if (h.tag == V_NONE) {
          vm_raise(vm, EXC_TypeError, "unhashable type: '%s'", cls->name->data);
          return -1;
        }
        bool found;
        Value r = call_special(vm, v, vm->names[N_hash], NULL, 0, &found);
        if (val_is_err(r)) return -1;
        int ok = r.tag == V_INT || r.tag == V_BOOL;
        if (ok) *out = r.u.i == -1 ? -2 : r.u.i;
        else vm_raise(vm, EXC_TypeError, "__hash__ method should return an integer");
        val_decref(r);
        return ok ? 0 : -1;
      }
      if (!val_is_err(class_lookup(cls, vm->cmp_names[C_EQ])) && cls != vm->object_class) {
        Value eq = class_lookup(cls, vm->cmp_names[C_EQ]);
        if (val_is_obj(eq, K_FUNC)) {
          vm_raise(vm, EXC_TypeError, "unhashable type: '%s'", cls->name->data);
          return -1;
        }
      }
      *out = (int64_t)((uintptr_t)v.u.o >> 4);
      return 0;
    }
    default:
      *out = (int64_t)((uintptr_t)v.u.o >> 4);
      return 0;
  }
}

/* ---- arithmetic ---- */

static Value zero_div(VM *vm, const char *what) { return vm_raise(vm, EXC_ZeroDivisionError, "%s", what); }

static Value int_pow(VM *vm, int64_t base, int64_t exp) {
  if (exp < 0) {
    if (base == 0) return zero_div(vm, "0.0 cannot be raised to a negative power");
    return val_float(pow((double)base, (double)exp));
  }
  int64_t result = 1;
  int64_t b = base;
  int64_t e = exp;
  while (e > 0) {
    if (e & 1) {
      if (__builtin_mul_overflow(result, b, &result)) return big_binop(vm, B_POW, val_int(base), val_int(exp));
    }
    e >>= 1;
    if (e > 0 && __builtin_mul_overflow(b, b, &b)) return big_binop(vm, B_POW, val_int(base), val_int(exp));
  }
  return val_int(result);
}

static Value int_binop(VM *vm, BinOp op, int64_t x, int64_t y) {
  int64_t r;
  switch (op) {
    case B_ADD:
      if (__builtin_add_overflow(x, y, &r)) return big_binop(vm, B_ADD, val_int(x), val_int(y));
      return val_int(r);
    case B_SUB:
      if (__builtin_sub_overflow(x, y, &r)) return big_binop(vm, B_SUB, val_int(x), val_int(y));
      return val_int(r);
    case B_MUL:
      if (__builtin_mul_overflow(x, y, &r)) return big_binop(vm, B_MUL, val_int(x), val_int(y));
      return val_int(r);
    case B_DIV:
      if (y == 0) return zero_div(vm, "division by zero");
      /* both operands exact as doubles: one rounding, the correct one; otherwise divide exactly as big ints */
      if (x >= -((int64_t)1 << 53) && x <= ((int64_t)1 << 53) && y >= -((int64_t)1 << 53) && y <= ((int64_t)1 << 53)) return val_float((double)x / (double)y);
      return big_binop(vm, B_DIV, val_int(x), val_int(y));
    case B_FLOORDIV: {
      if (y == 0) return zero_div(vm, "integer division or modulo by zero");
      if (x == INT64_MIN && y == -1) return big_binop(vm, B_FLOORDIV, val_int(x), val_int(y));
      int64_t q = x / y;
      if ((x % y != 0) && ((x < 0) != (y < 0))) q--;
      return val_int(q);
    }
    case B_MOD: {
      if (y == 0) return zero_div(vm, "integer modulo by zero");
      if (y == -1) return val_int(0);
      int64_t m = x % y;
      if (m != 0 && ((m < 0) != (y < 0))) m += y;
      return val_int(m);
    }
    case B_POW: return int_pow(vm, x, y);
    case B_LSHIFT:
      if (y < 0) return vm_raise(vm, EXC_ValueError, "negative shift count");
      if (x == 0) return val_int(0);
      int64_t shifted = y >= 63 ? 0 : (int64_t)((uint64_t)x << y);  /* wraps; the check below detects it */
      if (y >= 63 || (shifted >> y) != x) return big_binop(vm, B_LSHIFT, val_int(x), val_int(y));
      return val_int(shifted);
    case B_RSHIFT:
      if (y < 0) return vm_raise(vm, EXC_ValueError, "negative shift count");
      return val_int(y >= 63 ? (x < 0 ? -1 : 0) : x >> y);
    case B_BITOR: return val_int(x | y);
    case B_BITXOR: return val_int(x ^ y);
    case B_BITAND: return val_int(x & y);
    default: return VAL_NONE;
  }
}

/* CPython's float_divmod, including which zero results are negative. y is not 0. */
void float_divmod(double x, double y, double *floordiv, double *mod) {
  double m = fmod(x, y);
  double div = (x - m) / y;
  if (m != 0) {
    if ((y < 0) != (m < 0)) {
      m += y;
      div -= 1.0;
    }
  } else {
    m = copysign(0.0, y);
  }
  double fl;
  if (div != 0) {
    fl = floor(div);
    if (div - fl > 0.5) fl += 1.0;
  } else {
    fl = copysign(0.0, x / y);
  }
  *floordiv = fl;
  *mod = m;
}

static Value float_binop(VM *vm, BinOp op, double x, double y) {
  switch (op) {
    case B_ADD: return val_float(x + y);
    case B_SUB: return val_float(x - y);
    case B_MUL: return val_float(x * y);
    case B_DIV:
      if (y == 0) return zero_div(vm, "float division by zero");
      return val_float(x / y);
    case B_FLOORDIV:
    case B_MOD: {
      if (y == 0) return zero_div(vm, op == B_MOD ? "float modulo by zero" : "float floor division by zero");
      double fl, mod;
      float_divmod(x, y, &fl, &mod);
      return val_float(op == B_MOD ? mod : fl);
    }
    case B_POW:
      if (x == 0 && y < 0) return zero_div(vm, "0.0 cannot be raised to a negative power");
    {
      double r = pow(x, y);
      if (isinf(r) && !isinf(x) && !isinf(y)) return vm_raise(vm, EXC_OverflowError, "%s", "Numerical result out of range");
      return val_float(r);
    }
    default:
      return VAL_ERR;
  }
}

static Value repeat_seq(VM *vm, Value seq, int64_t n) {
  if (n < 0) n = 0;
  if (val_is_str(seq)) {
    Str *s = as_str(seq);
    if (s->len != 0 && (uint64_t)n > ((uint64_t)1 << 40) / s->len) return vm_raise(vm, EXC_MemoryError, "repeated string is too long");
    if (!mem_check(vm, 2 * s->len * (size_t)n)) return VAL_ERR;
    char *buf = xmalloc(s->len * (size_t)n + 1);
    for (int64_t i = 0; i < n; i++) memcpy(buf + s->len * (size_t)i, s->data, s->len);
    Value r = str_new(buf, s->len * (size_t)n);
    free(buf);
    return r;
  }
  Value *items;
  size_t cnt;
  bool is_list = val_is_obj(seq, K_LIST);
  if (is_list) {
    items = as_list(seq)->items;
    cnt = as_list(seq)->n;
  } else {
    items = as_tuple(seq)->items;
    cnt = as_tuple(seq)->n;
  }
  if (cnt != 0 && (uint64_t)n > ((uint64_t)1 << 32) / cnt) return vm_raise(vm, EXC_MemoryError, "repeated sequence is too long");
  size_t total = cnt * (size_t)n;
  if (!mem_check(vm, total * sizeof(Value))) return VAL_ERR;
  Value out = is_list ? list_new(total) : tuple_new(total);
  for (size_t i = 0; i < total; i++) {
    Value item = val_incref(items[i % cnt]);
    if (is_list) list_append(as_list(out), item);
    else as_tuple(out)->items[i] = item;
  }
  return out;
}

static Value concat_seq(VM *vm, Value a, Value b) {
  if (val_is_str(a)) {
    Str *x = as_str(a), *y = as_str(b);
    if (!mem_check(vm, 2 * (x->len + y->len))) return VAL_ERR;
    char *buf = xmalloc(x->len + y->len + 1);
    memcpy(buf, x->data, x->len);
    memcpy(buf + x->len, y->data, y->len);
    Value r = str_new(buf, x->len + y->len);
    free(buf);
    return r;
  }
  if (val_is_obj(a, K_LIST)) {
    List *x = as_list(a), *y = as_list(b);
    if (!mem_check(vm, (x->n + y->n) * sizeof(Value))) return VAL_ERR;
    Value out = list_new(x->n + y->n);
    for (size_t i = 0; i < x->n; i++) list_append(as_list(out), val_incref(x->items[i]));
    for (size_t i = 0; i < y->n; i++) list_append(as_list(out), val_incref(y->items[i]));
    return out;
  }
  Tuple *x = as_tuple(a), *y = as_tuple(b);
  if (!mem_check(vm, (x->n + y->n) * sizeof(Value))) return VAL_ERR;
  Value out = tuple_new(x->n + y->n);
  for (size_t i = 0; i < x->n; i++) as_tuple(out)->items[i] = val_incref(x->items[i]);
  for (size_t i = 0; i < y->n; i++) as_tuple(out)->items[x->n + i] = val_incref(y->items[i]);
  return out;
}

/* Returns V_ERR with *handled = false when no built-in rule applies. */
static Value builtin_binop(VM *vm, BinOp op, Value a, Value b, bool *handled) {
  *handled = true;
  if (val_is_obj(a, K_BIGINT) || val_is_obj(b, K_BIGINT)) {
    if (val_is_intlike(a) && val_is_intlike(b)) {
      if (op == B_MATMUL) {
        *handled = false;
        return VAL_ERR;
      }
      return big_binop(vm, op, a, b);
    }
    if ((a.tag == V_FLOAT || b.tag == V_FLOAT) && (val_is_intlike(a) || val_is_intlike(b))) {
      if (op == B_LSHIFT || op == B_RSHIFT || op == B_BITOR || op == B_BITXOR || op == B_BITAND || op == B_MATMUL) {
        *handled = false;
        return VAL_ERR;
      }
      double x, y;
      if (val_as_double(vm, a, &x) < 0 || val_as_double(vm, b, &y) < 0) return VAL_ERR;
      return float_binop(vm, op, x, y);
    }
    if (op == B_MUL && (a.tag == V_OBJ || b.tag == V_OBJ) && !(val_is_obj(a, K_INSTANCE) || val_is_obj(b, K_INSTANCE))) {
      Value other = val_is_obj(a, K_BIGINT) ? b : a;
      if (val_is_obj(other, K_STR) || val_is_obj(other, K_LIST) || val_is_obj(other, K_TUPLE) || val_is_bytes_like(other)) {
        return vm_raise(vm, EXC_OverflowError, "cannot fit 'int' into an index-sized integer");
      }
    }
  }
  if (is_number(a) && is_number(b)) {
    if (a.tag != V_FLOAT && b.tag != V_FLOAT) return int_binop(vm, op, a.u.i, b.u.i);
    if (op == B_LSHIFT || op == B_RSHIFT || op == B_BITOR || op == B_BITXOR || op == B_BITAND || op == B_MATMUL) {
      *handled = false;
      return VAL_ERR;
    }
    return float_binop(vm, op, as_double(a), as_double(b));
  }
  if (op == B_ADD && (val_is_bytes_like(a) || val_is_bytes_like(b)) && (vm_is_memoryview(vm, a) || vm_is_memoryview(vm, b))) {
    Value ca = vm_is_memoryview(vm, a) ? vm_memoryview_bytes(vm, a) : val_incref(a);
    Value cb = val_is_err(ca) ? ca : vm_is_memoryview(vm, b) ? vm_memoryview_bytes(vm, b) : val_incref(b);
    Value r = VAL_ERR;
    if (!val_is_err(ca) && !val_is_err(cb)) r = bytes_concat(vm, ca, cb);
    if (!val_is_err(ca)) val_decref(ca);
    if (!val_is_err(cb)) val_decref(cb);
    return r;
  }
  if (op == B_ADD && (val_is_bytes_like(a) || val_is_bytes_like(b))) {
    if (val_is_bytes_like(a) && val_is_bytes_like(b)) return bytes_concat(vm, a, b);
    if (val_is_bytes_like(a)) return vm_raise(vm, EXC_TypeError, "can't concat %s to %s", val_type_name(vm, b), val_type_name(vm, a));
  }
  if (op == B_MUL && ((val_is_bytes_like(a) && (b.tag == V_INT || b.tag == V_BOOL)) ||
                      (val_is_bytes_like(b) && (a.tag == V_INT || a.tag == V_BOOL)))) {
    return val_is_bytes_like(a) ? bytes_repeat(vm, a, b.u.i) : bytes_repeat(vm, b, a.u.i);
  }
  if (a.tag == V_OBJ && b.tag == V_OBJ && a.u.o->kind == b.u.o->kind && op == B_ADD &&
      (a.u.o->kind == K_STR || a.u.o->kind == K_LIST || a.u.o->kind == K_TUPLE)) {
    return concat_seq(vm, a, b);
  }
  if (op == B_MUL) {
    if (a.tag == V_OBJ && (b.tag == V_INT || b.tag == V_BOOL) &&
        (a.u.o->kind == K_STR || a.u.o->kind == K_LIST || a.u.o->kind == K_TUPLE)) {
      return repeat_seq(vm, a, b.u.i);
    }
    if (b.tag == V_OBJ && (a.tag == V_INT || a.tag == V_BOOL) &&
        (b.u.o->kind == K_STR || b.u.o->kind == K_LIST || b.u.o->kind == K_TUPLE)) {
      return repeat_seq(vm, b, a.u.i);
    }
  }
  if (op == B_MOD && val_is_str(a)) return str_percent(vm, as_str(a), b);
  if (op == B_MOD && val_is_bytes_like(a)) {
    Value fn = vm_lazy_name(vm, "__bytes_mod__");
    if (val_is_err(fn)) return fn;
    Value args[2] = {a, b};
    Value r = vm_call(vm, fn, args, 2, NULL, NULL, 0);
    return r;
  }
  if (op == B_BITOR && a.tag == V_OBJ && b.tag == V_OBJ && a.u.o->kind == K_DICT && b.u.o->kind == K_DICT) {
    Value out = dict_new();
    if (dict_update_from(vm, as_dict(out), a) < 0 || dict_update_from(vm, as_dict(out), b) < 0) {
      val_decref(out);
      return VAL_ERR;
    }
    return out;
  }
  if (a.tag == V_OBJ && b.tag == V_OBJ && a.u.o->kind == K_SET && b.u.o->kind == K_SET) {
    switch (op) {
      case B_BITOR: return set_combine(vm, a, b, 0);
      case B_BITAND: return set_combine(vm, a, b, 1);
      case B_SUB: return set_combine(vm, a, b, 2);
      case B_BITXOR: return set_combine(vm, a, b, 3);
      default: break;
    }
  }
  *handled = false;
  return VAL_ERR;
}

/* The user-defined method of a subclass of a built-in type wins over the built-in operation. Returns true with *out set
 * (possibly V_ERR) when a method produced a result. */
static bool user_binop(VM *vm, BinOp op, Value a, Value b, bool inplace, Value *out) {
  bool found;
  Value r;
  if (inplace) {
    r = call_special(vm, a, vm->ibinop_names[op], &b, 1, &found);
    if (found && (val_is_err(r) || r.tag != V_OBJ || r.u.o != vm->not_implemented.u.o)) return *out = r, true;
    if (found) val_decref(r);
  }
  r = call_special(vm, a, vm->binop_names[op], &b, 1, &found);
  if (found && (val_is_err(r) || r.tag != V_OBJ || r.u.o != vm->not_implemented.u.o)) return *out = r, true;
  if (found) val_decref(r);
  found = false;
  r = class_of(vm, a) == class_of(vm, b) ? VAL_ERR : call_special(vm, b, vm->rbinop_names[op], &a, 1, &found);
  if (found && (val_is_err(r) || r.tag != V_OBJ || r.u.o != vm->not_implemented.u.o)) return *out = r, true;
  if (found) val_decref(r);
  return false;
}

Value val_binop(VM *vm, BinOp op, Value a, Value b, bool inplace) {
  bool handled;
  if ((a.tag == V_OBJ && obj_sub(a)) || (b.tag == V_OBJ && obj_sub(b))) {
    Value ur;
    if (user_binop(vm, op, a, b, inplace, &ur)) return ur;
  }
  if (inplace && val_is_obj(a, K_LIST) && op == B_ADD) {
    if (list_extend(vm, as_list(a), b) < 0) return VAL_ERR;
    return val_incref(a);
  }
  if (inplace && val_is_obj(a, K_LIST) && op == B_MUL && (b.tag == V_INT || b.tag == V_BOOL)) {
    List *x = as_list(a);
    size_t cnt = x->n;
    if (b.u.i <= 0) {
      list_clear(x);
    } else {
      if (cnt && b.u.i > 1) {
        if ((uint64_t)b.u.i > SIZE_MAX / sizeof(Value) / cnt / 2 || !mem_check(vm, cnt * (size_t)b.u.i * sizeof(Value))) {
          if (val_is_err(vm->exc)) vm_raise(vm, EXC_MemoryError, "out of memory");
          return VAL_ERR;
        }
      }
      for (int64_t k = 1; k < b.u.i; k++) {
        for (size_t i = 0; i < cnt; i++) list_append(x, val_incref(x->items[i]));
      }
    }
    return val_incref(a);
  }
  if (inplace && val_is_obj(a, K_BYTEARRAY) && op == B_ADD && val_is_bytes_like(b)) {
    bytes_iadd(a, b);
    return val_incref(a);
  }
  if (inplace && op == B_BITOR && val_is_obj(a, K_DICT)) {
    if (dict_update_from(vm, as_dict(a), b) < 0) return VAL_ERR;
    return val_incref(a);
  }
  Value r = builtin_binop(vm, op, a, b, &handled);
  if (handled) return r;
  bool found;
  if (inplace) {
    r = call_special(vm, a, vm->ibinop_names[op], &b, 1, &found);
    if (found && (val_is_err(r) || r.tag != V_OBJ || r.u.o != vm->not_implemented.u.o)) return r;
    if (found) val_decref(r);
  }
  r = call_special(vm, a, vm->binop_names[op], &b, 1, &found);
  if (found && (val_is_err(r) || r.tag != V_OBJ || r.u.o != vm->not_implemented.u.o)) return r;
  if (found) val_decref(r);
  found = false;
  r = class_of(vm, a) == class_of(vm, b) ? VAL_ERR : call_special(vm, b, vm->rbinop_names[op], &a, 1, &found);
  if (found && (val_is_err(r) || r.tag != V_OBJ || r.u.o != vm->not_implemented.u.o)) return r;
  if (found) val_decref(r);
  if (op == B_BITOR && (val_is_obj(a, K_CLASS) || a.tag == V_NONE) && (val_is_obj(b, K_CLASS) || b.tag == V_NONE) &&
      !(a.tag == V_NONE && b.tag == V_NONE)) {  /* int | str, int | None: a union type, built by typing */
    Value mod = import_name(vm, "typing", 0, VAL_NONE, NULL);
    if (val_is_err(mod)) return VAL_ERR;
    Value fname = str_from_cstr("_class_or");
    Value fn = val_getattr(vm, mod, as_str(fname));
    val_decref(fname);
    val_decref(mod);
    if (val_is_err(fn)) return VAL_ERR;
    Value res = vm_call2(vm, fn, a, b);
    val_decref(fn);
    return res;
  }
  if (op == B_ADD && a.tag == V_OBJ && (a.u.o->kind == K_STR || a.u.o->kind == K_LIST || a.u.o->kind == K_TUPLE) &&
      !(b.tag == V_OBJ && b.u.o->kind == K_INSTANCE)) {
    return vm_raise(vm, EXC_TypeError, "can only concatenate %s (not \"%s\") to %s", val_type_name(vm, a), val_type_name(vm, b),
                    val_type_name(vm, a));
  }
  return vm_raise(vm, EXC_TypeError, "unsupported operand type(s) for %s: '%s' and '%s'", binop_symbols[op],
                  val_type_name(vm, a), val_type_name(vm, b));
}

Value val_unop(VM *vm, UnOp op, Value a) {
  if (op == U_NOT) {
    int t = val_truthy(vm, a);
    return t < 0 ? VAL_ERR : val_bool(t == 0);
  }
  if (val_is_obj(a, K_BIGINT)) {
    switch (op) {
      case U_NEG: return big_neg(a);
      case U_POS: return val_incref(a);
      default: return big_invert(a);
    }
  }
  if (a.tag == V_INT || a.tag == V_BOOL) {
    switch (op) {
      case U_NEG:
        if (a.u.i == INT64_MIN) return big_neg(a);
        return val_int(-a.u.i);
      case U_POS: return val_int(a.u.i);
      default: return val_int(~a.u.i);
    }
  }
  if (a.tag == V_FLOAT) {
    if (op == U_NEG) return val_float(-a.u.d);
    if (op == U_POS) return val_float(a.u.d);
  } else if (val_is_obj(a, K_INSTANCE) || obj_sub(a)) {
    bool found;
    NameId id = op == U_NEG ? N_neg : (op == U_POS ? N_pos : N_invert);
    Value r = call_special(vm, a, vm->names[id], NULL, 0, &found);
    if (found) return r;
  }
  static const char *const sym[] = {"-", "+", "not", "~"};
  return vm_raise(vm, EXC_TypeError, "bad operand type for unary %s: '%s'", sym[op], val_type_name(vm, a));
}
