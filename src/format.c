/* format.c - format specs, str % args and str.format(). */
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "bigint.h"
#include "buf.h"
#include "types.h"

/* ---- UTF-8 helpers ---- */

size_t utf8_count_chars(const char *s, size_t len) {
  size_t n = 0;
  for (size_t i = 0; i < len; i++) {
    if (((unsigned char)s[i] & 0xC0) != 0x80) n++;
  }
  return n;
}

int u8_encode(uint32_t cp, char out[4]) {
  if (cp < 0x80) {
    out[0] = (char)cp;
    return 1;
  }
  if (cp < 0x800) {
    out[0] = (char)(0xC0 | (cp >> 6));
    out[1] = (char)(0x80 | (cp & 0x3F));
    return 2;
  }
  if (cp < 0x10000) {
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
  }
  out[0] = (char)(0xF0 | (cp >> 18));
  out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
  out[3] = (char)(0x80 | (cp & 0x3F));
  return 4;
}

uint32_t u8_decode(const char *s, size_t len, size_t *i) {
  unsigned char c = (unsigned char)s[*i];
  (*i)++;
  if (c < 0x80) return c;
  int extra = c >= 0xF0 ? 3 : (c >= 0xE0 ? 2 : 1);
  uint32_t cp = c & (0x3Fu >> extra);
  for (int k = 0; k < extra && *i < len; k++, (*i)++) cp = (cp << 6) | ((unsigned char)s[*i] & 0x3F);
  return cp;
}

/* ---- format specification ---- */

typedef struct Spec {
  char fill[5];
  size_t fill_len;
  char align;   /* '<' '>' '^' '=' or 0 */
  char sign;    /* '+' '-' ' ' */
  bool alt;
  bool zero;
  bool has_width;
  size_t width;
  char group;   /* ',' '_' or 0 */
  bool has_fill, has_sign;
  bool has_prec;
  int prec;
  char type;    /* 0 when absent */
} Spec;

static int parse_spec(VM *vm, const Str *s, Spec *sp) {
  memset(sp, 0, sizeof *sp);
  sp->fill[0] = ' ';
  sp->fill_len = 1;
  sp->sign = '-';
  const char *p = s->data;
  size_t len = s->len;
  size_t i = 0;
  if (len > 0) {
    size_t j = 0;
    u8_decode(p, len, &j);
    if (j < len && strchr("<>^=", p[j]) && p[j]) {
      memcpy(sp->fill, p, j);
      sp->has_fill = true;
      sp->fill_len = j;
      sp->align = p[j];
      i = j + 1;
    } else if (strchr("<>^=", p[0])) {
      sp->align = p[0];
      i = 1;
    }
  }
  if (i < len && p[i] && strchr("+- ", p[i])) {
    sp->sign = p[i++];
    sp->has_sign = true;
  }
  if (i < len && p[i] == '#') {
    sp->alt = true;
    i++;
  }
  if (i < len && p[i] == '0') {
    sp->zero = true;
    i++;
  }
  if (i < len && p[i] >= '0' && p[i] <= '9') {
    sp->has_width = true;
    while (i < len && p[i] >= '0' && p[i] <= '9') sp->width = sp->width * 10 + (size_t)(p[i++] - '0');
  }
  if (i < len && (p[i] == ',' || p[i] == '_')) sp->group = p[i++];
  if (i < len && p[i] == '.') {
    i++;
    if (i >= len || p[i] < '0' || p[i] > '9') {
      vm_raise(vm, EXC_ValueError, "Format specifier missing precision");
      return -1;
    }
    sp->has_prec = true;
    while (i < len && p[i] >= '0' && p[i] <= '9') {
      sp->prec = sp->prec * 10 + (p[i++] - '0');
      if (sp->prec > 1 << 30) {
        vm_raise(vm, EXC_ValueError, "precision too big");
        return -1;
      }
    }
    if (!mem_check(vm, 3 * (size_t)sp->prec + 512)) return -1;
  }
  if (sp->has_width && (sp->width > SIZE_MAX / 32 || !mem_check(vm, 3 * sp->width * 4))) {
    if (!val_is_err(vm->exc)) vm_raise(vm, EXC_MemoryError, "format width is too large");
    return -1;
  }
  if (i < len) sp->type = p[i++];
  if (i < len) {
    vm_raise(vm, EXC_ValueError, "Invalid format specifier");
    return -1;
  }
  return 0;
}

/* Appends `body` padded to the spec's width; `prefix` (sign, 0x) stays in front of zero padding. */
static void emit_padded(Buf *out, const Spec *sp, const char *prefix, const char *body, size_t blen, char default_align,
                        bool numeric) {
  size_t plen = strlen(prefix);
  size_t chars = utf8_count_chars(prefix, plen) + utf8_count_chars(body, blen);
  size_t pad = sp->has_width && sp->width > chars ? sp->width - chars : 0;
  char align = sp->align;
  const char *fill = sp->fill;
  size_t fill_len = sp->fill_len;
  if (sp->zero) {  /* the '0' flag: fill with zeros unless a fill was given; numbers pad after the sign */
    if (!sp->has_fill) {
      fill = "0";
      fill_len = 1;
    }
    if (!align && numeric) align = '=';
  }
  if (!align) align = default_align;
  size_t left = 0, right = 0, mid = 0;
  switch (align) {
    case '<': right = pad; break;
    case '>': left = pad; break;
    case '^': left = pad / 2; right = pad - left; break;
    default: mid = pad; break;
  }
  for (size_t k = 0; k < left; k++) buf_add(out, fill, fill_len);
  buf_add(out, prefix, plen);
  for (size_t k = 0; k < mid; k++) buf_add(out, fill, fill_len);
  buf_add(out, body, blen);
  for (size_t k = 0; k < right; k++) buf_add(out, fill, fill_len);
}

/* Inserts a group separator every `every` digits into the integer part of `digits`. */
static void group_digits(Buf *out, const char *digits, size_t n, char sep, size_t every) {
  size_t int_end = 0;
  while (int_end < n && (every == 4 ? isxdigit((unsigned char)digits[int_end]) : isdigit((unsigned char)digits[int_end]))) {
    int_end++;
  }
  for (size_t i = 0; i < int_end; i++) {
    if (i > 0 && (int_end - i) % every == 0) buf_putc(out, sep);
    buf_putc(out, digits[i]);
  }
  buf_add(out, digits + int_end, n - int_end);
}

/* Zeros that pad a grouped number are grouped too: how many digits the integer part needs to fill the width. */
static size_t zero_digits(const Spec *sp, size_t ndigits, size_t other_chars, size_t every) {
  bool zeros = sp->has_width && (sp->has_fill ? sp->fill_len == 1 && sp->fill[0] == '0' : sp->zero) &&
               (sp->align == '=' || (!sp->align && sp->zero));
  if (!zeros || !ndigits) return ndigits;
  size_t want = sp->width > other_chars ? sp->width - other_chars : 0;
  size_t k = ndigits;
  while (k + (k - 1) / every < want) k++;
  return k;
}

static void group_padded(Buf *out, const Spec *sp, const char *digits, size_t n, size_t every, size_t prefix_len) {
  size_t int_end = 0;
  while (int_end < n && isxdigit((unsigned char)digits[int_end]) && (every == 4 || isdigit((unsigned char)digits[int_end]))) {
    int_end++;
  }
  size_t k = zero_digits(sp, int_end, prefix_len + (n - int_end), every);
  Buf wide = {0};
  for (size_t i = int_end; i < k; i++) buf_putc(&wide, '0');
  buf_add(&wide, digits, n);
  group_digits(out, wide.p, wide.len, sp->group, every);
  buf_free(&wide);
}

static size_t digits_to_base(uint64_t mag, int base, bool upper, char *out) {
  const char *set = upper ? "0123456789ABCDEF" : "0123456789abcdef";
  char tmp[72];
  size_t n = 0;
  if (mag == 0) tmp[n++] = '0';
  while (mag) {
    tmp[n++] = set[mag % (uint64_t)base];
    mag /= (uint64_t)base;
  }
  for (size_t i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
  out[n] = '\0';
  return n;
}

Value int_to_base(VM *vm, int64_t v, int base, const char *prefix, bool upper) {
  (void)vm;
  char digits[72];
  uint64_t mag = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
  digits_to_base(mag, base, upper, digits);
  return str_format("%s%s%s", v < 0 ? "-" : "", prefix, digits);
}

/* ---- floats ---- */

static void float_body(Buf *out, double a, char type, int prec, bool has_prec, bool alt) {
  if (isnan(a)) {
    buf_cstr(out, isupper((unsigned char)type) ? "NAN" : "nan");
    return;
  }
  if (isinf(a)) {
    buf_cstr(out, isupper((unsigned char)type) ? "INF" : "inf");
    return;
  }
  char fmt[16];
  int p = has_prec ? prec : 6;
  switch (type) {
    case 'e': case 'E': case 'f': case 'F':
      snprintf(fmt, sizeof fmt, alt ? "%%#.*%c" : "%%.*%c", type);
      buf_printf(out, fmt, p, a);
      break;
    case 'g': case 'G':
      if (p == 0) p = 1;
      snprintf(fmt, sizeof fmt, alt ? "%%#.*%c" : "%%.*%c", type);
      buf_printf(out, fmt, p, a);
      break;
    default: {  /* no type: repr, or %g-like with a precision */
      if (!has_prec) {
        Value r = float_repr(a);
        const char *text = as_str(r)->data, *e = strchr(text, 'e');
        if (alt && e && !memchr(text, '.', (size_t)(e - text))) {  /* '#' keeps the point: 1.e+16 */
          buf_add(out, text, (size_t)(e - text));
          buf_putc(out, '.');
          buf_cstr(out, e);
        } else {
          buf_add(out, text, as_str(r)->len);
        }
        val_decref(r);
      } else {
        /* like %g, but the exponent form starts one power earlier and a fixed form keeps a decimal */
        if (p == 0) p = 1;
        Buf sci = {0};
        buf_printf(&sci, "%.*e", p - 1, a);
        int exp10 = atoi(strrchr(sci.p, 'e') + 1);
        bool use_exp = exp10 < -4 || exp10 >= p - 1;
        Buf num = {0};
        if (use_exp) buf_printf(&num, alt ? "%#.*e" : "%.*e", p - 1, a);
        else buf_printf(&num, "%#.*f", p - 1 - exp10, a);
        if (!alt) {  /* drop trailing zeros of the fraction, leaving one in the fixed form */
          char *end = use_exp ? strchr(num.p, 'e') : num.p + num.len;
          char *cut = end;
          if (memchr(num.p, '.', (size_t)(end - num.p))) {
            while (cut[-1] == '0') cut--;
            if (cut[-1] == '.') cut--;
          }
          buf_add(out, num.p, (size_t)(cut - num.p));
          if (!use_exp && !memchr(num.p, '.', (size_t)(cut - num.p))) buf_cstr(out, ".0");
          buf_cstr(out, end);
        } else {
          buf_add(out, num.p, num.len);
        }
        buf_free(&sci);
        buf_free(&num);
      }
      break;
    }
  }
}

/* The option combinations Python rejects for numbers. `integral`: an int shown with an integer presentation type. */
static int check_number_spec(VM *vm, const Spec *sp, bool integral) {
  char t = sp->type;
  const char *bad = NULL;
  if (integral && sp->has_prec) bad = "Precision not allowed in integer format specifier";
  else if (t == 'c' && (sp->has_sign || sp->alt)) bad = "Sign and alternate form are not allowed with integer format specifier 'c'";
  else if (sp->group && (t == 'c' || t == 'n' || (sp->group == ',' && t && strchr("boxX", t)))) bad = "Cannot specify ',' or '_' with this type";
  if (!bad) return 0;
  vm_raise(vm, EXC_ValueError, "%s", bad);
  return -1;
}

static Value format_float(VM *vm, double v, const Spec *sp) {
  char type = sp->type;
  if (check_number_spec(vm, sp, false) < 0) return VAL_ERR;
  if (type && !strchr("eEfFgGn%", type)) {
    return vm_raise(vm, EXC_ValueError, "Unknown format code '%c' for object of type 'float'", type);
  }
  bool neg = signbit(v) && !isnan(v);
  double a = fabs(v);
  Buf body = {0};
  if (type == '%') {
    float_body(&body, a * 100.0, 'f', sp->prec, sp->has_prec, sp->alt);
    buf_putc(&body, '%');
  } else {
    float_body(&body, a, type == 'n' ? 'g' : type, sp->prec, sp->has_prec, sp->alt);
  }
  Buf grouped = {0};
  const char *b = body.p;
  size_t blen = body.len;
  const char *prefix = neg ? "-" : (sp->sign == '+' ? "+" : (sp->sign == ' ' ? " " : ""));
  if (sp->group) {
    group_padded(&grouped, sp, body.p, body.len, 3, strlen(prefix));
    b = grouped.p;
    blen = grouped.len;
  }
  Buf out = {0};
  emit_padded(&out, sp, prefix, b, blen, '>', !(isnan(v) || isinf(v)));
  buf_free(&body);
  buf_free(&grouped);
  return buf_to_str(&out);
}

static Value format_int_text(VM *vm, bool neg, const char *digits, size_t n, int base, const Spec *sp);

static Value format_big(VM *vm, Value v, const Spec *sp) {
  char type = sp->type;
  if (type && strchr("eEfFgG%", type)) {
    double d;
    if (big_to_double(vm, v, &d) < 0) return VAL_ERR;
    return format_float(vm, d, sp);
  }
  if (check_number_spec(vm, sp, true) < 0) return VAL_ERR;
  if (type == 'c') return vm_raise(vm, EXC_OverflowError, "%%c arg not in range(0x110000)%s", "");
  if (type && !strchr("dxXobn", type)) {
    return vm_raise(vm, EXC_ValueError, "Unknown format code '%c' for object of type 'int'", type);
  }
  int base = type == 'x' || type == 'X' ? 16 : (type == 'o' ? 8 : (type == 'b' ? 2 : 10));
  bool neg;
  size_t n;
  char *digits = big_digits(v, base, type == 'X', &neg, &n);
  Value r = format_int_text(vm, neg, digits, n, base, sp);
  free(digits);
  return r;
}

static Value format_int(VM *vm, int64_t v, const Spec *sp) {
  char type = sp->type;
  if (type && strchr("eEfFgG%", type)) return format_float(vm, (double)v, sp);
  if (!type || strchr("dxXobnc", type)) {
    if (check_number_spec(vm, sp, true) < 0) return VAL_ERR;
  }
  if (type == 'c') {
    if (v < 0 || v > 0x10FFFF) return vm_raise(vm, EXC_OverflowError, "%%c arg not in range(0x110000)%s", "");
    char enc[4];
    int n = u8_encode((uint32_t)v, enc);
    Buf out = {0};
    emit_padded(&out, sp, "", enc, (size_t)n, '>', false);
    return buf_to_str(&out);
  }
  if (type && !strchr("dxXobn", type)) {
    return vm_raise(vm, EXC_ValueError, "Unknown format code '%c' for object of type 'int'", type);
  }
  int base = type == 'x' || type == 'X' ? 16 : (type == 'o' ? 8 : (type == 'b' ? 2 : 10));
  uint64_t mag = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
  char digits[72];
  size_t n = digits_to_base(mag, base, type == 'X', digits);
  return format_int_text(vm, v < 0, digits, n, base, sp);
}

static Value format_int_text(VM *vm, bool neg, const char *digits, size_t n, int base, const Spec *sp) {
  (void)vm;
  char type = sp->type;
  Buf grouped = {0};
  const char *body = digits;
  size_t blen = n;
  char prefix[8];
  size_t pl = 0;
  if (neg) prefix[pl++] = '-';
  else if (sp->sign == '+') prefix[pl++] = '+';
  else if (sp->sign == ' ') prefix[pl++] = ' ';
  if (sp->alt && base != 10) {
    prefix[pl++] = '0';
    prefix[pl++] = type == 'X' ? 'X' : (type == 'o' ? 'o' : (type == 'b' ? 'b' : 'x'));
  }
  prefix[pl] = '\0';
  if (sp->group) {
    group_padded(&grouped, sp, digits, n, (base == 10 || sp->group == ',') ? 3 : 4, pl);
    body = grouped.p;
    blen = grouped.len;
  }
  Buf out = {0};
  emit_padded(&out, sp, prefix, body, blen, '>', true);
  buf_free(&grouped);
  return buf_to_str(&out);
}

static Value format_str(VM *vm, const Str *s, const Spec *sp) {
  if (sp->type && sp->type != 's') {
    return vm_raise(vm, EXC_ValueError, "Unknown format code '%c' for object of type 'str'", sp->type);
  }
  if (sp->has_sign || sp->alt || sp->group || sp->align == '=') {
    return vm_raise(vm, EXC_ValueError, "Invalid format specifier for object of type 'str'");
  }
  size_t len = s->len;
  if (sp->has_prec) {
    size_t chars = 0, i = 0;
    while (i < len && chars < (size_t)sp->prec) {
      u8_decode(s->data, len, &i);
      chars++;
    }
    len = i;
  }
  Buf out = {0};
  emit_padded(&out, sp, "", s->data, len, '<', false);
  return buf_to_str(&out);
}

Value val_format(VM *vm, Value v, Str *spec) {
  if (!spec || spec->len == 0) return val_str(vm, v);
  if (val_is_obj(v, K_INSTANCE)) {
    Value m = class_lookup_cstr(((Instance *)v.u.o)->cls, "__format__");
    if (!val_is_err(m)) return vm_call2(vm, m, v, val_obj(spec));
  }
  Spec sp;
  if (parse_spec(vm, spec, &sp) < 0) return VAL_ERR;
  switch (v.tag) {
    case V_INT: return format_int(vm, v.u.i, &sp);
    case V_OBJ:
      if (val_is_obj(v, K_BIGINT)) return format_big(vm, v, &sp);
      break;
    case V_BOOL:
      if (spec->len == 0) {
        Value s = val_str(vm, v);
        Value r = format_str(vm, as_str(s), &sp);
        val_decref(s);
        return r;
      }
      return format_int(vm, v.u.i, &sp);
    case V_FLOAT: return format_float(vm, v.u.d, &sp);
    default: break;
  }
  if (val_is_str(v)) return format_str(vm, as_str(v), &sp);
  return vm_raise(vm, EXC_TypeError, "unsupported format string passed to %s.__format__", val_type_name(vm, v));
}

/* ---- str % args ---- */

typedef struct PctArgs {
  Value *items;
  size_t n, pos;
  Value mapping;  /* dict when the format uses %(key)s */
  bool single_obj;
} PctArgs;

static Value pct_next(VM *vm, PctArgs *a) {
  if (a->pos >= a->n) return vm_raise(vm, EXC_TypeError, "not enough arguments for format string");
  return a->items[a->pos++];
}

static int pct_int_arg(VM *vm, Value v, char conv, int64_t *out) {
  if (v.tag == V_INT || v.tag == V_BOOL) {
    *out = v.u.i;
    return 0;
  }
  if (v.tag == V_FLOAT && strchr("diu", conv)) {
    *out = (int64_t)v.u.d;
    return 0;
  }
  if (val_is_obj(v, K_INSTANCE)) {
    Value m = class_lookup_cstr(((Instance *)v.u.o)->cls, "__index__");
    if (!val_is_err(m)) {
      Value r = vm_call1(vm, m, v);
      if (val_is_err(r)) return -1;
      bool ok = r.tag == V_INT || r.tag == V_BOOL;
      if (ok) *out = r.u.i;
      val_decref(r);
      if (ok) return 0;
    }
  }
  vm_raise(vm, EXC_TypeError, "%%%c format: %s is required, not %s", conv, strchr("diu", conv) ? "a real number" : "an integer",
           val_type_name(vm, v));
  return -1;
}

Value str_percent(VM *vm, Str *fmt, Value args) {
  PctArgs pa = {0};
  Value one = args;
  if (val_is_obj(args, K_TUPLE)) {
    pa.items = as_tuple(args)->items;
    pa.n = as_tuple(args)->n;
  } else {
    pa.items = &one;
    pa.n = 1;
    pa.single_obj = true;
  }
  if (val_is_obj(args, K_DICT)) pa.mapping = args;
  Buf out = {0};
  const char *p = fmt->data;
  size_t len = fmt->len;
  for (size_t i = 0; i < len;) {
    if (p[i] != '%') {
      size_t j = i;
      while (j < len && p[j] != '%') j++;
      buf_add(&out, p + i, j - i);
      i = j;
      continue;
    }
    size_t start = i;
    i++;
    Value keyval = VAL_ERR;
    if (i < len && p[i] == '(') {
      size_t j = i + 1;
      int depth = 1;
      while (j < len && depth) {
        if (p[j] == '(') depth++;
        else if (p[j] == ')') depth--;
        j++;
      }
      if (depth || pa.mapping.tag != V_OBJ) {
        buf_free(&out);
        if (depth) return vm_raise(vm, EXC_ValueError, "incomplete format key");
        return vm_raise(vm, EXC_TypeError, "format requires a mapping");
      }
      Value key = str_new(p + i + 1, j - i - 2);
      Value found = dict_get(vm, as_dict(pa.mapping), key);
      if (val_is_err(found)) {
        buf_free(&out);
        if (val_is_err(vm->exc)) vm_raise_key(vm, key);
        val_decref(key);
        return VAL_ERR;
      }
      val_decref(key);
      keyval = found;
      i = j;
    }
    bool left = false, plus = false, space = false, alt = false, zero = false;
    for (; i < len; i++) {
      if (p[i] == '-') left = true;
      else if (p[i] == '+') plus = true;
      else if (p[i] == ' ') space = true;
      else if (p[i] == '#') alt = true;
      else if (p[i] == '0') zero = true;
      else break;
    }
    int width = 0, prec = -1;
    if (i < len && p[i] == '*') {
      Value w = pct_next(vm, &pa);
      int64_t wi;
      if (val_is_err(w) || pct_int_arg(vm, w, 'd', &wi) < 0) {
        buf_free(&out);
        return VAL_ERR;
      }
      if (wi < 0) {
        left = true;
        wi = -wi;
      }
      if (wi > 1 << 30) goto too_big;
      width = (int)wi;
      i++;
    } else {
      while (i < len && p[i] >= '0' && p[i] <= '9') {
        if (width > (1 << 30) / 10) goto too_big;
        width = width * 10 + (p[i++] - '0');
      }
    }
    if (width > 0 && !mem_check(vm, 3 * (size_t)width + out.len)) {
      buf_free(&out);
      return VAL_ERR;
    }
    if (i < len && p[i] == '.') {
      i++;
      prec = 0;
      if (i < len && p[i] == '*') {
        Value w = pct_next(vm, &pa);
        int64_t wi;
        if (val_is_err(w) || pct_int_arg(vm, w, 'd', &wi) < 0) {
          buf_free(&out);
          return VAL_ERR;
        }
        if (wi > 1 << 30) goto too_big;
        prec = (int)wi;
        i++;
      } else {
        while (i < len && p[i] >= '0' && p[i] <= '9') {
          if (prec > (1 << 30) / 10) goto too_big;
          prec = prec * 10 + (p[i++] - '0');
        }
      }
      if (prec > 0 && !mem_check(vm, 3 * (size_t)prec + out.len)) {
        buf_free(&out);
        return VAL_ERR;
      }
    }
    while (i < len && (p[i] == 'l' || p[i] == 'h' || p[i] == 'L')) i++;
    if (i >= len) {
      buf_free(&out);
      return vm_raise(vm, EXC_ValueError, "incomplete format");
    }
    char conv = p[i++];
    if (conv == '%') {
      if (p[i - 2] != '%') {  /* "%5%": CPython takes it for a conversion that wants an argument */
        buf_free(&out);
        if (pa.pos < pa.n) return vm_raise(vm, EXC_ValueError, "unsupported format character '%%' (0x25)");
        return vm_raise(vm, EXC_TypeError, "not enough arguments for format string");
      }
      buf_putc(&out, '%');
      continue;
    }
    Value arg = !val_is_err(keyval) ? keyval : pct_next(vm, &pa);
    if (val_is_err(arg)) {
      buf_free(&out);
      return VAL_ERR;
    }
    Buf body = {0};
    char prefix[4] = {0};
    bool numeric = false;
    int status = 0;
    switch (conv) {
      case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': {
        int64_t v = 0;
        int base = conv == 'x' || conv == 'X' ? 16 : (conv == 'o' ? 8 : 10);
        char small[72];
        char *heap = NULL;
        const char *digits = small;
        bool vneg;
        /* a float beyond 64 bits (or not finite) goes through int(), as in CPython */
        Value converted = VAL_ERR;
        if (arg.tag == V_FLOAT && strchr("diu", conv) && !(fabs(arg.u.d) < 9.2e18)) {
          if (!isfinite(arg.u.d)) {
            vm_raise(vm, isnan(arg.u.d) ? EXC_ValueError : EXC_OverflowError, "cannot convert float %s to integer",
                     isnan(arg.u.d) ? "NaN" : "infinity");
            status = -1;
            break;
          }
          converted = big_from_double(arg.u.d);
        }
        Value shown = val_is_err(converted) ? arg : converted;
        if (val_is_obj(shown, K_BIGINT)) {
          size_t dl;
          heap = big_digits(shown, base, conv == 'X', &vneg, &dl);
          val_decref(converted);
          digits = heap;
        } else {
          if (pct_int_arg(vm, arg, conv, &v) < 0) {
            status = -1;
            break;
          }
          uint64_t mag = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
          digits_to_base(mag, base, conv == 'X', small);
          vneg = v < 0;
        }
        numeric = true;
        size_t pl = 0;
        if (vneg) prefix[pl++] = '-';
        else if (plus) prefix[pl++] = '+';
        else if (space) prefix[pl++] = ' ';
        buf_cstr(&body, digits);
        free(heap);
        if (prec >= 0) {
          while ((int)body.len < prec) {
            memmove(body.p + 1, body.p, body.len + 1);
            body.p[0] = '0';
            body.len++;
          }
        }
        if (alt && base != 10) {
          Buf pre = {0};
          buf_cstr(&pre, prefix);
          buf_cstr(&pre, conv == 'o' ? "0o" : (conv == 'X' ? "0X" : "0x"));
          size_t m = pre.len < 3 ? pre.len : 3;
          memcpy(prefix, pre.p, m);
          prefix[m] = '\0';
          buf_free(&pre);
        }
        break;
      }
      case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': {
        double v;
        if (val_as_double(vm, arg, &v) < 0) {
          vm_clear_error(vm);
          vm_raise(vm, EXC_TypeError, "must be real number, not %s", val_type_name(vm, arg));
          status = -1;
          break;
        }
        numeric = !(isnan(v) || isinf(v));
        bool neg = signbit(v) && !isnan(v);
        float_body(&body, fabs(v), conv, prec, prec >= 0, alt);
        prefix[0] = neg ? '-' : (plus ? '+' : (space ? ' ' : '\0'));
        break;
      }
      case 'c': {
        if (arg.tag == V_INT && (arg.u.i < 0 || arg.u.i > 0x10FFFF)) {
          vm_raise(vm, EXC_OverflowError, "%%c arg not in range(0x110000)");
          status = -1;
        } else if (val_is_obj(arg, K_BIGINT)) {
          vm_raise(vm, EXC_OverflowError, "%%c arg not in range(0x110000)");
          status = -1;
        } else if (arg.tag == V_INT) {
          char enc[4];
          int n = u8_encode((uint32_t)arg.u.i, enc);
          buf_add(&body, enc, (size_t)n);
        } else if (val_is_str(arg) && as_str(arg)->nchars == 1) {
          buf_add(&body, as_str(arg)->data, as_str(arg)->len);
        } else {
          vm_raise(vm, EXC_TypeError, "%%c requires int or char");
          status = -1;
        }
        break;
      }
      case 's': case 'r': case 'a': {
        Value s = conv == 's' ? val_str(vm, arg) : conv == 'a' ? val_ascii(vm, arg) : val_repr(vm, arg);
        if (val_is_err(s)) {
          status = -1;
          break;
        }
        size_t slen = as_str(s)->len;
        if (prec >= 0) {
          size_t chars = 0, k = 0;
          while (k < slen && chars < (size_t)prec) {
            u8_decode(as_str(s)->data, slen, &k);
            chars++;
          }
          slen = k;
        }
        if (buf_room(vm, &body, slen)) buf_add(&body, as_str(s)->data, slen);
        else status = -1;
        val_decref(s);
        break;
      }
      default:
        vm_raise(vm, EXC_ValueError, "unsupported format character '%c' (0x%x) at index %zu", conv, (unsigned)(unsigned char)conv, i - 1);
        status = -1;
        break;
    }
    if (status < 0) {
      buf_free(&body);
      buf_free(&out);
      return VAL_ERR;
    }
    Spec sp = {0};
    sp.fill[0] = ' ';
    sp.fill_len = 1;
    sp.has_width = width > 0;
    sp.width = (size_t)width;
    sp.zero = zero && !left && !strchr("sracb", conv);  /* text is never zero-padded */
    sp.align = left ? '<' : 0;
    if (!buf_room(vm, &out, body.len + (size_t)(width > 0 ? width : 0) + 8)) {
      buf_free(&body);
      buf_free(&out);
      return VAL_ERR;
    }
    emit_padded(&out, &sp, prefix, body.p ? body.p : "", body.len, '>', numeric);
    buf_free(&body);
    (void)start;
  }
  if (!pa.single_obj ? (pa.pos < pa.n) : (pa.pos < pa.n && pa.mapping.tag != V_OBJ)) {
    buf_free(&out);
    return vm_raise(vm, EXC_TypeError, "not all arguments converted during string formatting");
  }
  return buf_to_str(&out);
too_big:
  buf_free(&out);
  return vm_raise(vm, EXC_ValueError, "width or precision too big");
}

/* ---- str.format ---- */

typedef struct FmtState {
  Value *args;
  size_t nargs;
  Str **kwn;
  Value *kwv;
  size_t nkw;
  size_t next_auto;
  int mode;  /* 0 unknown, 1 automatic, 2 manual */
  Value mapping;  /* format_map: names are looked up here; VAL_ERR for format() */
} FmtState;

static Value fmt_run(VM *vm, const char *p, size_t len, FmtState *st, int depth);

static Value fmt_field(VM *vm, const char *f, size_t flen, FmtState *st, int depth) {
  /* split name[!conv][:spec] */
  size_t i = 0;
  int brackets = 0;
  while (i < flen) {
    if (f[i] == '[') brackets++;
    else if (f[i] == ']') brackets--;
    else if (!brackets && (f[i] == '!' || f[i] == ':')) break;
    i++;
  }
  size_t name_end = i;
  char conv = 0;
  if (i < flen && f[i] == '!') {
    if (i + 1 >= flen) return vm_raise(vm, EXC_ValueError, "end of string while looking for conversion specifier");
    conv = f[i + 1];
    i += 2;
  }
  const char *spec = "";
  size_t spec_len = 0;
  if (i < flen) {
    if (f[i] != ':') return vm_raise(vm, EXC_ValueError, "expected ':' after conversion specifier");
    spec = f + i + 1;
    spec_len = flen - i - 1;
  }
  /* first component */
  size_t k = 0;
  while (k < name_end && f[k] != '.' && f[k] != '[') k++;
  Value obj;
  Value found = VAL_ERR;  /* owned, from format_map */
  if (!val_is_err(st->mapping)) {
    if (k == 0 || (f[0] >= '0' && f[0] <= '9')) return vm_raise(vm, EXC_ValueError, "Format string contains positional fields%s", "");
    Value nm = str_new(f, k);
    found = val_getitem(vm, st->mapping, nm);
    val_decref(nm);
    if (val_is_err(found)) return VAL_ERR;
    obj = found;
  } else if (k == 0) {
    if (st->mode == 2) return vm_raise(vm, EXC_ValueError, "cannot switch from manual field specification to automatic field numbering");
    st->mode = 1;
    if (st->next_auto >= st->nargs) return vm_raise(vm, EXC_IndexError, "Replacement index %zu out of range for positional args tuple", st->next_auto);
    obj = st->args[st->next_auto++];
  } else if (f[0] >= '0' && f[0] <= '9') {
    if (st->mode == 1) return vm_raise(vm, EXC_ValueError, "cannot switch from automatic field numbering to manual field specification");
    st->mode = 2;
    size_t idx = 0;
    for (size_t j = 0; j < k; j++) idx = idx * 10 + (size_t)(f[j] - '0');
    if (idx >= st->nargs) return vm_raise(vm, EXC_IndexError, "Replacement index %zu out of range for positional args tuple", idx);
    obj = st->args[idx];
  } else {
    obj = VAL_ERR;
    for (size_t j = 0; j < st->nkw; j++) {
      if (st->kwn[j]->len == k && memcmp(st->kwn[j]->data, f, k) == 0) obj = st->kwv[j];
    }
    if (val_is_err(obj)) {
      Value nm = str_new(f, k);
      vm_raise_key(vm, nm);
      val_decref(nm);
      return VAL_ERR;
    }
  }
  Value cur = val_is_err(found) ? val_incref(obj) : found;
  while (k < name_end) {
    if (f[k] == '.') {
      size_t j = k + 1;
      while (j < name_end && f[j] != '.' && f[j] != '[') j++;
      Value nm = str_new(f + k + 1, j - k - 1);
      Value next = val_getattr(vm, cur, as_str(nm));
      val_decref(nm);
      val_decref(cur);
      if (val_is_err(next)) return VAL_ERR;
      cur = next;
      k = j;
    } else if (f[k] == '[') {
      size_t j = k + 1;
      while (j < name_end && f[j] != ']') j++;
      Value key;
      bool digits = j > k + 1;
      for (size_t q = k + 1; q < j; q++) {
        if (f[q] < '0' || f[q] > '9') digits = false;
      }
      if (digits) {
        int64_t n = 0;
        for (size_t q = k + 1; q < j; q++) n = n * 10 + (f[q] - '0');
        key = val_int(n);
      } else {
        key = str_new(f + k + 1, j - k - 1);
      }
      Value next = val_getitem(vm, cur, key);
      val_decref(key);
      val_decref(cur);
      if (val_is_err(next)) return VAL_ERR;
      cur = next;
      k = j + 1;
    } else {
      val_decref(cur);
      return vm_raise(vm, EXC_ValueError, "Only '.' or '[' may follow ']' in format field specifier");
    }
  }
  Value converted = cur;
  if (conv == 'r' || conv == 'a') {
    converted = conv == 'a' ? val_ascii(vm, cur) : val_repr(vm, cur);
    val_decref(cur);
  } else if (conv == 's') {
    converted = val_str(vm, cur);
    val_decref(cur);
  } else if (conv) {
    val_decref(cur);
    return vm_raise(vm, EXC_ValueError, "Unknown conversion specifier %c", conv);
  }
  if (val_is_err(converted)) return VAL_ERR;
  Value specstr = VAL_ERR;
  if (spec_len) {
    specstr = depth < 2 ? fmt_run(vm, spec, spec_len, st, depth + 1) : vm_raise(vm, EXC_ValueError, "Max string recursion exceeded");
    if (val_is_err(specstr)) {
      val_decref(converted);
      return VAL_ERR;
    }
  }
  Value r = val_format(vm, converted, val_is_err(specstr) ? NULL : as_str(specstr));
  val_decref(converted);
  if (!val_is_err(specstr)) val_decref(specstr);
  return r;
}

static Value fmt_run(VM *vm, const char *p, size_t len, FmtState *st, int depth) {
  Buf out = {0};
  for (size_t i = 0; i < len;) {
    char c = p[i];
    if (c == '{') {
      if (i + 1 < len && p[i + 1] == '{') {
        buf_putc(&out, '{');
        i += 2;
        continue;
      }
      size_t j = i + 1;
      int nest = 1;
      while (j < len && nest) {
        if (p[j] == '{') nest++;
        else if (p[j] == '}') nest--;
        j++;
      }
      if (nest) {
        buf_free(&out);
        return vm_raise(vm, EXC_ValueError, "expected '}' before end of string");
      }
      Value piece = fmt_field(vm, p + i + 1, j - i - 2, st, depth);
      if (val_is_err(piece) || !buf_room(vm, &out, as_str(piece)->len)) {
        val_decref(piece);
        buf_free(&out);
        return VAL_ERR;
      }
      buf_add(&out, as_str(piece)->data, as_str(piece)->len);
      val_decref(piece);
      i = j;
    } else if (c == '}') {
      if (i + 1 < len && p[i + 1] == '}') {
        buf_putc(&out, '}');
        i += 2;
        continue;
      }
      buf_free(&out);
      return vm_raise(vm, EXC_ValueError, "Single '}' encountered in format string");
    } else {
      buf_putc(&out, c);
      i++;
    }
  }
  return buf_to_str(&out);
}

Value str_format_method(VM *vm, Str *fmt, Value *args, size_t nargs, Str **kwn, Value *kwv, size_t nkw) {
  FmtState st = {args, nargs, kwn, kwv, nkw, 0, 0, VAL_ERR};
  return fmt_run(vm, fmt->data, fmt->len, &st, 0);
}

Value str_format_map(VM *vm, Str *fmt, Value mapping) {
  FmtState st = {NULL, 0, NULL, NULL, 0, 0, 0, mapping};
  return fmt_run(vm, fmt->data, fmt->len, &st, 0);
}
