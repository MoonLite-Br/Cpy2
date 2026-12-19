/* zinflate.c - DEFLATE decompression (RFC 1951) with zlib (RFC 1950) and gzip (RFC 1952) framing. */
#include <stdlib.h>
#include <string.h>

#include "zcore.h"

typedef struct Huff {
  uint16_t count[16];
  uint16_t symbol[320];
} Huff;

typedef struct In {
  const uint8_t *p;
  size_t n, pos;
  uint32_t bitbuf;
  int bitcnt;
  int truncated;
} In;

typedef struct Out {
  uint8_t *buf;
  size_t len, cap;
} Out;

static int bits(In *s, int need) {
  uint32_t val = s->bitbuf;
  while (s->bitcnt < need) {
    if (s->pos >= s->n) {
      s->truncated = 1;
      return 0;
    }
    val |= (uint32_t)s->p[s->pos++] << s->bitcnt;
    s->bitcnt += 8;
  }
  s->bitbuf = val >> need;
  s->bitcnt -= need;
  return (int)(val & ((1u << need) - 1));
}

static void out_put(Out *o, uint8_t b) {
  if (o->len == o->cap) {
    o->cap = o->cap ? o->cap * 2 : 4096;
    o->buf = realloc(o->buf, o->cap);
    if (!o->buf) abort();
  }
  o->buf[o->len++] = b;
}

/* Builds a canonical decoding table. Returns 0 for a complete set, >0 when incomplete, <0 when over-subscribed. */
static int construct(Huff *h, const uint16_t *length, int n) {
  uint16_t offs[16];
  for (int l = 0; l <= 15; l++) h->count[l] = 0;
  for (int sym = 0; sym < n; sym++) h->count[length[sym]]++;
  if (h->count[0] == n) return 0;
  int left = 1;
  for (int l = 1; l <= 15; l++) {
    left <<= 1;
    left -= h->count[l];
    if (left < 0) return left;
  }
  offs[1] = 0;
  for (int l = 1; l < 15; l++) offs[l + 1] = (uint16_t)(offs[l] + h->count[l]);
  for (int sym = 0; sym < n; sym++)
    if (length[sym] != 0) h->symbol[offs[length[sym]]++] = (uint16_t)sym;
  return left;
}

static int decode(In *s, const Huff *h) {
  int code = 0, first = 0, index = 0;
  for (int len = 1; len <= 15; len++) {
    code |= bits(s, 1);
    if (s->truncated) return -1;
    int count = h->count[len];
    if (code - count < first) return h->symbol[index + (code - first)];
    index += count;
    first += count;
    first <<= 1;
    code <<= 1;
  }
  return -2;
}

static const uint16_t LBASE[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint16_t LEXT[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t DBASE[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint16_t DEXT[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

/* Decodes one block's symbols. Returns NULL on success, a message on error; sets s->truncated on end of input. */
static const char *codes(In *s, Out *o, const Huff *lencode, const Huff *distcode, unsigned wsize) {
  for (;;) {
    int sym = decode(s, lencode);
    if (s->truncated) return NULL;
    if (sym < 0) return "invalid literal/length code";
    if (sym < 256) {
      out_put(o, (uint8_t)sym);
    } else if (sym == 256) {
      return NULL;
    } else {
      sym -= 257;
      if (sym >= 29) return "invalid literal/length code";
      int len = LBASE[sym] + bits(s, LEXT[sym]);
      int ds = decode(s, distcode);
      if (s->truncated) return NULL;
      if (ds < 0 || ds >= 30) return "invalid distance code";
      size_t dist = (size_t)DBASE[ds] + (size_t)bits(s, DEXT[ds]);
      if (s->truncated) return NULL;
      if (dist > o->len || dist > wsize) return "invalid distance too far back";
      for (int i = 0; i < len; i++) out_put(o, o->buf[o->len - dist]);
    }
  }
}

static Huff fixed_l, fixed_d;
static int fixed_ready;

static void make_fixed(void) {
  uint16_t lengths[320];
  int sym;
  for (sym = 0; sym < 144; sym++) lengths[sym] = 8;
  for (; sym < 256; sym++) lengths[sym] = 9;
  for (; sym < 280; sym++) lengths[sym] = 7;
  for (; sym < 288; sym++) lengths[sym] = 8;
  construct(&fixed_l, lengths, 288);
  for (sym = 0; sym < 30; sym++) lengths[sym] = 5;
  construct(&fixed_d, lengths, 30);
  fixed_ready = 1;
}

/* Inflates raw deflate data. Returns NULL on success (or truncation, flagged in s->truncated). */
static const char *inflate_blocks(In *s, Out *o, unsigned wsize, int *finished) {
  int last;
  *finished = 0;
  do {
    last = bits(s, 1);
    int type = bits(s, 2);
    if (s->truncated) return NULL;
    if (type == 0) {
      s->bitbuf = 0;
      s->bitcnt = 0;
      if (s->pos + 4 > s->n) {
        s->truncated = 1;
        return NULL;
      }
      unsigned len = s->p[s->pos] | (unsigned)s->p[s->pos + 1] << 8;
      unsigned nlen = s->p[s->pos + 2] | (unsigned)s->p[s->pos + 3] << 8;
      s->pos += 4;
      if (len != (~nlen & 0xffff)) return "invalid stored block lengths";
      size_t avail = s->n - s->pos;
      size_t take = len < avail ? len : avail;
      for (size_t i = 0; i < take; i++) out_put(o, s->p[s->pos + i]);
      s->pos += take;
      if (take < len) {
        s->truncated = 1;
        return NULL;
      }
    } else if (type == 1 || type == 2) {
      Huff dl, dd;
      const Huff *lc, *dc;
      if (type == 1) {
        if (!fixed_ready) make_fixed();
        lc = &fixed_l;
        dc = &fixed_d;
      } else {
        int nlen = bits(s, 5) + 257, ndist = bits(s, 5) + 1, ncode = bits(s, 4) + 4;
        if (s->truncated) return NULL;
        if (nlen > 286 || ndist > 30) return "too many length or distance symbols";
        static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        uint16_t lengths[320];
        int idx;
        for (idx = 0; idx < ncode; idx++) lengths[order[idx]] = (uint16_t)bits(s, 3);
        for (; idx < 19; idx++) lengths[order[idx]] = 0;
        if (s->truncated) return NULL;
        Huff cl;
        if (construct(&cl, lengths, 19) != 0) return "invalid code lengths set";
        idx = 0;
        while (idx < nlen + ndist) {
          int sym = decode(s, &cl);
          if (s->truncated) return NULL;
          if (sym < 0) return "invalid code lengths set";
          if (sym < 16) {
            lengths[idx++] = (uint16_t)sym;
          } else {
            int len = 0, rep;
            if (sym == 16) {
              if (idx == 0) return "invalid bit length repeat";
              len = lengths[idx - 1];
              rep = 3 + bits(s, 2);
            } else if (sym == 17) {
              rep = 3 + bits(s, 3);
            } else {
              rep = 11 + bits(s, 7);
            }
            if (s->truncated) return NULL;
            if (idx + rep > nlen + ndist) return "invalid bit length repeat";
            while (rep--) lengths[idx++] = (uint16_t)len;
          }
        }
        if (lengths[256] == 0) return "invalid code -- missing end-of-block";
        int err = construct(&dl, lengths, nlen);
        if (err < 0 || (err > 0 && nlen - dl.count[0] != 1)) return "invalid literal/lengths set";
        err = construct(&dd, lengths + nlen, ndist);
        if (err < 0 || (err > 0 && ndist - dd.count[0] != 1)) return "invalid distances set";
        lc = &dl;
        dc = &dd;
      }
      const char *m = codes(s, o, lc, dc, wsize);
      if (m) return m;
      if (s->truncated) return NULL;
    } else {
      return "invalid block type";
    }
  } while (!last);
  *finished = 1;
  return NULL;
}

ZInflateStatus z_inflate(const uint8_t *in, size_t n, int wbits, uint8_t **out, size_t *out_len, size_t *used,
                         const char **msg) {
  In s = {in, n, 0, 0, 0, 0};
  Out o = {NULL, 0, 0};
  ZInflateStatus st = ZI_DONE;
  const char *m = NULL;
  int mode;  /* 0 raw, 1 zlib, 2 gzip, 3 auto */
  unsigned wsize = 32768;
  if (wbits < 0) mode = 0, wbits = -wbits;
  else if (wbits >= 40) mode = 3, wbits -= 32;
  else if (wbits >= 24) mode = 2, wbits -= 16;
  else mode = 1;
  if (wbits != 0) wsize = 1u << wbits;
  int gz_crc_check = 0;
  if (mode == 3) {
    if (n >= 2 && in[0] == 0x1f && in[1] == 0x8b) mode = 2;
    else mode = 1;
  }
  if (mode == 1) {
    if (n < 2) {
      st = ZI_NEED_MORE;
      goto done;
    }
    unsigned hdr = (unsigned)in[0] << 8 | in[1];
    if (hdr % 31 != 0) {
      m = "incorrect header check";
      goto fail;
    }
    if ((in[0] & 15) != 8) {
      m = "unknown compression method";
      goto fail;
    }
    unsigned winbits = (unsigned)(in[0] >> 4) + 8;
    if (winbits > 15 || (wbits != 0 && winbits > (unsigned)wbits)) {
      m = "invalid window size";
      goto fail;
    }
    if (in[1] & 0x20) {
      m = "need dictionary";
      goto fail;
    }
    s.pos = 2;
  } else if (mode == 2) {
    if (n < 10) {
      st = ZI_NEED_MORE;
      goto done;
    }
    if (in[0] != 0x1f || in[1] != 0x8b) {
      m = "incorrect header check";
      goto fail;
    }
    if (in[2] != 8) {
      m = "unknown compression method";
      goto fail;
    }
    unsigned flg = in[3];
    if (flg & 0xe0) {
      m = "unknown header flags set";
      goto fail;
    }
    size_t p = 10;
    if (flg & 4) {
      if (p + 2 > n) { st = ZI_NEED_MORE; goto done; }
      p += 2 + ((size_t)in[p] | (size_t)in[p + 1] << 8);
    }
    for (int bit = 8; bit <= 16; bit <<= 1) {
      if (flg & (unsigned)bit) {
        while (p < n && in[p]) p++;
        p++;
      }
    }
    if (flg & 2) p += 2;
    if (p > n) { st = ZI_NEED_MORE; goto done; }
    s.pos = p;
    gz_crc_check = 1;
  }
  int finished = 0;
  m = inflate_blocks(&s, &o, wsize, &finished);
  if (m) goto fail;
  if (!finished) {
    st = ZI_NEED_MORE;
    goto done;
  }
  s.bitbuf = 0;
  s.bitcnt = 0;
  if (mode == 1) {
    if (s.pos + 4 > n) { st = ZI_NEED_MORE; goto done; }
    uint32_t want = (uint32_t)in[s.pos] << 24 | (uint32_t)in[s.pos + 1] << 16 | (uint32_t)in[s.pos + 2] << 8 | in[s.pos + 3];
    if (want != z_adler32(1, o.buf, o.len)) { m = "incorrect data check"; goto fail; }
    s.pos += 4;
  } else if (gz_crc_check) {
    if (s.pos + 8 > n) { st = ZI_NEED_MORE; goto done; }
    const uint8_t *t = in + s.pos;
    uint32_t crc = (uint32_t)t[0] | (uint32_t)t[1] << 8 | (uint32_t)t[2] << 16 | (uint32_t)t[3] << 24;
    uint32_t isz = (uint32_t)t[4] | (uint32_t)t[5] << 8 | (uint32_t)t[6] << 16 | (uint32_t)t[7] << 24;
    if (crc != z_crc32(0, o.buf, o.len)) { m = "incorrect data check"; goto fail; }
    if (isz != (uint32_t)o.len) { m = "incorrect length check"; goto fail; }
    s.pos += 8;
  }
done:
  if (!o.buf) o.buf = malloc(1);
  *out = o.buf;
  *out_len = o.len;
  *used = s.pos;
  return st;
fail:
  if (!o.buf) o.buf = malloc(1);
  *out = o.buf;
  *out_len = o.len;
  *used = s.pos;
  *msg = m;
  return ZI_ERROR;
}
