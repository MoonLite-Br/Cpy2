/* unicode.h - compact character classification and case mapping. */
#ifndef CPY2_UNICODE_H
#define CPY2_UNICODE_H

#include <stdbool.h>
#include <stdint.h>

/* Covers Latin (including Vietnamese), Greek, Cyrillic, CJK and common symbols; the full Unicode
 * database arrives with the unicodedata module in the standard library phase. */
uint32_t cp_upper(uint32_t cp);
uint32_t cp_lower(uint32_t cp);
bool cp_is_upper(uint32_t cp);
bool cp_is_lower(uint32_t cp);
bool cp_is_alpha(uint32_t cp);
bool cp_is_digit(uint32_t cp);
bool cp_is_space(uint32_t cp);

#endif
