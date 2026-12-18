/* hashes.c - message digests implemented from the published specifications (RFC 1321, FIPS 180-4, FIPS 202,
 * RFC 7693). One-shot interface; the Python layer keeps the data and digests on demand. */
#include "hashes.h"

#include <stdlib.h>
#include <string.h>

/* ---- constants ---- */

static const uint32_t MD5_T[64] = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au,
    0xa8304613u, 0xfd469501u, 0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
    0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u, 0xf61e2562u, 0xc040b340u,
    0x265e5a51u, 0xe9b6c7aau, 0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
    0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu, 0xa9e3e905u, 0xfcefa3f8u,
    0x676f02d9u, 0x8d2a4c8au, 0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
    0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u, 0x289b7ec6u, 0xeaa127fau,
    0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
    0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u,
    0xffeff47du, 0x85845dd1u, 0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
    0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u,
};
static const uint32_t K256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};
static const uint64_t K512[80] = {
    0x428a2f98d728ae22ull, 0x7137449123ef65cdull, 0xb5c0fbcfec4d3b2full, 0xe9b5dba58189dbbcull,
    0x3956c25bf348b538ull, 0x59f111f1b605d019ull, 0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull,
    0xd807aa98a3030242ull, 0x12835b0145706fbeull, 0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull,
    0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull, 0x9bdc06a725c71235ull, 0xc19bf174cf692694ull,
    0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull, 0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull,
    0x2de92c6f592b0275ull, 0x4a7484aa6ea6e483ull, 0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull,
    0x983e5152ee66dfabull, 0xa831c66d2db43210ull, 0xb00327c898fb213full, 0xbf597fc7beef0ee4ull,
    0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull, 0x06ca6351e003826full, 0x142929670a0e6e70ull,
    0x27b70a8546d22ffcull, 0x2e1b21385c26c926ull, 0x4d2c6dfc5ac42aedull, 0x53380d139d95b3dfull,
    0x650a73548baf63deull, 0x766a0abb3c77b2a8ull, 0x81c2c92e47edaee6ull, 0x92722c851482353bull,
    0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull, 0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull,
    0xd192e819d6ef5218ull, 0xd69906245565a910ull, 0xf40e35855771202aull, 0x106aa07032bbd1b8ull,
    0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull, 0x2748774cdf8eeb99ull, 0x34b0bcb5e19b48a8ull,
    0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull, 0x5b9cca4f7763e373ull, 0x682e6ff3d6b2b8a3ull,
    0x748f82ee5defb2fcull, 0x78a5636f43172f60ull, 0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
    0x90befffa23631e28ull, 0xa4506cebde82bde9ull, 0xbef9a3f7b2c67915ull, 0xc67178f2e372532bull,
    0xca273eceea26619cull, 0xd186b8c721c0c207ull, 0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull,
    0x06f067aa72176fbaull, 0x0a637dc5a2c898a6ull, 0x113f9804bef90daeull, 0x1b710b35131c471bull,
    0x28db77f523047d84ull, 0x32caab7b40c72493ull, 0x3c9ebe0a15c9bebcull, 0x431d67c49c100d4cull,
    0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull, 0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull,
};
static const uint32_t IV256[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu,
    0x1f83d9abu, 0x5be0cd19u,
};
static const uint64_t IV512[8] = {
    0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull,
    0x510e527fade682d1ull, 0x9b05688c2b3e6c1full, 0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull,
};
static const uint32_t IV224[8] = {
    0xc1059ed8u, 0x367cd507u, 0x3070dd17u, 0xf70e5939u, 0xffc00b31u, 0x68581511u,
    0x64f98fa7u, 0xbefa4fa4u,
};
static const uint64_t IV384[8] = {
    0xcbbb9d5dc1059ed8ull, 0x629a292a367cd507ull, 0x9159015a3070dd17ull, 0x152fecd8f70e5939ull,
    0x67332667ffc00b31ull, 0x8eb44a8768581511ull, 0xdb0c2e0d64f98fa7ull, 0x47b5481dbefa4fa4ull,
};

static const uint64_t KECCAK_RC[24] = {0x0000000000000001ull, 0x0000000000008082ull, 0x800000000000808aull, 0x8000000080008000ull, 0x000000000000808bull, 0x0000000080000001ull, 0x8000000080008081ull, 0x8000000000008009ull, 0x000000000000008aull, 0x0000000000000088ull, 0x0000000080008009ull, 0x000000008000000aull, 0x000000008000808bull, 0x800000000000008bull, 0x8000000000008089ull, 0x8000000000008003ull, 0x8000000000008002ull, 0x8000000000000080ull, 0x000000000000800aull, 0x800000008000000aull, 0x8000000080008081ull, 0x8000000000008080ull, 0x0000000080000001ull, 0x8000000080008008ull};

static uint32_t rol32(uint32_t x, unsigned n) { return (x << n) | (x >> (32 - n)); }
static uint32_t ror32(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }
static uint64_t rol64(uint64_t x, unsigned n) { return n ? (x << n) | (x >> (64 - n)) : x; }
static uint64_t ror64(uint64_t x, unsigned n) { return (x >> n) | (x << (64 - n)); }

static uint32_t ld32le(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t ld32be(const uint8_t *p) { return (uint32_t)p[3] | (uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24; }
static uint64_t ld64le(const uint8_t *p) { return (uint64_t)ld32le(p) | (uint64_t)ld32le(p + 4) << 32; }
static uint64_t ld64be(const uint8_t *p) { return (uint64_t)ld32be(p) << 32 | (uint64_t)ld32be(p + 4); }
static void st32le(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void st32be(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (24 - 8 * i)); }
static void st64le(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void st64be(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (56 - 8 * i)); }

/* Merkle-Damgard padding: copies data, appends 0x80, zeros and the bit length (lenbytes wide). Caller frees. */
static uint8_t *md_pad(const uint8_t *d, size_t n, size_t block, size_t lenbytes, int big_endian, size_t *outlen) {
  size_t total = n + 1 + lenbytes;
  total = (total + block - 1) / block * block;
  uint8_t *m = calloc(total, 1);
  if (!m) abort();
  if (n) memcpy(m, d, n);
  m[n] = 0x80;
  uint64_t bits = (uint64_t)n * 8;
  for (size_t i = 0; i < 8; i++) {
    uint8_t b = (uint8_t)(bits >> (8 * i));
    if (big_endian) m[total - 1 - i] = b;
    else m[total - lenbytes + i] = b;
  }
  *outlen = total;
  return m;
}

/* ---- MD5 ---- */

static void md5(const uint8_t *d, size_t n, uint8_t *out) {
  static const unsigned S[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9, 14, 20, 5, 9,
                                 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                 4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
  uint32_t h[4] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
  size_t len;
  uint8_t *m = md_pad(d, n, 64, 8, 0, &len);
  for (size_t off = 0; off < len; off += 64) {
    uint32_t w[16];
    for (int i = 0; i < 16; i++) w[i] = ld32le(m + off + 4 * (size_t)i);
    uint32_t a = h[0], b = h[1], c = h[2], dd = h[3];
    for (unsigned i = 0; i < 64; i++) {
      uint32_t f;
      unsigned g;
      if (i < 16) f = (b & c) | (~b & dd), g = i;
      else if (i < 32) f = (dd & b) | (~dd & c), g = (5 * i + 1) % 16;
      else if (i < 48) f = b ^ c ^ dd, g = (3 * i + 5) % 16;
      else f = c ^ (b | ~dd), g = (7 * i) % 16;
      uint32_t t = dd;
      dd = c;
      c = b;
      b = b + rol32(a + f + MD5_T[i] + w[g], S[i]);
      a = t;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += dd;
  }
  free(m);
  for (int i = 0; i < 4; i++) st32le(out + 4 * i, h[i]);
}

/* ---- SHA-1 ---- */

static void sha1(const uint8_t *d, size_t n, uint8_t *out) {
  uint32_t h[5] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u};
  size_t len;
  uint8_t *m = md_pad(d, n, 64, 8, 1, &len);
  for (size_t off = 0; off < len; off += 64) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = ld32be(m + off + 4 * (size_t)i);
    for (int i = 16; i < 80; i++) w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], dd = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
      uint32_t f, k;
      if (i < 20) f = (b & c) | (~b & dd), k = 0x5a827999u;
      else if (i < 40) f = b ^ c ^ dd, k = 0x6ed9eba1u;
      else if (i < 60) f = (b & c) | (b & dd) | (c & dd), k = 0x8f1bbcdcu;
      else f = b ^ c ^ dd, k = 0xca62c1d6u;
      uint32_t t = rol32(a, 5) + f + e + k + w[i];
      e = dd, dd = c, c = rol32(b, 30), b = a, a = t;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += dd, h[4] += e;
  }
  free(m);
  for (int i = 0; i < 5; i++) st32be(out + 4 * i, h[i]);
}

/* ---- SHA-224 / SHA-256 ---- */

static void sha256_core(const uint8_t *d, size_t n, const uint32_t *iv, uint8_t *out, int words) {
  uint32_t h[8];
  memcpy(h, iv, sizeof h);
  size_t len;
  uint8_t *m = md_pad(d, n, 64, 8, 1, &len);
  for (size_t off = 0; off < len; off += 64) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = ld32be(m + off + 4 * (size_t)i);
    for (int i = 16; i < 64; i++) {
      uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
      uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t v[8];
    memcpy(v, h, sizeof v);
    for (int i = 0; i < 64; i++) {
      uint32_t s1 = ror32(v[4], 6) ^ ror32(v[4], 11) ^ ror32(v[4], 25);
      uint32_t ch = (v[4] & v[5]) ^ (~v[4] & v[6]);
      uint32_t t1 = v[7] + s1 + ch + K256[i] + w[i];
      uint32_t s0 = ror32(v[0], 2) ^ ror32(v[0], 13) ^ ror32(v[0], 22);
      uint32_t mj = (v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]);
      uint32_t t2 = s0 + mj;
      v[7] = v[6], v[6] = v[5], v[5] = v[4], v[4] = v[3] + t1, v[3] = v[2], v[2] = v[1], v[1] = v[0], v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) h[i] += v[i];
  }
  free(m);
  for (int i = 0; i < words; i++) st32be(out + 4 * i, h[i]);
}

static void sha256(const uint8_t *d, size_t n, uint8_t *out) { sha256_core(d, n, IV256, out, 8); }
static void sha224(const uint8_t *d, size_t n, uint8_t *out) { sha256_core(d, n, IV224, out, 7); }

/* ---- SHA-384 / SHA-512 ---- */

static void sha512_core(const uint8_t *d, size_t n, const uint64_t *iv, uint8_t *out, int words) {
  uint64_t h[8];
  memcpy(h, iv, sizeof h);
  size_t len;
  uint8_t *m = md_pad(d, n, 128, 16, 1, &len);
  for (size_t off = 0; off < len; off += 128) {
    uint64_t w[80];
    for (int i = 0; i < 16; i++) w[i] = ld64be(m + off + 8 * (size_t)i);
    for (int i = 16; i < 80; i++) {
      uint64_t s0 = ror64(w[i - 15], 1) ^ ror64(w[i - 15], 8) ^ (w[i - 15] >> 7);
      uint64_t s1 = ror64(w[i - 2], 19) ^ ror64(w[i - 2], 61) ^ (w[i - 2] >> 6);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint64_t v[8];
    memcpy(v, h, sizeof v);
    for (int i = 0; i < 80; i++) {
      uint64_t s1 = ror64(v[4], 14) ^ ror64(v[4], 18) ^ ror64(v[4], 41);
      uint64_t ch = (v[4] & v[5]) ^ (~v[4] & v[6]);
      uint64_t t1 = v[7] + s1 + ch + K512[i] + w[i];
      uint64_t s0 = ror64(v[0], 28) ^ ror64(v[0], 34) ^ ror64(v[0], 39);
      uint64_t mj = (v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]);
      uint64_t t2 = s0 + mj;
      v[7] = v[6], v[6] = v[5], v[5] = v[4], v[4] = v[3] + t1, v[3] = v[2], v[2] = v[1], v[1] = v[0], v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) h[i] += v[i];
  }
  free(m);
  for (int i = 0; i < words; i++) st64be(out + 8 * i, h[i]);
}

static void sha512(const uint8_t *d, size_t n, uint8_t *out) { sha512_core(d, n, IV512, out, 8); }
static void sha384(const uint8_t *d, size_t n, uint8_t *out) { sha512_core(d, n, IV384, out, 6); }

/* ---- Keccak: SHA-3 and SHAKE ---- */

static void keccak_f(uint64_t st[25]) {
  static const unsigned rotc[24] = {1, 3, 6, 10, 15, 21, 28, 36, 45, 55, 2, 14, 27, 41, 56, 8, 25, 43, 62, 18, 39, 61, 20, 44};
  static const unsigned piln[24] = {10, 7, 11, 17, 18, 3, 5, 16, 8, 21, 24, 4, 15, 23, 19, 13, 12, 2, 20, 14, 22, 9, 6, 1};
  for (int round = 0; round < 24; round++) {
    uint64_t bc[5];
    for (int i = 0; i < 5; i++) bc[i] = st[i] ^ st[i + 5] ^ st[i + 10] ^ st[i + 15] ^ st[i + 20];
    for (int i = 0; i < 5; i++) {
      uint64_t t = bc[(i + 4) % 5] ^ rol64(bc[(i + 1) % 5], 1);
      for (int j = 0; j < 25; j += 5) st[j + i] ^= t;
    }
    uint64_t t = st[1];
    for (int i = 0; i < 24; i++) {
      unsigned j = piln[i];
      uint64_t b = st[j];
      st[j] = rol64(t, rotc[i]);
      t = b;
    }
    for (int j = 0; j < 25; j += 5) {
      for (int i = 0; i < 5; i++) bc[i] = st[j + i];
      for (int i = 0; i < 5; i++) st[j + i] ^= (~bc[(i + 1) % 5]) & bc[(i + 2) % 5];
    }
    st[0] ^= KECCAK_RC[round];
  }
}

static void keccak(const uint8_t *d, size_t n, size_t rate, uint8_t pad, uint8_t *out, size_t outlen) {
  uint64_t st[25] = {0};
  size_t total = (n / rate + 1) * rate;
  uint8_t *m = calloc(total, 1);
  if (!m) abort();
  if (n) memcpy(m, d, n);
  m[n] ^= pad;
  m[total - 1] ^= 0x80;
  for (size_t off = 0; off < total; off += rate) {
    for (size_t i = 0; i < rate / 8; i++) st[i] ^= ld64le(m + off + 8 * i);
    keccak_f(st);
  }
  free(m);
  size_t done = 0;
  for (;;) {
    uint8_t block[200];
    for (int i = 0; i < 25; i++) st64le(block + 8 * i, st[i]);
    size_t take = outlen - done < rate ? outlen - done : rate;
    memcpy(out + done, block, take);
    done += take;
    if (done >= outlen) break;
    keccak_f(st);
  }
}

static void sha3_224(const uint8_t *d, size_t n, uint8_t *o) { keccak(d, n, 144, 0x06, o, 28); }
static void sha3_256(const uint8_t *d, size_t n, uint8_t *o) { keccak(d, n, 136, 0x06, o, 32); }
static void sha3_384(const uint8_t *d, size_t n, uint8_t *o) { keccak(d, n, 104, 0x06, o, 48); }
static void sha3_512(const uint8_t *d, size_t n, uint8_t *o) { keccak(d, n, 72, 0x06, o, 64); }

/* ---- BLAKE2 ---- */

static const uint8_t SIGMA[10][16] = {
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}, {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
    {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4}, {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
    {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13}, {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
    {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11}, {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
    {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5}, {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0}};

static void b2b_compress(uint64_t h[8], const uint8_t *blk, uint64_t t, int last) {
  uint64_t m[16], v[16];
  for (int i = 0; i < 16; i++) m[i] = ld64le(blk + 8 * i);
  for (int i = 0; i < 8; i++) v[i] = h[i], v[i + 8] = IV512[i];
  v[12] ^= t;
  if (last) v[14] = ~v[14];
#define G64(a, b, c, d, x, y) \
  v[a] = v[a] + v[b] + (x); v[d] = ror64(v[d] ^ v[a], 32); v[c] += v[d]; v[b] = ror64(v[b] ^ v[c], 24); \
  v[a] = v[a] + v[b] + (y); v[d] = ror64(v[d] ^ v[a], 16); v[c] += v[d]; v[b] = ror64(v[b] ^ v[c], 63);
  for (int r = 0; r < 12; r++) {
    const uint8_t *s = SIGMA[r % 10];
    G64(0, 4, 8, 12, m[s[0]], m[s[1]]) G64(1, 5, 9, 13, m[s[2]], m[s[3]])
    G64(2, 6, 10, 14, m[s[4]], m[s[5]]) G64(3, 7, 11, 15, m[s[6]], m[s[7]])
    G64(0, 5, 10, 15, m[s[8]], m[s[9]]) G64(1, 6, 11, 12, m[s[10]], m[s[11]])
    G64(2, 7, 8, 13, m[s[12]], m[s[13]]) G64(3, 4, 9, 14, m[s[14]], m[s[15]])
  }
#undef G64
  for (int i = 0; i < 8; i++) h[i] ^= v[i] ^ v[i + 8];
}

static void b2s_compress(uint32_t h[8], const uint8_t *blk, uint64_t t, int last) {
  uint32_t m[16], v[16];
  for (int i = 0; i < 16; i++) m[i] = ld32le(blk + 4 * i);
  for (int i = 0; i < 8; i++) v[i] = h[i], v[i + 8] = IV256[i];
  v[12] ^= (uint32_t)t;
  v[13] ^= (uint32_t)(t >> 32);
  if (last) v[14] = ~v[14];
#define G32(a, b, c, d, x, y) \
  v[a] = v[a] + v[b] + (x); v[d] = ror32(v[d] ^ v[a], 16); v[c] += v[d]; v[b] = ror32(v[b] ^ v[c], 12); \
  v[a] = v[a] + v[b] + (y); v[d] = ror32(v[d] ^ v[a], 8); v[c] += v[d]; v[b] = ror32(v[b] ^ v[c], 7);
  for (int r = 0; r < 10; r++) {
    const uint8_t *s = SIGMA[r];
    G32(0, 4, 8, 12, m[s[0]], m[s[1]]) G32(1, 5, 9, 13, m[s[2]], m[s[3]])
    G32(2, 6, 10, 14, m[s[4]], m[s[5]]) G32(3, 7, 11, 15, m[s[6]], m[s[7]])
    G32(0, 5, 10, 15, m[s[8]], m[s[9]]) G32(1, 6, 11, 12, m[s[10]], m[s[11]])
    G32(2, 7, 8, 13, m[s[12]], m[s[13]]) G32(3, 4, 9, 14, m[s[14]], m[s[15]])
  }
#undef G32
  for (int i = 0; i < 8; i++) h[i] ^= v[i] ^ v[i + 8];
}

/* wide: BLAKE2b (64-byte words, 128-byte blocks); otherwise BLAKE2s. Returns 0 for invalid parameters. */
static size_t blake2(int wide, const uint8_t *d, size_t n, const HashParams *p, uint8_t *out) {
  size_t maxout = wide ? 64 : 32, blk = wide ? 128 : 64, saltmax = wide ? 16 : 8;
  size_t outlen = p && p->out_len ? p->out_len : maxout;
  size_t klen = p ? p->key_len : 0;
  if (outlen < 1 || outlen > maxout || klen > maxout) return 0;
  if (p && (p->salt_len > saltmax || p->person_len > saltmax)) return 0;
  uint8_t salt[16] = {0}, person[16] = {0};
  if (p && p->salt_len) memcpy(salt, p->salt, p->salt_len);
  if (p && p->person_len) memcpy(person, p->person, p->person_len);
  size_t total = n + (klen ? blk : 0);
  uint8_t *m = calloc(total ? total : 1, 1);
  if (!m) abort();
  if (klen) memcpy(m, p->key, klen);
  if (n) memcpy(m + (klen ? blk : 0), d, n);
  size_t nblocks = total ? (total + blk - 1) / blk : 1;
  uint8_t full[64];
  uint8_t *padded = calloc(nblocks * blk, 1);
  if (!padded) abort();
  if (total) memcpy(padded, m, total);
  free(m);
  uint64_t param = 0x01010000ull ^ ((uint64_t)klen << 8) ^ (uint64_t)outlen;
  if (wide) {
    uint64_t h[8];
    for (int i = 0; i < 8; i++) h[i] = IV512[i];
    h[0] ^= param;
    h[4] ^= ld64le(salt), h[5] ^= ld64le(salt + 8), h[6] ^= ld64le(person), h[7] ^= ld64le(person + 8);
    for (size_t b = 0; b < nblocks; b++) {
      int last = b + 1 == nblocks;
      uint64_t t = last ? (uint64_t)total : (uint64_t)((b + 1) * blk);
      b2b_compress(h, padded + b * blk, t, last);
    }
    for (int i = 0; i < 8; i++) st64le(full + 8 * i, h[i]);
  } else {
    uint32_t h[8];
    for (int i = 0; i < 8; i++) h[i] = IV256[i];
    h[0] ^= (uint32_t)param;
    h[4] ^= ld32le(salt), h[5] ^= ld32le(salt + 4), h[6] ^= ld32le(person), h[7] ^= ld32le(person + 4);
    for (size_t b = 0; b < nblocks; b++) {
      int last = b + 1 == nblocks;
      uint64_t t = last ? (uint64_t)total : (uint64_t)((b + 1) * blk);
      b2s_compress(h, padded + b * blk, t, last);
    }
    for (int i = 0; i < 8; i++) st32le(full + 4 * i, h[i]);
  }
  free(padded);
  memcpy(out, full, outlen);
  return outlen;
}

/* ---- registry ---- */

typedef void (*FixedFn)(const uint8_t *, size_t, uint8_t *);
typedef struct Entry {
  HashInfo info;
  FixedFn fn;  /* NULL for SHAKE and BLAKE2 */
  int kind;    /* 0 fixed, 1 shake128, 2 shake256, 3 blake2b, 4 blake2s */
} Entry;

static const Entry TABLE[] = {
    {{"md5", 64, 16}, md5, 0},         {{"sha1", 64, 20}, sha1, 0},         {{"sha224", 64, 28}, sha224, 0},
    {{"sha256", 64, 32}, sha256, 0},   {{"sha384", 128, 48}, sha384, 0},    {{"sha512", 128, 64}, sha512, 0},
    {{"sha3_224", 144, 28}, sha3_224, 0}, {{"sha3_256", 136, 32}, sha3_256, 0}, {{"sha3_384", 104, 48}, sha3_384, 0},
    {{"sha3_512", 72, 64}, sha3_512, 0}, {{"shake_128", 168, 0}, NULL, 1},  {{"shake_256", 136, 0}, NULL, 2},
    {{"blake2b", 128, 64}, NULL, 3},   {{"blake2s", 64, 32}, NULL, 4},
};

const HashInfo *hash_find(const char *name) {
  for (size_t i = 0; i < sizeof TABLE / sizeof *TABLE; i++)
    if (strcmp(TABLE[i].info.name, name) == 0) return &TABLE[i].info;
  return NULL;
}

size_t hash_digest(const HashInfo *h, const uint8_t *data, size_t n, const HashParams *p, uint8_t *out) {
  const Entry *e = (const Entry *)h;  /* info is the first member */
  switch (e->kind) {
    case 0: e->fn(data, n, out); return h->digest_size;
    case 1: case 2: {
      size_t len = p ? p->out_len : 0;
      if (len) keccak(data, n, h->block_size, 0x1f, out, len);
      return len;
    }
    default: return blake2(e->kind == 3, data, n, p, out);
  }
}

void hash_hmac(const HashInfo *h, const uint8_t *key, size_t klen, const uint8_t *msg, size_t n, uint8_t *out) {
  size_t bs = h->block_size, ds = h->digest_size;
  uint8_t k[HASH_MAX_BLOCK] = {0};
  if (klen > bs) hash_digest(h, key, klen, NULL, k);
  else if (klen) memcpy(k, key, klen);
  uint8_t inner[HASH_MAX_DIGEST];
  uint8_t *buf = malloc(bs + (n > ds ? n : ds));
  if (!buf) abort();
  for (size_t i = 0; i < bs; i++) buf[i] = k[i] ^ 0x36;
  memcpy(buf + bs, msg, n);
  hash_digest(h, buf, bs + n, NULL, inner);
  for (size_t i = 0; i < bs; i++) buf[i] = k[i] ^ 0x5c;
  memcpy(buf + bs, inner, ds);
  hash_digest(h, buf, bs + ds, NULL, out);
  free(buf);
}

void hash_pbkdf2(const HashInfo *h, const uint8_t *pw, size_t pwlen, const uint8_t *salt, size_t saltlen,
                 uint64_t iters, uint8_t *out, size_t dklen) {
  size_t ds = h->digest_size;
  uint8_t *sb = malloc(saltlen + 4);
  if (!sb) abort();
  memcpy(sb, salt, saltlen);
  for (size_t blockno = 1, done = 0; done < dklen; blockno++) {
    st32be(sb + saltlen, (uint32_t)blockno);
    uint8_t u[HASH_MAX_DIGEST], t[HASH_MAX_DIGEST];
    hash_hmac(h, pw, pwlen, sb, saltlen + 4, u);
    memcpy(t, u, ds);
    for (uint64_t i = 1; i < iters; i++) {
      hash_hmac(h, pw, pwlen, u, ds, u);
      for (size_t j = 0; j < ds; j++) t[j] ^= u[j];
    }
    size_t take = dklen - done < ds ? dklen - done : ds;
    memcpy(out + done, t, take);
    done += take;
  }
  free(sb);
}
