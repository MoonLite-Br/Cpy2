/* types_str.c - methods of str. */
#include <stdlib.h>
#include <string.h>

#include "buf.h"
#include "types.h"
#include "unicode.h"

#define SELF(name) \
  Str *self = self_str(vm, a, name); \
  if (!self) return VAL_ERR

static Str *self_str(VM *vm, const CallArgs *a, const char *name) {
  if (a->npos < 1 || !val_is_str(a->pos[0])) {
    vm_raise(vm, EXC_TypeError, "descriptor '%s' requires a 'str' object", name);
    return NULL;
  }
  return as_str(a->pos[0]);
}

Str *arg_str(VM *vm, Value v, const char *fname) {
  if (!val_is_str(v)) {
    vm_raise(vm, EXC_TypeError, "%s must be str, not %s", fname, val_type_name(vm, v));
    return NULL;
  }
  return as_str(v);
}

static size_t byte_to_char(const Str *s, size_t b) { return s->ascii ? b : utf8_count_chars(s->data, b); }

static Value sub(const Str *s, size_t from, size_t to) { return str_new(s->data + from, to - from); }

/* Naive substring search in [from, to). Returns SIZE_MAX when absent. */
static size_t find_bytes(const char *h, size_t from, size_t to, const char *n, size_t nl) {
  if (nl == 0) return from <= to ? from : SIZE_MAX;
  if (to < nl) return SIZE_MAX;
  for (size_t i = from; i + nl <= to; i++) {
    if (h[i] == n[0] && memcmp(h + i, n, nl) == 0) return i;
  }
  return SIZE_MAX;
}

static size_t rfind_bytes(const char *h, size_t from, size_t to, const char *n, size_t nl) {
  if (to < nl || to - nl < from) return SIZE_MAX;
  for (size_t i = to - nl + 1; i-- > from;) {
    if (memcmp(h + i, n, nl) == 0) return i;
  }
  return SIZE_MAX;
}

/* Resolves optional [start, end) char arguments at positions i and i+1 into byte offsets. */
static int range_args(VM *vm, const CallArgs *a, size_t i, const Str *s, size_t *from, size_t *to) {
  int64_t n = (int64_t)s->nchars;
  int64_t st = 0, en = n;
  if (a->npos > i && a->pos[i].tag != V_NONE && val_as_index(vm, a->pos[i], &st) < 0) return -1;
  if (a->npos > i + 1 && a->pos[i + 1].tag != V_NONE && val_as_index(vm, a->pos[i + 1], &en) < 0) return -1;
  if (st < 0) st = st + n < 0 ? 0 : st + n;
  if (en < 0) en = en + n < 0 ? 0 : en + n;
  if (en > n) en = n;
  bool none_left = st > en;  /* even the empty string is not found there */
  if (st > n) st = n;
  *from = str_offset(s, (size_t)st);
  *to = en < st ? *from : str_offset(s, (size_t)en);
  return none_left;
}

static Value do_find(VM *vm, const CallArgs *a, const char *name, bool reverse, bool raise) {
  SELF(name);
  if (a->npos < 2 || a->npos > 4) return vm_raise(vm, EXC_TypeError, "%s() takes from 1 to 3 arguments", name);
  Str *needle = arg_str(vm, a->pos[1], "argument");
  if (!needle) return VAL_ERR;
  size_t from, to;
  int empty = range_args(vm, a, 2, self, &from, &to);
  if (empty < 0) return VAL_ERR;
  size_t at = empty ? SIZE_MAX : reverse ? rfind_bytes(self->data, from, to, needle->data, needle->len)
                      : find_bytes(self->data, from, to, needle->data, needle->len);
  if (at == SIZE_MAX) {
    if (raise) return vm_raise(vm, EXC_ValueError, "substring not found");
    return val_int(-1);
  }
  return val_int((int64_t)byte_to_char(self, at));
}

static Value m_find(VM *vm, const CallArgs *a) { return do_find(vm, a, "find", false, false); }
static Value m_rfind(VM *vm, const CallArgs *a) { return do_find(vm, a, "rfind", true, false); }
static Value m_index(VM *vm, const CallArgs *a) { return do_find(vm, a, "index", false, true); }
static Value m_rindex(VM *vm, const CallArgs *a) { return do_find(vm, a, "rindex", true, true); }

static Value m_count(VM *vm, const CallArgs *a) {
  SELF("count");
  if (a->npos < 2) return vm_raise(vm, EXC_TypeError, "count() takes at least 1 argument");
  Str *needle = arg_str(vm, a->pos[1], "argument");
  if (!needle) return VAL_ERR;
  size_t from, to;
  int empty = range_args(vm, a, 2, self, &from, &to);
  if (empty < 0) return VAL_ERR;
  if (empty) return val_int(0);
  if (needle->len == 0) return val_int((int64_t)byte_to_char(self, to) - (int64_t)byte_to_char(self, from) + 1);
  int64_t n = 0;
  for (size_t i = from; i + needle->len <= to;) {
    size_t at = find_bytes(self->data, i, to, needle->data, needle->len);
    if (at == SIZE_MAX) break;
    n++;
    i = at + needle->len;
  }
  return val_int(n);
}

static Value m_replace(VM *vm, const CallArgs *a) {
  SELF("replace");
  if (a->npos < 3 || a->npos > 4) return vm_raise(vm, EXC_TypeError, "replace() takes 2 or 3 arguments");
  Str *old = arg_str(vm, a->pos[1], "replace() argument 1");
  Str *nw = old ? arg_str(vm, a->pos[2], "replace() argument 2") : NULL;
  if (!nw) return VAL_ERR;
  int64_t limit = -1;
  if (a->npos == 4 && val_as_index(vm, a->pos[3], &limit) < 0) return VAL_ERR;
  if (nw->len > old->len) {  /* a growing replacement: size the result before building it */
    size_t count = old->len ? 0 : self->len + 1;
    for (size_t at = 0; old->len && (at = find_bytes(self->data, at, self->len, old->data, old->len)) != SIZE_MAX; at += old->len) {
      count++;
    }
    if (limit >= 0 && (size_t)limit < count) count = (size_t)limit;
    if (!mem_check(vm, 3 * (self->len + count * (nw->len - old->len)))) return VAL_ERR;
  } else if (!mem_check(vm, 3 * self->len)) {
    return VAL_ERR;
  }
  Buf out = {0};
  size_t i = 0;
  int64_t done = 0;
  if (old->len == 0) {
    while (i <= self->len) {
      if (limit < 0 || done < limit) {
        buf_add(&out, nw->data, nw->len);
        done++;
      }
      if (i == self->len) break;
      size_t j = i;
      u8_decode(self->data, self->len, &j);
      buf_add(&out, self->data + i, j - i);
      i = j;
    }
    return buf_to_str(&out);
  }
  while (i < self->len) {
    size_t at = (limit >= 0 && done >= limit) ? SIZE_MAX : find_bytes(self->data, i, self->len, old->data, old->len);
    if (at == SIZE_MAX) {
      buf_add(&out, self->data + i, self->len - i);
      break;
    }
    buf_add(&out, self->data + i, at - i);
    buf_add(&out, nw->data, nw->len);
    i = at + old->len;
    done++;
  }
  return buf_to_str(&out);
}

static Value affix(VM *vm, const CallArgs *a, const char *name, bool suffix) {
  SELF(name);
  if (a->npos < 2 || a->npos > 4) return vm_raise(vm, EXC_TypeError, "%s() takes from 1 to 3 arguments", name);
  size_t from, to;
  int empty = range_args(vm, a, 2, self, &from, &to);
  if (empty < 0) return VAL_ERR;
  Value arg = a->pos[1];
  size_t count = val_is_obj(arg, K_TUPLE) ? as_tuple(arg)->n : 1;
  for (size_t i = 0; i < count; i++) {
    Value item = val_is_obj(arg, K_TUPLE) ? as_tuple(arg)->items[i] : arg;
    if (!val_is_str(item)) {
      return vm_raise(vm, EXC_TypeError, "%s first arg must be str or a tuple of str, not %s", name, val_type_name(vm, item));
    }
    Str *p = as_str(item);
    if (empty || to - from < p->len) continue;
    const char *at = suffix ? self->data + to - p->len : self->data + from;
    if (memcmp(at, p->data, p->len) == 0) return val_bool(true);
  }
  return val_bool(false);
}

static Value m_startswith(VM *vm, const CallArgs *a) { return affix(vm, a, "startswith", false); }
static Value m_endswith(VM *vm, const CallArgs *a) { return affix(vm, a, "endswith", true); }

/* ---- case ---- */

typedef uint32_t (*CaseFn)(uint32_t);

typedef enum { CASE_UPPER, CASE_LOWER, CASE_FOLD, CASE_SWAP, CASE_CAPITALIZE, CASE_TITLE } CaseMode;

/* Capital sigma lowers to the final form when a cased letter precedes it and none follows (apostrophes, periods and
   other marks inside a word are skipped). */
static bool case_ignorable(uint32_t cp) {
  return cp == '\'' || cp == '.' || cp == ':' || cp == '^' || cp == '`' || cp == 0xAD || cp == 0xB7 || cp == 0x2019 ||
         (cp >= 0x300 && cp <= 0x36F);
}

static bool final_sigma(const Str *s, size_t next, bool cased_before) {
  if (!cased_before) return false;
  while (next < s->len) {
    uint32_t cp = u8_decode(s->data, s->len, &next);
    if (!case_ignorable(cp)) return !cp_is_cased(cp);
  }
  return true;
}

static Value map_case(const Str *s, CaseMode mode) {
  Buf out = {0};
  bool cased = false;  /* the last character that is not case-ignorable was cased (final sigma) */
  bool in_word = false;  /* the previous character was cased (title) */
  for (size_t i = 0; i < s->len;) {
    bool first = i == 0;
    uint32_t cp = u8_decode(s->data, s->len, &i);
    CaseMode m = mode;
    if (mode == CASE_CAPITALIZE) m = first ? CASE_TITLE : CASE_LOWER;
    else if (mode == CASE_TITLE && in_word) m = CASE_LOWER;
    else if (mode == CASE_SWAP) m = cp_is_upper(cp) ? CASE_LOWER : CASE_UPPER;
    uint32_t to[3] = {cp, 0, 0};
    int n = 1;
    if (mode == CASE_SWAP && !cp_is_upper(cp) && !cp_is_lower(cp)) n = 1;
    else if (m == CASE_UPPER) n = cp_full_upper(cp, to);
    else if (m == CASE_TITLE) n = cp_full_title(cp, to);
    else if (m == CASE_FOLD) n = cp_full_fold(cp, to);
    else if (cp == 0x3A3 && final_sigma(s, i, cased)) to[0] = 0x3C2;
    else n = cp_full_lower(cp, to);
    for (int k = 0; k < n; k++) {
      char enc[4];
      int len = u8_encode(to[k], enc);
      buf_add(&out, enc, (size_t)len);
    }
    if (!case_ignorable(cp)) cased = cp_is_cased(cp);
    in_word = cp_is_cased(cp);
  }
  return buf_to_str(&out);
}

static Value m_upper(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "upper")) return VAL_ERR;
  SELF("upper");
  return map_case(self, CASE_UPPER);
}

static Value m_lower(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "lower")) return VAL_ERR;
  SELF("lower");
  return map_case(self, CASE_LOWER);
}

static Value m_casefold(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "casefold")) return VAL_ERR;
  SELF("casefold");
  return map_case(self, CASE_FOLD);
}

static Value m_swapcase(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "swapcase")) return VAL_ERR;
  SELF("swapcase");
  return map_case(self, CASE_SWAP);
}

static Value m_capitalize(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "capitalize")) return VAL_ERR;
  SELF("capitalize");
  return map_case(self, CASE_CAPITALIZE);
}

static Value m_title(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "title")) return VAL_ERR;
  SELF("title");
  return map_case(self, CASE_TITLE);
}

/* ---- classification ---- */

typedef bool (*CpPred)(uint32_t);

static bool is_alnum(uint32_t cp) { return cp_is_alpha(cp) || cp_is_digit(cp) || cp_is_numeric(cp); }

static Value all_chars(const Str *s, CpPred pred) {
  if (s->len == 0) return val_bool(false);
  for (size_t i = 0; i < s->len;) {
    if (!pred(u8_decode(s->data, s->len, &i))) return val_bool(false);
  }
  return val_bool(true);
}

static Value m_isnumeric(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isnumeric")) return VAL_ERR;
  SELF("isnumeric");
  return all_chars(self, cp_is_numeric);
}

static Value m_isdecimal(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isdecimal")) return VAL_ERR;
  SELF("isdecimal");
  return all_chars(self, cp_is_decimal);
}

static Value m_isprintable(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isprintable")) return VAL_ERR;
  SELF("isprintable");
  for (size_t i = 0; i < self->len;) {
    if (!cp_is_printable(u8_decode(self->data, self->len, &i))) return val_bool(false);
  }
  return val_bool(true);
}

static Value m_istitle(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "istitle")) return VAL_ERR;
  SELF("istitle");
  bool cased = false, any = false;
  for (size_t i = 0; i < self->len;) {
    uint32_t cp = u8_decode(self->data, self->len, &i);
    if (cp_is_upper(cp) || cp_is_title(cp)) {
      if (cased) return val_bool(false);
      cased = any = true;
    } else if (cp_is_lower(cp)) {
      if (!cased) return val_bool(false);
      any = true;
    } else {
      cased = false;
    }
  }
  return val_bool(any);
}

static Value m_isalpha(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isalpha")) return VAL_ERR;
  SELF("isalpha");
  return all_chars(self, cp_is_alpha);
}
static Value m_isdigit(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isdigit")) return VAL_ERR;
  SELF("isdigit");
  return all_chars(self, cp_is_digit);
}
static Value m_isalnum(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isalnum")) return VAL_ERR;
  SELF("isalnum");
  return all_chars(self, is_alnum);
}
static Value m_isidentifier(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isidentifier")) return VAL_ERR;
  SELF("isidentifier");
  if (self->len == 0) return val_bool(false);
  for (size_t i = 0, first = 1; i < self->len; first = 0) {
    uint32_t cp = u8_decode(self->data, self->len, &i);
    bool ok = first ? cp_is_id_start(cp) : cp_is_id_continue(cp);
    if (!ok) return val_bool(false);
  }
  return val_bool(true);
}
static Value m_isascii(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isascii")) return VAL_ERR;
  SELF("isascii");
  return val_bool(self->ascii != 0);
}

static Value m_isspace(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isspace")) return VAL_ERR;
  SELF("isspace");
  return all_chars(self, cp_is_space);
}

static Value case_test(const Str *s, bool upper) {
  bool seen = false;
  for (size_t i = 0; i < s->len;) {
    uint32_t cp = u8_decode(s->data, s->len, &i);
    if (cp_is_title(cp) || (upper ? cp_is_lower(cp) : cp_is_upper(cp))) return val_bool(false);
    if (upper ? cp_is_upper(cp) : cp_is_lower(cp)) seen = true;
  }
  return val_bool(seen);
}

static Value m_isupper(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "isupper")) return VAL_ERR;
  SELF("isupper");
  return case_test(self, true);
}
static Value m_islower(VM *vm, const CallArgs *a) {
  if (!only_self(vm, a, "islower")) return VAL_ERR;
  SELF("islower");
  return case_test(self, false);
}

/* ---- splitting and joining ---- */

static Value m_split_impl(VM *vm, const CallArgs *a, const char *name, bool right) {
  SELF(name);
  Value sepv = args_get(a, 1, "sep");
  Value maxv = args_get(a, 2, "maxsplit");
  int64_t maxsplit = -1;
  if (!val_is_err(maxv) && val_as_index(vm, maxv, &maxsplit) < 0) return VAL_ERR;
  Value out = list_new(8);
  bool ws = val_is_err(sepv) || sepv.tag == V_NONE;
  if (ws) {
    /* collect words as byte ranges */
    size_t cap = 16, n = 0;
    size_t *rng = xmalloc(cap * 2 * sizeof *rng);
    for (size_t i = 0; i < self->len;) {
      size_t j = i;
      uint32_t cp = u8_decode(self->data, self->len, &j);
      if (cp_is_space(cp)) {
        i = j;
        continue;
      }
      size_t start = i;
      i = j;
      while (i < self->len) {
        j = i;
        cp = u8_decode(self->data, self->len, &j);
        if (cp_is_space(cp)) break;
        i = j;
      }
      if (mem_short(vm)) {
        free(rng);
        val_decref(out);
        return VAL_ERR;
      }
      if (n == cap) {
        cap *= 2;
        size_t *grown = realloc(rng, cap * 2 * sizeof *rng);
        if (!grown) {
          free(rng);
          val_decref(out);
          return vm_raise(vm, EXC_MemoryError, "out of memory");
        }
        rng = grown;
      }
      rng[2 * n] = start;
      rng[2 * n + 1] = i;
      n++;
    }
    if (maxsplit < 0 || (size_t)maxsplit >= n) {
      for (size_t k = 0; k < n && !mem_low; k++) list_append(as_list(out), sub(self, rng[2 * k], rng[2 * k + 1]));
    } else if (!right) {
      for (size_t k = 0; k < (size_t)maxsplit && !mem_low; k++) list_append(as_list(out), sub(self, rng[2 * k], rng[2 * k + 1]));
      list_append(as_list(out), sub(self, rng[2 * maxsplit], self->len));  /* the remainder is kept as it is */
    } else {
      size_t first = n - (size_t)maxsplit;
      list_append(as_list(out), sub(self, 0, rng[2 * (first - 1) + 1]));
      for (size_t k = first; k < n && !mem_low; k++) list_append(as_list(out), sub(self, rng[2 * k], rng[2 * k + 1]));
    }
    free(rng);
    return out;
  }
  Str *sep = arg_str(vm, sepv, "sep");
  if (!sep) {
    val_decref(out);
    return VAL_ERR;
  }
  if (sep->len == 0) {
    val_decref(out);
    return vm_raise(vm, EXC_ValueError, "empty separator");
  }
  if (!right) {
    size_t i = 0;
    int64_t done = 0;
    for (;;) {
      size_t at = (maxsplit >= 0 && done >= maxsplit) ? SIZE_MAX : find_bytes(self->data, i, self->len, sep->data, sep->len);
      if (at == SIZE_MAX) {
        list_append(as_list(out), sub(self, i, self->len));
        break;
      }
      list_append(as_list(out), sub(self, i, at));
      i = at + sep->len;
      done++;
    }
    return out;
  }
  size_t end = self->len;
  int64_t done = 0;
  Value parts = list_new(8);
  for (;;) {
    size_t at = (maxsplit >= 0 && done >= maxsplit) ? SIZE_MAX : rfind_bytes(self->data, 0, end, sep->data, sep->len);
    if (at == SIZE_MAX) {
      list_append(as_list(parts), sub(self, 0, end));
      break;
    }
    list_append(as_list(parts), sub(self, at + sep->len, end));
    end = at;
    done++;
  }
  for (size_t k = as_list(parts)->n; k-- > 0;) list_append(as_list(out), val_incref(as_list(parts)->items[k]));
  val_decref(parts);
  if (mem_short(vm)) {
    val_decref(out);
    return VAL_ERR;
  }
  return out;
}

static Value m_split(VM *vm, const CallArgs *a) {
  static const char *const kw_m_split[] = {"sep", "maxsplit"};
  if (method_args(vm, a, "split", 2, kw_m_split, 2) < 0) return VAL_ERR;
  return m_split_impl(vm, a, "split", false);
}
static Value m_rsplit(VM *vm, const CallArgs *a) {
  static const char *const kw_m_rsplit[] = {"sep", "maxsplit"};
  if (method_args(vm, a, "rsplit", 2, kw_m_rsplit, 2) < 0) return VAL_ERR;
  return m_split_impl(vm, a, "rsplit", true);
}

static Value m_splitlines(VM *vm, const CallArgs *a) {
  static const char *const kw_m_splitlines[] = {"keepends"};
  if (method_args(vm, a, "splitlines", 1, kw_m_splitlines, 1) < 0) return VAL_ERR;
  SELF("splitlines");
  Value keepv = args_get(a, 1, "keepends");
  bool keep = !val_is_err(keepv) && val_truthy(vm, keepv) > 0;
  Value out = list_new(8);
  size_t start = 0;
  for (size_t i = 0; i < self->len;) {
    if (mem_short(vm)) {
      val_decref(out);
      return VAL_ERR;
    }
    char c = self->data[i];
    if (c == '\n' || c == '\r') {
      size_t eol = i + 1;
      if (c == '\r' && eol < self->len && self->data[eol] == '\n') eol++;
      list_append(as_list(out), sub(self, start, keep ? eol : i));
      start = eol;
      i = eol;
    } else {
      i++;
    }
  }
  if (start < self->len) list_append(as_list(out), sub(self, start, self->len));
  return out;
}

static Value m_join(VM *vm, const CallArgs *a) {
  SELF("join");
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "join() takes exactly one argument (%zu given)", a->npos - 1);
  Value items = list_from_iterable(vm, a->pos[1]);
  if (val_is_err(items)) return VAL_ERR;
  Buf out = {0};
  List *l = as_list(items);
  size_t total = 0;
  for (size_t i = 0; i < l->n; i++) {
    if (val_is_str(l->items[i])) total += as_str(l->items[i])->len + self->len;
  }
  if (!mem_check(vm, 3 * total)) {  /* the growing buffer and the finished string */
    val_decref(items);
    return VAL_ERR;
  }
  for (size_t i = 0; i < l->n; i++) {
    if (!val_is_str(l->items[i])) {
      vm_raise(vm, EXC_TypeError, "sequence item %zu: expected str instance, %s found", i, val_type_name(vm, l->items[i]));
      buf_free(&out);
      val_decref(items);
      return VAL_ERR;
    }
    if (i > 0) buf_add(&out, self->data, self->len);
    buf_add(&out, as_str(l->items[i])->data, as_str(l->items[i])->len);
  }
  val_decref(items);
  return buf_to_str(&out);
}

/* ---- stripping ---- */

static bool in_charset(const Str *set, uint32_t cp) {
  for (size_t i = 0; i < set->len;) {
    if (u8_decode(set->data, set->len, &i) == cp) return true;
  }
  return false;
}

static Value strip_impl(VM *vm, const CallArgs *a, const char *name, bool left, bool right) {
  SELF(name);
  Str *set = NULL;
  Value cv = args_get(a, 1, "chars");
  if (!val_is_err(cv) && cv.tag != V_NONE) {
    set = arg_str(vm, cv, "strip arg");
    if (!set) return VAL_ERR;
  }
  size_t start = 0, end = self->len;
  while (left && start < end) {
    size_t j = start;
    uint32_t cp = u8_decode(self->data, self->len, &j);
    if (set ? !in_charset(set, cp) : !cp_is_space(cp)) break;
    start = j;
  }
  while (right && end > start) {
    size_t b = end - 1;
    while (b > start && ((unsigned char)self->data[b] & 0xC0) == 0x80) b--;
    size_t j = b;
    uint32_t cp = u8_decode(self->data, self->len, &j);
    if (set ? !in_charset(set, cp) : !cp_is_space(cp)) break;
    end = b;
  }
  return sub(self, start, end);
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

static Value m_removeprefix(VM *vm, const CallArgs *a) {
  SELF("removeprefix");
  if (args_count(vm, a, "removeprefix", 2, 2) < 0) return VAL_ERR;
  Str *p = arg_str(vm, a->pos[1], "removeprefix() argument");
  if (!p) return VAL_ERR;
  if (self->len >= p->len && memcmp(self->data, p->data, p->len) == 0) return sub(self, p->len, self->len);
  return val_incref(a->pos[0]);
}

static Value m_removesuffix(VM *vm, const CallArgs *a) {
  SELF("removesuffix");
  if (args_count(vm, a, "removesuffix", 2, 2) < 0) return VAL_ERR;
  Str *p = arg_str(vm, a->pos[1], "removesuffix() argument");
  if (!p) return VAL_ERR;
  if (p->len && self->len >= p->len && memcmp(self->data + self->len - p->len, p->data, p->len) == 0) {
    return sub(self, 0, self->len - p->len);
  }
  return val_incref(a->pos[0]);
}

/* ---- padding ---- */

static int fill_arg(VM *vm, const CallArgs *a, size_t i, char out[5], size_t *len) {
  out[0] = ' ';
  *len = 1;
  if (a->npos > i) {
    Str *f = arg_str(vm, a->pos[i], "fill character");
    if (!f) return -1;
    if (f->nchars != 1) {
      vm_raise(vm, EXC_TypeError, "The fill character must be exactly one character long");
      return -1;
    }
    memcpy(out, f->data, f->len);
    *len = f->len;
  }
  return 0;
}

static Value pad_impl(VM *vm, const CallArgs *a, const char *name, int mode) {
  SELF(name);
  if (a->npos < 2 || a->npos > 3) return vm_raise(vm, EXC_TypeError, "%s() takes 1 or 2 arguments", name);
  int64_t width;
  if (val_as_index(vm, a->pos[1], &width) < 0) return VAL_ERR;
  char fill[5];
  size_t fl;
  if (fill_arg(vm, a, 2, fill, &fl) < 0) return VAL_ERR;
  size_t total = width > 0 ? (size_t)width : 0;
  if (total <= self->nchars) return val_incref(a->pos[0]);
  size_t pad = total - self->nchars;
  size_t left = mode == 0 ? 0 : (mode == 1 ? pad : pad / 2 + (pad & total & 1));
  size_t right = pad - left;
  if (pad > SIZE_MAX / 16 || !mem_check(vm, 3 * (pad * fl + self->len))) {
    if (val_is_err(vm->exc)) vm_raise(vm, EXC_OverflowError, "padded string is too long");
    return VAL_ERR;
  }
  Buf out = {0};
  for (size_t i = 0; i < left; i++) buf_add(&out, fill, fl);
  buf_add(&out, self->data, self->len);
  for (size_t i = 0; i < right; i++) buf_add(&out, fill, fl);
  return buf_to_str(&out);
}

static Value m_ljust(VM *vm, const CallArgs *a) { return pad_impl(vm, a, "ljust", 0); }
static Value m_rjust(VM *vm, const CallArgs *a) { return pad_impl(vm, a, "rjust", 1); }
static Value m_center(VM *vm, const CallArgs *a) { return pad_impl(vm, a, "center", 2); }

static Value m_zfill(VM *vm, const CallArgs *a) {
  SELF("zfill");
  int64_t width;
  if (a->npos != 2 || val_as_index(vm, a->pos[1], &width) < 0) return a->npos != 2 ? vm_raise(vm, EXC_TypeError, "zfill() takes exactly one argument") : VAL_ERR;
  if (width <= 0 || (size_t)width <= self->nchars) return val_incref(a->pos[0]);
  size_t pad = (size_t)width - self->nchars;
  if (pad > SIZE_MAX / 16 || !mem_check(vm, 3 * (pad + self->len))) {
    if (val_is_err(vm->exc)) vm_raise(vm, EXC_OverflowError, "padded string is too long");
    return VAL_ERR;
  }
  Buf out = {0};
  size_t skip = 0;
  if (self->len && (self->data[0] == '+' || self->data[0] == '-')) {
    buf_putc(&out, self->data[0]);
    skip = 1;
  }
  buf_fill(&out, '0', pad);
  buf_add(&out, self->data + skip, self->len - skip);
  return buf_to_str(&out);
}

static Value partition_impl(VM *vm, const CallArgs *a, const char *name, bool right) {
  SELF(name);
  Str *sep = a->npos == 2 ? arg_str(vm, a->pos[1], "separator") : NULL;
  if (!sep) return a->npos == 2 ? VAL_ERR : vm_raise(vm, EXC_TypeError, "%s() takes exactly one argument", name);
  if (sep->len == 0) return vm_raise(vm, EXC_ValueError, "empty separator");
  size_t at = right ? rfind_bytes(self->data, 0, self->len, sep->data, sep->len)
                    : find_bytes(self->data, 0, self->len, sep->data, sep->len);
  Value t = tuple_new(3);
  if (at == SIZE_MAX) {
    as_tuple(t)->items[0] = right ? str_new("", 0) : val_incref(a->pos[0]);
    as_tuple(t)->items[1] = str_new("", 0);
    as_tuple(t)->items[2] = right ? val_incref(a->pos[0]) : str_new("", 0);
  } else {
    as_tuple(t)->items[0] = sub(self, 0, at);
    as_tuple(t)->items[1] = val_incref(a->pos[1]);
    as_tuple(t)->items[2] = sub(self, at + sep->len, self->len);
  }
  return t;
}

static Value m_partition(VM *vm, const CallArgs *a) { return partition_impl(vm, a, "partition", false); }
static Value m_rpartition(VM *vm, const CallArgs *a) { return partition_impl(vm, a, "rpartition", true); }

static Value m_format_map(VM *vm, const CallArgs *a) {
  SELF("format_map");
  if (a->npos != 2 || a->nkw) return vm_raise(vm, EXC_TypeError, "format_map() takes exactly one argument%s", "");
  return str_format_map(vm, self, a->pos[1]);
}

static Value m_format(VM *vm, const CallArgs *a) {
  SELF("format");
  return str_format_method(vm, self, a->pos + 1, a->npos - 1, a->kwn, a->kwv, a->nkw);
}

static Value m_expandtabs(VM *vm, const CallArgs *a) {
  static const char *const kw_m_expandtabs[] = {"tabsize"};
  if (method_args(vm, a, "expandtabs", 1, kw_m_expandtabs, 1) < 0) return VAL_ERR;
  SELF("expandtabs");
  int64_t tab = 8;
  if (a->npos > 1 && val_as_index(vm, a->pos[1], &tab) < 0) return VAL_ERR;
  Buf out = {0};
  size_t col = 0;
  for (size_t i = 0; i < self->len; i++) {
    char c = self->data[i];
    if (c == '\t') {
      size_t n = tab > 0 ? (size_t)tab - col % (size_t)tab : 0;
      if (tab > INT32_MAX || !buf_room(vm, &out, n)) {
        buf_free(&out);
        if (val_is_err(vm->exc)) vm_raise(vm, EXC_OverflowError, "tab size is too large");
        return VAL_ERR;
      }
      buf_fill(&out, ' ', n);
      col += n;
    } else {
      buf_putc(&out, c);
      col = c == '\n' || c == '\r' ? 0 : col + (((unsigned char)c & 0xC0) != 0x80);
    }
  }
  return buf_to_str(&out);
}

/* str.translate(table): table maps ordinals to ordinals, strings or None (delete); missing keys are unchanged */
static Value m_translate(VM *vm, const CallArgs *a) {
  SELF("translate");
  if (a->npos != 2) return vm_raise(vm, EXC_TypeError, "translate() takes exactly one argument (%zu given)", a->npos - 1);
  Buf out = {0};
  for (size_t i = 0; i < self->len;) {
    size_t start = i;
    uint32_t cp = u8_decode(self->data, self->len, &i);
    if (out.len + 64 > out.cap && !mem_check(vm, 2 * out.len)) {
      buf_free(&out);
      return VAL_ERR;
    }
    Value key = val_int((int64_t)cp);
    Value r = val_getitem(vm, a->pos[1], key);
    if (val_is_err(r)) {
      if (vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_KeyError])) ||
          vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_IndexError]))) {
        vm_clear_error(vm);
        buf_add(&out, self->data + start, i - start);
        continue;
      }
      buf_free(&out);
      return VAL_ERR;
    }
    if (r.tag == V_NONE) {
    } else if (r.tag == V_INT) {
      if (r.u.i < 0 || r.u.i > 0x10FFFF) {
        buf_free(&out);
        return vm_raise(vm, EXC_ValueError, "character mapping must be in range(0x110000)%s", "");
      }
      char enc[4];
      int n = u8_encode((uint32_t)r.u.i, enc);
      buf_add(&out, enc, (size_t)n);
    } else if (val_is_str(r)) {
      if (!buf_room(vm, &out, as_str(r)->len)) {
        val_decref(r);
        buf_free(&out);
        return VAL_ERR;
      }
      buf_add(&out, as_str(r)->data, as_str(r)->len);
      val_decref(r);
    } else {
      val_decref(r);
      buf_free(&out);
      return vm_raise(vm, EXC_TypeError, "character mapping must return integer, None or str%s", "");
    }
  }
  return buf_to_str(&out);
}

/* str.maketrans(x[, y[, z]]): classmethod building a translate() table */
static Value m_maketrans(VM *vm, const CallArgs *a) {
  size_t n = a->npos - 1;
  if (n < 1 || n > 3) return vm_raise(vm, EXC_TypeError, "maketrans expected 1 to 3 arguments, got %zu", n);
  Value d = dict_new();
  Dict *dd = (Dict *)d.u.o;
  if (n == 1) {
    if (!val_is_obj(a->pos[1], K_DICT)) {
      val_decref(d);
      return vm_raise(vm, EXC_TypeError, "if you give only one argument to maketrans it must be a dict%s", "");
    }
    Dict *src = (Dict *)a->pos[1].u.o;
    for (size_t i = 0; i < src->nentries; i++) {
      const DictEntry *e = &src->entries[i];
      if (val_is_err(e->key)) continue;
      Value k = e->key;
      Value kk = k;
      if (val_is_str(k)) {
        if (as_str(k)->nchars != 1) {
          val_decref(d);
          return vm_raise(vm, EXC_ValueError, "string keys in translate table must be of length 1%s", "");
        }
        size_t pos = 0;
        kk = val_int((int64_t)u8_decode(as_str(k)->data, as_str(k)->len, &pos));
      } else if (k.tag != V_INT) {
        val_decref(d);
        return vm_raise(vm, EXC_TypeError, "keys in translate table must be strings or integers%s", "");
      }
      if (dict_set(vm, dd, kk, e->value) < 0) {
        val_decref(d);
        return VAL_ERR;
      }
    }
    return d;
  }
  if (!val_is_str(a->pos[1]) || !val_is_str(a->pos[2])) {
    val_decref(d);
    return vm_raise(vm, EXC_TypeError, "maketrans arguments must be strings%s", "");
  }
  Str *x = as_str(a->pos[1]), *y = as_str(a->pos[2]);
  if (x->nchars != y->nchars) {
    val_decref(d);
    return vm_raise(vm, EXC_ValueError, "the first two maketrans arguments must have equal length%s", "");
  }
  for (size_t i = 0, j = 0; i < x->len;) {
    Value k = val_int((int64_t)u8_decode(x->data, x->len, &i));
    Value v = val_int((int64_t)u8_decode(y->data, y->len, &j));
    if (dict_set(vm, dd, k, v) < 0) {
      val_decref(d);
      return VAL_ERR;
    }
  }
  if (n == 3) {
    if (!val_is_str(a->pos[3])) {
      val_decref(d);
      return vm_raise(vm, EXC_TypeError, "maketrans third argument must be a string%s", "");
    }
    Str *z = as_str(a->pos[3]);
    for (size_t i = 0; i < z->len;) {
      Value k = val_int((int64_t)u8_decode(z->data, z->len, &i));
      if (dict_set(vm, dd, k, VAL_NONE) < 0) {
        val_decref(d);
        return VAL_ERR;
      }
    }
  }
  return d;
}

/* ---- constructor ---- */

static Value str_new_inner(VM *vm, const CallArgs *a) {
  const Value *enc = a->npos > 2 ? &a->pos[2] : NULL, *errs = a->npos > 3 ? &a->pos[3] : NULL;
  Value *obj = a->npos > 1 ? (Value *)&a->pos[1] : NULL;
  for (size_t k = 0; k < a->nkw; k++) {
    if (strcmp(a->kwn[k]->data, "encoding") == 0) enc = &a->kwv[k];
    else if (strcmp(a->kwn[k]->data, "errors") == 0) errs = &a->kwv[k];
    else if (strcmp(a->kwn[k]->data, "object") == 0) obj = (Value *)&a->kwv[k];
    else return vm_raise(vm, EXC_TypeError, "'%s' is an invalid keyword argument for str()", a->kwn[k]->data);
  }
  if (enc || errs) {  /* str(bytes_like, encoding, errors): decode */
    if (!obj) return str_new("", 0);
    if (vm_is_memoryview(vm, *obj)) {  /* decode the bytes the view holds */
      Value conv = vm_memoryview_bytes(vm, *obj);
      if (val_is_err(conv)) return VAL_ERR;
      Value *pos2 = xmalloc((a->npos + 1) * sizeof *pos2);
      Value *kwv2 = xmalloc((a->nkw + 1) * sizeof *kwv2);
      memcpy(pos2, a->pos, a->npos * sizeof *pos2);
      memcpy(kwv2, a->kwv, a->nkw * sizeof *kwv2);
      if (obj >= a->pos && obj < a->pos + a->npos) pos2[obj - a->pos] = conv;
      else kwv2[obj - a->kwv] = conv;
      CallArgs a2 = {pos2, a->npos, kwv2, a->kwn, a->nkw};
      Value r = str_new_inner(vm, &a2);
      val_decref(conv);
      free(pos2);
      free(kwv2);
      return r;
    }
    if (!val_is_bytes_like(*obj))
      return vm_raise(vm, EXC_TypeError, "decoding to str: need a bytes-like object, %s found", val_type_name(vm, *obj));
    Value fname = str_from_cstr("decode");
    Value fn = val_getattr(vm, *obj, as_str(fname));
    val_decref(fname);
    if (val_is_err(fn)) return VAL_ERR;
    Value args[2] = {enc ? *enc : str_from_cstr("utf-8"), errs ? *errs : str_from_cstr("strict")};
    Value r = vm_call(vm, fn, args, 2, NULL, NULL, 0);
    if (!enc) val_decref(args[0]);
    if (!errs) val_decref(args[1]);
    val_decref(fn);
    return r;
  }
  if (a->npos == 1 && !obj) return str_new("", 0);
  if (a->npos > 3) return vm_raise(vm, EXC_TypeError, "str() takes at most 3 arguments (%zu given)", a->npos - 1);
  if (a->npos != 2 && !obj) return vm_raise(vm, EXC_TypeError, "str() takes at most 1 argument (%zu given)", a->npos - 1);
  return val_str(vm, *obj);
}

static Value m_getnewargs(VM *vm, const CallArgs *a) {
  SELF("__getnewargs__");
  Value t = tuple_new(1);
  as_tuple(t)->items[0] = str_new(self->data, self->len);
  return t;
}

static Value str_new_fn(VM *vm, const CallArgs *a) { return new_for_class(a, str_new_inner(vm, a), vm->str_class); }

static Value m_len(VM *vm, const CallArgs *a) {
  SELF("__len__");
  return val_int((int64_t)self->nchars);
}

void types_str_init(VM *vm) {
  static const MethodDef defs[] = {
      {"find", m_find},          {"rfind", m_rfind},       {"index", m_index},       {"rindex", m_rindex},
      {"count", m_count},        {"replace", m_replace},   {"startswith", m_startswith}, {"endswith", m_endswith},
      {"upper", m_upper},        {"lower", m_lower},       {"casefold", m_casefold},    {"swapcase", m_swapcase},
      {"capitalize", m_capitalize}, {"title", m_title},    {"isalpha", m_isalpha},   {"isdigit", m_isdigit},
      {"isnumeric", m_isnumeric}, {"isdecimal", m_isdecimal},
      {"isprintable", m_isprintable}, {"istitle", m_istitle}, {"format_map", m_format_map}, {"isalnum", m_isalnum},   {"isspace", m_isspace}, {"isidentifier", m_isidentifier}, {"isascii", m_isascii},
      {"isupper", m_isupper},    {"islower", m_islower},   {"split", m_split},       {"rsplit", m_rsplit},
      {"splitlines", m_splitlines}, {"join", m_join},      {"strip", m_strip},       {"lstrip", m_lstrip},
      {"rstrip", m_rstrip},      {"removeprefix", m_removeprefix}, {"removesuffix", m_removesuffix},
      {"ljust", m_ljust},        {"rjust", m_rjust},       {"center", m_center},     {"zfill", m_zfill},
      {"partition", m_partition}, {"rpartition", m_rpartition}, {"format", m_format}, {"expandtabs", m_expandtabs}, {"translate", m_translate}, {"maketrans", m_maketrans},
      {"__len__", m_len},        {"__new__", str_new_fn},   {"__getnewargs__", m_getnewargs},
  };
  register_methods(vm, vm->str_class, defs, sizeof defs / sizeof *defs);
  register_classmethod(vm, vm->str_class, "maketrans");
}
