/* builtins.c - native helpers and the built-in functions. */
#include <errno.h>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "bigint.h"
#include "buf.h"
#include "types.h"
#include "vm_internal.h"
#include "thread.h"

__extension__ typedef __int128 i128;

/* ---- registration and argument helpers ---- */

void register_methods(VM *vm, Class *cls, const MethodDef *defs, size_t n) {
  for (size_t i = 0; i < n; i++) native_method(vm, cls, defs[i].name, defs[i].fn);
}

/* Wraps the native method already registered under name in a classmethod. */
void register_classmethod(VM *vm, Class *cls, const char *name) {
  Value kn = str_from_cstr(name), fn = str_from_cstr("__func__");
  Value f = dict_get_str(cls->dict, as_str(kn));
  Value cm = instance_new(vm->classmethod_class);
  dict_set_str(((Instance *)cm.u.o)->dict, as_str(fn), f);
  dict_set_str(cls->dict, as_str(kn), cm);
  val_decref(cm);
  val_decref(kn);
  val_decref(fn);
}

Value native_method(VM *vm, Class *cls, const char *name, NativeFn fn) {
  (void)vm;
  Value key = str_from_cstr(name);
  Value b = builtin_new(name, fn);
  ((Builtin *)b.u.o)->bytes_args = cls == vm->bytes_class || cls == vm->bytearray_class || cls == vm->file_class;
  dict_set_str(cls->dict, as_str(key), b);
  val_decref(key);
  val_decref(b);
  return VAL_NONE;
}

bool only_self(VM *vm, const CallArgs *a, const char *name) {
  if (a->npos == 1 && !a->nkw) return true;
  if (a->nkw) vm_raise(vm, EXC_TypeError, "%s() takes no keyword arguments", name);
  else vm_raise(vm, EXC_TypeError, "%s() takes no arguments (%zu given)", name, a->npos ? a->npos - 1 : 0);
  return false;
}

int args_count(VM *vm, const CallArgs *a, const char *fname, size_t min, size_t max) {
  if (a->npos >= min && a->npos <= max) return 0;
  if (min == max) {
    vm_raise(vm, EXC_TypeError, "%s() takes exactly %zu argument%s (%zu given)", fname, min, min == 1 ? "" : "s", a->npos);
  } else if (a->npos < min) {
    vm_raise(vm, EXC_TypeError, "%s() takes at least %zu argument%s (%zu given)", fname, min, min == 1 ? "" : "s", a->npos);
  } else {
    vm_raise(vm, EXC_TypeError, "%s() takes at most %zu argument%s (%zu given)", fname, max, max == 1 ? "" : "s", a->npos);
  }
  return -1;
}

int args_no_kw(VM *vm, const CallArgs *a, const char *fname) {
  if (a->nkw == 0) return 0;
  vm_raise(vm, EXC_TypeError, "%s() takes no keyword arguments", fname);
  return -1;
}

Value args_get(const CallArgs *a, size_t i, const char *name) {
  if (i < a->npos) return a->pos[i];
  for (size_t k = 0; k < a->nkw; k++) {
    if (name && strcmp(a->kwn[k]->data, name) == 0) return a->kwv[k];
  }
  return VAL_ERR;
}

/* Rejects keyword arguments other than the listed names. */
int check_kw(VM *vm, const CallArgs *a, const char *fname, const char *const *allowed, size_t nallowed) {
  for (size_t k = 0; k < a->nkw; k++) {
    bool ok = false;
    for (size_t i = 0; i < nallowed; i++) {
      if (strcmp(a->kwn[k]->data, allowed[i]) == 0) ok = true;
    }
    if (!ok) {
      vm_raise(vm, EXC_TypeError, "%s() got an unexpected keyword argument '%s'", fname, a->kwn[k]->data);
      return -1;
    }
  }
  return 0;
}

int method_args(VM *vm, const CallArgs *a, const char *name, size_t max, const char *const *kw, size_t nkw) {
  if (args_count(vm, a, name, 1, max + 1) < 0) return -1;
  return check_kw(vm, a, name, kw, nkw);
}

/* ---- print and input ---- */

/* globals(): the namespace of the calling code (natives have no frame of their own). */
static Value b_globals(VM *vm, const CallArgs *a) {
  if (a->npos != 0) return vm_raise(vm, EXC_TypeError, "globals() takes no arguments (%zu given)", a->npos);
  if (!vm->frame || !vm->frame->globals) return vm_raise(vm, EXC_RuntimeError, "globals(): no active frame%s", "");
  return val_incref(val_obj(vm->frame->globals));
}

static Value b_print(VM *vm, const CallArgs *a) {
  static const char *const allowed[] = {"sep", "end", "file", "flush"};
  if (check_kw(vm, a, "print", allowed, 4) < 0) return VAL_ERR;
  Value sepv = args_get(a, a->npos, "sep");
  Value endv = args_get(a, a->npos, "end");
  Str *sep = NULL, *end = NULL;
  if (!val_is_err(sepv) && sepv.tag != V_NONE && !(sep = arg_str(vm, sepv, "sep"))) return VAL_ERR;
  if (!val_is_err(endv) && endv.tag != V_NONE && !(end = arg_str(vm, endv, "end"))) return VAL_ERR;
  Value filev = args_get(a, a->npos, "file");
  if (val_is_err(filev) || filev.tag == V_NONE) {
    /* no explicit file: follow the current sys.stdout (redirect_stdout, user replacements) */
    Value sysm = dict_get_cstr(vm->modules, "sys");
    if (!val_is_err(sysm) && val_is_obj(sysm, K_MODULE)) {
      Value cur = dict_get_cstr(((ModuleObj *)sysm.u.o)->dict, "stdout");
      if (!val_is_err(cur) && cur.tag != V_NONE) filev = cur;
    }
  }
  FILE *out = stdout;
  Value writer = VAL_NONE;  /* a Python-level object with write(), used when file is not a native stream */
  if (!val_is_err(filev) && filev.tag != V_NONE) {
    bool closed = false;
    FILE *fp = io_file_handle(filev, &closed);
    if (fp) {
      if (closed) return vm_raise(vm, EXC_ValueError, "I/O operation on closed file.%s", "");
      out = fp;
    } else {
      Value wn = str_from_cstr("write");
      writer = val_getattr(vm, filev, as_str(wn));
      val_decref(wn);
      if (val_is_err(writer)) return VAL_ERR;
    }
  }
  if (out == stderr) fflush(stdout);
  if (!val_is_none(writer)) {
    /* like CPython, write() is called once per piece: each argument, each separator, then the end string */
    Value res = VAL_NONE;
    for (size_t i = 0; i <= a->npos && !val_is_err(res); i++) {
      Value piece;
      if (i < a->npos) {
        if (i) {
          Value sp = sep ? str_new(sep->data, sep->len) : str_from_cstr(" ");
          Value r = vm_call1(vm, writer, sp);
          val_decref(sp);
          if (val_is_err(r)) {
            res = VAL_ERR;
            break;
          }
          val_decref(r);
        }
        piece = val_str(vm, a->pos[i]);
      } else {
        piece = end ? str_new(end->data, end->len) : str_from_cstr("\n");
      }
      if (val_is_err(piece)) {
        res = VAL_ERR;
        break;
      }
      Value r = vm_call1(vm, writer, piece);
      val_decref(piece);
      if (val_is_err(r)) res = VAL_ERR;
      else val_decref(r);
    }
    if (val_is_err(res)) {
      val_decref(writer);
      return VAL_ERR;
    }
    val_decref(writer);
    Value fl2 = args_get(a, a->npos, "flush");
    if (!val_is_err(fl2) && val_truthy(vm, fl2) > 0) {
      Value fn = str_from_cstr("flush");
      Value f = val_getattr(vm, filev, as_str(fn));
      val_decref(fn);
      if (val_is_err(f)) {
        vm_clear_error(vm);
      } else {
        Value rr = vm_call0(vm, f);
        val_decref(f);
        if (val_is_err(rr)) return VAL_ERR;
        val_decref(rr);
      }
    }
    return VAL_NONE;
  }
  Buf b = {0};
  for (size_t i = 0; i < a->npos; i++) {
    if (i) {
      if (sep) buf_add(&b, sep->data, sep->len);
      else buf_putc(&b, ' ');
    }
    Value s = val_str(vm, a->pos[i]);
    if (val_is_err(s)) {
      buf_free(&b);
      return VAL_ERR;
    }
    buf_add(&b, as_str(s)->data, as_str(s)->len);
    val_decref(s);
  }
  if (end) buf_add(&b, end->data, end->len);
  else buf_putc(&b, '\n');
  Value fl = args_get(a, a->npos, "flush");
  bool do_flush = !val_is_err(fl) && val_truthy(vm, fl) > 0;
  if (b.len) fwrite(b.p, 1, b.len, out);
  buf_free(&b);
  if (do_flush) fflush(out);
  return VAL_NONE;
}

static Value b_input(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "input", 0, 1) < 0) return VAL_ERR;
  if (a->npos == 1) {
    Value s = val_str(vm, a->pos[0]);
    if (val_is_err(s)) return s;
    fputs(as_str(s)->data, stdout);
    val_decref(s);
  }
  fflush(stdout);
  char *line = NULL;
  size_t cap = 0;
  ssize_t n;
  for (;;) {
    thread_allow_begin(vm);
    errno = 0;
    n = getline(&line, &cap, stdin);
    int err = errno;
    thread_allow_end(vm);
    if (n >= 0 || err != EINTR) break;
    clearerr(stdin);
    if (signal_pending_flag && signal_dispatch(vm) < 0) {
      free(line);
      return VAL_ERR;
    }
  }
  if (signal_pending_flag && signal_dispatch(vm) < 0) {  /* a signal can also cut a line short */
    free(line);
    return VAL_ERR;
  }
  if (n < 0) {
    free(line);
    return vm_raise(vm, EXC_EOFError, "EOF when reading a line");
  }
  while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) n--;
  Value r = str_new(line, (size_t)n);
  free(line);
  return r;
}

/* ---- numeric functions ---- */

static Value b_abs(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "abs", 1, 1) < 0) return VAL_ERR;
  Value x = a->pos[0];
  if (x.tag == V_INT || x.tag == V_BOOL) {
    if (x.u.i == INT64_MIN) return big_abs(x);
    return val_int(x.u.i < 0 ? -x.u.i : x.u.i);
  }
  if (val_is_obj(x, K_BIGINT)) return big_abs(x);
  if (x.tag == V_FLOAT) return val_float(fabs(x.u.d));
  if (val_is_obj(x, K_INSTANCE)) {
    Value m = class_lookup_cstr(((Instance *)x.u.o)->cls, "__abs__");
    if (!val_is_err(m)) return vm_call1(vm, m, x);
  }
  return vm_raise(vm, EXC_TypeError, "bad operand type for abs(): '%s'", val_type_name(vm, x));
}

static Value b_divmod(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "divmod", 2, 2) < 0) return VAL_ERR;
  Value q = val_binop(vm, B_FLOORDIV, a->pos[0], a->pos[1], false);
  if (val_is_err(q)) return q;
  Value r = val_binop(vm, B_MOD, a->pos[0], a->pos[1], false);
  if (val_is_err(r)) {
    val_decref(q);
    return r;
  }
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = q;
  as_tuple(t)->items[1] = r;
  return t;
}

static bool int_is_zero(Value v) { return (v.tag == V_INT || v.tag == V_BOOL) && v.u.i == 0; }

static int int_is_neg(VM *vm, Value v) {
  if (v.tag == V_INT || v.tag == V_BOOL) return v.u.i < 0;
  Value r = val_compare(vm, v, val_int(0), C_LT);
  if (val_is_err(r)) return -1;
  int t = r.u.i != 0;
  val_decref(r);
  return t;
}

/* a - q * b, consuming nothing */
static Value int_sub_mul(VM *vm, Value a, Value q, Value b) {
  Value p = val_binop(vm, B_MUL, q, b, false);
  if (val_is_err(p)) return VAL_ERR;
  Value r = val_binop(vm, B_SUB, a, p, false);
  val_decref(p);
  return r;
}

/* The inverse of b modulo m (m != 0): a new int with the sign of m, or VAL_ERR (ValueError when b has no inverse). */
static Value int_invmod(VM *vm, Value b, Value m) {
  int neg = int_is_neg(vm, m);
  if (neg < 0) return VAL_ERR;
  Value mabs = neg ? val_binop(vm, B_SUB, val_int(0), m, false) : val_incref(m);
  if (val_is_err(mabs)) return VAL_ERR;
  /* extended Euclid on (|m|, b mod |m|), tracking only the coefficient of b */
  Value r0 = mabs, r1 = val_binop(vm, B_MOD, b, mabs, false);
  Value t0 = val_int(0), t1 = val_int(1);
  Value result = VAL_ERR;
  while (!val_is_err(r1) && !int_is_zero(r1)) {
    Value q = val_binop(vm, B_FLOORDIV, r0, r1, false);
    Value r2 = val_is_err(q) ? VAL_ERR : int_sub_mul(vm, r0, q, r1);
    Value t2 = val_is_err(r2) ? VAL_ERR : int_sub_mul(vm, t0, q, t1);
    if (!val_is_err(q)) val_decref(q);
    val_decref(r0);
    val_decref(t0);
    r0 = r1;
    t0 = t1;
    r1 = r2;
    t1 = t2;
    if (val_is_err(t2)) break;
  }
  if (!val_is_err(r1)) {
    if (r0.tag == V_INT && r0.u.i == 1) {
      result = val_binop(vm, B_MOD, t0, m, false);  /* Python's % takes the sign of m */
    } else {
      vm_raise(vm, EXC_ValueError, "%s", "base is not invertible for the given modulus");
    }
  }
  val_decref(r0);
  val_decref(t0);
  if (!val_is_err(r1)) val_decref(r1);
  if (!val_is_err(t1)) val_decref(t1);
  return result;
}

static Value b_pow(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "pow", 2, 3) < 0) return VAL_ERR;
  if (a->npos == 2) return val_binop(vm, B_POW, a->pos[0], a->pos[1], false);
  Value b = a->pos[0], e = a->pos[1], m = a->pos[2];
  if (!val_is_intlike(b) || !val_is_intlike(e) || !val_is_intlike(m)) {
    return vm_raise(vm, EXC_TypeError, "pow() 3rd argument not allowed unless all arguments are integers");
  }
  if (int_is_zero(m)) return vm_raise(vm, EXC_ValueError, "pow() 3rd argument cannot be 0");
  int eneg = int_is_neg(vm, e);
  if (eneg < 0) return VAL_ERR;
  if (eneg) {  /* pow(b, -n, m) == pow(inverse of b, n, m) */
    Value inv = int_invmod(vm, b, m);
    if (val_is_err(inv)) return VAL_ERR;
    Value ne = val_binop(vm, B_SUB, val_int(0), e, false);
    if (val_is_err(ne)) {
      val_decref(inv);
      return VAL_ERR;
    }
    Value pos[3] = {inv, ne, m};
    CallArgs ca = {pos, 3, NULL, NULL, 0};
    Value r = b_pow(vm, &ca);
    val_decref(inv);
    val_decref(ne);
    return r;
  }
  if (val_is_obj(b, K_BIGINT) || val_is_obj(e, K_BIGINT) || val_is_obj(m, K_BIGINT) || m.u.i == INT64_MIN) return big_powmod(vm, b, e, m);
  i128 mod = m.u.i, result = 1 % mod, base = b.u.i % mod;
  if (base < 0) base += mod < 0 ? -mod : mod;
  int64_t exp = e.u.i;
  while (exp > 0) {
    if (exp & 1) result = (result * base) % mod;
    base = (base * base) % mod;
    exp >>= 1;
  }
  if (mod < 0 && result != 0) result += mod;
  return val_int((int64_t)result);
}

static Value b_round(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "round", 1, 2) < 0) return VAL_ERR;
  Value x = a->pos[0];
  bool has_nd = a->npos == 2 && a->pos[1].tag != V_NONE;
  int64_t nd = 0;
  if (has_nd && val_as_index(vm, a->pos[1], &nd) < 0) return VAL_ERR;
  if (x.tag == V_INT || x.tag == V_BOOL) {
    if (!has_nd || nd >= 0) return val_int(x.u.i);
    int64_t p = 1;
    for (int64_t i = 0; i < -nd && p < INT64_MAX / 10; i++) p *= 10;
    int64_t q = x.u.i / p, r = x.u.i % p;
    int64_t twice = (r < 0 ? -r : r) * 2;
    if (twice > p || (twice == p && (q & 1))) q += x.u.i < 0 ? -1 : 1;
    return val_int(q * p);
  }
  if (val_is_obj(x, K_BIGINT)) {
    if (!has_nd || nd >= 0) return val_incref(x);
    Value p = val_binop(vm, B_POW, val_int(10), val_int(-nd), false);
    Value q = val_binop(vm, B_FLOORDIV, x, p, false);
    Value qp = val_binop(vm, B_MUL, q, p, false);
    Value r = val_binop(vm, B_SUB, x, qp, false);
    Value twice = val_binop(vm, B_MUL, r, val_int(2), false);
    int c = big_cmp(twice, p);
    Value odd = val_binop(vm, B_BITAND, q, val_int(1), false);
    if (c > 0 || (c == 0 && odd.u.i == 1)) val_set(&q, val_binop(vm, B_ADD, q, val_int(1), false));
    Value out = val_binop(vm, B_MUL, q, p, false);
    val_decref(p);
    val_decref(qp);
    val_decref(r);
    val_decref(twice);
    val_decref(q);
    return out;
  }
  if (x.tag != V_FLOAT) {
    if (val_is_obj(x, K_INSTANCE)) {
      Value m = class_lookup_cstr(((Instance *)x.u.o)->cls, "__round__");
      if (!val_is_err(m)) return a->npos == 2 ? vm_call2(vm, m, x, a->pos[1]) : vm_call1(vm, m, x);
    }
    return vm_raise(vm, EXC_TypeError, "type %s doesn't define __round__ method", val_type_name(vm, x));
  }
  double d = x.u.d;
  if (!has_nd) {
    if (isnan(d)) return vm_raise(vm, EXC_ValueError, "cannot convert float NaN to integer");
    if (isinf(d)) return vm_raise(vm, EXC_OverflowError, "cannot convert float infinity to integer");
    double r = nearbyint(d);
    if (fabs(r) >= 9.2233720368547758e18) return big_from_double(r);
    return val_int((int64_t)r);
  }
  if (!isfinite(d)) return val_float(d);
  if (nd > 300) return val_float(d);
  if (nd >= 0) {
    char buf[400];
    snprintf(buf, sizeof buf, "%.*f", (int)nd, d);
    return val_float(strtod(buf, NULL));
  }
  double p = pow(10.0, (double)-nd);
  return val_float(nearbyint(d / p) * p);
}

static Value b_sum(VM *vm, const CallArgs *a) {
  static const char *const allowed[] = {"start"};
  if (check_kw(vm, a, "sum", allowed, 1) < 0) return VAL_ERR;
  if (a->npos < 1 || a->npos > 2) return vm_raise(vm, EXC_TypeError, "sum() takes at least 1 positional argument (%zu given)", a->npos);
  Value start = a->npos == 2 ? a->pos[1] : (a->nkw ? a->kwv[0] : val_int(0));
  if (val_is_str(start)) return vm_raise(vm, EXC_TypeError, "sum() can't sum strings [use ''.join(seq) instead]");
  Value it = val_iter(vm, a->pos[0]);
  if (val_is_err(it)) return it;
  Value acc = val_incref(start);
  double fsum = 0.0, comp = 0.0;
  bool fmode = false;
  for (;;) {
    Value x = val_next(vm, it);
    if (val_is_err(x)) break;
    /* floats are summed with Neumaier compensation, like CPython 3.12 */
    if (!fmode && acc.tag == V_FLOAT && (x.tag == V_FLOAT || x.tag == V_INT)) {
      fmode = true;
      fsum = acc.u.d;
      comp = 0.0;
    }
    if (fmode && x.tag == V_INT) {
      fsum += (double)x.u.i;  /* CPython compensates floats only */
      continue;
    }
    if (fmode && x.tag == V_FLOAT) {
      double d = x.u.d;
      double t = fsum + d;
      if (isfinite(t)) comp += fabs(fsum) >= fabs(d) ? (fsum - t) + d : (d - t) + fsum;
      fsum = t;
      val_decref(x);
      continue;
    }
    if (fmode) {
      val_set(&acc, val_float(isfinite(fsum) ? fsum + comp : fsum));
      fmode = false;
    }
    Value n = val_binop(vm, B_ADD, acc, x, false);
    val_decref(x);
    val_decref(acc);
    if (val_is_err(n)) {
      val_decref(it);
      return n;
    }
    acc = n;
  }
  val_decref(it);
  if (!val_is_err(vm->exc)) {
    val_decref(acc);
    return VAL_ERR;
  }
  if (fmode) {
    val_decref(acc);
    return val_float(isfinite(fsum) ? fsum + comp : fsum);
  }
  return acc;
}

static Value minmax(VM *vm, const CallArgs *a, const char *name, CmpOp better) {
  static const char *const allowed[] = {"key", "default"};
  if (check_kw(vm, a, name, allowed, 2) < 0) return VAL_ERR;
  Value key = args_get(a, a->npos, "key");
  Value deflt = args_get(a, a->npos, "default");
  bool use_key = !val_is_err(key) && key.tag != V_NONE;
  if (a->npos == 0) return vm_raise(vm, EXC_TypeError, "%s expected at least 1 argument, got 0", name);
  Value src;
  bool owned = false;
  if (a->npos == 1) {
    src = val_iter(vm, a->pos[0]);
    if (val_is_err(src)) return src;
    owned = true;
  } else {
    src = list_new(a->npos);
    for (size_t i = 0; i < a->npos; i++) list_append(as_list(src), val_incref(a->pos[i]));
    Value it = val_iter(vm, src);
    val_decref(src);
    src = it;
    owned = true;
  }
  Value best = VAL_ERR, best_key = VAL_ERR;
  for (;;) {
    Value x = val_next(vm, src);
    if (val_is_err(x)) break;
    Value k = use_key ? vm_call1(vm, key, x) : val_incref(x);
    if (val_is_err(k)) {
      val_decref(x);
      val_decref(best);
      val_decref(best_key);
      val_decref(src);
      return VAL_ERR;
    }
    if (val_is_err(best)) {
      best = x;
      best_key = k;
      continue;
    }
    Value r = val_compare(vm, k, best_key, better);
    int t = val_is_err(r) ? -1 : (r.tag == V_BOOL ? (int)r.u.i : val_truthy(vm, r));
    if (!val_is_err(r)) val_decref(r);
    if (t < 0) {
      val_decref(x);
      val_decref(k);
      val_decref(best);
      val_decref(best_key);
      val_decref(src);
      return VAL_ERR;
    }
    if (t) {
      val_decref(best);
      val_decref(best_key);
      best = x;
      best_key = k;
    } else {
      val_decref(x);
      val_decref(k);
    }
  }
  if (owned) val_decref(src);
  val_decref(best_key);
  if (!val_is_err(vm->exc)) {
    val_decref(best);
    return VAL_ERR;
  }
  if (val_is_err(best)) {
    if (!val_is_err(deflt)) return val_incref(deflt);
    return vm_raise(vm, EXC_ValueError, "%s() iterable argument is empty", name);
  }
  return best;
}

static Value b_min(VM *vm, const CallArgs *a) { return minmax(vm, a, "min", C_LT); }
static Value b_max(VM *vm, const CallArgs *a) { return minmax(vm, a, "max", C_GT); }

static Value b_any_all(VM *vm, const CallArgs *a, bool all) {
  if (args_count(vm, a, all ? "all" : "any", 1, 1) < 0) return VAL_ERR;
  Value it = val_iter(vm, a->pos[0]);
  if (val_is_err(it)) return it;
  bool result = all;
  for (;;) {
    Value x = val_next(vm, it);
    if (val_is_err(x)) break;
    int t = val_truthy(vm, x);
    val_decref(x);
    if (t < 0) {
      val_decref(it);
      return VAL_ERR;
    }
    if ((t != 0) != all) {
      result = !all;
      break;
    }
  }
  val_decref(it);
  if (!val_is_err(vm->exc)) return VAL_ERR;
  return val_bool(result);
}

static Value b_any(VM *vm, const CallArgs *a) { return b_any_all(vm, a, false); }
static Value b_all(VM *vm, const CallArgs *a) { return b_any_all(vm, a, true); }

/* ---- conversion ---- */

static Value b_hex(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "hex", 1, 1) < 0) return VAL_ERR;
  if (val_is_obj(a->pos[0], K_BIGINT)) return big_to_str(a->pos[0], 16, "0x", false);
  int64_t v;
  if (val_as_index(vm, a->pos[0], &v) < 0) return VAL_ERR;
  return int_to_base(vm, v, 16, "0x", false);
}
static Value b_bin(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "bin", 1, 1) < 0) return VAL_ERR;
  if (val_is_obj(a->pos[0], K_BIGINT)) return big_to_str(a->pos[0], 2, "0b", false);
  int64_t v;
  if (val_as_index(vm, a->pos[0], &v) < 0) return VAL_ERR;
  return int_to_base(vm, v, 2, "0b", false);
}
static Value b_oct(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "oct", 1, 1) < 0) return VAL_ERR;
  if (val_is_obj(a->pos[0], K_BIGINT)) return big_to_str(a->pos[0], 8, "0o", false);
  int64_t v;
  if (val_as_index(vm, a->pos[0], &v) < 0) return VAL_ERR;
  return int_to_base(vm, v, 8, "0o", false);
}

static Value b_chr(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "chr", 1, 1) < 0) return VAL_ERR;
  int64_t v;
  if (val_as_index(vm, a->pos[0], &v) < 0) return VAL_ERR;
  if (v < 0 || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return vm_raise(vm, EXC_ValueError, "chr() arg not in range(0x110000)");
  char enc[4];
  int n = u8_encode((uint32_t)v, enc);
  return str_new(enc, (size_t)n);
}

static Value b_ord(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "ord", 1, 1) < 0) return VAL_ERR;
  if (!val_is_str(a->pos[0])) return vm_raise(vm, EXC_TypeError, "ord() expected string of length 1, but %s found", val_type_name(vm, a->pos[0]));
  Str *s = as_str(a->pos[0]);
  if (s->nchars != 1) return vm_raise(vm, EXC_TypeError, "ord() expected a character, but string of length %zu found", s->nchars);
  size_t i = 0;
  return val_int(u8_decode(s->data, s->len, &i));
}

static Value b_ascii(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "ascii", 1, 1) < 0) return VAL_ERR;
  return val_ascii(vm, a->pos[0]);
}

static Value b_repr(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "repr", 1, 1) < 0) return VAL_ERR;
  return val_repr(vm, a->pos[0]);
}

static Value b_format(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "format", 1, 2) < 0) return VAL_ERR;
  Str *spec = NULL;
  if (a->npos == 2 && !(spec = arg_str(vm, a->pos[1], "format() argument 2"))) return VAL_ERR;
  return val_format(vm, a->pos[0], spec);
}

static Value b_len(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "len", 1, 1) < 0) return VAL_ERR;
  int64_t n = val_len(vm, a->pos[0]);
  return n < 0 ? VAL_ERR : val_int(n);
}

static Value b_id(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "id", 1, 1) < 0) return VAL_ERR;
  Value v = a->pos[0];
  if (v.tag == V_OBJ) return val_int((int64_t)(uintptr_t)v.u.o);
  return val_int(v.tag == V_NONE ? 1 : (v.tag == V_BOOL ? 2 + v.u.i : (v.tag == V_INT ? v.u.i * 2 + 1000003 : 7)));
}

static Value b_hash(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "hash", 1, 1) < 0) return VAL_ERR;
  int64_t h;
  if (val_hash(vm, a->pos[0], &h) < 0) return VAL_ERR;
  return val_int(h);
}

/* ---- types and attributes ---- */

/* The class whose `hook` (__instancecheck__ / __subclasscheck__) decides for `cls`: a metaclass for a class, the
 * class of an object such as a union (int | str) or a typing alias. */
static Class *check_hook_owner(Value cls) {
  if (val_is_obj(cls, K_CLASS)) return ((Class *)cls.u.o)->meta;
  if (val_is_obj(cls, K_INSTANCE)) return ((Instance *)cls.u.o)->cls;
  return NULL;
}

static int class_check(VM *vm, Value cls, const char *fname, const char *hook) {
  if (val_is_obj(cls, K_CLASS)) return 0;
  if (val_is_obj(cls, K_TUPLE)) {
    for (size_t i = 0; i < as_tuple(cls)->n; i++) {
      if (!vm_enter_recursive(vm, "")) return -1;
      int rc = class_check(vm, as_tuple(cls)->items[i], fname, hook);
      vm_leave_recursive(vm);
      if (rc < 0) return -1;
    }
    return 0;
  }
  if (val_is_obj(cls, K_INSTANCE) && val_is_obj(class_lookup_cstr(check_hook_owner(cls), hook), K_FUNC)) return 0;
  vm_raise(vm, EXC_TypeError, "%s() arg 2 must be a type, a tuple of types, or a union", fname);
  return -1;
}

/* isinstance()/issubclass() with a metaclass that defines __instancecheck__ / __subclasscheck__ (abc, typing protocols). */
static int meta_check(VM *vm, Value cls, const char *hook, Value arg, bool *handled) {
  *handled = false;
  Class *m = check_hook_owner(cls);
  if (!m) return 0;
  Value h = class_lookup_cstr(m, hook);
  if (!val_is_obj(h, K_FUNC)) return 0;
  *handled = true;
  Value r = vm_call2(vm, h, cls, arg);
  if (val_is_err(r)) return -1;
  int t = val_truthy(vm, r);
  val_decref(r);
  return t;
}

static int isinstance_of(VM *vm, Value x, Value cls) {
  if (val_is_obj(cls, K_TUPLE)) {
    for (size_t i = 0; i < as_tuple(cls)->n; i++) {
      if (!vm_enter_recursive(vm, "")) return -1;
      int r = isinstance_of(vm, x, as_tuple(cls)->items[i]);
      vm_leave_recursive(vm);
      if (r != 0) return r;
    }
    return 0;
  }
  if (val_is_obj(cls, K_CLASS) && (Class *)cls.u.o == vm->range_class && val_is_obj(x, K_INSTANCE)) {
    /* the Cpy2 class that stands in for range() beyond 64 bits */
    const Class *k = ((const Instance *)x.u.o)->cls;
    Value module = dict_get_cstr(k->dict, "__module__");
    if (val_is_str(module) && strcmp(as_str(module)->data, "_bigrange") == 0) return 1;
  }
  bool handled;
  int r = meta_check(vm, cls, "__instancecheck__", x, &handled);
  if (handled) return r;
  return val_isinstance(vm, x, (Class *)cls.u.o);
}

static Value b_isinstance(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "isinstance", 2, 2) < 0 || class_check(vm, a->pos[1], "isinstance", "__instancecheck__") < 0) return VAL_ERR;
  int r = isinstance_of(vm, a->pos[0], a->pos[1]);
  return r < 0 ? VAL_ERR : val_bool(r);
}

static int issubclass_of(VM *vm, Value c, Value cls) {
  if (val_is_obj(cls, K_TUPLE)) {
    for (size_t i = 0; i < as_tuple(cls)->n; i++) {
      if (!vm_enter_recursive(vm, "")) return -1;
      int r = issubclass_of(vm, c, as_tuple(cls)->items[i]);
      vm_leave_recursive(vm);
      if (r != 0) return r;
    }
    return 0;
  }
  bool handled;
  int r = meta_check(vm, cls, "__subclasscheck__", c, &handled);
  if (handled) return r;
  return class_is_subclass((Class *)c.u.o, (Class *)cls.u.o);
}

static Value b_issubclass(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "issubclass", 2, 2) < 0) return VAL_ERR;
  if (!val_is_obj(a->pos[0], K_CLASS)) return vm_raise(vm, EXC_TypeError, "issubclass() arg 1 must be a class");
  if (class_check(vm, a->pos[1], "issubclass", "__subclasscheck__") < 0) return VAL_ERR;
  int r = issubclass_of(vm, a->pos[0], a->pos[1]);
  return r < 0 ? VAL_ERR : val_bool(r);
}

/* Adds the string keys of d to the set-like dict names. */
static int dir_collect(VM *vm, Dict *names, Dict *d) {
  for (size_t i = 0; i < d->nentries; i++) {
    Value k = d->entries[i].key;
    if (val_is_err(k) || !val_is_str(k)) continue;
    if (dict_set(vm, names, k, VAL_NONE) < 0) return -1;
  }
  return 0;
}

/* dir(obj): the attribute names of an instance, class (with its bases) or module, sorted; a user __dir__ wins.
 * Without an argument, the names of the calling scope. */
static Value b_dir(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "dir", 0, 1) < 0) return VAL_ERR;
  Value names = dict_new();
  Dict *nd = (Dict *)names.u.o;
  int rc = 0;
  if (a->npos == 0) {
    if (!vm->frame || !vm->frame->globals) {
      val_decref(names);
      return vm_raise(vm, EXC_RuntimeError, "dir(): no active frame%s", "");
    }
    Frame *f = vm->frame;
    if (f->locals) {  /* module or class body */
      rc = dir_collect(vm, nd, f->locals);
    } else {  /* function: the bound local, cell and free variables */
      size_t nvar = f->code->varnames->n, ncell = f->code->cellnames->n, nfree = f->code->freenames->n;
      for (size_t i = 0; i < nvar + ncell + nfree && rc == 0; i++) {
        Value v = f->slots[i];
        if (i >= nvar && val_is_obj(v, K_CELL)) v = ((Cell *)v.u.o)->value;
        if (val_is_err(v)) continue;
        Value name = i < nvar ? f->code->varnames->items[i]
                              : i < nvar + ncell ? f->code->cellnames->items[i - nvar] : f->code->freenames->items[i - nvar - ncell];
        rc = dict_set(vm, nd, name, VAL_NONE);
      }
    }
  } else {
    Value x = a->pos[0];
    if (val_is_obj(x, K_INSTANCE)) {
      Value m = class_lookup_cstr(((Instance *)x.u.o)->cls, "__dir__");
      if (!val_is_err(m)) {
        val_decref(names);
        Value r = vm_call1(vm, m, x);
        if (val_is_err(r)) return r;
        Value l = list_new(0);
        Value it = val_iter(vm, r);
        val_decref(r);
        if (val_is_err(it)) {
          val_decref(l);
          return VAL_ERR;
        }
        for (Value v = val_next(vm, it); !val_is_err(v); v = val_next(vm, it)) list_append(as_list(l), v);
        val_decref(it);
        if (!val_is_err(vm->exc)) {
          val_decref(l);
          return VAL_ERR;
        }
        if (list_sort(vm, as_list(l), VAL_NONE, false) < 0) {
          val_decref(l);
          return VAL_ERR;
        }
        return l;
      }
      if (((Instance *)x.u.o)->dict) rc = dir_collect(vm, nd, ((Instance *)x.u.o)->dict);
    } else if (val_is_obj(x, K_MODULE)) {
      rc = dir_collect(vm, nd, ((ModuleObj *)x.u.o)->dict);
    }
    if (rc == 0) {
      Class *c = val_is_obj(x, K_CLASS) ? (Class *)x.u.o : class_of(vm, x);
      for (size_t i = 0; rc == 0 && c && i < c->nmro; i++) rc = dir_collect(vm, nd, c->mro[i]->dict);
    }
  }
  if (rc < 0) {
    val_decref(names);
    return VAL_ERR;
  }
  Value l = list_new(nd->used);
  for (size_t i = 0; i < nd->nentries; i++)
    if (!val_is_err(nd->entries[i].key)) list_append(as_list(l), val_incref(nd->entries[i].key));
  val_decref(names);
  if (list_sort(vm, as_list(l), VAL_NONE, false) < 0) {
    val_decref(l);
    return VAL_ERR;
  }
  return l;
}

static Value call_dunder0(VM *vm, Value x, const char *name) {
  Value key = str_from_cstr(name);
  Value m = val_getattr(vm, x, as_str(key));
  val_decref(key);
  if (val_is_err(m)) return VAL_ERR;
  Value r = vm_call(vm, m, NULL, 0, NULL, NULL, 0);
  val_decref(m);
  return r;
}

static Value b_aiter(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "aiter", 1, 1) < 0) return VAL_ERR;
  return call_dunder0(vm, a->pos[0], "__aiter__");
}

static Value b_anext(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "anext", 1, 1) < 0) return VAL_ERR;
  return call_dunder0(vm, a->pos[0], "__anext__");
}

static Value b_vars(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "vars", 1, 1) < 0) return VAL_ERR;
  Value key = str_from_cstr("__dict__");
  Value r = val_getattr(vm, a->pos[0], as_str(key));
  val_decref(key);
  if (val_is_err(r)) {
    vm_clear_error(vm);
    return vm_raise(vm, EXC_TypeError, "vars() argument must have __dict__ attribute%s", "");
  }
  return r;
}

static Value b_callable(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "callable", 1, 1) < 0) return VAL_ERR;
  Value x = a->pos[0];
  if (x.tag != V_OBJ) return val_bool(false);
  switch (x.u.o->kind) {
    case K_FUNC: case K_BUILTIN: case K_BOUND: case K_CLASS: return val_bool(true);
    case K_INSTANCE: return val_bool(!val_is_err(class_lookup(((Instance *)x.u.o)->cls, vm->names[N_call])));
    default: return val_bool(false);
  }
}

/* __import__(name, globals=None, locals=None, fromlist=(), level=0) */
static Value b_import(VM *vm, const CallArgs *a) {
  static const char *const pnames[5] = {"name", "globals", "locals", "fromlist", "level"};
  Value arg[5] = {VAL_ERR, VAL_NONE, VAL_NONE, VAL_NONE, val_int(0)};
  if (a->npos > 5) return vm_raise(vm, EXC_TypeError, "__import__() takes at most 5 arguments (%zu given)", a->npos);
  for (size_t i = 0; i < a->npos; i++) arg[i] = a->pos[i];
  for (size_t k = 0; k < a->nkw; k++) {
    size_t i = 0;
    while (i < 5 && strcmp(a->kwn[k]->data, pnames[i]) != 0) i++;
    if (i == 5) return vm_raise(vm, EXC_TypeError, "__import__() got an unexpected keyword argument '%s'", a->kwn[k]->data);
    if (i < a->npos) return vm_raise(vm, EXC_TypeError, "argument for __import__() given by name ('%s') and position (%zu)", pnames[i], i + 1);
    arg[i] = a->kwv[k];
  }
  if (val_is_err(arg[0])) return vm_raise(vm, EXC_TypeError, "__import__() missing required argument 'name' (pos 1)%s", "");
  if (!val_is_str(arg[0])) return vm_raise(vm, EXC_TypeError, "__import__() argument 1 must be str, not %s", val_type_name(vm, arg[0]));
  int64_t level;
  if (val_as_index(vm, arg[4], &level) < 0) return VAL_ERR;
  if (level < 0) return vm_raise(vm, EXC_ValueError, "level must be >= 0%s", "");
  if (level == 0 && as_str(arg[0])->len == 0) return vm_raise(vm, EXC_ValueError, "Empty module name%s", "");
  return import_name(vm, as_str(arg[0])->data, level, arg[3], val_is_obj(arg[1], K_DICT) ? as_dict(arg[1]) : NULL);
}

static Value b_getattr(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "getattr", 2, 3) < 0) return VAL_ERR;
  Str *name = attr_name_arg(vm, a->pos[1]);
  if (!name) return VAL_ERR;
  Value r = val_getattr(vm, a->pos[0], name);
  if (val_is_err(r) && a->npos == 3 && !val_is_err(vm->exc) &&
      vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_AttributeError]))) {
    vm_clear_error(vm);
    return val_incref(a->pos[2]);
  }
  return r;
}

static Value b_hasattr(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "hasattr", 2, 2) < 0) return VAL_ERR;
  Str *name = attr_name_arg(vm, a->pos[1]);
  if (!name) return VAL_ERR;
  Value r = val_getattr(vm, a->pos[0], name);
  if (!val_is_err(r)) {
    val_decref(r);
    return val_bool(true);
  }
  if (vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_AttributeError]))) {
    vm_clear_error(vm);
    return val_bool(false);
  }
  return VAL_ERR;
}

static Value b_setattr(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "setattr", 3, 3) < 0) return VAL_ERR;
  Str *name = attr_name_arg(vm, a->pos[1]);
  if (!name) return VAL_ERR;
  return val_setattr(vm, a->pos[0], name, a->pos[2]) < 0 ? VAL_ERR : VAL_NONE;
}

static Value b_delattr(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "delattr", 2, 2) < 0) return VAL_ERR;
  Str *name = attr_name_arg(vm, a->pos[1]);
  if (!name) return VAL_ERR;
  return val_delattr(vm, a->pos[0], name) < 0 ? VAL_ERR : VAL_NONE;
}

/* ---- iteration ---- */

/* iter(callable, sentinel): calls callable() until it returns the sentinel. */
static Value call_iter_next(VM *vm, Iter *it) {
  if (it->pos) return VAL_ERR;
  Value v = vm_call0(vm, it->src);
  if (val_is_err(v)) return v;
  int eq = val_eq(vm, v, it->aux);
  if (eq < 0) {
    val_decref(v);
    return VAL_ERR;
  }
  if (eq) {
    val_decref(v);
    it->pos = 1;
    return VAL_ERR;
  }
  return v;
}

static Value b_iter(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "iter", 1, 2) < 0) return VAL_ERR;
  if (a->npos == 2) {
    {
      Value cb = b_callable(vm, &(CallArgs){a->pos, 1, NULL, NULL, 0});
      if (!cb.u.i) return vm_raise(vm, EXC_TypeError, "iter(v, w): v must be callable");
    }
    Value it = iter_new(call_iter_next, a->pos[0], a->pos[1]);
    ((Iter *)it.u.o)->pos = 0;
    return it;
  }
  return val_iter(vm, a->pos[0]);
}

static Value b_next(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "next", 1, 2) < 0) return VAL_ERR;
  Value r = val_next(vm, a->pos[0]);
  if (!val_is_err(r)) return r;
  if (!val_is_err(vm->exc)) return VAL_ERR;
  if (a->npos == 2) return val_incref(a->pos[1]);
  return vm_raise_stop_iteration(vm);
}

static Value enumerate_next(VM *vm, Iter *it) {
  Value x = val_next(vm, it->src);
  if (val_is_err(x)) return x;
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = val_int(it->pos++);
  as_tuple(t)->items[1] = x;
  return t;
}

static Value b_enumerate(VM *vm, const CallArgs *a) {
  static const char *const allowed[] = {"start"};
  if (check_kw(vm, a, "enumerate", allowed, 1) < 0) return VAL_ERR;
  if (a->npos < 1 || a->npos > 2) return vm_raise(vm, EXC_TypeError, "enumerate() takes 1 or 2 positional arguments");
  int64_t start = 0;
  Value sv = args_get(a, 1, "start");
  if (!val_is_err(sv) && val_as_index(vm, sv, &start) < 0) return VAL_ERR;
  Value src = val_iter(vm, a->pos[0]);
  if (val_is_err(src)) return src;
  Value it = iter_new(enumerate_next, src, VAL_NONE);
  val_decref(src);
  ((Iter *)it.u.o)->pos = start;
  return it;
}

/* Source i ran out under strict=True: every other source must be exhausted too. */
static Value zip_strict_end(VM *vm, List *its, size_t i) {
  size_t k = i;
  const char *what = "shorter";
  if (i == 0) {
    for (k = 1; k < its->n; k++) {
      Value x = val_next(vm, its->items[k]);
      if (!val_is_err(x)) {
        val_decref(x);
        what = "longer";
        break;
      }
      if (val_is_err(vm->exc)) continue;  /* exhausted, nothing raised */
      return VAL_ERR;
    }
    if (k == its->n) return VAL_ERR;
  }
  if (k == 1) return vm_raise(vm, EXC_ValueError, "zip() argument 2 is %s than argument 1", what);
  return vm_raise(vm, EXC_ValueError, "zip() argument %d is %s than arguments 1-%d", (int)k + 1, what, (int)k);
}

static Value zip_next(VM *vm, Iter *it) {
  List *its = as_list(it->aux);
  if (its->n == 0) return VAL_ERR;
  Value t = tuple_new(its->n);
  for (size_t i = 0; i < its->n; i++) {
    Value x = val_next(vm, its->items[i]);
    if (val_is_err(x)) {
      val_decref(t);
      if (it->stop && val_is_err(vm->exc)) return zip_strict_end(vm, its, i);
      return x;
    }
    as_tuple(t)->items[i] = x;
  }
  return t;
}

static Value b_zip(VM *vm, const CallArgs *a) {
  static const char *const allowed[] = {"strict"};
  if (check_kw(vm, a, "zip", allowed, 1) < 0) return VAL_ERR;
  int strict = 0;
  if (a->nkw) {
    strict = val_truthy(vm, a->kwv[0]);
    if (strict < 0) return VAL_ERR;
  }
  Value its = list_new(a->npos);
  for (size_t i = 0; i < a->npos; i++) {
    Value it = val_iter(vm, a->pos[i]);
    if (val_is_err(it)) {
      val_decref(its);
      return it;
    }
    list_append(as_list(its), it);
  }
  Value r = iter_new(zip_next, VAL_NONE, its);
  ((Iter *)r.u.o)->stop = strict;
  val_decref(its);
  return r;
}

static Value map_next(VM *vm, Iter *it) {
  List *its = as_list(it->aux);
  Value small[8];
  size_t n = its->n;
  Value *argv = n <= 8 ? small : xmalloc(n * sizeof *argv);
  for (size_t i = 0; i < n; i++) {
    argv[i] = val_next(vm, its->items[i]);
    if (val_is_err(argv[i])) {
      for (size_t k = 0; k < i; k++) val_decref(argv[k]);
      if (argv != small) free(argv);
      return VAL_ERR;
    }
  }
  Value r = vm_call(vm, it->src, argv, n, NULL, NULL, 0);
  for (size_t i = 0; i < n; i++) val_decref(argv[i]);
  if (argv != small) free(argv);
  return r;
}

static Value b_map(VM *vm, const CallArgs *a) {
  if (a->npos < 2) return vm_raise(vm, EXC_TypeError, "map() must have at least two arguments.");
  Value its = list_new(a->npos);
  for (size_t i = 1; i < a->npos; i++) {
    Value it = val_iter(vm, a->pos[i]);
    if (val_is_err(it)) {
      val_decref(its);
      return it;
    }
    list_append(as_list(its), it);
  }
  Value r = iter_new(map_next, a->pos[0], its);
  val_decref(its);
  return r;
}

static Value filter_next(VM *vm, Iter *it) {
  for (;;) {
    Value x = val_next(vm, it->src);
    if (val_is_err(x)) return x;
    int t;
    if (it->aux.tag == V_NONE) {
      t = val_truthy(vm, x);
    } else {
      Value r = vm_call1(vm, it->aux, x);
      if (val_is_err(r)) {
        val_decref(x);
        return r;
      }
      t = val_truthy(vm, r);
      val_decref(r);
    }
    if (t < 0) {
      val_decref(x);
      return VAL_ERR;
    }
    if (t) return x;
    val_decref(x);
  }
}

static Value b_filter(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "filter", 2, 2) < 0) return VAL_ERR;
  Value src = val_iter(vm, a->pos[1]);
  if (val_is_err(src)) return src;
  Value r = iter_new(filter_next, src, a->pos[0]);
  val_decref(src);
  return r;
}

static Value b_reversed(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "reversed", 1, 1) < 0) return VAL_ERR;
  Value l = list_from_iterable(vm, a->pos[0]);
  if (val_is_err(l)) return l;
  List *x = as_list(l);
  for (size_t i = 0; i < x->n / 2; i++) {
    Value t = x->items[i];
    x->items[i] = x->items[x->n - 1 - i];
    x->items[x->n - 1 - i] = t;
  }
  Value it = val_iter(vm, l);
  val_decref(l);
  return it;
}

static Value b_sorted(VM *vm, const CallArgs *a) {
  static const char *const allowed[] = {"key", "reverse"};
  if (check_kw(vm, a, "sorted", allowed, 2) < 0) return VAL_ERR;
  if (a->npos != 1) return vm_raise(vm, EXC_TypeError, "sorted expected 1 argument, got %zu", a->npos);
  Value l = list_from_iterable(vm, a->pos[0]);
  if (val_is_err(l)) return l;
  Value key = args_get(a, a->npos, "key");
  Value rev = args_get(a, a->npos, "reverse");
  bool reverse = !val_is_err(rev) && val_truthy(vm, rev) > 0;
  if (list_sort(vm, as_list(l), key, reverse) < 0) {
    val_decref(l);
    return VAL_ERR;
  }
  return l;
}

static Value b_exit(VM *vm, const CallArgs *a) {
  Value args = tuple_new(a->npos > 0 ? 1 : 0);
  if (a->npos > 0) as_tuple(args)->items[0] = val_incref(a->pos[0]);
  Value exc = exc_new(vm, vm->exc_class[EXC_SystemExit], args);
  val_decref(args);
  if (val_is_obj(exc, K_INSTANCE)) {  /* exc_new skips __init__, so set SystemExit.code here */
    Value key = str_from_cstr("code");
    dict_set_str(((Instance *)exc.u.o)->dict, as_str(key), a->npos > 0 ? a->pos[0] : VAL_NONE);
    val_decref(key);
  }
  tb_unwind_reset(vm);
  val_set(&vm->exc, exc);
  return VAL_ERR;
}

/* ---- setup ---- */

static void define(VM *vm, const char *name, NativeFn fn) {
  Value key = str_from_cstr(name);
  Value b = builtin_new(name, fn);
  dict_set_str(vm->builtins, as_str(key), b);
  val_decref(key);
  val_decref(b);
}

void builtins_funcs_init(VM *vm) {
  static const MethodDef funcs[] = {
      {"print", b_print}, {"globals", b_globals},       {"input", b_input},     {"abs", b_abs},         {"divmod", b_divmod},
      {"pow", b_pow},           {"round", b_round},     {"sum", b_sum},         {"min", b_min},
      {"max", b_max},           {"any", b_any},         {"all", b_all},         {"hex", b_hex},
      {"bin", b_bin},           {"oct", b_oct},         {"chr", b_chr},         {"ord", b_ord},
      {"repr", b_repr},         {"ascii", b_ascii},      {"format", b_format},   {"len", b_len},
      {"id", b_id},             {"hash", b_hash},       {"isinstance", b_isinstance}, {"issubclass", b_issubclass},
      {"callable", b_callable}, {"vars", b_vars}, {"getattr", b_getattr}, {"__import__", b_import}, {"hasattr", b_hasattr}, {"setattr", b_setattr},
      {"delattr", b_delattr},   {"iter", b_iter},       {"next", b_next},       {"enumerate", b_enumerate},
      {"open", builtin_open}, {"zip", b_zip},           {"map", b_map},         {"filter", b_filter},   {"reversed", b_reversed},
      {"sorted", b_sorted},     {"dir", b_dir},         {"aiter", b_aiter},     {"anext", b_anext},     {"exit", b_exit},       {"quit", b_exit},
  };
  for (size_t i = 0; i < sizeof funcs / sizeof *funcs; i++) define(vm, funcs[i].name, funcs[i].fn);
  define(vm, "__build_class__", builtin_build_class);
}

void types_init(VM *vm) {
  types_object_init(vm);
  tb_init(vm);
  types_str_init(vm);
  types_seq_init(vm);
  types_num_init(vm);
  types_gen_init(vm);
  types_io_init(vm);
  types_bytes_init(vm);
  types_descr_init(vm);
  types_generic_dunders_init(vm);
}

void builtins_init(VM *vm) {
  builtins_funcs_init(vm);
  /* historical aliases of OSError */
  Value os = val_obj(vm->exc_class[EXC_OSError]);
  Value n1 = str_from_cstr("IOError"), n2 = str_from_cstr("EnvironmentError");
  dict_set_str(vm->builtins, as_str(n1), os);
  dict_set_str(vm->builtins, as_str(n2), os);
  val_decref(n1);
  val_decref(n2);
}

/* `import builtins`: a module view of the builtin namespace (a snapshot taken at first import). */
Value mod_builtins_init(VM *vm) {
  Value m = mod_create(vm, "builtins");
  for (size_t i = 0; i < vm->builtins->nentries; i++) {
    const DictEntry *e = &vm->builtins->entries[i];
    if (val_is_err(e->key) || !val_is_obj(e->key, K_STR)) continue;
    mod_set(vm, m, as_str(e->key)->data, val_incref(e->value));
  }
  return m;
}
