/* types_bytes.c - methods and constructors of bytes and bytearray, plus str.encode. */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "buf.h"
#include "bytes.h"
#include "types.h"

#define SELF(name) \
  Bytes *self = self_bytes(vm, a, name); \
  if (!self) return VAL_ERR

static Bytes *self_bytes(VM *vm, const CallArgs *a, const char *name) {
  if (a->npos < 1 || !val_is_bytes_like(a->pos[0])) {
    vm_raise(vm, EXC_TypeError, "descriptor '%s' requires a 'bytes' or 'bytearray' object", name);
    return NULL;
  }
  return as_bytes(a->pos[0]);
}

static Value mk(const Bytes *self, const void *p, size_t n) { return bytes_new(p, n, self->base.kind == K_BYTEARRAY); }

/* Optional argument: positional index i (self is 0) or keyword `name`; NULL when absent. */
static Value *opt_arg(const CallArgs *a, size_t i, const char *name) {
  if (a->npos > i) return &a->pos[i];
  for (size_t k = 0; k < a->nkw; k++) {
    if (strcmp(a->kwn[k]->data, name) == 0) return &a->kwv[k];
  }
  return NULL;
}

/* A bytes-like argument; `one` backs an int that stands for a single byte. */
typedef struct Needle {
  const unsigned char *p;
  size_t n;
  unsigned char one;
} Needle;

static int get_needle(VM *vm, Value v, Needle *nd, bool allow_int) {
  if (val_is_bytes_like(v)) {
    nd->p = as_bytes(v)->data;
    nd->n = as_bytes(v)->len;
    return 0;
  }
  if (allow_int && (v.tag == V_INT || v.tag == V_BOOL)) {
    int64_t x;
    if (bytes_byte_arg(vm, v, &x) < 0) return -1;
    nd->one = (unsigned char)x;
    nd->p = &nd->one;
    nd->n = 1;
    return 0;
  }
  vm_raise(vm, EXC_TypeError, "a bytes-like object is required, not '%s'", val_type_name(vm, v));
  return -1;
}

static bool is_space(unsigned char c) { return c == ' ' || (c >= 9 && c <= 13); }

/* ---- searching ---- */

static size_t find_in(const unsigned char *h, size_t from, size_t to, const unsigned char *n, size_t nl) {
  if (to < from || to - from < nl) return SIZE_MAX;
  if (nl == 0) return from;
  for (size_t i = from; i + nl <= to; i++) {
    if (h[i] == n[0] && memcmp(h + i, n, nl) == 0) return i;
  }
  return SIZE_MAX;
}

static size_t rfind_in(const unsigned char *h, size_t from, size_t to, const unsigned char *n, size_t nl) {
  if (to < from || to - from < nl) return SIZE_MAX;
  for (size_t i = to - nl + 1; i-- > from;) {
    if (memcmp(h + i, n, nl) == 0) return i;
  }
  return SIZE_MAX;
}

/* Optional [start, end) arguments at positions i and i+1, clamped like slices. */
static int range_args(VM *vm, const CallArgs *a, size_t i, size_t len, size_t *from, size_t *to) {
  int64_t n = (int64_t)len, st = 0, en = n;
  if (a->npos > i && a->pos[i].tag != V_NONE && val_as_bound(vm, a->pos[i], &st) < 0) return -1;
  if (a->npos > i + 1 && a->pos[i + 1].tag != V_NONE && val_as_bound(vm, a->pos[i + 1], &en) < 0) return -1;
  if (st < 0) st = st + n < 0 ? 0 : st + n;
  if (en < 0) en = en + n < 0 ? 0 : en + n;
  if (en > n) en = n;
  bool none_left = st > en;  /* even the empty string is not found there */
  if (st > n) st = n;
  *from = (size_t)st;
  *to = en < st ? *from : (size_t)en;
  return none_left;
}

static Value do_find(VM *vm, const CallArgs *a, const char *name, bool reverse, bool raise) {
  SELF(name);
  if (a->npos < 2 || a->npos > 4) return vm_raise(vm, EXC_TypeError, "%s() takes from 1 to 3 arguments", name);
  Needle nd;
  if (get_needle(vm, a->pos[1], &nd, true) < 0) return VAL_ERR;
  size_t from, to;
  int empty = range_args(vm, a, 2, self->len, &from, &to);
  if (empty < 0) return VAL_ERR;
  size_t at = empty ? SIZE_MAX : reverse ? rfind_in(self->data, from, to, nd.p, nd.n) : find_in(self->data, from, to, nd.p, nd.n);
  if (at == SIZE_MAX) {
    if (raise) return vm_raise(vm, EXC_ValueError, "subsection not found");
    return val_int(-1);
  }
  return val_int((int64_t)at);
}

static Value m_find(VM *vm, const CallArgs *a) { return do_find(vm, a, "find", false, false); }
static Value m_rfind(VM *vm, const CallArgs *a) { return do_find(vm, a, "rfind", true, false); }
static Value m_index(VM *vm, const CallArgs *a) { return do_find(vm, a, "index", false, true); }
static Value m_rindex(VM *vm, const CallArgs *a) { return do_find(vm, a, "rindex", true, true); }

static Value m_count(VM *vm, const CallArgs *a) {
  SELF("count");
  if (a->npos < 2 || a->npos > 4) return vm_raise(vm, EXC_TypeError, "count() takes from 1 to 3 arguments");
  Needle nd;
  if (get_needle(vm, a->pos[1], &nd, true) < 0) return VAL_ERR;
  size_t from, to;
  int empty = range_args(vm, a, 2, self->len, &from, &to);
  if (empty < 0) return VAL_ERR;
  if (empty) return val_int(0);
  if (nd.n == 0) return val_int((int64_t)(to - from) + 1);
  int64_t n = 0;
  for (size_t i = from; i + nd.n <= to;) {
    size_t at = find_in(self->data, i, to, nd.p, nd.n);
    if (at == SIZE_MAX) break;
    n++;
    i = at + nd.n;
  }
  return val_int(n);
}

static Value affix(VM *vm, const CallArgs *a, const char *name, bool suffix) {
  SELF(name);
  if (a->npos < 2 || a->npos > 4) return vm_raise(vm, EXC_TypeError, "%s() takes from 1 to 3 arguments", name);
  size_t from, to;
  int empty = range_args(vm, a, 2, self->len, &from, &to);
  if (empty < 0) return VAL_ERR;
  Value arg = a->pos[1];
  size_t cnt = 1;
  bool tup = val_is_obj(arg, K_TUPLE);
  if (tup) cnt = as_tuple(arg)->n;
  for (size_t k = 0; k < cnt; k++) {
    Needle nd;
    if (get_needle(vm, tup ? as_tuple(arg)->items[k] : arg, &nd, false) < 0) return VAL_ERR;
    if (empty || nd.n > to - from) continue;
    const unsigned char *at = suffix ? self->data + to - nd.n : self->data + from;
    if (nd.n == 0 || memcmp(at, nd.p, nd.n) == 0) return val_bool(true);
  }
  return val_bool(false);
}

static Value m_startswith(VM *vm, const CallArgs *a) { return affix(vm, a, "startswith", false); }
static Value m_endswith(VM *vm, const CallArgs *a) { return affix(vm, a, "endswith", true); }

/* ---- transformations ---- */

static Value m_replace(VM *vm, const CallArgs *a) {
  SELF("replace");
  if (a->npos < 3 || a->npos > 4) return vm_raise(vm, EXC_TypeError, "replace() takes from 2 to 3 arguments");
  Needle old, nw;
  if (get_needle(vm, a->pos[1], &old, false) < 0 || get_needle(vm, a->pos[2], &nw, false) < 0) return VAL_ERR;
  int64_t limit = -1;
  if (a->npos > 3 && val_as_index(vm, a->pos[3], &limit) < 0) return VAL_ERR;
  if (nw.n > old.n) {  /* a growing replacement: an upper bound on the result */
    size_t count = old.n ? 0 : self->len + 1;
    for (size_t at = 0; old.n && at + old.n <= self->len;) {
      if (memcmp(self->data + at, old.p, old.n) == 0) {
        count++;
        at += old.n;
      } else {
        at++;
      }
    }
    if (limit >= 0 && (size_t)limit < count) count = (size_t)limit;
    if (!mem_check(vm, 3 * (self->len + count * (nw.n - old.n)))) return VAL_ERR;
  }
  Buf out = {0};
  size_t i = 0;
  int64_t done = 0;
  if (old.n == 0) {
    for (;;) {
      if (limit >= 0 && done >= limit) break;
      buf_add(&out, (const char *)nw.p, nw.n);
      done++;
      if (i >= self->len) break;
      buf_putc(&out, (char)self->data[i++]);
    }
    if (i < self->len) buf_add(&out, (const char *)self->data + i, self->len - i);
  } else {
    while (i < self->len) {
      size_t at = (limit >= 0 && done >= limit) ? SIZE_MAX : find_in(self->data, i, self->len, old.p, old.n);
      if (at == SIZE_MAX) break;
      buf_add(&out, (const char *)self->data + i, at - i);
      buf_add(&out, (const char *)nw.p, nw.n);
      i = at + old.n;
      done++;
    }
    buf_add(&out, (const char *)self->data + i, self->len - i);
  }
  Value r = mk(self, out.p, out.len);
  buf_free(&out);
  return r;
}

static Value m_split_impl(VM *vm, const CallArgs *a, bool right, const char *name) {
  SELF(name);
  Value *sep = opt_arg(a, 1, "sep");
  Value *mx = opt_arg(a, 2, "maxsplit");
  int64_t max = -1;
  if (mx && val_as_index(vm, *mx, &max) < 0) return VAL_ERR;
  if (max < 0) max = INT64_MAX;
  Value out = list_new(4);
  if (!sep || sep->tag == V_NONE) {
    size_t n = self->len;
    if (!right) {
      size_t i = 0;
      while (i < n) {
        while (i < n && is_space(self->data[i])) i++;
        if (i >= n) break;
        if (max == 0) {
          list_append(as_list(out), mk(self, self->data + i, n - i));  /* the remainder is kept as it is */
          i = n;
          break;
        }
        size_t j = i;
        while (j < n && !is_space(self->data[j])) j++;
        list_append(as_list(out), mk(self, self->data + i, j - i));
        max--;
        i = j;
      }
    } else {
      size_t e = n;
      while (e > 0) {
        while (e > 0 && is_space(self->data[e - 1])) e--;
        if (e == 0) break;
        if (max == 0) {
          list_append(as_list(out), mk(self, self->data, e));
          e = 0;
          break;
        }
        size_t j = e;
        while (j > 0 && !is_space(self->data[j - 1])) j--;
        list_append(as_list(out), mk(self, self->data + j, e - j));
        max--;
        e = j;
      }
      List *l = as_list(out);
      for (size_t i = 0, j = l->n; i + 1 < j; i++, j--) {
        Value t = l->items[i];
        l->items[i] = l->items[j - 1];
        l->items[j - 1] = t;
      }
    }
    return out;
  }
  Needle nd;
  if (get_needle(vm, *sep, &nd, false) < 0) {
    val_decref(out);
    return VAL_ERR;
  }
  if (nd.n == 0) {
    val_decref(out);
    return vm_raise(vm, EXC_ValueError, "empty separator");
  }
  if (!right) {
    size_t i = 0;
    while (max > 0) {
      size_t at = find_in(self->data, i, self->len, nd.p, nd.n);
      if (at == SIZE_MAX) break;
      list_append(as_list(out), mk(self, self->data + i, at - i));
      i = at + nd.n;
      max--;
    }
    list_append(as_list(out), mk(self, self->data + i, self->len - i));
  } else {
    size_t e = self->len;
    while (max > 0) {
      size_t at = rfind_in(self->data, 0, e, nd.p, nd.n);
      if (at == SIZE_MAX) break;
      list_append(as_list(out), mk(self, self->data + at + nd.n, e - at - nd.n));
      e = at;
      max--;
    }
    list_append(as_list(out), mk(self, self->data, e));
    List *l = as_list(out);
    for (size_t i = 0, j = l->n; i + 1 < j; i++, j--) {
      Value t = l->items[i];
      l->items[i] = l->items[j - 1];
      l->items[j - 1] = t;
    }
  }
  return out;
}

static Value m_split(VM *vm, const CallArgs *a) {
  static const char *const kw_m_split[] = {"sep", "maxsplit"};
  if (method_args(vm, a, "split", 2, kw_m_split, 2) < 0) return VAL_ERR;
  return m_split_impl(vm, a, false, "split");
}
static Value m_rsplit(VM *vm, const CallArgs *a) {
  static const char *const kw_m_rsplit[] = {"sep", "maxsplit"};
  if (method_args(vm, a, "rsplit", 2, kw_m_rsplit, 2) < 0) return VAL_ERR;
  return m_split_impl(vm, a, true, "rsplit");
}

static Value m_splitlines(VM *vm, const CallArgs *a) {
  static const char *const kw_m_splitlines[] = {"keepends"};
  if (method_args(vm, a, "splitlines", 1, kw_m_splitlines, 1) < 0) return VAL_ERR;
  SELF("splitlines");
  Value *ke = opt_arg(a, 1, "keepends");
  bool keep = false;
  if (ke) {
    int t = val_truthy(vm, *ke);
    if (t < 0) return VAL_ERR;
    keep = t != 0;
  }
  Value out = list_new(4);
  size_t i = 0, n = self->len;
  while (i < n) {
    size_t j = i;
    while (j < n && self->data[j] != '\n' && self->data[j] != '\r') j++;
    size_t e = j;
    if (j < n) j += (self->data[j] == '\r' && j + 1 < n && self->data[j + 1] == '\n') ? 2 : 1;
    list_append(as_list(out), mk(self, self->data + i, (keep ? j : e) - i));
    i = j;
  }
  return out;
}

static Value m_join(VM *vm, const CallArgs *a) {
  SELF("join");
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "join() takes exactly one argument");
  Value it = val_iter(vm, a->pos[1]);
  if (val_is_err(it)) return VAL_ERR;
  Buf out = {0};
  size_t k = 0;
  for (;; k++) {
    Value x = val_next(vm, it);
    if (val_is_err(x)) break;
    if (vm_is_memoryview(vm, x)) {
      Value conv = vm_memoryview_bytes(vm, x);
      val_decref(x);
      x = conv;
      if (val_is_err(x)) {
        val_decref(it);
        buf_free(&out);
        return VAL_ERR;
      }
    }
    if (!val_is_bytes_like(x)) {
      vm_raise(vm, EXC_TypeError, "sequence item %zu: expected a bytes-like object, %s found", k, val_type_name(vm, x));
      val_decref(x);
      val_decref(it);
      buf_free(&out);
      return VAL_ERR;
    }
    if (k) buf_add(&out, (const char *)self->data, self->len);
    buf_add(&out, (const char *)as_bytes(x)->data, as_bytes(x)->len);
    val_decref(x);
  }
  val_decref(it);
  if (!val_is_err(vm->exc)) {
    buf_free(&out);
    return VAL_ERR;
  }
  Value r = mk(self, out.p ? out.p : "", out.len);
  buf_free(&out);
  return r;
}

static Value strip_impl(VM *vm, const CallArgs *a, const char *name, bool left, bool right) {
  SELF(name);
  Needle chars = {0};
  bool custom = a->npos > 1 && a->pos[1].tag != V_NONE;
  if (a->npos > 2) return vm_raise(vm, EXC_TypeError, "%s() takes at most 1 argument", name);
  if (custom && get_needle(vm, a->pos[1], &chars, false) < 0) return VAL_ERR;
  size_t s = 0, e = self->len;
#define STRIPPED(c) (custom ? memchr(chars.p, (c), chars.n) != NULL : is_space((unsigned char)(c)))
  if (left) while (s < e && STRIPPED(self->data[s])) s++;
  if (right) while (e > s && STRIPPED(self->data[e - 1])) e--;
#undef STRIPPED
  return mk(self, self->data + s, e - s);
}

static Value m_strip(VM *vm, const CallArgs *a) {
  static const char *const kw_m_strip[] = {NULL};
  if (method_args(vm, a, "strip", 1, kw_m_strip, 0) < 0) return VAL_ERR;
  return strip_impl(vm, a, "strip", true, true);
}
static Value m_lstrip(VM *vm, const CallArgs *a) {
  static const char *const kw_m_lstrip[] = {NULL};
  if (method_args(vm, a, "lstrip", 1, kw_m_lstrip, 0) < 0) return VAL_ERR;
  return strip_impl(vm, a, "lstrip", true, false);
}
static Value m_rstrip(VM *vm, const CallArgs *a) {
  static const char *const kw_m_rstrip[] = {NULL};
  if (method_args(vm, a, "rstrip", 1, kw_m_rstrip, 0) < 0) return VAL_ERR;
  return strip_impl(vm, a, "rstrip", false, true);
}

static Value case_impl(VM *vm, const CallArgs *a, const char *name, int mode) {
  SELF(name);
  Value r = mk(self, self->data, self->len);
  unsigned char *p = as_bytes(r)->data;
  bool start = true;
  for (size_t i = 0; i < self->len; i++) {
    unsigned char c = p[i];
    bool alpha = isalpha(c) != 0;
    switch (mode) {
      case 0: p[i] = (unsigned char)toupper(c); break;
      case 1: p[i] = (unsigned char)tolower(c); break;
      case 2: p[i] = (unsigned char)(isupper(c) ? tolower(c) : toupper(c)); break;
      case 3: p[i] = (unsigned char)(i == 0 ? toupper(c) : tolower(c)); break;
      default: p[i] = (unsigned char)(start ? toupper(c) : tolower(c)); break;
    }
    start = !alpha;
  }
  return r;
}

static Value m_upper(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "upper")) return VAL_ERR;
  return case_impl(vm, a, "upper", 0);
}
static Value m_lower(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "lower")) return VAL_ERR;
  return case_impl(vm, a, "lower", 1);
}
static Value m_swapcase(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "swapcase")) return VAL_ERR;
  return case_impl(vm, a, "swapcase", 2);
}
static Value m_capitalize(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "capitalize")) return VAL_ERR;
  return case_impl(vm, a, "capitalize", 3);
}
static Value m_title(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "title")) return VAL_ERR;
  return case_impl(vm, a, "title", 4);
}

/* mode: 0 alpha, 1 digit, 2 alnum, 3 space, 4 upper, 5 lower */
static Value is_impl(VM *vm, const CallArgs *a, const char *name, int mode) {
  SELF(name);
  if (mode == 4 || mode == 5) {
    bool cased = false;
    for (size_t i = 0; i < self->len; i++) {
      unsigned char c = self->data[i];
      if (isupper(c)) {
        if (mode == 5) return val_bool(false);
        cased = true;
      } else if (islower(c)) {
        if (mode == 4) return val_bool(false);
        cased = true;
      }
    }
    return val_bool(cased);
  }
  if (self->len == 0) return val_bool(false);
  for (size_t i = 0; i < self->len; i++) {
    unsigned char c = self->data[i];
    bool ok = mode == 0 ? isalpha(c) != 0 : mode == 1 ? isdigit(c) != 0 : mode == 2 ? isalnum(c) != 0 : is_space(c);
    if (!ok) return val_bool(false);
  }
  return val_bool(true);
}

static Value m_istitle(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "istitle")) return VAL_ERR;
  if (!val_is_bytes_like(a->pos[0])) return vm_raise(vm, EXC_TypeError, "descriptor 'istitle' requires a bytes-like object%s", "");
  const Bytes *b = as_bytes(a->pos[0]);
  bool cased = false, any = false;
  for (size_t i = 0; i < b->len; i++) {
    unsigned char c = b->data[i];
    bool up = c >= 'A' && c <= 'Z', low = c >= 'a' && c <= 'z';
    if ((up && cased) || (low && !cased)) return val_bool(false);
    cased = up || low;
    any = any || cased;
  }
  return val_bool(any);
}

static Value m_expandtabs(VM *vm, const CallArgs *a) {
  static const char *const kw[] = {"tabsize"};
  if (method_args(vm, a, "expandtabs", 1, kw, 1) < 0) return VAL_ERR;
  if (!val_is_bytes_like(a->pos[0])) return vm_raise(vm, EXC_TypeError, "descriptor 'expandtabs' requires a bytes-like object%s", "");
  int64_t tab = 8;
  if (a->npos > 1 && val_as_index(vm, a->pos[1], &tab) < 0) return VAL_ERR;
  if (a->nkw && val_as_index(vm, a->kwv[0], &tab) < 0) return VAL_ERR;
  if (tab > INT32_MAX) return vm_raise(vm, EXC_OverflowError, "tab size is too large%s", "");
  const Bytes *b = as_bytes(a->pos[0]);  /* read after __index__ ran */
  Buf out = {0};
  size_t col = 0;
  for (size_t i = 0; i < b->len; i++) {
    char c = (char)b->data[i];
    size_t n = c == '\t' ? (tab > 0 ? (size_t)tab - col % (size_t)tab : 0) : 1;
    if (!buf_room(vm, &out, n)) {
      buf_free(&out);
      return VAL_ERR;
    }
    if (c == '\t') {
      for (size_t k = 0; k < n; k++) buf_putc(&out, ' ');
      col += n;
    } else {
      buf_putc(&out, c);
      col = c == '\n' || c == '\r' ? 0 : col + 1;
    }
  }
  Value r = bytes_new((const unsigned char *)out.p, out.len, b->base.kind == K_BYTEARRAY);
  buf_free(&out);
  return r;
}

static Value m_isalpha(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isalpha")) return VAL_ERR;
  return is_impl(vm, a, "isalpha", 0);
}
static Value m_isdigit(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isdigit")) return VAL_ERR;
  return is_impl(vm, a, "isdigit", 1);
}
static Value m_isalnum(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isalnum")) return VAL_ERR;
  return is_impl(vm, a, "isalnum", 2);
}
static Value m_isspace(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isspace")) return VAL_ERR;
  return is_impl(vm, a, "isspace", 3);
}
static Value m_isupper(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isupper")) return VAL_ERR;
  return is_impl(vm, a, "isupper", 4);
}
static Value m_islower(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "islower")) return VAL_ERR;
  return is_impl(vm, a, "islower", 5);
}

static Value partition_impl(VM *vm, const CallArgs *a, const char *name, bool right) {
  SELF(name);
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "%s() takes exactly one argument", name);
  Needle nd;
  if (get_needle(vm, a->pos[1], &nd, false) < 0) return VAL_ERR;
  if (nd.n == 0) return vm_raise(vm, EXC_ValueError, "empty separator");
  size_t at = right ? rfind_in(self->data, 0, self->len, nd.p, nd.n) : find_in(self->data, 0, self->len, nd.p, nd.n);
  Value t = tuple_new(3);
  if (at == SIZE_MAX) {
    as_tuple(t)->items[0] = right ? mk(self, NULL, 0) : mk(self, self->data, self->len);
    as_tuple(t)->items[1] = mk(self, NULL, 0);
    as_tuple(t)->items[2] = right ? mk(self, self->data, self->len) : mk(self, NULL, 0);
    return t;
  }
  as_tuple(t)->items[0] = mk(self, self->data, at);
  as_tuple(t)->items[1] = mk(self, nd.p, nd.n);
  as_tuple(t)->items[2] = mk(self, self->data + at + nd.n, self->len - at - nd.n);
  return t;
}

static Value m_partition(VM *vm, const CallArgs *a) { return partition_impl(vm, a, "partition", false); }
static Value m_rpartition(VM *vm, const CallArgs *a) { return partition_impl(vm, a, "rpartition", true); }

/* mode: 0 ljust, 1 rjust, 2 center */
static Value just_impl(VM *vm, const CallArgs *a, const char *name, int mode) {
  SELF(name);
  if (a->npos < 2 || a->npos > 3) return vm_raise(vm, EXC_TypeError, "%s() takes from 1 to 2 arguments", name);
  int64_t w;
  if (val_as_index(vm, a->pos[1], &w) < 0) return VAL_ERR;
  unsigned char fill = ' ';
  if (a->npos == 3) {
    Needle nd;
    if (get_needle(vm, a->pos[2], &nd, false) < 0) return VAL_ERR;
    if (nd.n != 1) return vm_raise(vm, EXC_TypeError, "%s() argument 2 must be a byte string of length 1", name);
    fill = nd.p[0];
  }
  if (w <= (int64_t)self->len) return mk(self, self->data, self->len);
  if (!mem_check(vm, (size_t)w)) return VAL_ERR;
  size_t pad = (size_t)w - self->len;
  size_t lp = mode == 0 ? 0 : mode == 1 ? pad : pad / 2 + (pad & (size_t)w & 1);
  Value r = mk(self, NULL, (size_t)w);
  unsigned char *p = as_bytes(r)->data;
  memset(p, fill, (size_t)w);
  memcpy(p + lp, self->data, self->len);
  return r;
}

static Value m_ljust(VM *vm, const CallArgs *a) { return just_impl(vm, a, "ljust", 0); }
static Value m_rjust(VM *vm, const CallArgs *a) { return just_impl(vm, a, "rjust", 1); }
static Value m_center(VM *vm, const CallArgs *a) { return just_impl(vm, a, "center", 2); }

static Value m_zfill(VM *vm, const CallArgs *a) {
  SELF("zfill");
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "zfill() takes exactly one argument");
  int64_t w;
  if (val_as_index(vm, a->pos[1], &w) < 0) return VAL_ERR;
  if (w <= (int64_t)self->len) return mk(self, self->data, self->len);
  if (!mem_check(vm, (size_t)w)) return VAL_ERR;
  size_t pad = (size_t)w - self->len;
  Value r = mk(self, NULL, (size_t)w);
  unsigned char *p = as_bytes(r)->data;
  size_t sign = self->len && (self->data[0] == '+' || self->data[0] == '-') ? 1 : 0;
  memset(p, '0', (size_t)w);
  if (sign) p[0] = self->data[0];
  memcpy(p + sign + pad, self->data + sign, self->len - sign);
  return r;
}

static Value fix_impl(VM *vm, const CallArgs *a, const char *name, bool suffix) {
  SELF(name);
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "%s() takes exactly one argument", name);
  Needle nd;
  if (get_needle(vm, a->pos[1], &nd, false) < 0) return VAL_ERR;
  if (nd.n <= self->len && nd.n > 0) {
    const unsigned char *at = suffix ? self->data + self->len - nd.n : self->data;
    if (memcmp(at, nd.p, nd.n) == 0) {
      return suffix ? mk(self, self->data, self->len - nd.n) : mk(self, self->data + nd.n, self->len - nd.n);
    }
  }
  return mk(self, self->data, self->len);
}

static Value m_removeprefix(VM *vm, const CallArgs *a) { return fix_impl(vm, a, "removeprefix", false); }
static Value m_removesuffix(VM *vm, const CallArgs *a) { return fix_impl(vm, a, "removesuffix", true); }

static Value m_translate(VM *vm, const CallArgs *a) {
  SELF("translate");
  if (a->npos < 2 || a->npos > 3) return vm_raise(vm, EXC_TypeError, "translate() takes from 1 to 2 arguments");
  Needle table = {0}, del = {0};
  bool has_table = a->pos[1].tag != V_NONE;
  if (has_table) {
    if (get_needle(vm, a->pos[1], &table, false) < 0) return VAL_ERR;
    if (table.n != 256) return vm_raise(vm, EXC_ValueError, "translation table must be 256 characters long");
  }
  if (a->npos == 3 && get_needle(vm, a->pos[2], &del, false) < 0) return VAL_ERR;
  Buf out = {0};
  for (size_t i = 0; i < self->len; i++) {
    unsigned char c = self->data[i];
    if (del.n && memchr(del.p, c, del.n)) continue;
    buf_putc(&out, (char)(has_table ? table.p[c] : c));
  }
  Value r = mk(self, out.p ? out.p : "", out.len);
  buf_free(&out);
  return r;
}

static Value m_maketrans(VM *vm, const CallArgs *a) {
  size_t o = a->npos && val_is_obj(a->pos[0], K_CLASS) ? 1 : 0;
  if (a->npos != o + 2) return vm_raise(vm, EXC_TypeError, "maketrans expected 2 arguments, got %zu", a->npos - o);
  Needle from, to;
  if (get_needle(vm, a->pos[o], &from, false) < 0 || get_needle(vm, a->pos[o + 1], &to, false) < 0) return VAL_ERR;
  if (from.n != to.n) return vm_raise(vm, EXC_ValueError, "maketrans arguments must have same length");
  Value r = bytes_new(NULL, 256, false);
  for (size_t i = 0; i < 256; i++) as_bytes(r)->data[i] = (unsigned char)i;
  for (size_t i = 0; i < from.n; i++) as_bytes(r)->data[from.p[i]] = to.p[i];
  return r;
}

/* ---- hex ---- */

static Value m_hex(VM *vm, const CallArgs *a) {
  static const char *const kw_m_hex[] = {"sep", "bytes_per_sep"};
  if (method_args(vm, a, "hex", 2, kw_m_hex, 2) < 0) return VAL_ERR;
  SELF("hex");
  Value *per = opt_arg(a, 2, "bytes_per_sep");
  if (per && per->tag != V_INT && per->tag != V_BOOL && !val_is_obj(*per, K_INSTANCE)) {
    return vm_raise(vm, EXC_TypeError, "'%s' object cannot be interpreted as an integer", val_type_name(vm, *per));
  }
  Value *sepv = opt_arg(a, 1, "sep");
  char sep = 0;
  if (sepv) {
    Needle nd;
    if (val_is_str(*sepv)) {
      if (as_str(*sepv)->len != 1) return vm_raise(vm, EXC_ValueError, "sep must be length 1.");
      sep = as_str(*sepv)->data[0];
    } else {
      if (get_needle(vm, *sepv, &nd, false) < 0) return VAL_ERR;
      if (nd.n != 1) return vm_raise(vm, EXC_ValueError, "sep must be length 1.");
      sep = (char)nd.p[0];
    }
  }
  int64_t group = 1;  /* bytes between separators: counted from the right, or from the left if negative */
  if (per && val_as_bound(vm, *per, &group) < 0) return VAL_ERR;
  size_t size = group < 0 ? (size_t)-group : (size_t)group;
  Buf out = {0};
  for (size_t i = 0; i < self->len; i++) {
    if (sep && i && size && (group > 0 ? self->len - i : i) % size == 0) buf_putc(&out, sep);
    buf_printf(&out, "%02x", self->data[i]);
  }
  Value r = buf_to_str(&out);
  return r;
}

static int hexval(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static Value hex_to_bytes(VM *vm, const CallArgs *a, bool mut) {
  size_t o = a->npos && val_is_obj(a->pos[0], K_CLASS) ? 1 : 0;
  if (a->npos != o + 1) return vm_raise(vm, EXC_TypeError, "fromhex() takes exactly one argument");
  Str *s = arg_str(vm, a->pos[o], "fromhex() argument");
  if (!s) return VAL_ERR;
  Buf out = {0};
  for (size_t i = 0; i < s->len;) {
    if (is_space((unsigned char)s->data[i])) {
      i++;
      continue;
    }
    int hi = hexval(s->data[i]);
    int lo = i + 1 < s->len ? hexval(s->data[i + 1]) : -1;
    if (hi < 0 || lo < 0) {
      size_t bad = hi < 0 ? i : i + 1;
      buf_free(&out);
      return vm_raise(vm, EXC_ValueError, "non-hexadecimal number found in fromhex() arg at position %zu", bad);
    }
    buf_putc(&out, (char)(hi * 16 + lo));
    i += 2;
  }
  Value r = bytes_new(out.p ? out.p : "", out.len, mut);
  buf_free(&out);
  return r;
}

static Value m_bytes_fromhex(VM *vm, const CallArgs *a) { return hex_to_bytes(vm, a, false); }
static Value m_bytearray_fromhex(VM *vm, const CallArgs *a) { return hex_to_bytes(vm, a, true); }

/* ---- codecs ---- */

typedef enum Enc { ENC_UTF8, ENC_ASCII, ENC_LATIN1, ENC_UTF8_SIG, ENC_UTF16, ENC_UTF16LE, ENC_UTF16BE, ENC_UTF32, ENC_UTF32LE, ENC_UTF32BE } Enc;
typedef enum Errs { ERR_STRICT, ERR_IGNORE, ERR_REPLACE } Errs;

static const char *enc_name(Enc e) {
  static const char *const names[] = {"utf-8", "ascii", "latin-1", "utf-8-sig", "utf-16", "utf-16-le", "utf-16-be", "utf-32", "utf-32-le", "utf-32-be"};
  return names[e];
}

static int enc_lookup(VM *vm, Value *v, Enc *out) {
  *out = ENC_UTF8;
  if (!v) return 0;
  Str *s = arg_str(vm, *v, "encoding");
  if (!s) return -1;
  char norm[32];
  size_t n = s->len < sizeof norm - 1 ? s->len : sizeof norm - 1;
  for (size_t i = 0; i < n; i++) {
    char c = (char)tolower((unsigned char)s->data[i]);
    norm[i] = c == '_' ? '-' : c;
  }
  norm[n] = 0;
  if (!strcmp(norm, "utf-8") || !strcmp(norm, "utf8") || !strcmp(norm, "u8")) *out = ENC_UTF8;
  else if (!strcmp(norm, "ascii") || !strcmp(norm, "us-ascii")) *out = ENC_ASCII;
  else if (!strcmp(norm, "latin-1") || !strcmp(norm, "latin1") || !strcmp(norm, "iso-8859-1") || !strcmp(norm, "l1")) *out = ENC_LATIN1;
  else if (!strcmp(norm, "utf-8-sig") || !strcmp(norm, "utf8-sig")) *out = ENC_UTF8_SIG;
  else if (!strcmp(norm, "utf-16") || !strcmp(norm, "utf16") || !strcmp(norm, "u16")) *out = ENC_UTF16;
  else if (!strcmp(norm, "utf-16-le") || !strcmp(norm, "utf-16le")) *out = ENC_UTF16LE;
  else if (!strcmp(norm, "utf-16-be") || !strcmp(norm, "utf-16be")) *out = ENC_UTF16BE;
  else if (!strcmp(norm, "utf-32") || !strcmp(norm, "utf32") || !strcmp(norm, "u32")) *out = ENC_UTF32;
  else if (!strcmp(norm, "utf-32-le") || !strcmp(norm, "utf-32le")) *out = ENC_UTF32LE;
  else if (!strcmp(norm, "utf-32-be") || !strcmp(norm, "utf-32be")) *out = ENC_UTF32BE;
  else {
    vm_raise(vm, EXC_LookupError, "unknown encoding: %s", s->data);
    return -1;
  }
  return 0;
}

static int errs_lookup(VM *vm, Value *v, Errs *out) {
  *out = ERR_STRICT;
  if (!v) return 0;
  Str *s = arg_str(vm, *v, "errors");
  if (!s) return -1;
  if (!strcmp(s->data, "strict")) *out = ERR_STRICT;
  else if (!strcmp(s->data, "ignore")) *out = ERR_IGNORE;
  else if (!strcmp(s->data, "replace")) *out = ERR_REPLACE;
  else {
    vm_raise(vm, EXC_LookupError, "unknown error handler name '%s'", s->data);
    return -1;
  }
  return 0;
}

static Value decode_bytes(VM *vm, const unsigned char *p, size_t n, Enc enc, Errs errs);

/* Encodings and error handlers beyond the built-in ones are served by lib/codecs.cpi (its registry, charmap
 * codecs and error handler protocol). Called after enc_lookup/errs_lookup raised: a LookupError means "not
 * built in", anything else is the caller's error and propagates. */
static Value codec_fallback(VM *vm, const char *fn, Value subject, Value *enc, Value *errs) {
  if (!vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_LookupError]))) return VAL_ERR;
  vm_clear_error(vm);
  Value mod = import_name(vm, "codecs", 0, VAL_NONE, NULL);
  if (val_is_err(mod)) return VAL_ERR;
  Value fname = str_from_cstr(fn);
  Value f = val_getattr(vm, mod, as_str(fname));
  val_decref(fname);
  val_decref(mod);
  if (val_is_err(f)) return VAL_ERR;
  Value args[3] = {subject, enc ? *enc : str_from_cstr("utf-8"), errs ? *errs : str_from_cstr("strict")};
  Value r = vm_call(vm, f, args, 3, NULL, NULL, 0);
  if (!enc) val_decref(args[1]);
  if (!errs) val_decref(args[2]);
  val_decref(f);
  return r;
}

/* Raises UnicodeEncodeError/UnicodeDecodeError with the five CPython fields; steals obj. */
static Value raise_unicode(VM *vm, ExcId id, const char *enc, Value obj, size_t start, size_t end, const char *reason) {
  Value args[5] = {str_from_cstr(enc), obj, val_int((int64_t)start), val_int((int64_t)end), str_from_cstr(reason)};
  Value exc = vm_call(vm, val_obj(vm->exc_class[id]), args, 5, NULL, NULL, 0);
  val_decref(args[0]);
  val_decref(args[1]);
  val_decref(args[4]);
  if (val_is_err(exc)) return exc;
  Value r = vm_raise_obj(vm, exc);
  val_decref(exc);
  return r;
}

static Value raise_decode(VM *vm, Enc enc, const unsigned char *p, size_t n, size_t start, size_t end, const char *why);

static void put_unit(Buf *out, uint32_t v, int width, bool big) {
  for (int k = 0; k < width; k++) {
    int shift = big ? 8 * (width - 1 - k) : 8 * k;
    buf_putc(out, (char)((v >> shift) & 0xFF));
  }
}

/* UTF-8-sig / UTF-16 / UTF-32 families. Native byte order is little-endian, as on every platform we target. */
static Value encode_wide(Str *s, Enc enc) {
  Buf out = {0};
  if (enc == ENC_UTF8_SIG) {
    buf_add(&out, "\xEF\xBB\xBF", 3);
    buf_add(&out, s->data, s->len);
  } else {
    bool w32 = enc >= ENC_UTF32;
    bool big = enc == ENC_UTF16BE || enc == ENC_UTF32BE;
    if (enc == ENC_UTF16 || enc == ENC_UTF32) put_unit(&out, 0xFEFF, w32 ? 4 : 2, false);
    size_t i = 0;
    while (i < s->len) {
      uint32_t cp = u8_decode(s->data, s->len, &i);
      if (w32) {
        put_unit(&out, cp, 4, big);
      } else if (cp >= 0x10000) {
        cp -= 0x10000;
        put_unit(&out, 0xD800 | (cp >> 10), 2, big);
        put_unit(&out, 0xDC00 | (cp & 0x3FF), 2, big);
      } else {
        put_unit(&out, cp, 2, big);
      }
    }
  }
  Value r = bytes_new(out.p ? out.p : "", out.len, false);
  buf_free(&out);
  return r;
}

static Value decode_wide(VM *vm, const unsigned char *p, size_t n, Enc enc, Errs errs) {
  Buf out = {0};
  size_t i = 0;
  if (enc == ENC_UTF8_SIG) {
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) i = 3;
    return decode_bytes(vm, p + i, n - i, ENC_UTF8, errs);
  }
  bool w32 = enc >= ENC_UTF32;
  size_t w = w32 ? 4 : 2;
  bool big = enc == ENC_UTF16BE || enc == ENC_UTF32BE;
  if (enc == ENC_UTF16 || enc == ENC_UTF32) {
    if (n >= w) {
      uint32_t bom = 0;
      for (size_t k = 0; k < w; k++) bom |= (uint32_t)p[k] << (8 * k);
      uint32_t bom_be = 0;
      for (size_t k = 0; k < w; k++) bom_be = (bom_be << 8) | p[k];
      if (bom == 0xFEFF) i = w;
      else if (bom_be == 0xFEFF) {
        big = true;
        i = w;
      }
    }
  }
  while (i < n) {
    const char *why = NULL;
    size_t used = w;
    uint32_t cp = 0;
    if (n - i < w) {
      why = "truncated data";
      used = n - i;
    } else {
      uint32_t u = 0;
      for (size_t k = 0; k < w; k++) u |= (uint32_t)p[i + (big ? w - 1 - k : k)] << (8 * k);
      cp = u;
      if (w32) {
        if (u > 0x10FFFF || (u >= 0xD800 && u <= 0xDFFF)) why = "code point not in range(0x110000)";
      } else if (u >= 0xD800 && u <= 0xDBFF) {
        if (n - i < 4) {
          why = "unexpected end of data";
          used = n - i;
        } else {
          uint32_t lo = 0;
          for (size_t k = 0; k < 2; k++) lo |= (uint32_t)p[i + 2 + (big ? 1 - k : k)] << (8 * k);
          if (lo >= 0xDC00 && lo <= 0xDFFF) {
            cp = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
            used = 4;
          } else {
            why = "illegal UTF-16 surrogate";
          }
        }
      } else if (u >= 0xDC00 && u <= 0xDFFF) {
        why = "illegal encoding";
      }
    }
    if (why) {
      if (errs == ERR_STRICT) {
        buf_free(&out);
        return raise_decode(vm, enc, p, n, i, i + used, why);
      }
      if (errs == ERR_REPLACE) buf_cstr(&out, "\xEF\xBF\xBD");
      i += used;
      continue;
    }
    char tmp[4];
    int k = u8_encode(cp, tmp);
    buf_add(&out, tmp, (size_t)k);
    i += used;
  }
  return buf_to_str(&out);
}

static Value raise_decode(VM *vm, Enc enc, const unsigned char *p, size_t n, size_t start, size_t end, const char *why) {
  return raise_unicode(vm, EXC_UnicodeDecodeError, enc_name(enc), bytes_new((const char *)p, n, false), start, end, why);
}

static Value encode_str(VM *vm, Str *s, Enc enc, Errs errs) {
  if (enc >= ENC_UTF8_SIG) return encode_wide(s, enc);
  if (enc == ENC_UTF8) return bytes_new(s->data, s->len, false);
  unsigned limit = enc == ENC_ASCII ? 0x80 : 0x100;
  Buf out = {0};
  size_t i = 0, pos = 0;
  while (i < s->len) {
    uint32_t cp = u8_decode(s->data, s->len, &i);
    if (cp < limit) {
      buf_putc(&out, (char)cp);
    } else if (errs == ERR_REPLACE) {
      buf_putc(&out, '?');
    } else if (errs == ERR_STRICT) {
      size_t end = pos + 1;
      for (size_t j = i; j < s->len;) {
        if (u8_decode(s->data, s->len, &j) < limit) break;
        end++;
      }
      buf_free(&out);
      return raise_unicode(vm, EXC_UnicodeEncodeError, enc_name(enc), val_incref(val_obj(s)), pos, end,
                           enc == ENC_ASCII ? "ordinal not in range(128)" : "ordinal not in range(256)");
    }
    pos++;
  }
  Value r = bytes_new(out.p ? out.p : "", out.len, false);
  buf_free(&out);
  return r;
}

static Value m_encode(VM *vm, const CallArgs *a) {
  if (a->npos < 1 || !val_is_str(a->pos[0])) return vm_raise(vm, EXC_TypeError, "descriptor 'encode' requires a 'str' object");
  static const char *const kw[] = {"encoding", "errors"};
  if (method_args(vm, a, "encode", 2, kw, 2) < 0) return VAL_ERR;
  Enc enc;
  Errs errs;
  if (enc_lookup(vm, opt_arg(a, 1, "encoding"), &enc) < 0 || errs_lookup(vm, opt_arg(a, 2, "errors"), &errs) < 0)
    return codec_fallback(vm, "_str_encode", a->pos[0], opt_arg(a, 1, "encoding"), opt_arg(a, 2, "errors"));
  return encode_str(vm, as_str(a->pos[0]), enc, errs);
}

/* Length of the valid UTF-8 sequence at p[i], or 0 with *why set and *bad = bytes consumed by the invalid prefix. */
static size_t utf8_seq(const unsigned char *p, size_t n, size_t i, const char **why, size_t *bad) {
  unsigned char c = p[i];
  *bad = 1;
  if (c < 0x80) return 1;
  size_t need;
  unsigned char lo = 0x80, hi = 0xBF;
  if (c >= 0xC2 && c <= 0xDF) need = 1;
  else if (c >= 0xE0 && c <= 0xEF) {
    need = 2;
    if (c == 0xE0) lo = 0xA0;
    if (c == 0xED) hi = 0x9F;
  } else if (c >= 0xF0 && c <= 0xF4) {
    need = 3;
    if (c == 0xF0) lo = 0x90;
    if (c == 0xF4) hi = 0x8F;
  } else {
    *why = "invalid start byte";
    return 0;
  }
  for (size_t k = 1; k <= need; k++) {
    if (i + k >= n) {
      *why = "unexpected end of data";
      return 0;
    }
    unsigned char d = p[i + k];
    unsigned char l = k == 1 ? lo : 0x80, h = k == 1 ? hi : 0xBF;
    if (d < l || d > h) {
      *why = "invalid continuation byte";
      return 0;
    }
    *bad = k + 1;
  }
  return need + 1;
}

static Value decode_bytes(VM *vm, const unsigned char *p, size_t n, Enc enc, Errs errs) {
  if (enc >= ENC_UTF8_SIG) return decode_wide(vm, p, n, enc, errs);
  Buf out = {0};
  size_t i = 0;
  while (i < n) {
    if (enc == ENC_LATIN1) {
      char tmp[4];
      int k = u8_encode(p[i], tmp);
      buf_add(&out, tmp, (size_t)k);
      i++;
      continue;
    }
    const char *why = NULL;
    size_t bad = 1, len;
    if (enc == ENC_ASCII) {
      len = p[i] < 0x80 ? 1 : 0;
      why = "ordinal not in range(128)";
    } else {
      len = utf8_seq(p, n, i, &why, &bad);
    }
    if (len) {
      buf_add(&out, (const char *)p + i, len);
      i += len;
      continue;
    }
    if (errs == ERR_STRICT) {
      buf_free(&out);
      if (bad > 1 && enc == ENC_UTF8 && why[0] == 'u') return raise_decode(vm, enc, p, n, i, i + bad, why);
      return raise_decode(vm, enc, p, n, i, i + 1, why);
    }
    if (errs == ERR_REPLACE) buf_cstr(&out, "\xEF\xBF\xBD");
    i += bad;
  }
  return buf_to_str(&out);
}

static Value m_decode(VM *vm, const CallArgs *a) {
  static const char *const kw_m_decode[] = {"encoding", "errors"};
  if (method_args(vm, a, "decode", 2, kw_m_decode, 2) < 0) return VAL_ERR;
  SELF("decode");
  Enc enc;
  Errs errs;
  if (enc_lookup(vm, opt_arg(a, 1, "encoding"), &enc) < 0 || errs_lookup(vm, opt_arg(a, 2, "errors"), &errs) < 0)
    return codec_fallback(vm, "_bytes_decode", a->pos[0], opt_arg(a, 1, "encoding"), opt_arg(a, 2, "errors"));
  return decode_bytes(vm, self->data, self->len, enc, errs);
}

/* ---- bytearray mutators ---- */

#define SELF_MUT(name) \
  Bytes *self = self_bytes(vm, a, name); \
  if (!self) return VAL_ERR; \
  if (self->base.kind != K_BYTEARRAY) return vm_raise(vm, EXC_AttributeError, "'bytes' object has no attribute '%s'", name)

static Value m_append(VM *vm, const CallArgs *a) {
  SELF_MUT("append");
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "append() takes exactly one argument");
  int64_t x;
  if (bytes_byte_arg(vm, a->pos[1], &x) < 0) return VAL_ERR;
  unsigned char c = (unsigned char)x;
  bytes_splice(self, self->len, 0, &c, 1);
  return VAL_NONE;
}

static Value m_extend(VM *vm, const CallArgs *a) {
  SELF_MUT("extend");
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "extend() takes exactly one argument");
  Buf src = {0};
  if (bytes_collect(vm, a->pos[1], &src) < 0) {
    buf_free(&src);
    return VAL_ERR;
  }
  bytes_splice(self, self->len, 0, (const unsigned char *)src.p, src.len);
  buf_free(&src);
  return VAL_NONE;
}

static Value m_pop(VM *vm, const CallArgs *a) {
  static const char *const kw_m_pop[] = {NULL};
  if (method_args(vm, a, "pop", 1, kw_m_pop, 0) < 0) return VAL_ERR;
  SELF_MUT("pop");
  int64_t i = -1;
  if (a->npos > 2) return vm_raise(vm, EXC_TypeError, "pop() takes at most 1 argument");
  if (a->npos == 2 && val_as_index(vm, a->pos[1], &i) < 0) return VAL_ERR;
  if (self->len == 0) return vm_raise(vm, EXC_IndexError, "pop from empty bytearray");
  if (i < 0) i += (int64_t)self->len;
  if (i < 0 || i >= (int64_t)self->len) return vm_raise(vm, EXC_IndexError, "pop index out of range");
  unsigned char c = self->data[i];
  bytes_splice(self, (size_t)i, 1, NULL, 0);
  return val_int(c);
}

static Value m_insert(VM *vm, const CallArgs *a) {
  SELF_MUT("insert");
  if (a->npos != 3) return vm_raise(vm, EXC_TypeError, "insert() takes exactly 2 arguments");
  int64_t i, x;
  if (val_as_index(vm, a->pos[1], &i) < 0 || bytes_byte_arg(vm, a->pos[2], &x) < 0) return VAL_ERR;
  int64_t n = (int64_t)self->len;
  if (i < 0) i = i + n < 0 ? 0 : i + n;
  if (i > n) i = n;
  unsigned char c = (unsigned char)x;
  bytes_splice(self, (size_t)i, 0, &c, 1);
  return VAL_NONE;
}

static Value m_remove(VM *vm, const CallArgs *a) {
  SELF_MUT("remove");
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "remove() takes exactly one argument");
  int64_t x;
  if (bytes_byte_arg(vm, a->pos[1], &x) < 0) return VAL_ERR;
  for (size_t i = 0; i < self->len; i++) {
    if (self->data[i] == (unsigned char)x) {
      bytes_splice(self, i, 1, NULL, 0);
      return VAL_NONE;
    }
  }
  return vm_raise(vm, EXC_ValueError, "value not found in bytearray");
}

static Value m_clear(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "clear")) return VAL_ERR;
  SELF_MUT("clear");
  bytes_splice(self, 0, self->len, NULL, 0);
  return VAL_NONE;
}

static Value m_reverse(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "reverse")) return VAL_ERR;
  SELF_MUT("reverse");
  for (size_t i = 0, j = self->len; i + 1 < j; i++, j--) {
    unsigned char t = self->data[i];
    self->data[i] = self->data[j - 1];
    self->data[j - 1] = t;
  }
  return VAL_NONE;
}

static Value m_copy(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "copy")) return VAL_ERR;
  SELF_MUT("copy");
  return mk(self, self->data, self->len);
}

/* ---- constructors ---- */

static Value construct(VM *vm, const CallArgs *a, bool mut) {
  const char *nm = mut ? "bytearray" : "bytes";
  Value *src = a->npos > 1 ? &a->pos[1] : NULL;
  Value *enc = opt_arg(a, 2, "encoding");
  Value *errs = opt_arg(a, 3, "errors");
  for (size_t k = 0; k < a->nkw; k++) {
    if (strcmp(a->kwn[k]->data, "source") == 0) src = &a->kwv[k];
    else if (strcmp(a->kwn[k]->data, "encoding") && strcmp(a->kwn[k]->data, "errors")) {
      return vm_raise(vm, EXC_TypeError, "%s() got an unexpected keyword argument '%s'", nm, a->kwn[k]->data);
    }
  }
  if (a->npos > 4) return vm_raise(vm, EXC_TypeError, "%s() takes at most 3 arguments (%zu given)", nm, a->npos - 1);
  if (!src) {
    if (enc || errs) return vm_raise(vm, EXC_TypeError, "encoding or errors without sequence argument");
    return bytes_new(NULL, 0, mut);
  }
  if (val_is_str(*src)) {
    if (!enc) return vm_raise(vm, EXC_TypeError, "string argument without an encoding");
    Enc e;
    Errs er;
    Value r;
    if (enc_lookup(vm, enc, &e) < 0 || errs_lookup(vm, errs, &er) < 0) r = codec_fallback(vm, "_str_encode", *src, enc, errs);
    else r = encode_str(vm, as_str(*src), e, er);
    if (!val_is_err(r) && mut) {
      Value m = bytes_new(as_bytes(r)->data, as_bytes(r)->len, true);
      val_decref(r);
      return m;
    }
    return r;
  }
  if (enc || errs) return vm_raise(vm, EXC_TypeError, "encoding without a string argument");
  if (src->tag == V_INT || src->tag == V_BOOL) {
    if (src->u.i < 0) return vm_raise(vm, EXC_ValueError, "negative count");
    if ((uint64_t)src->u.i > (SIZE_MAX / 4)) return vm_raise(vm, EXC_OverflowError, "cannot fit 'int' into an index-sized integer");
    if (!mem_check(vm, (size_t)src->u.i)) return VAL_ERR;
    return bytes_new(NULL, (size_t)src->u.i, mut);
  }
  if (src->tag != V_OBJ) return vm_raise(vm, EXC_TypeError, "cannot convert '%s' object to bytes", val_type_name(vm, *src));
  if (!mut && val_is_obj(*src, K_BYTES)) return val_incref(*src);
  if (!mut && val_is_obj(*src, K_INSTANCE)) {  /* objects with __bytes__ (memoryview, user types) */
    Value m = class_lookup_cstr(((Instance *)src->u.o)->cls, "__bytes__");
    if (!val_is_err(m)) {
      Value r = vm_call1(vm, m, *src);
      if (!val_is_err(r) && !val_is_obj(r, K_BYTES)) {
        vm_raise(vm, EXC_TypeError, "__bytes__ returned non-bytes (type %s)", val_type_name(vm, r));
        val_decref(r);
        return VAL_ERR;
      }
      return r;
    }
  }
  Buf out = {0};
  Value it = val_is_bytes_like(*src) ? VAL_NONE : val_iter(vm, *src);
  if (val_is_err(it)) return vm_raise(vm, EXC_TypeError, "cannot convert '%s' object to bytes", val_type_name(vm, *src));
  val_decref(it);
  if (bytes_collect(vm, *src, &out) < 0) {
    buf_free(&out);
    return VAL_ERR;
  }
  Value r = bytes_new(out.p ? out.p : "", out.len, mut);
  buf_free(&out);
  return r;
}

static Value m_getnewargs(VM *vm, const CallArgs *a) {
  SELF("__getnewargs__");
  Value t = tuple_new(1);
  as_tuple(t)->items[0] = bytes_new(self->data, self->len, false);
  return t;
}

static Value bytes_ctor(VM *vm, const CallArgs *a) { return new_for_class(a, construct(vm, a, false), vm->bytes_class); }
static Value bytearray_ctor(VM *vm, const CallArgs *a) { return new_for_class(a, construct(vm, a, true), vm->bytearray_class); }

void types_bytes_init(VM *vm) {
  static const MethodDef common[] = {
      {"find", m_find},          {"rfind", m_rfind},       {"index", m_index},     {"rindex", m_rindex},
      {"count", m_count},        {"startswith", m_startswith}, {"endswith", m_endswith}, {"replace", m_replace},
      {"split", m_split},        {"rsplit", m_rsplit},     {"splitlines", m_splitlines}, {"join", m_join},
      {"strip", m_strip},        {"lstrip", m_lstrip},     {"rstrip", m_rstrip},   {"upper", m_upper},
      {"lower", m_lower},        {"swapcase", m_swapcase}, {"capitalize", m_capitalize}, {"title", m_title},
      {"isalpha", m_isalpha},    {"isdigit", m_isdigit},   {"isalnum", m_isalnum}, {"isspace", m_isspace},
      {"isupper", m_isupper},    {"islower", m_islower},   {"partition", m_partition}, {"rpartition", m_rpartition},
      {"ljust", m_ljust},        {"rjust", m_rjust},       {"center", m_center},   {"zfill", m_zfill},
      {"removeprefix", m_removeprefix}, {"removesuffix", m_removesuffix}, {"translate", m_translate},
      {"istitle", m_istitle},     {"expandtabs", m_expandtabs},
      {"maketrans", m_maketrans}, {"hex", m_hex},          {"decode", m_decode},
  };
  register_methods(vm, vm->bytes_class, common, sizeof common / sizeof *common);
  register_methods(vm, vm->bytearray_class, common, sizeof common / sizeof *common);
  static const MethodDef bytes_only[] = {{"__new__", bytes_ctor}, {"fromhex", m_bytes_fromhex}, {"__getnewargs__", m_getnewargs}};
  static const MethodDef array_only[] = {
      {"__new__", bytearray_ctor}, {"fromhex", m_bytearray_fromhex}, {"append", m_append}, {"extend", m_extend},
      {"pop", m_pop},              {"insert", m_insert},             {"remove", m_remove}, {"clear", m_clear},
      {"reverse", m_reverse},      {"copy", m_copy},
  };
  register_methods(vm, vm->bytes_class, bytes_only, sizeof bytes_only / sizeof *bytes_only);
  register_methods(vm, vm->bytearray_class, array_only, sizeof array_only / sizeof *array_only);
  static const MethodDef str_defs[] = {{"encode", m_encode}};
  register_methods(vm, vm->str_class, str_defs, 1);
}
