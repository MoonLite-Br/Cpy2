/* unicode.h - compact character classification and case mapping. */
#ifndef CPY2_UNICODE_H
#define CPY2_UNICODE_H

#include <stdbool.h>
#include <stdint.h>

/* Covers Latin (including Vietnamese), Greek, Cyrillic, CJK and common symbols; the full Unicode
 * database arrives with the unicodedata module in the standard library phase.  Case mapping and the upper/lower
 * properties are complete (unicode_case.h). */
uint32_t cp_upper(uint32_t cp);
uint32_t cp_lower(uint32_t cp);
bool cp_is_upper(uint32_t cp);
bool cp_is_lower(uint32_t cp);
bool cp_is_title(uint32_t cp);
bool cp_is_cased(uint32_t cp);
/* Full case mappings (one code point may become up to three); each returns the number written to out. */
int cp_full_upper(uint32_t cp, uint32_t out[3]);
int cp_full_lower(uint32_t cp, uint32_t out[3]);
int cp_full_title(uint32_t cp, uint32_t out[3]);
int cp_full_fold(uint32_t cp, uint32_t out[3]);
bool cp_is_alpha(uint32_t cp);
bool cp_is_digit(uint32_t cp);
bool cp_is_decimal(uint32_t cp);
bool cp_is_numeric(uint32_t cp);
bool cp_is_printable(uint32_t cp);
bool cp_is_id_start(uint32_t cp);
bool cp_is_id_continue(uint32_t cp);
bool cp_is_space(uint32_t cp);

#endif
