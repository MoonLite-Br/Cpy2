/* hashes.h - message digests (MD5, SHA-1, SHA-2, SHA-3/SHAKE, BLAKE2) and PBKDF2, with no external library. */
#ifndef CPY2_HASHES_H
#define CPY2_HASHES_H

#include <stddef.h>
#include <stdint.h>

#define HASH_MAX_DIGEST 64
#define HASH_MAX_BLOCK 168

typedef struct HashParams {
  size_t out_len;        /* SHAKE output length / BLAKE2 digest size (0: algorithm default) */
  const uint8_t *key;    /* BLAKE2 only */
  size_t key_len;
  const uint8_t *salt;   /* BLAKE2 only, zero-padded to the algorithm's salt size */
  size_t salt_len;
  const uint8_t *person; /* BLAKE2 only */
  size_t person_len;
} HashParams;

typedef struct HashInfo {
  const char *name;
  size_t block_size;
  size_t digest_size;    /* 0 for the extendable-output functions */
} HashInfo;

const HashInfo *hash_find(const char *name);
/* Digest of data into out (capacity at least out_len or HASH_MAX_DIGEST for fixed-size algorithms; SHAKE and BLAKE2
 * callers size it themselves from p->out_len). Returns the number of bytes written, or 0 for an invalid parameter. */
size_t hash_digest(const HashInfo *h, const uint8_t *data, size_t n, const HashParams *p, uint8_t *out);
/* HMAC and PBKDF2-HMAC over a fixed-size algorithm; out must hold dklen bytes. */
void hash_hmac(const HashInfo *h, const uint8_t *key, size_t klen, const uint8_t *msg, size_t n, uint8_t *out);
void hash_pbkdf2(const HashInfo *h, const uint8_t *pw, size_t pwlen, const uint8_t *salt, size_t saltlen,
                 uint64_t iters, uint8_t *out, size_t dklen);

#endif
