/* unicode.c - compact character classification and case mapping. */
#include "unicode.h"
#include <stddef.h>

typedef struct { uint32_t lo, hi; int32_t delta; uint32_t step; } CaseDelta;
typedef struct { uint32_t cp, n, out[3]; } CaseSpecial;
typedef struct { uint32_t lo, hi; } CpRange;

#include "unicode_case.h"

#define COUNT(a) (sizeof(a) / sizeof *(a))

static bool in_ranges(const CpRange *r, size_t n, uint32_t cp) {
  size_t lo = 0, hi = n;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (cp < r[mid].lo) hi = mid;
    else if (cp > r[mid].hi) lo = mid + 1;
    else return true;
  }
  return false;
}

static uint32_t apply_delta(const CaseDelta *r, size_t n, uint32_t cp) {
  size_t lo = 0, hi = n;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (cp < r[mid].lo) hi = mid;
    else if (cp > r[mid].hi) lo = mid + 1;
    else return (cp - r[mid].lo) % r[mid].step ? cp : (uint32_t)((int32_t)cp + r[mid].delta);
  }
  return cp;
}

static int full_map(const CaseSpecial *t, size_t n, uint32_t cp, uint32_t simple, uint32_t out[3]) {
  size_t lo = 0, hi = n;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (cp < t[mid].cp) hi = mid;
    else if (cp > t[mid].cp) lo = mid + 1;
    else {
      for (uint32_t k = 0; k < t[mid].n; k++) out[k] = t[mid].out[k];
      return (int)t[mid].n;
    }
  }
  out[0] = simple;
  return 1;
}

bool cp_is_lower(uint32_t cp) {
  if (cp < 0x80) return cp >= 'a' && cp <= 'z';
  return in_ranges(range_lower, COUNT(range_lower), cp);
}

bool cp_is_upper(uint32_t cp) {
  if (cp < 0x80) return cp >= 'A' && cp <= 'Z';
  return in_ranges(range_upper, COUNT(range_upper), cp);
}

bool cp_is_title(uint32_t cp) { return cp >= 0x80 && in_ranges(range_title, COUNT(range_title), cp); }

bool cp_is_cased(uint32_t cp) { return cp_is_lower(cp) || cp_is_upper(cp) || cp_is_title(cp); }

uint32_t cp_upper(uint32_t cp) {
  if (cp < 0x80) return (cp >= 'a' && cp <= 'z') ? cp - 32 : cp;
  return apply_delta(delta_upper, COUNT(delta_upper), cp);
}

uint32_t cp_lower(uint32_t cp) {
  if (cp < 0x80) return (cp >= 'A' && cp <= 'Z') ? cp + 32 : cp;
  return apply_delta(delta_lower, COUNT(delta_lower), cp);
}

int cp_full_upper(uint32_t cp, uint32_t out[3]) {
  return full_map(special_upper, COUNT(special_upper), cp, cp_upper(cp), out);
}

int cp_full_lower(uint32_t cp, uint32_t out[3]) {
  return full_map(special_lower, COUNT(special_lower), cp, cp_lower(cp), out);
}

int cp_full_title(uint32_t cp, uint32_t out[3]) {
  return full_map(special_title, COUNT(special_title), cp, cp_upper(cp), out);
}

int cp_full_fold(uint32_t cp, uint32_t out[3]) {
  return full_map(special_fold, COUNT(special_fold), cp, cp_lower(cp), out);
}

#define IN(table) in_ranges(table, COUNT(table), cp)

bool cp_is_alpha(uint32_t cp) {
  if (cp < 0x80) return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
  return IN(range_alpha);
}

bool cp_is_digit(uint32_t cp) {
  if (cp < 0x80) return cp >= '0' && cp <= '9';
  return IN(range_digit);
}

bool cp_is_decimal(uint32_t cp) {
  if (cp < 0x80) return cp >= '0' && cp <= '9';
  return IN(range_decimal);
}

bool cp_is_numeric(uint32_t cp) {
  if (cp < 0x80) return cp >= '0' && cp <= '9';
  return IN(range_numeric);
}

bool cp_is_printable(uint32_t cp) {
  if (cp < 0x80) return cp >= 0x20 && cp < 0x7F;
  return IN(range_printable);
}

bool cp_is_id_start(uint32_t cp) {
  if (cp < 0x80) return cp == '_' || cp_is_alpha(cp);
  return IN(range_id_start);
}

bool cp_is_id_continue(uint32_t cp) {
  if (cp < 0x80) return cp == '_' || cp_is_alpha(cp) || cp_is_digit(cp);
  return IN(range_id_continue);
}

bool cp_is_space(uint32_t cp) {
  return cp == ' ' || (cp >= 9 && cp <= 13) || (cp >= 0x1C && cp <= 0x1F) || cp == 0x85 || cp == 0xA0 ||
         (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000;
}
