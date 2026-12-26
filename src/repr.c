/* repr.c - repr() and str() of the built-in types. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unicode.h"
#include "types.h"
#include "bigint.h"
#include "buf.h"
#include "vm.h"

/* ---- floats ---- */

/* Shortest decimal string that round-trips, formatted like Python's repr(float). */
Value float_repr(double d) {
  char buf[64];
  if (isnan(d)) return str_from_cstr("nan");
  if (isinf(d)) return str_from_cstr(d < 0 ? "-inf" : "inf");
  if (d == 0) return str_from_cstr(signbit(d) ? "-0.0" : "0.0");
  int prec = 1;
  for (; prec <= 17; prec++) {
    snprintf(buf, sizeof buf, "%.*e", prec - 1, d);
    if (strtod(buf, NULL) == d) break;
    /* the correctly rounded digits may miss while a neighbouring digit string still round-trips
     * (shortest repr, as in CPython): try last digit +1 and -1 */
    {
      char *e = strchr(buf, 'e');
      int ex = atoi(e + 1);
      unsigned long long m = 0;
      for (const char *q = buf; q < e; q++) {
        if (*q >= '0' && *q <= '9') m = m * 10 + (unsigned long long)(*q - '0');
      }
      bool neg = d < 0;
      bool found = false;
      for (int k = 0; k < 2 && !found; k++) {
        unsigned long long mm = k == 0 ? m + 1 : m - 1;
        char cand[64];
        snprintf(cand, sizeof cand, "%llue%d", mm, ex - (prec - 1));
        double v = strtod(cand, NULL);
        if (neg ? -v == d : v == d) {
          /* keep the digit count: rewrite mm as d.ddd e ex (mm may have carried to prec+1 digits) */
          char ds[32];
          snprintf(ds, sizeof ds, "%llu", mm);
          size_t len = strlen(ds);
          int ex2 = ex + (int)len - prec;
          size_t pos = 0;
          if (neg) buf[pos++] = '-';
          buf[pos++] = ds[0];
          if (len > 1) buf[pos++] = '.';
          for (size_t i = 1; i < len; i++) buf[pos++] = ds[i];
          snprintf(buf + pos, sizeof buf - pos, "e%d", ex2);
          found = true;
        }
      }
      if (found) break;
    }
  }
  /* buf is d.ddddde[+-]XX; split into digits and exponent */
  char digits[32];
  size_t nd = 0;
  const char *p = buf;
  bool neg = false;
  if (*p == '-') {
    neg = true;
    p++;
  }
  for (; *p && *p != 'e'; p++) {
    if (*p != '.') digits[nd++] = *p;
  }
  digits[nd] = '\0';
  int exp10 = atoi(p + 1);
  while (nd > 1 && digits[nd - 1] == '0') digits[--nd] = '\0';
  Buf out = {0};
  if (neg) buf_cstr(&out, "-");
  if (exp10 >= -4 && exp10 < 16) {
    if (exp10 < 0) {
      buf_cstr(&out, "0.");
      for (int i = 0; i < -exp10 - 1; i++) buf_cstr(&out, "0");
      buf_cstr(&out, digits);
    } else if ((int)nd <= exp10 + 1) {
      buf_cstr(&out, digits);
      for (int i = 0; i < exp10 + 1 - (int)nd; i++) buf_cstr(&out, "0");
      buf_cstr(&out, ".0");
    } else {
      buf_add(&out, digits, (size_t)exp10 + 1);
      buf_cstr(&out, ".");
      buf_cstr(&out, digits + exp10 + 1);
    }
  } else {
    buf_add(&out, digits, 1);
    if (nd > 1) {
      buf_cstr(&out, ".");
      buf_cstr(&out, digits + 1);
    }
    char e[16];
    snprintf(e, sizeof e, "e%c%02d", exp10 < 0 ? '-' : '+', abs(exp10));
    buf_cstr(&out, e);
  }
  return buf_to_str(&out);
}

/* ---- strings ---- */

static void escape_cp(Buf *b, uint32_t cp) {
  char tmp[16];
  if (cp <= 0xFF) snprintf(tmp, sizeof tmp, "\\x%02x", (unsigned)cp);
  else if (cp <= 0xFFFF) snprintf(tmp, sizeof tmp, "\\u%04x", (unsigned)cp);
  else snprintf(tmp, sizeof tmp, "\\U%08x", (unsigned)cp);
  buf_cstr(b, tmp);
}

Value val_ascii(VM *vm, Value v) {
  Value r = val_repr(vm, v);
  if (val_is_err(r)) return r;
  const Str *s = as_str(r);
  Buf b = {0};
  for (size_t i = 0; i < s->len;) {
    if (!buf_room(vm, &b, 16)) {
      buf_free(&b);
      val_decref(r);
      return VAL_ERR;
    }
    size_t start = i;
    uint32_t cp = u8_decode(s->data, s->len, &i);
    if (cp < 0x80) buf_add(&b, s->data + start, 1);
    else escape_cp(&b, cp);
  }
  val_decref(r);
  return buf_to_str(&b);
}

static void repr_str_into(Buf *b, const Str *s) {
  bool has_single = memchr(s->data, '\'', s->len) != NULL;
  bool has_double = memchr(s->data, '"', s->len) != NULL;
  char quote = (has_single && !has_double) ? '"' : '\'';
  buf_add(b, &quote, 1);
  for (size_t i = 0; i < s->len; i++) {
    unsigned char c = (unsigned char)s->data[i];
    char tmp[8];
    if (c == (unsigned char)quote || c == '\\') {
      tmp[0] = '\\';
      tmp[1] = (char)c;
      buf_add(b, tmp, 2);
    } else if (c == '\n') {
      buf_cstr(b, "\\n");
    } else if (c == '\r') {
      buf_cstr(b, "\\r");
    } else if (c == '\t') {
      buf_cstr(b, "\\t");
    } else if (c < 0x20 || c == 0x7f) {
      snprintf(tmp, sizeof tmp, "\\x%02x", c);
      buf_cstr(b, tmp);
    } else if (c >= 0x80) {
      size_t next = i;
      uint32_t cp = u8_decode(s->data, s->len, &next);
      if (cp_is_printable(cp)) buf_add(b, s->data + i, next - i);
      else escape_cp(b, cp);
      i = next - 1;
    } else {
      buf_add(b, (const char *)&c, 1);
    }
  }
  buf_add(b, &quote, 1);
}

/* ---- generic repr ---- */

static Value repr_items(VM *vm, Value seq, const char *open, const char *close, bool trailing_comma) {
  bool is_list = seq.u.o->kind == K_LIST;
  Buf b = {0};
  buf_cstr(&b, open);
  size_t i = 0;
  for (;; i++) {  /* a __repr__ may change the list */
    if (i >= (is_list ? as_list(seq)->n : as_tuple(seq)->n)) break;
    Value item = val_incref(is_list ? as_list(seq)->items[i] : as_tuple(seq)->items[i]);
    Value r = val_repr(vm, item);
    val_decref(item);
    if (val_is_err(r)) {
      free(b.p);
      return r;
    }
    if (!buf_room(vm, &b, as_str(r)->len + 8)) {
      val_decref(r);
      free(b.p);
      return VAL_ERR;
    }
    if (i) buf_cstr(&b, ", ");
    buf_add(&b, as_str(r)->data, as_str(r)->len);
    val_decref(r);
  }
  if (trailing_comma && i == 1) buf_cstr(&b, ",");
  buf_cstr(&b, close);
  return buf_to_str(&b);
}

static Value repr_dict(VM *vm, Dict *d) {
  Buf b = {0};
  buf_cstr(&b, "{");
  bool first = true;
  size_t pos = 0;
  Value key, value;
  int64_t hash;
  while (dict_next_held(d, &pos, &key, &value, &hash)) {
    Value k = val_repr(vm, key);
    Value v = val_is_err(k) ? VAL_ERR : val_repr(vm, value);
    val_decref(key);
    val_decref(value);
    if (val_is_err(k) || val_is_err(v)) {
      val_decref(k);
      free(b.p);
      return VAL_ERR;
    }
    if (!buf_room(vm, &b, as_str(k)->len + as_str(v)->len + 8)) {
      val_decref(k);
      val_decref(v);
      free(b.p);
      return VAL_ERR;
    }
    if (!first) buf_cstr(&b, ", ");
    first = false;
    buf_add(&b, as_str(k)->data, as_str(k)->len);
    buf_cstr(&b, ": ");
    buf_add(&b, as_str(v)->data, as_str(v)->len);
    val_decref(k);
    val_decref(v);
  }
  buf_cstr(&b, "}");
  return buf_to_str(&b);
}

static Value repr_set(VM *vm, Dict *d) {
  const char *nm = d->sub.cls ? d->sub.cls->name->data : "set";
  bool plain = strcmp(nm, "set") == 0;
  if (d->used == 0) return str_format("%s()", nm);
  Buf b = {0};
  if (!plain) {
    buf_cstr(&b, nm);
    buf_cstr(&b, "(");
  }
  buf_cstr(&b, "{");
  bool first = true;
  size_t pos = 0;
  Value key, value;
  int64_t hash;
  while (dict_next_held(d, &pos, &key, &value, &hash)) {
    Value k = val_repr(vm, key);
    val_decref(key);
    val_decref(value);
    if (val_is_err(k)) {
      free(b.p);
      return k;
    }
    if (!buf_room(vm, &b, as_str(k)->len + 8)) {
      val_decref(k);
      free(b.p);
      return VAL_ERR;
    }
    if (!first) buf_cstr(&b, ", ");
    first = false;
    buf_add(&b, as_str(k)->data, as_str(k)->len);
    val_decref(k);
  }
  buf_cstr(&b, plain ? "}" : "})");
  return buf_to_str(&b);
}

/* Calls a user-defined special method; returns VAL_ERR with *found = false if the class has none. */
static Value user_str_method(VM *vm, Value v, NameId id, bool *found) {
  Value m = class_lookup(((Instance *)v.u.o)->cls, vm->names[id]);
  *found = !val_is_err(m);
  if (!*found) return VAL_ERR;
  Value r = vm_call(vm, m, &v, 1, NULL, NULL, 0);
  if (!val_is_err(r) && !val_is_str(r)) {
    val_decref(r);
    return vm_raise(vm, EXC_TypeError, "%s returned non-string", vm->names[id]->data);
  }
  return r;
}

static Value repr_impl(VM *vm, Value v, bool use_hook);

Value val_repr(VM *vm, Value v) { return repr_impl(vm, v, true); }
Value val_repr_raw(VM *vm, Value v) { return repr_impl(vm, v, false); }

static Value repr_impl(VM *vm, Value v, bool use_hook) {
  if (vm->depth > vm->max_depth - 20) return vm_raise(vm, EXC_RecursionError, "maximum recursion depth exceeded while getting the repr of an object");
  vm->depth++;
  Value r;
  switch (v.tag) {
    case V_NONE: r = str_from_cstr("None"); break;
    case V_BOOL: r = str_from_cstr(v.u.i ? "True" : "False"); break;
    case V_INT: r = str_format("%lld", (long long)v.u.i); break;
    case V_FLOAT: r = float_repr(v.u.d); break;
    case V_ERR: r = str_from_cstr("<error>"); break;
    default:
      {
        Value rh = use_hook ? sub_hook(vm, v, N_repr) : VAL_ERR;
        if (!val_is_err(rh)) {
          r = vm_call1(vm, rh, v);
          if (!val_is_err(r) && !val_is_str(r)) {
            val_decref(r);
            r = vm_raise(vm, EXC_TypeError, "__repr__ returned non-string");
          }
          vm->depth--;
          return r;
        }
      }
      switch (v.u.o->kind) {
        case K_STR: {
          Buf b = {0};
          repr_str_into(&b, as_str(v));
          r = buf_to_str(&b);
          break;
        }
        case K_BIGINT: r = big_to_str(v, 10, "", false); break;
        case K_BYTES: case K_BYTEARRAY: r = bytes_repr(as_bytes(v)); break;
        case K_TUPLE: r = repr_items(vm, v, "(", ")", true); break;
        case K_LIST: r = repr_items(vm, v, "[", "]", false); break;
        case K_DICT: r = repr_dict(vm, as_dict(v)); break;
        case K_SET: r = repr_set(vm, as_dict(v)); break;
        case K_RANGE: {
          Range *g = (Range *)v.u.o;
          if (g->step == 1) r = str_format("range(%lld, %lld)", (long long)g->start, (long long)g->stop);
          else r = str_format("range(%lld, %lld, %lld)", (long long)g->start, (long long)g->stop, (long long)g->step);
          break;
        }
        case K_FUNC: r = str_format("<function %s>", as_func(v)->name->data); break;
        case K_BUILTIN: r = str_format("<built-in function %s>", ((Builtin *)v.u.o)->name); break;
        case K_BOUND: r = str_format("<bound method %s>", val_is_obj(((Bound *)v.u.o)->func, K_FUNC) ? as_func(((Bound *)v.u.o)->func)->name->data : "?"); break;
        case K_CLASS: {
          const Class *c = (const Class *)v.u.o;
          Value mod = dict_get_str(c->dict, vm->names[N_module]), qn = dict_get_str(c->dict, vm->names[N_qualname]);
          const char *name = val_is_str(qn) ? as_str(qn)->data : c->name->data;
          if (val_is_str(mod) && strcmp(as_str(mod)->data, "builtins") != 0) r = str_format("<class '%s.%s'>", as_str(mod)->data, name);
          else r = str_format("<class '%s'>", name);
          break;
        }
        case K_MODULE: r = str_format("<module '%s'>", ((ModuleObj *)v.u.o)->name->data); break;
        case K_INSTANCE: {
          Instance *i = (Instance *)v.u.o;
          bool found;
          r = user_str_method(vm, v, N_repr, &found);
          if (!found) r = str_format("<%s object>", i->cls->name->data);
          break;
        }
        case K_ITER:
          if (((Iter *)v.u.o)->next == gen_next) r = str_format("<generator object %s>", gen_name((Iter *)v.u.o));
          else r = str_from_cstr("<iterator object>");
          break;
        default: r = str_from_cstr("<object>"); break;
      }
  }
  vm->depth--;
  return r;
}

Value val_str(VM *vm, Value v) {
  if (val_is_str(v)) {
    if (!v.u.o->has_sub) return val_incref(v);
    Value sh = sub_hook(vm, v, N_str);  /* str() of a str subclass: its __str__, else a plain copy of the text */
    if (val_is_err(sh)) return str_new(as_str(v)->data, as_str(v)->len);
    Value r = vm_call1(vm, sh, v);
    if (!val_is_err(r) && !val_is_str(r)) {
      val_decref(r);
      return vm_raise(vm, EXC_TypeError, "__str__ returned non-string");
    }
    return r;
  }
  if (val_is_obj(v, K_INSTANCE)) {
    bool found;
    Value r = user_str_method(vm, v, N_str, &found);
    if (found) return r;
  }
  Value sh = sub_hook(vm, v, N_str);
  if (!val_is_err(sh)) {
    Value r = vm_call1(vm, sh, v);
    if (!val_is_err(r) && !val_is_str(r)) {
      val_decref(r);
      return vm_raise(vm, EXC_TypeError, "__str__ returned non-string");
    }
    return r;
  }
  return val_repr(vm, v);
}
