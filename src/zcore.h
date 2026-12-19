/* zcore.h - DEFLATE compressor/decompressor, CRC-32 and Adler-32, with no external library. The compressor follows
 * the structure of zlib's deflate (hash chains, lazy matching, tree construction) so that output sizes and bytes
 * agree with zlib for the same level. */
#ifndef CPY2_ZCORE_H
#define CPY2_ZCORE_H

#include <stddef.h>
#include <stdint.h>

#define Z_DEFAULT_STRATEGY 0
#define Z_FILTERED 1
#define Z_HUFFMAN_ONLY 2
#define Z_RLE 3
#define Z_FIXED 4

uint32_t z_crc32(uint32_t crc, const uint8_t *p, size_t n);
uint32_t z_adler32(uint32_t adler, const uint8_t *p, size_t n);

/* Raw DEFLATE body. final != 0: ends with the last block. final == 0: all data in non-final blocks followed by an
 * empty stored block (a sync flush), leaving the output byte-aligned. Returns a malloc'd buffer. */
uint8_t *z_deflate_raw(const uint8_t *in, size_t n, int level, int wbits, int mem_level, int strategy, int final,
                       size_t *out_len);

typedef enum { ZI_DONE = 0, ZI_NEED_MORE = 1, ZI_ERROR = -1 } ZInflateStatus;

/* Decompresses a zlib (wbits 8..15), raw (-8..-15), gzip (24..31) or auto-detected (40..47, 0) stream. out is a
 * malloc'd buffer holding everything decoded so far (also on ZI_NEED_MORE and ZI_ERROR). *used is the number of
 * input bytes consumed by a complete stream. *msg is set on ZI_ERROR. */
ZInflateStatus z_inflate(const uint8_t *in, size_t n, int wbits, uint8_t **out, size_t *out_len, size_t *used,
                         const char **msg);

#endif
