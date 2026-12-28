/* bigint.c - arbitrary-precision integer arithmetic on sign-magnitude values with 32-bit limbs. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "bigint.h"

__extension__ typedef unsigned __int128 u128;

#define SHIFT_LIMIT ((uint64_t)1 << 32)  /* largest shift/size (in bits) that is accepted */

/* ---- magnitudes: heap arrays of limbs, trimmed of leading zeros ---- */

typedef struct Mag {
  size_t n;
  uint32_t *d;
} Mag;

static Mag mag_alloc(size_t n) {
  Mag m = {n, xcalloc((n ? n : 1) * sizeof(uint32_t))};
  return m;
}

static void mag_trim(Mag *m) {
  while (m->n > 0 && m->d[m->n - 1] == 0) m->n--;
}

static int mag_cmp(const uint32_t *a, size_t na, const uint32_t *b, size_t nb) {
  if (na != nb) return na < nb ? -1 : 1;
  for (size_t i = na; i-- > 0;) {
    if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
  }
  return 0;
}

static Mag mag_add(const uint32_t *a, size_t na, const uint32_t *b, size_t nb) {
  if (na < nb) {
    const uint32_t *t = a;
    a = b;
    b = t;
    size_t tn = na;
    na = nb;
    nb = tn;
  }
  Mag r = mag_alloc(na + 1);
  uint64_t carry = 0;
  for (size_t i = 0; i < na; i++) {
    uint64_t s = (uint64_t)a[i] + (i < nb ? b[i] : 0) + carry;
    r.d[i] = (uint32_t)s;
    carry = s >> 32;
  }
  r.d[na] = (uint32_t)carry;
  mag_trim(&r);
  return r;
}

/* a - b, requires a >= b. */
static Mag mag_sub(const uint32_t *a, size_t na, const uint32_t *b, size_t nb) {
  Mag r = mag_alloc(na);
  int64_t borrow = 0;
  for (size_t i = 0; i < na; i++) {
    int64_t t = (int64_t)a[i] - (i < nb ? (int64_t)b[i] : 0) - borrow;
    borrow = t < 0;
    r.d[i] = (uint32_t)(t + (borrow ? (int64_t)1 << 32 : 0));
  }
  mag_trim(&r);
  return r;
}

static Mag mag_mul(const uint32_t *a, size_t na, const uint32_t *b, size_t nb) {
  if (na == 0 || nb == 0) return mag_alloc(0);
  Mag r = mag_alloc(na + nb);
  for (size_t i = 0; i < na; i++) {
    uint64_t carry = 0, ai = a[i];
    if (ai == 0) continue;
    for (size_t j = 0; j < nb; j++) {
      uint64_t t = ai * b[j] + r.d[i + j] + carry;
      r.d[i + j] = (uint32_t)t;
      carry = t >> 32;
    }
    r.d[i + nb] = (uint32_t)carry;
  }
  mag_trim(&r);
  return r;
}

static size_t clz32(uint32_t x) {
  size_t n = 0;
  while (!(x & 0x80000000u)) {
    x <<= 1;
    n++;
  }
  return n;
}

static Mag mag_shl(const uint32_t *a, size_t na, uint64_t bits) {
  if (na == 0) return mag_alloc(0);
  size_t limbs = (size_t)(bits / 32);
  unsigned s = (unsigned)(bits % 32);
  Mag r = mag_alloc(na + limbs + 1);
  for (size_t i = 0; i < na; i++) {
    uint64_t v = (uint64_t)a[i] << s;
    r.d[i + limbs] |= (uint32_t)v;
    r.d[i + limbs + 1] |= (uint32_t)(v >> 32);
  }
  mag_trim(&r);
  return r;
}

static Mag mag_shr(const uint32_t *a, size_t na, uint64_t bits) {
  size_t limbs = (size_t)(bits / 32);
  unsigned s = (unsigned)(bits % 32);
  if (limbs >= na) return mag_alloc(0);
  Mag r = mag_alloc(na - limbs);
  for (size_t i = limbs; i < na; i++) {
    uint64_t v = a[i];
    if (i + 1 < na) v |= (uint64_t)a[i + 1] << 32;
    r.d[i - limbs] = (uint32_t)(v >> s);
  }
  mag_trim(&r);
  return r;
}

/* In place: m = m * mul + add. */
static void mag_muladd(Mag *m, uint32_t mul, uint32_t add) {
  uint64_t carry = add;
  for (size_t i = 0; i < m->n; i++) {
    uint64_t t = (uint64_t)m->d[i] * mul + carry;
    m->d[i] = (uint32_t)t;
    carry = t >> 32;
  }
  if (carry) {
    m->d = xrealloc(m->d, (m->n + 1) * sizeof(uint32_t));
    m->d[m->n++] = (uint32_t)carry;
  }
}

/* In place: m = m / div, returns the remainder. */
static uint32_t mag_divsmall(Mag *m, uint32_t div) {
  uint64_t rem = 0;
  for (size_t i = m->n; i-- > 0;) {
    uint64_t cur = (rem << 32) | m->d[i];
    m->d[i] = (uint32_t)(cur / div);
    rem = cur % div;
  }
  mag_trim(m);
  return (uint32_t)rem;
}

/* Knuth algorithm D. Requires nb >= 1 and b[nb-1] != 0. */
static void mag_divmod(const uint32_t *a, size_t na, const uint32_t *b, size_t nb, Mag *q, Mag *r) {
  if (mag_cmp(a, na, b, nb) < 0) {
    *q = mag_alloc(0);
    *r = mag_alloc(na);
    memcpy(r->d, a, na * sizeof(uint32_t));
    return;
  }
  if (nb == 1) {
    *q = mag_alloc(na);
    memcpy(q->d, a, na * sizeof(uint32_t));
    uint32_t rem = mag_divsmall(q, b[0]);
    *r = mag_alloc(rem ? 1 : 0);
    if (rem) r->d[0] = rem;
    return;
  }
  unsigned s = (unsigned)clz32(b[nb - 1]);
  uint32_t *vn = xcalloc(nb * sizeof(uint32_t));
  uint32_t *un = xcalloc((na + 1) * sizeof(uint32_t));
  for (size_t i = nb - 1; i > 0; i--) vn[i] = s ? (b[i] << s) | (b[i - 1] >> (32 - s)) : b[i];
  vn[0] = b[0] << s;
  un[na] = s ? a[na - 1] >> (32 - s) : 0;
  for (size_t i = na - 1; i > 0; i--) un[i] = s ? (a[i] << s) | (a[i - 1] >> (32 - s)) : a[i];
  un[0] = a[0] << s;
  *q = mag_alloc(na - nb + 1);
  const uint64_t B = (uint64_t)1 << 32;
  for (size_t j = na - nb + 1; j-- > 0;) {
    uint64_t num = ((uint64_t)un[j + nb] << 32) | un[j + nb - 1];
    uint64_t qhat = num / vn[nb - 1], rhat = num % vn[nb - 1];
    while (qhat >= B || qhat * vn[nb - 2] > ((rhat << 32) | un[j + nb - 2])) {
      qhat--;
      rhat += vn[nb - 1];
      if (rhat >= B) break;
    }
    int64_t k = 0, t;
    for (size_t i = 0; i < nb; i++) {
      uint64_t p = qhat * vn[i];
      t = (int64_t)un[i + j] - k - (int64_t)(p & 0xFFFFFFFFu);
      un[i + j] = (uint32_t)t;
      k = (int64_t)(p >> 32) - (t >> 32);
    }
    t = (int64_t)un[j + nb] - k;
    un[j + nb] = (uint32_t)t;
    q->d[j] = (uint32_t)qhat;
    if (t < 0) {
      q->d[j]--;
      uint64_t c = 0;
      for (size_t i = 0; i < nb; i++) {
        uint64_t sum = (uint64_t)un[i + j] + vn[i] + c;
        un[i + j] = (uint32_t)sum;
        c = sum >> 32;
      }
      un[j + nb] += (uint32_t)c;
    }
  }
  mag_trim(q);
  *r = mag_alloc(nb);
  for (size_t i = 0; i < nb; i++) r->d[i] = s ? (un[i] >> s) | (uint32_t)((uint64_t)un[i + 1] << (32 - s)) : un[i];
  mag_trim(r);
  free(vn);
  free(un);
}

/* ---- values <-> magnitudes ---- */

/* Read-only view of an int-like value as sign + magnitude. */
typedef struct View {
  bool neg;
  size_t n;
  const uint32_t *d;
  uint32_t tmp[2];
} View;

static void view_of(Value v, View *w) {
  if (v.tag == V_OBJ) {
    BigInt *b = as_big(v);
    w->neg = b->neg;
    w->n = b->n;
    w->d = b->d;
    return;
  }
  int64_t i = v.u.i;
  uint64_t m = i < 0 ? (uint64_t)0 - (uint64_t)i : (uint64_t)i;
  w->neg = i < 0;
  w->tmp[0] = (uint32_t)m;
  w->tmp[1] = (uint32_t)(m >> 32);
  w->n = w->tmp[1] ? 2 : (w->tmp[0] ? 1 : 0);
  w->d = w->tmp;
}

/* Builds the normalised value from a magnitude and sign, taking over (and freeing) m. */
static Value from_mag(Mag m, bool neg) {
  mag_trim(&m);
  if (m.n <= 2) {
    uint64_t u = m.n == 0 ? 0 : (m.n == 1 ? m.d[0] : ((uint64_t)m.d[1] << 32) | m.d[0]);
    if (!neg && u <= (uint64_t)INT64_MAX) {
      free(m.d);
      return val_int((int64_t)u);
    }
    if (neg && u <= (uint64_t)INT64_MAX + 1) {
      free(m.d);
      return val_int((int64_t)(0 - u));
    }
  }
  BigInt *b = obj_alloc(sizeof(BigInt) + m.n * sizeof(uint32_t), K_BIGINT);
  b->neg = neg;
  b->n = m.n;
  memcpy(b->d, m.d, m.n * sizeof(uint32_t));
  free(m.d);
  return val_obj(b);
}

static Mag mag_copy(const View *v) {
  Mag m = mag_alloc(v->n);
  memcpy(m.d, v->d, v->n * sizeof(uint32_t));
  return m;
}

static uint64_t view_bits(const View *v) {
  if (v->n == 0) return 0;
  return (uint64_t)(v->n - 1) * 32 + (32 - clz32(v->d[v->n - 1]));
}

int64_t big_bit_length(Value a) {
  View v;
  view_of(a, &v);
  return (int64_t)view_bits(&v);
}

/* ---- signed arithmetic ---- */

static Value signed_add(const View *a, bool aneg, const View *b, bool bneg) {
  if (aneg == bneg) return from_mag(mag_add(a->d, a->n, b->d, b->n), aneg);
  int c = mag_cmp(a->d, a->n, b->d, b->n);
  if (c == 0) return val_int(0);
  if (c > 0) return from_mag(mag_sub(a->d, a->n, b->d, b->n), aneg);
  return from_mag(mag_sub(b->d, b->n, a->d, a->n), bneg);
}

/* Floor division and modulo; b must be non-zero. Either output may be NULL. */
static void signed_divmod(const View *a, const View *b, Value *q, Value *r) {
  Mag mq, mr;
  mag_divmod(a->d, a->n, b->d, b->n, &mq, &mr);
  bool qneg = a->neg != b->neg;
  if (qneg && mr.n > 0) {
    Mag one = mag_alloc(1);
    one.d[0] = 1;
    Mag q1 = mag_add(mq.d, mq.n, one.d, 1);
    free(one.d);
    free(mq.d);
    mq = q1;
    Mag r1 = mag_sub(b->d, b->n, mr.d, mr.n);
    free(mr.d);
    mr = r1;
  }
  if (q) *q = from_mag(mq, qneg);
  else free(mq.d);
  if (r) *r = from_mag(mr, b->neg);
  else free(mr.d);
}

Value big_neg(Value a) {
  View v;
  view_of(a, &v);
  return from_mag(mag_copy(&v), !v.neg);
}

Value big_abs(Value a) {
  View v;
  view_of(a, &v);
  return from_mag(mag_copy(&v), false);
}

/* ---- bitwise operations through two's complement ---- */

static uint32_t *to_twos(const View *v, size_t len) {
  uint32_t *t = xcalloc(len * sizeof(uint32_t));
  memcpy(t, v->d, v->n * sizeof(uint32_t));
  if (v->neg) {
    uint64_t carry = 1;
    for (size_t i = 0; i < len; i++) {
      uint64_t s = (uint64_t)(uint32_t)~t[i] + carry;
      t[i] = (uint32_t)s;
      carry = s >> 32;
    }
  }
  return t;
}

static Value from_twos(uint32_t *t, size_t len) {
  bool neg = (t[len - 1] & 0x80000000u) != 0;
  if (neg) {
    uint64_t carry = 1;
    for (size_t i = 0; i < len; i++) {
      uint64_t s = (uint64_t)(uint32_t)~t[i] + carry;
      t[i] = (uint32_t)s;
      carry = s >> 32;
    }
  }
  Mag m = {len, t};
  return from_mag(m, neg);
}

static Value bit_op(BinOp op, const View *a, const View *b) {
  size_t len = (a->n > b->n ? a->n : b->n) + 1;
  uint32_t *x = to_twos(a, len), *y = to_twos(b, len);
  for (size_t i = 0; i < len; i++) {
    x[i] = op == B_BITAND ? (x[i] & y[i]) : op == B_BITOR ? (x[i] | y[i]) : (x[i] ^ y[i]);
  }
  free(y);
  return from_twos(x, len);
}

Value big_invert(Value a) {  /* ~a == -a - 1 */
  View v;
  view_of(a, &v);
  Mag one = mag_alloc(1);
  one.d[0] = 1;
  Value r;
  if (v.neg) r = from_mag(mag_sub(v.d, v.n, one.d, 1), false);
  else r = from_mag(mag_add(v.d, v.n, one.d, 1), true);
  free(one.d);
  return r;
}

/* ---- powers ---- */

static Value big_pow(VM *vm, const View *base, const View *exp, Value bv) {
  if (exp->neg) {
    double bd;
    if (big_to_double(vm, bv, &bd) < 0) return VAL_ERR;
    if (base->n == 0) return vm_raise(vm, EXC_ZeroDivisionError, "0.0 cannot be raised to a negative power");
    double ed = exp->n > 2 ? -INFINITY : -(double)(((uint64_t)(exp->n > 1 ? exp->d[1] : 0) << 32) | exp->d[0]);
    return val_float(pow(bd, ed));
  }
  if (exp->n == 0) return val_int(1);
  if (base->n == 0) return val_int(0);
  if (base->n == 1 && base->d[0] == 1) return val_int(base->neg && (exp->d[0] & 1) ? -1 : 1);
  if (exp->n > 1) return vm_raise(vm, EXC_OverflowError, "exponent too large");
  uint64_t e = exp->d[0];
  if (view_bits(base) * e > SHIFT_LIMIT) return vm_raise(vm, EXC_OverflowError, "result of ** is too large");
  bool neg = base->neg && (e & 1);
  Mag result = mag_alloc(1);
  result.d[0] = 1;
  Mag b = mag_copy(base);
  while (e) {
    if (e & 1) {
      Mag t = mag_mul(result.d, result.n, b.d, b.n);
      free(result.d);
      result = t;
    }
    e >>= 1;
    if (e) {
      Mag t = mag_mul(b.d, b.n, b.d, b.n);
      free(b.d);
      b = t;
    }
  }
  free(b.d);
  return from_mag(result, neg);
}

Value big_powmod(VM *vm, Value b, Value e, Value m) {
  View bv, ev, mv;
  view_of(b, &bv);
  view_of(e, &ev);
  view_of(m, &mv);
  if (ev.neg) return vm_raise(vm, EXC_ValueError, "pow() 2nd argument cannot be negative when 3rd argument specified");
  if (mv.n == 0) return vm_raise(vm, EXC_ValueError, "pow() 3rd argument cannot be 0");
  Value base;
  signed_divmod(&bv, &mv, NULL, &base);
  Value result = val_int(1);
  {
    Value one_mod;
    View rv;
    view_of(result, &rv);
    signed_divmod(&rv, &mv, NULL, &one_mod);
    result = one_mod;
  }
  uint64_t nbits = view_bits(&ev);
  for (uint64_t i = nbits; i-- > 0;) {
    View rv;
    view_of(result, &rv);
    Mag sq = mag_mul(rv.d, rv.n, rv.d, rv.n);
    Value sqv = from_mag(sq, false);
    View sv;
    view_of(sqv, &sv);
    Value rem;
    signed_divmod(&sv, &mv, NULL, &rem);
    val_decref(sqv);
    val_decref(result);
    result = rem;
    if ((ev.d[i / 32] >> (i % 32)) & 1) {
      View r2, b2;
      view_of(result, &r2);
      view_of(base, &b2);
      Value prod = from_mag(mag_mul(r2.d, r2.n, b2.d, b2.n), false);
      View pv;
      view_of(prod, &pv);
      signed_divmod(&pv, &mv, NULL, &rem);
      val_decref(prod);
      val_decref(result);
      result = rem;
    }
  }
  val_decref(base);
  return result;
}

/* ---- float conversion ---- */

static double mag_to_double(const View *v) {
  uint64_t bits = view_bits(v);
  if (bits <= 64) {
    uint64_t u = v->n == 0 ? 0 : (v->n == 1 ? v->d[0] : ((uint64_t)v->d[1] << 32) | v->d[0]);
    return (double)u;
  }
  uint64_t sh = bits - 64;
  Mag top = mag_shr(v->d, v->n, sh);
  uint64_t u = top.n == 1 ? top.d[0] : ((uint64_t)top.d[1] << 32) | top.d[0];
  free(top.d);
  bool sticky = false;
  for (size_t i = 0; i < sh / 32 && !sticky; i++) sticky = v->d[i] != 0;
  if (!sticky && sh % 32) sticky = (v->d[sh / 32] & (((uint32_t)1 << (sh % 32)) - 1)) != 0;
  if (sticky) u |= 1;
  if (sh > 2000) return INFINITY;
  return ldexp((double)u, (int)sh);
}

int big_to_double(VM *vm, Value a, double *out) {
  View v;
  view_of(a, &v);
  double d = mag_to_double(&v);
  if (isinf(d)) {
    vm_raise(vm, EXC_OverflowError, "int too large to convert to float");
    return -1;
  }
  *out = v.neg ? -d : d;
  return 0;
}

Value big_from_double(double d) {
  bool neg = d < 0;
  d = fabs(d);
  if (d < 1.0) return val_int(0);
  int e;
  double m = frexp(d, &e);
  uint64_t mant = (uint64_t)ldexp(m, 53);
  int sh = e - 53;
  Mag base = mag_alloc(2);
  base.d[0] = (uint32_t)mant;
  base.d[1] = (uint32_t)(mant >> 32);
  mag_trim(&base);
  Mag r = sh >= 0 ? mag_shl(base.d, base.n, (uint64_t)sh) : mag_shr(base.d, base.n, (uint64_t)-sh);
  free(base.d);
  return from_mag(r, neg);
}

int big_cmp(Value a, Value b) {
  View x, y;
  view_of(a, &x);
  view_of(b, &y);
  if (x.neg != y.neg) return x.neg ? -1 : 1;
  int c = mag_cmp(x.d, x.n, y.d, y.n);
  return x.neg ? -c : c;
}

int big_cmp_double(Value a, double d) {
  if (isnan(d)) return 2;
  if (isinf(d)) return d > 0 ? -1 : 1;
  double fl = floor(d);
  Value f = big_from_double(fl);  /* floor of d as an int (trunc of floor) */
  int c = big_cmp(a, f);
  val_decref(f);
  if (c == 0 && d > fl) return -1;
  return c;
}

/* ---- text ---- */

Value big_from_digits(const char *s, size_t n, int base, bool neg) {
  Mag m = mag_alloc(0);
  size_t chunk = 1;
  uint32_t chunk_mul = (uint32_t)base;
  while ((uint64_t)chunk_mul * (uint64_t)base <= 0xFFFFFFFFu) {
    chunk_mul *= (uint32_t)base;
    chunk++;
  }
  size_t i = 0;
  while (i < n) {
    size_t take = n - i < chunk ? n - i : chunk;
    uint32_t acc = 0, mul = 1;
    for (size_t k = 0; k < take; k++) {
      char c = s[i + k];
      uint32_t dv = c <= '9' ? (uint32_t)(c - '0') : (uint32_t)((c | 0x20) - 'a' + 10);
      acc = acc * (uint32_t)base + dv;
      mul *= (uint32_t)base;
    }
    mag_muladd(&m, take == chunk ? chunk_mul : mul, acc);
    i += take;
  }
  return from_mag(m, neg);
}

char *big_digits(Value a, int base, bool upper, bool *neg, size_t *len) {
  View v;
  view_of(a, &v);
  *neg = v.neg;
  const char *set = upper ? "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ" : "0123456789abcdefghijklmnopqrstuvwxyz";
  if (v.n == 0) {
    char *z = xmalloc(2);
    z[0] = '0';
    z[1] = 0;
    *len = 1;
    return z;
  }
  size_t cap = v.n * 32 + 2;  /* enough for base 2 */
  char *tmp = xmalloc(cap);
  size_t n = 0;
  if (base == 2 || base == 8 || base == 16) {
    unsigned bits = base == 2 ? 1 : base == 8 ? 3 : 4;
    uint64_t total = view_bits(&v);
    for (uint64_t pos = 0; pos < total; pos += bits) {
      unsigned dv = 0;
      for (unsigned k = 0; k < bits; k++) {
        uint64_t bp = pos + k;
        if (bp < total && ((v.d[bp / 32] >> (bp % 32)) & 1)) dv |= 1u << k;
      }
      tmp[n++] = set[dv];
    }
  } else {
    Mag m = mag_copy(&v);
    uint32_t chunk_div = 1;
    unsigned chunk = 0;
    while ((uint64_t)chunk_div * (uint64_t)base <= 0xFFFFFFFFu) {
      chunk_div *= (uint32_t)base;
      chunk++;
    }
    while (m.n > 0) {
      uint32_t rem = mag_divsmall(&m, chunk_div);
      for (unsigned k = 0; k < chunk; k++) {
        if (m.n == 0 && rem == 0) break;
        tmp[n++] = set[rem % (uint32_t)base];
        rem /= (uint32_t)base;
      }
    }
    free(m.d);
  }
  char *out = xmalloc(n + 1);
  for (size_t i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
  out[n] = 0;
  free(tmp);
  *len = n;
  return out;
}

Value big_to_str(Value a, int base, const char *prefix, bool upper) {
  bool neg;
  size_t len;
  char *d = big_digits(a, base, upper, &neg, &len);
  Value r = str_format("%s%s%s", neg ? "-" : "", prefix, d);
  free(d);
  return r;
}

int64_t big_hash(Value a) {
  View v;
  view_of(a, &v);
  const uint64_t M = ((uint64_t)1 << 61) - 1;
  uint64_t r = 0;
  for (size_t i = v.n; i-- > 0;) r = (uint64_t)((((u128)r << 32) | v.d[i]) % M);
  int64_t h = (int64_t)r;
  if (v.neg) h = -h;
  return h == -1 ? -2 : h;
}

/* ---- operators ---- */

static Value true_div(VM *vm, const View *a, const View *b) {
  if (b->n == 0) return vm_raise(vm, EXC_ZeroDivisionError, "division by zero");
  if (a->n == 0) return val_float(0.0);
  bool neg = a->neg != b->neg;
  int64_t k = (int64_t)view_bits(b) - (int64_t)view_bits(a) + 66;  /* scale so the quotient has >= 65 bits */
  Mag x = k > 0 ? mag_shl(a->d, a->n, (uint64_t)k) : mag_copy(a);
  Mag y = k < 0 ? mag_shl(b->d, b->n, (uint64_t)-k) : mag_copy(b);
  Mag q, r;
  mag_divmod(x.d, x.n, y.d, y.n, &q, &r);
  u128 qq = 0;
  for (size_t i = q.n; i-- > 0 && q.n <= 4;) qq = (qq << 32) | q.d[i];
  if (r.n > 0) qq |= 1;
  double d = ldexp((double)qq, (int)-k);
  free(x.d);
  free(y.d);
  free(q.d);
  free(r.d);
  if (isinf(d)) return vm_raise(vm, EXC_OverflowError, "integer division result too large for a float");
  return val_float(neg ? -d : d);
}

Value big_binop(VM *vm, BinOp op, Value av, Value bv) {
  View a, b;
  view_of(av, &a);
  view_of(bv, &b);
  size_t limbs = a.n + b.n;  /* working space and result, a few times over */
  if (op == B_LSHIFT && !b.neg && b.n == 1) limbs += b.d[0] / 32;
  if (!mem_check(vm, limbs * 3 * sizeof(uint32_t))) return VAL_ERR;
  switch (op) {
    case B_ADD: return signed_add(&a, a.neg, &b, b.neg);
    case B_SUB: return signed_add(&a, a.neg, &b, !b.neg);
    case B_MUL: return from_mag(mag_mul(a.d, a.n, b.d, b.n), a.neg != b.neg);
    case B_DIV:
      if (a.n == 0 && b.n != 0) return val_float(b.neg ? -0.0 : 0.0);
      return true_div(vm, &a, &b);
    case B_FLOORDIV: {
      if (b.n == 0) return vm_raise(vm, EXC_ZeroDivisionError, "integer division or modulo by zero");
      Value q;
      signed_divmod(&a, &b, &q, NULL);
      return q;
    }
    case B_MOD: {
      if (b.n == 0) return vm_raise(vm, EXC_ZeroDivisionError, "integer modulo by zero");
      Value r;
      signed_divmod(&a, &b, NULL, &r);
      return r;
    }
    case B_POW: return big_pow(vm, &a, &b, av);
    case B_LSHIFT: {
      if (b.neg) return vm_raise(vm, EXC_ValueError, "negative shift count");
      if (a.n == 0) return val_int(0);
      if (b.n > 2 || (b.n == 2 && b.d[1] != 0) || view_bits(&a) + b.d[0] > SHIFT_LIMIT) {
        return vm_raise(vm, EXC_OverflowError, "shift count too large");
      }
      return from_mag(mag_shl(a.d, a.n, b.n ? b.d[0] : 0), a.neg);
    }
    case B_RSHIFT: {
      if (b.neg) return vm_raise(vm, EXC_ValueError, "negative shift count");
      uint64_t s = b.n == 0 ? 0 : (b.n == 1 ? b.d[0] : (b.n == 2 ? (((uint64_t)b.d[1] << 32) | b.d[0]) : UINT64_MAX));
      if (!a.neg) return from_mag(mag_shr(a.d, a.n, s), false);
      Mag one = mag_alloc(1);
      one.d[0] = 1;
      Mag m1 = mag_sub(a.d, a.n, one.d, 1);  /* |a| - 1 */
      Mag sh = mag_shr(m1.d, m1.n, s);
      Mag res = mag_add(sh.d, sh.n, one.d, 1);
      free(one.d);
      free(m1.d);
      free(sh.d);
      return from_mag(res, true);
    }
    case B_BITOR: case B_BITXOR: case B_BITAND: return bit_op(op, &a, &b);
    default: return vm_raise(vm, EXC_TypeError, "unsupported operand type(s) for integers");
  }
}
