/* ops.c - truthiness, equality, hashing, comparison and arithmetic over all value types. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "types.h"
#include "vm.h"

static const char *const binop_symbols[] = {"+", "-", "*", "/", "//", "%", "**", "@", "<<", ">>", "|", "^", "&"};
static const char *const cmp_symbols[] = {"==", "!=", "<", "<=", ">", ">="};

static bool is_number(Value v) { return v.tag == V_BOOL || v.tag == V_INT || v.tag == V_FLOAT; }

static double as_double(Value v) { return v.tag == V_FLOAT ? v.u.d : (double)v.u.i; }

int val_as_double(VM *vm, Value v, double *out) {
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
  vm_raise(vm, EXC_TypeError, "'%s' object cannot be interpreted as an integer", val_type_name(vm, v));
  return -1;
}

/* Calls a special method defined by a user class; V_ERR + *found = false when the class has none. */
static Value call_special(VM *vm, Value self, Str *name, Value *args, size_t nargs, bool *found) {
  *found = false;
  if (!val_is_obj(self, K_INSTANCE)) return VAL_ERR;
  Value m = class_lookup(((Instance *)self.u.o)->cls, name);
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
  switch (v.u.o->kind) {
    case K_STR: return as_str(v)->len != 0;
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

static int seq_compare(VM *vm, Value *a, size_t na, Value *b, size_t nb, CmpOp op);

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

static bool dict_equal(VM *vm, Dict *a, Dict *b, bool *err) {
  *err = false;
  if (a->used != b->used) return false;
  for (size_t i = 0; i < a->nentries; i++) {
    DictEntry *e = &a->entries[i];
    if (e->key.tag == V_ERR) continue;
    DictEntry *f = dict_find(vm, b, e->key, e->hash, err);
    if (*err) return false;
    if (!f) return false;
    if (a->gc.base.kind == K_DICT) {
      int eq = val_eq(vm, e->value, f->value);
      if (eq < 0) {
        *err = true;
        return false;
      }
      if (!eq) return false;
    }
  }
  return true;
}

/* Result of an equality/ordering test: 0/1, -1 error, or -2 when the types do not support the operation. */
static int compare_builtin(VM *vm, Value a, Value b, CmpOp op) {
  if (is_number(a) && is_number(b)) {
    if ((a.tag == V_FLOAT && isnan(a.u.d)) || (b.tag == V_FLOAT && isnan(b.u.d))) return op == C_NE ? 1 : 0;
    return cmp_result(num_cmp(a, b), op);
  }
  if (a.tag == V_NONE || b.tag == V_NONE) {
    if (op == C_EQ) return a.tag == b.tag;
    if (op == C_NE) return a.tag != b.tag;
    return -2;
  }
  if (a.tag != V_OBJ || b.tag != V_OBJ) return op == C_EQ ? 0 : (op == C_NE ? 1 : -2);
  ObjKind ka = a.u.o->kind, kb = b.u.o->kind;
  if (ka == K_STR && kb == K_STR) return cmp_result(str_cmp(as_str(a), as_str(b)), op);
  if (ka == K_TUPLE && kb == K_TUPLE) {
    return seq_compare(vm, as_tuple(a)->items, as_tuple(a)->n, as_tuple(b)->items, as_tuple(b)->n, op);
  }
  if (ka == K_LIST && kb == K_LIST) {
    return seq_compare(vm, as_list(a)->items, as_list(a)->n, as_list(b)->items, as_list(b)->n, op);
  }
  if ((ka == K_DICT && kb == K_DICT) || (ka == K_SET && kb == K_SET)) {
    if (op != C_EQ && op != C_NE) return -2;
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

/* Compares lists/tuples element by element (equality first, then the first differing pair). */
static int seq_compare(VM *vm, Value *a, size_t na, Value *b, size_t nb, CmpOp op) {
  size_t n = na < nb ? na : nb;
  size_t i = 0;
  for (; i < n; i++) {
    int eq = val_eq(vm, a[i], b[i]);
    if (eq < 0) return -1;
    if (!eq) break;
  }
  if (i == n) {
    int c = na < nb ? -1 : (na > nb ? 1 : 0);
    return cmp_result(c, op);
  }
  if (op == C_EQ) return 0;
  if (op == C_NE) return 1;
  Value r = val_compare(vm, a[i], b[i], op);
  if (val_is_err(r)) return -1;
  int t = r.tag == V_BOOL ? (int)r.u.i : val_truthy(vm, r);
  val_decref(r);
  return t;
}

Value val_compare(VM *vm, Value a, Value b, CmpOp op) {
  if (op == C_IS) return val_bool(a.tag == b.tag && (a.tag == V_NONE || (a.tag == V_OBJ ? a.u.o == b.u.o : a.u.i == b.u.i)));
  if (op == C_ISNOT) return val_bool(!(a.tag == b.tag && (a.tag == V_NONE || (a.tag == V_OBJ ? a.u.o == b.u.o : a.u.i == b.u.i))));
  if (op == C_IN || op == C_NOTIN) {
    int r = val_contains(vm, b, a);
    if (r < 0) return VAL_ERR;
    return val_bool(op == C_IN ? r != 0 : r == 0);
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

static int64_t hash_double(double d) {
  if (d == floor(d) && fabs(d) < 9.2e18) {
    int64_t i = (int64_t)d;
    return i == -1 ? -2 : i;
  }
  if (isnan(d)) return 0;
  if (isinf(d)) return d > 0 ? 314159 : -314159;
  int64_t bits;
  memcpy(&bits, &d, sizeof bits);
  int64_t h = bits ^ (bits >> 32);
  return h == -1 ? -2 : h;
}

int val_hash(VM *vm, Value v, int64_t *out) {
  switch (v.tag) {
    case V_NONE: *out = 0x2a5b3c; return 0;
    case V_BOOL: case V_INT: *out = v.u.i == -1 ? -2 : v.u.i; return 0;
    case V_FLOAT: *out = hash_double(v.u.d); return 0;
    case V_ERR: return -1;
    default: break;
  }
  switch (v.u.o->kind) {
    case K_STR:
      *out = str_hash(as_str(v));
      return 0;
    case K_TUPLE: {
      uint64_t h = 0x345678;
      for (size_t i = 0; i < as_tuple(v)->n; i++) {
        int64_t eh;
        if (val_hash(vm, as_tuple(v)->items[i], &eh) < 0) return -1;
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
    case K_LIST: case K_DICT: case K_SET:
      vm_raise(vm, EXC_TypeError, "unhashable type: '%s'", val_type_name(vm, v));
      return -1;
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
      if (__builtin_mul_overflow(result, b, &result)) return vm_raise(vm, EXC_OverflowError, "integer overflow");
    }
    e >>= 1;
    if (e > 0 && __builtin_mul_overflow(b, b, &b)) return vm_raise(vm, EXC_OverflowError, "integer overflow");
  }
  return val_int(result);
}

static Value int_binop(VM *vm, BinOp op, int64_t x, int64_t y) {
  int64_t r;
  switch (op) {
    case B_ADD:
      if (__builtin_add_overflow(x, y, &r)) return vm_raise(vm, EXC_OverflowError, "integer overflow");
      return val_int(r);
    case B_SUB:
      if (__builtin_sub_overflow(x, y, &r)) return vm_raise(vm, EXC_OverflowError, "integer overflow");
      return val_int(r);
    case B_MUL:
      if (__builtin_mul_overflow(x, y, &r)) return vm_raise(vm, EXC_OverflowError, "integer overflow");
      return val_int(r);
    case B_DIV:
      if (y == 0) return zero_div(vm, "division by zero");
      return val_float((double)x / (double)y);
    case B_FLOORDIV: {
      if (y == 0) return zero_div(vm, "integer division or modulo by zero");
      if (x == INT64_MIN && y == -1) return vm_raise(vm, EXC_OverflowError, "integer overflow");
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
      if (y >= 63 || ((x << y) >> y) != x) return vm_raise(vm, EXC_OverflowError, "integer overflow");
      return val_int(x << y);
    case B_RSHIFT:
      if (y < 0) return vm_raise(vm, EXC_ValueError, "negative shift count");
      return val_int(y >= 63 ? (x < 0 ? -1 : 0) : x >> y);
    case B_BITOR: return val_int(x | y);
    case B_BITXOR: return val_int(x ^ y);
    case B_BITAND: return val_int(x & y);
    default: return VAL_NONE;
  }
}

static Value float_binop(VM *vm, BinOp op, double x, double y) {
  switch (op) {
    case B_ADD: return val_float(x + y);
    case B_SUB: return val_float(x - y);
    case B_MUL: return val_float(x * y);
    case B_DIV:
      if (y == 0) return zero_div(vm, "float division by zero");
      return val_float(x / y);
    case B_FLOORDIV: {
      if (y == 0) return zero_div(vm, "float floor division by zero");
      double mod = fmod(x, y);
      double div = (x - mod) / y;
      if (mod != 0 && ((y < 0) != (mod < 0))) div -= 1.0;
      double fl = floor(div);
      if (div - fl > 0.5) fl += 1.0;
      return val_float(fl);
    }
    case B_MOD: {
      if (y == 0) return zero_div(vm, "float modulo by zero");
      double mod = fmod(x, y);
      if (mod != 0 && ((y < 0) != (mod < 0))) mod += y;
      return val_float(mod);
    }
    case B_POW:
      if (x == 0 && y < 0) return zero_div(vm, "0.0 cannot be raised to a negative power");
      return val_float(pow(x, y));
    default:
      return VAL_ERR;
  }
}

static Value repeat_seq(VM *vm, Value seq, int64_t n) {
  if (n < 0) n = 0;
  if (val_is_str(seq)) {
    Str *s = as_str(seq);
    if (s->len != 0 && (uint64_t)n > ((uint64_t)1 << 40) / s->len) return vm_raise(vm, EXC_MemoryError, "repeated string is too long");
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
  Value out = is_list ? list_new(total) : tuple_new(total);
  for (size_t i = 0; i < total; i++) {
    Value item = val_incref(items[i % cnt]);
    if (is_list) list_append(as_list(out), item);
    else as_tuple(out)->items[i] = item;
  }
  return out;
}

static Value concat_seq(Value a, Value b) {
  if (val_is_str(a)) {
    Str *x = as_str(a), *y = as_str(b);
    char *buf = xmalloc(x->len + y->len + 1);
    memcpy(buf, x->data, x->len);
    memcpy(buf + x->len, y->data, y->len);
    Value r = str_new(buf, x->len + y->len);
    free(buf);
    return r;
  }
  if (val_is_obj(a, K_LIST)) {
    List *x = as_list(a), *y = as_list(b);
    Value out = list_new(x->n + y->n);
    for (size_t i = 0; i < x->n; i++) list_append(as_list(out), val_incref(x->items[i]));
    for (size_t i = 0; i < y->n; i++) list_append(as_list(out), val_incref(y->items[i]));
    return out;
  }
  Tuple *x = as_tuple(a), *y = as_tuple(b);
  Value out = tuple_new(x->n + y->n);
  for (size_t i = 0; i < x->n; i++) as_tuple(out)->items[i] = val_incref(x->items[i]);
  for (size_t i = 0; i < y->n; i++) as_tuple(out)->items[x->n + i] = val_incref(y->items[i]);
  return out;
}

/* Returns V_ERR with *handled = false when no built-in rule applies. */
static Value builtin_binop(VM *vm, BinOp op, Value a, Value b, bool *handled) {
  *handled = true;
  if (is_number(a) && is_number(b)) {
    if (a.tag != V_FLOAT && b.tag != V_FLOAT) return int_binop(vm, op, a.u.i, b.u.i);
    if (op == B_LSHIFT || op == B_RSHIFT || op == B_BITOR || op == B_BITXOR || op == B_BITAND || op == B_MATMUL) {
      *handled = false;
      return VAL_ERR;
    }
    return float_binop(vm, op, as_double(a), as_double(b));
  }
  if (a.tag == V_OBJ && b.tag == V_OBJ && a.u.o->kind == b.u.o->kind && op == B_ADD &&
      (a.u.o->kind == K_STR || a.u.o->kind == K_LIST || a.u.o->kind == K_TUPLE)) {
    return concat_seq(a, b);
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

Value val_binop(VM *vm, BinOp op, Value a, Value b, bool inplace) {
  bool handled;
  if (inplace && val_is_obj(a, K_LIST) && op == B_ADD && val_is_obj(b, K_LIST)) {
    List *x = as_list(a), *y = as_list(b);
    size_t n = y->n;  /* y may be x */
    for (size_t i = 0; i < n; i++) list_append(x, val_incref(y->items[i]));
    return val_incref(a);
  }
  if (inplace && val_is_obj(a, K_LIST) && op == B_MUL && (b.tag == V_INT || b.tag == V_BOOL)) {
    List *x = as_list(a);
    size_t cnt = x->n;
    if (b.u.i <= 0) {
      for (size_t i = 0; i < cnt; i++) val_decref(x->items[i]);
      x->n = 0;
    } else {
      for (int64_t k = 1; k < b.u.i; k++) {
        for (size_t i = 0; i < cnt; i++) list_append(x, val_incref(x->items[i]));
      }
    }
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
  r = call_special(vm, b, vm->rbinop_names[op], &a, 1, &found);
  if (found && (val_is_err(r) || r.tag != V_OBJ || r.u.o != vm->not_implemented.u.o)) return r;
  if (found) val_decref(r);
  return vm_raise(vm, EXC_TypeError, "unsupported operand type(s) for %s: '%s' and '%s'", binop_symbols[op],
                  val_type_name(vm, a), val_type_name(vm, b));
}

Value val_unop(VM *vm, UnOp op, Value a) {
  if (op == U_NOT) {
    int t = val_truthy(vm, a);
    return t < 0 ? VAL_ERR : val_bool(t == 0);
  }
  if (a.tag == V_INT || a.tag == V_BOOL) {
    switch (op) {
      case U_NEG:
        if (a.u.i == INT64_MIN) return vm_raise(vm, EXC_OverflowError, "integer overflow");
        return val_int(-a.u.i);
      case U_POS: return val_int(a.u.i);
      default: return val_int(~a.u.i);
    }
  }
  if (a.tag == V_FLOAT) {
    if (op == U_NEG) return val_float(-a.u.d);
    if (op == U_POS) return val_float(a.u.d);
  } else if (val_is_obj(a, K_INSTANCE)) {
    bool found;
    NameId id = op == U_NEG ? N_neg : (op == U_POS ? N_pos : N_invert);
    Value r = call_special(vm, a, vm->names[id], NULL, 0, &found);
    if (found) return r;
  }
  static const char *const sym[] = {"-", "+", "not", "~"};
  return vm_raise(vm, EXC_TypeError, "bad operand type for unary %s: '%s'", sym[op], val_type_name(vm, a));
}
