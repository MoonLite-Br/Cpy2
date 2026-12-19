/* zdeflate.c - DEFLATE compression (RFC 1951), CRC-32 and Adler-32. Structured after zlib's deflate.c/trees.c. */
#include <stdlib.h>
#include <string.h>

#include "zcore.h"

/* ---- checksums ---- */

uint32_t z_crc32(uint32_t crc, const uint8_t *p, size_t n) {
  static uint32_t table[256];
  static int init;
  if (!init) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
      table[i] = c;
    }
    init = 1;
  }
  crc = ~crc;
  for (size_t i = 0; i < n; i++) crc = table[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
  return ~crc;
}

uint32_t z_adler32(uint32_t adler, const uint8_t *p, size_t n) {
  uint32_t a = adler & 0xffff, b = adler >> 16;
  while (n) {
    size_t chunk = n < 5552 ? n : 5552;
    for (size_t i = 0; i < chunk; i++) {
      a += p[i];
      b += a;
    }
    a %= 65521u;
    b %= 65521u;
    p += chunk;
    n -= chunk;
  }
  return (b << 16) | a;
}

/* ---- constants ---- */

#define MIN_MATCH 3
#define MAX_MATCH 258
#define MIN_LOOKAHEAD (MAX_MATCH + MIN_MATCH + 1)
#define TOO_FAR 4096
#define LENGTH_CODES 29
#define LITERALS 256
#define L_CODES (LITERALS + 1 + LENGTH_CODES)
#define D_CODES 30
#define BL_CODES 19
#define HEAP_SIZE (2 * L_CODES + 1)
#define MAX_BITS 15
#define MAX_BL_BITS 7
#define END_BLOCK 256
#define REP_3_6 16
#define REPZ_3_10 17
#define REPZ_11_138 18

typedef struct Ct {
  uint16_t fc;  /* freq or code */
  uint16_t dl;  /* dad or len */
} Ct;

typedef struct TreeDesc {
  Ct *dyn;
  int max_code;
  const Ct *stat;
  const int *extra;
  int base, elems, max_length;
} TreeDesc;

static const int extra_lbits[LENGTH_CODES] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const int extra_dbits[D_CODES] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
static const int extra_blbits[BL_CODES] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 3, 7};
static const uint8_t bl_order[BL_CODES] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

static Ct static_ltree[L_CODES + 2];
static Ct static_dtree[D_CODES];
static uint8_t dist_code[512];
static uint8_t length_code[MAX_MATCH - MIN_MATCH + 1];
static int base_length[LENGTH_CODES];
static int base_dist[D_CODES];
static int tables_ready;

static unsigned bi_reverse(unsigned code, int len) {
  unsigned res = 0;
  do {
    res |= code & 1;
    code >>= 1;
    res <<= 1;
  } while (--len > 0);
  return res >> 1;
}

static void gen_codes(Ct *tree, int max_code, const uint16_t *bl_count) {
  uint16_t next_code[MAX_BITS + 1];
  unsigned code = 0;
  for (int bits = 1; bits <= MAX_BITS; bits++) {
    code = (code + bl_count[bits - 1]) << 1;
    next_code[bits] = (uint16_t)code;
  }
  for (int n = 0; n <= max_code; n++) {
    int len = tree[n].dl;
    if (len == 0) continue;
    tree[n].fc = (uint16_t)bi_reverse(next_code[len]++, len);
  }
}

static void tr_static_init(void) {
  if (tables_ready) return;
  int length = 0, code;
  for (code = 0; code < LENGTH_CODES - 1; code++) {
    base_length[code] = length;
    for (int n = 0; n < (1 << extra_lbits[code]); n++) length_code[length++] = (uint8_t)code;
  }
  length_code[length - 1] = (uint8_t)code;
  int dist = 0;
  for (code = 0; code < 16; code++) {
    base_dist[code] = dist;
    for (int n = 0; n < (1 << extra_dbits[code]); n++) dist_code[dist++] = (uint8_t)code;
  }
  dist >>= 7;
  for (; code < D_CODES; code++) {
    base_dist[code] = dist << 7;
    for (int n = 0; n < (1 << (extra_dbits[code] - 7)); n++) dist_code[256 + dist++] = (uint8_t)code;
  }
  uint16_t bl_count[MAX_BITS + 1] = {0};
  int n = 0;
  while (n <= 143) static_ltree[n++].dl = 8, bl_count[8]++;
  while (n <= 255) static_ltree[n++].dl = 9, bl_count[9]++;
  while (n <= 279) static_ltree[n++].dl = 7, bl_count[7]++;
  while (n <= 287) static_ltree[n++].dl = 8, bl_count[8]++;
  gen_codes(static_ltree, L_CODES + 1, bl_count);
  for (n = 0; n < D_CODES; n++) {
    static_dtree[n].dl = 5;
    static_dtree[n].fc = (uint16_t)bi_reverse((unsigned)n, 5);
  }
  tables_ready = 1;
}

#define D_CODE(dist) ((dist) < 256 ? dist_code[dist] : dist_code[256 + ((dist) >> 7)])

/* ---- compressor state ---- */

typedef struct Config {
  uint16_t good, lazy, nice, chain;
  int fast;
} Config;

static const Config CONFIG[10] = {{0, 0, 0, 0, 0},       {4, 4, 8, 4, 1},       {4, 5, 16, 8, 1},     {4, 6, 32, 32, 1},
                                  {4, 4, 16, 16, 0},     {8, 16, 32, 32, 0},    {8, 16, 128, 128, 0}, {8, 32, 128, 256, 0},
                                  {32, 128, 258, 1024, 0}, {32, 258, 258, 4096, 0}};

typedef struct Deflate {
  /* input */
  const uint8_t *in;
  size_t avail_in;
  /* output */
  uint8_t *out;
  size_t out_len, out_cap;
  uint64_t bi_buf;
  int bi_valid;
  /* window */
  unsigned w_size, w_mask, window_size;
  uint8_t *window;
  uint16_t *prev, *head;
  unsigned ins_h, hash_size, hash_mask, hash_shift;
  long block_start;
  unsigned match_length, prev_match, match_available, strstart, match_start, lookahead, prev_length;
  unsigned max_chain_length, max_lazy_match, good_match;
  int nice_match, level, strategy;
  unsigned insert;
  /* trees */
  Ct dyn_ltree[HEAP_SIZE], dyn_dtree[2 * D_CODES + 1], bl_tree[2 * BL_CODES + 1];
  TreeDesc l_desc, d_desc, bl_desc;
  uint16_t bl_count[MAX_BITS + 1];
  int heap[2 * L_CODES + 1];
  int heap_len, heap_max;
  uint8_t depth[2 * L_CODES + 1];
  uint16_t *d_buf;
  uint8_t *l_buf;
  unsigned lit_bufsize, sym_next, sym_end;
  unsigned long opt_len, static_len;
  unsigned matches;
} Deflate;

static void out_byte(Deflate *s, unsigned b) {
  if (s->out_len == s->out_cap) {
    s->out_cap = s->out_cap ? s->out_cap * 2 : 1024;
    s->out = realloc(s->out, s->out_cap);
    if (!s->out) abort();
  }
  s->out[s->out_len++] = (uint8_t)b;
}

static void send_bits(Deflate *s, unsigned value, int length) {
  s->bi_buf |= (uint64_t)value << s->bi_valid;
  s->bi_valid += length;
  while (s->bi_valid >= 8) {
    out_byte(s, (unsigned)(s->bi_buf & 0xff));
    s->bi_buf >>= 8;
    s->bi_valid -= 8;
  }
}

static void bi_windup(Deflate *s) {
  if (s->bi_valid > 0) out_byte(s, (unsigned)(s->bi_buf & 0xff));
  s->bi_buf = 0;
  s->bi_valid = 0;
}

#define send_code(s, c, tree) send_bits(s, (tree)[c].fc, (tree)[c].dl)

static void init_block(Deflate *s) {
  for (int n = 0; n < L_CODES; n++) s->dyn_ltree[n].fc = 0;
  for (int n = 0; n < D_CODES; n++) s->dyn_dtree[n].fc = 0;
  for (int n = 0; n < BL_CODES; n++) s->bl_tree[n].fc = 0;
  s->dyn_ltree[END_BLOCK].fc = 1;
  s->opt_len = s->static_len = 0;
  s->sym_next = s->matches = 0;
}

/* ---- Huffman tree construction (trees.c) ---- */

static int smaller(const Ct *tree, int n, int m, const uint8_t *depth) {
  return tree[n].fc < tree[m].fc || (tree[n].fc == tree[m].fc && depth[n] <= depth[m]);
}

static void pqdownheap(Deflate *s, const Ct *tree, int k) {
  int v = s->heap[k];
  int j = k << 1;
  while (j <= s->heap_len) {
    if (j < s->heap_len && smaller(tree, s->heap[j + 1], s->heap[j], s->depth)) j++;
    if (smaller(tree, v, s->heap[j], s->depth)) break;
    s->heap[k] = s->heap[j];
    k = j;
    j <<= 1;
  }
  s->heap[k] = v;
}

static void gen_bitlen(Deflate *s, TreeDesc *desc) {
  Ct *tree = desc->dyn;
  int max_code = desc->max_code;
  const Ct *stree = desc->stat;
  const int *extra = desc->extra;
  int base = desc->base, max_length = desc->max_length;
  int h, n, m, bits, xbits, overflow = 0;
  for (bits = 0; bits <= MAX_BITS; bits++) s->bl_count[bits] = 0;
  tree[s->heap[s->heap_max]].dl = 0;
  for (h = s->heap_max + 1; h < HEAP_SIZE; h++) {
    n = s->heap[h];
    bits = tree[tree[n].dl].dl + 1;
    if (bits > max_length) bits = max_length, overflow++;
    tree[n].dl = (uint16_t)bits;
    if (n > max_code) continue;
    s->bl_count[bits]++;
    xbits = 0;
    if (n >= base) xbits = extra[n - base];
    unsigned long f = tree[n].fc;
    s->opt_len += f * (unsigned)(bits + xbits);
    if (stree) s->static_len += f * (unsigned)(stree[n].dl + xbits);
  }
  if (overflow == 0) return;
  do {
    bits = max_length - 1;
    while (s->bl_count[bits] == 0) bits--;
    s->bl_count[bits]--;
    s->bl_count[bits + 1] = (uint16_t)(s->bl_count[bits + 1] + 2);
    s->bl_count[max_length]--;
    overflow -= 2;
  } while (overflow > 0);
  for (bits = max_length; bits != 0; bits--) {
    n = s->bl_count[bits];
    while (n != 0) {
      m = s->heap[--h];
      if (m > max_code) continue;
      if ((int)tree[m].dl != bits) {
        s->opt_len += (unsigned long)(((long)bits - (long)tree[m].dl) * (long)tree[m].fc);
        tree[m].dl = (uint16_t)bits;
      }
      n--;
    }
  }
}

static void build_tree(Deflate *s, TreeDesc *desc) {
  Ct *tree = desc->dyn;
  const Ct *stree = desc->stat;
  int elems = desc->elems;
  int n, m, max_code = -1, node;
  s->heap_len = 0;
  s->heap_max = HEAP_SIZE;
  for (n = 0; n < elems; n++) {
    if (tree[n].fc != 0) {
      s->heap[++s->heap_len] = max_code = n;
      s->depth[n] = 0;
    } else {
      tree[n].dl = 0;
    }
  }
  while (s->heap_len < 2) {
    node = s->heap[++s->heap_len] = (max_code < 2 ? ++max_code : 0);
    tree[node].fc = 1;
    s->depth[node] = 0;
    s->opt_len--;
    if (stree) s->static_len -= stree[node].dl;
  }
  desc->max_code = max_code;
  for (n = s->heap_len / 2; n >= 1; n--) pqdownheap(s, tree, n);
  node = elems;
  do {
    n = s->heap[1];
    s->heap[1] = s->heap[s->heap_len--];
    pqdownheap(s, tree, 1);
    m = s->heap[1];
    s->heap[--s->heap_max] = n;
    s->heap[--s->heap_max] = m;
    tree[node].fc = (uint16_t)(tree[n].fc + tree[m].fc);
    s->depth[node] = (uint8_t)((s->depth[n] >= s->depth[m] ? s->depth[n] : s->depth[m]) + 1);
    tree[n].dl = tree[m].dl = (uint16_t)node;
    s->heap[1] = node++;
    pqdownheap(s, tree, 1);
  } while (s->heap_len >= 2);
  s->heap[--s->heap_max] = s->heap[1];
  gen_bitlen(s, desc);
  gen_codes(tree, max_code, s->bl_count);
}

static void scan_tree(Deflate *s, Ct *tree, int max_code) {
  int prevlen = -1, curlen, nextlen = tree[0].dl, count = 0, max_count = 7, min_count = 4;
  if (nextlen == 0) max_count = 138, min_count = 3;
  tree[max_code + 1].dl = 0xffff;
  for (int n = 0; n <= max_code; n++) {
    curlen = nextlen;
    nextlen = tree[n + 1].dl;
    if (++count < max_count && curlen == nextlen) continue;
    else if (count < min_count) s->bl_tree[curlen].fc = (uint16_t)(s->bl_tree[curlen].fc + count);
    else if (curlen != 0) {
      if (curlen != prevlen) s->bl_tree[curlen].fc++;
      s->bl_tree[REP_3_6].fc++;
    } else if (count <= 10) s->bl_tree[REPZ_3_10].fc++;
    else s->bl_tree[REPZ_11_138].fc++;
    count = 0;
    prevlen = curlen;
    if (nextlen == 0) max_count = 138, min_count = 3;
    else if (curlen == nextlen) max_count = 6, min_count = 3;
    else max_count = 7, min_count = 4;
  }
}

static void send_tree(Deflate *s, Ct *tree, int max_code) {
  int prevlen = -1, curlen, nextlen = tree[0].dl, count = 0, max_count = 7, min_count = 4;
  if (nextlen == 0) max_count = 138, min_count = 3;
  for (int n = 0; n <= max_code; n++) {
    curlen = nextlen;
    nextlen = tree[n + 1].dl;
    if (++count < max_count && curlen == nextlen) continue;
    else if (count < min_count) {
      do { send_code(s, curlen, s->bl_tree); } while (--count != 0);
    } else if (curlen != 0) {
      if (curlen != prevlen) {
        send_code(s, curlen, s->bl_tree);
        count--;
      }
      send_code(s, REP_3_6, s->bl_tree);
      send_bits(s, (unsigned)(count - 3), 2);
    } else if (count <= 10) {
      send_code(s, REPZ_3_10, s->bl_tree);
      send_bits(s, (unsigned)(count - 3), 3);
    } else {
      send_code(s, REPZ_11_138, s->bl_tree);
      send_bits(s, (unsigned)(count - 11), 7);
    }
    count = 0;
    prevlen = curlen;
    if (nextlen == 0) max_count = 138, min_count = 3;
    else if (curlen == nextlen) max_count = 6, min_count = 3;
    else max_count = 7, min_count = 4;
  }
}

static int build_bl_tree(Deflate *s) {
  scan_tree(s, s->dyn_ltree, s->l_desc.max_code);
  scan_tree(s, s->dyn_dtree, s->d_desc.max_code);
  build_tree(s, &s->bl_desc);
  int max_blindex;
  for (max_blindex = BL_CODES - 1; max_blindex >= 3; max_blindex--)
    if (s->bl_tree[bl_order[max_blindex]].dl != 0) break;
  s->opt_len += 3 * ((unsigned long)max_blindex + 1) + 5 + 5 + 4;
  return max_blindex;
}

static void send_all_trees(Deflate *s, int lcodes, int dcodes, int blcodes) {
  send_bits(s, (unsigned)(lcodes - 257), 5);
  send_bits(s, (unsigned)(dcodes - 1), 5);
  send_bits(s, (unsigned)(blcodes - 4), 4);
  for (int rank = 0; rank < blcodes; rank++) send_bits(s, s->bl_tree[bl_order[rank]].dl, 3);
  send_tree(s, s->dyn_ltree, lcodes - 1);
  send_tree(s, s->dyn_dtree, dcodes - 1);
}

static void compress_block(Deflate *s, const Ct *ltree, const Ct *dtree) {
  for (unsigned sx = 0; sx < s->sym_next; sx++) {
    unsigned dist = s->d_buf[sx];
    int lc = s->l_buf[sx];
    if (dist == 0) {
      send_code(s, lc, ltree);
    } else {
      int code = length_code[lc];
      send_code(s, code + LITERALS + 1, ltree);
      int extra = extra_lbits[code];
      if (extra != 0) send_bits(s, (unsigned)(lc - base_length[code]), extra);
      dist--;
      code = D_CODE(dist);
      send_code(s, code, dtree);
      extra = extra_dbits[code];
      if (extra != 0) send_bits(s, dist - (unsigned)base_dist[code], extra);
    }
  }
  send_code(s, END_BLOCK, ltree);
}

static void tr_stored_block(Deflate *s, const uint8_t *buf, unsigned long stored_len, int last) {
  send_bits(s, (unsigned)last, 3);  /* STORED_BLOCK << 1 is 0 */
  bi_windup(s);
  out_byte(s, (unsigned)(stored_len & 0xff));
  out_byte(s, (unsigned)((stored_len >> 8) & 0xff));
  out_byte(s, (unsigned)(~stored_len & 0xff));
  out_byte(s, (unsigned)((~stored_len >> 8) & 0xff));
  for (unsigned long i = 0; i < stored_len; i++) out_byte(s, buf[i]);
}

static void tr_flush_block(Deflate *s, const uint8_t *buf, unsigned long stored_len, int last) {
  unsigned long opt_lenb, static_lenb;
  int max_blindex = 0;
  if (s->level > 0) {
    build_tree(s, &s->l_desc);
    build_tree(s, &s->d_desc);
    max_blindex = build_bl_tree(s);
    opt_lenb = (s->opt_len + 3 + 7) >> 3;
    static_lenb = (s->static_len + 3 + 7) >> 3;
    if (static_lenb <= opt_lenb || s->strategy == Z_FIXED) opt_lenb = static_lenb;
  } else {
    opt_lenb = static_lenb = stored_len + 5;
  }
  if (stored_len + 4 <= opt_lenb && buf != NULL) {
    tr_stored_block(s, buf, stored_len, last);
  } else if (static_lenb == opt_lenb) {
    send_bits(s, (2u << 0) + (unsigned)last, 3);  /* STATIC_TREES = 1: (1 << 1) + last */
    compress_block(s, static_ltree, static_dtree);
  } else {
    send_bits(s, (4u) + (unsigned)last, 3);  /* DYN_TREES = 2: (2 << 1) + last */
    send_all_trees(s, s->l_desc.max_code + 1, s->d_desc.max_code + 1, max_blindex + 1);
    compress_block(s, s->dyn_ltree, s->dyn_dtree);
  }
  init_block(s);
  if (last) bi_windup(s);
}

static int tr_tally(Deflate *s, unsigned dist, unsigned lc) {
  s->d_buf[s->sym_next] = (uint16_t)dist;
  s->l_buf[s->sym_next++] = (uint8_t)lc;
  if (dist == 0) {
    s->dyn_ltree[lc].fc++;
  } else {
    s->matches++;
    dist--;
    s->dyn_ltree[length_code[lc] + LITERALS + 1].fc++;
    s->dyn_dtree[D_CODE(dist)].fc++;
  }
  return s->sym_next == s->sym_end;
}

/* ---- window and matching (deflate.c) ---- */

#define MAX_DIST(s) ((s)->w_size - MIN_LOOKAHEAD)
#define UPDATE_HASH(s, h, c) ((h) = (((h) << (s)->hash_shift) ^ (c)) & (s)->hash_mask)
#define INSERT_STRING(s, str, match_head) \
  (UPDATE_HASH(s, (s)->ins_h, (s)->window[(str) + (MIN_MATCH - 1)]), \
   (match_head) = (s)->prev[(str) & (s)->w_mask] = (s)->head[(s)->ins_h], (s)->head[(s)->ins_h] = (uint16_t)(str))

static void slide_hash(Deflate *s) {
  unsigned wsize = s->w_size;
  for (unsigned n = 0; n < s->hash_size; n++) s->head[n] = (uint16_t)(s->head[n] >= wsize ? s->head[n] - wsize : 0);
  for (unsigned n = 0; n < wsize; n++) s->prev[n] = (uint16_t)(s->prev[n] >= wsize ? s->prev[n] - wsize : 0);
}

static void fill_window(Deflate *s) {
  unsigned wsize = s->w_size;
  do {
    unsigned more = s->window_size - s->lookahead - s->strstart;
    if (s->strstart >= wsize + MAX_DIST(s)) {
      memcpy(s->window, s->window + wsize, wsize - more);
      s->match_start -= wsize;
      s->strstart -= wsize;
      s->block_start -= (long)wsize;
      if (s->insert > s->strstart) s->insert = s->strstart;
      slide_hash(s);
      more += wsize;
    }
    if (s->avail_in == 0) break;
    unsigned n = s->avail_in < more ? (unsigned)s->avail_in : more;
    memcpy(s->window + s->strstart + s->lookahead, s->in, n);
    s->in += n;
    s->avail_in -= n;
    s->lookahead += n;
    if (s->lookahead + s->insert >= MIN_MATCH) {
      unsigned str = s->strstart - s->insert;
      s->ins_h = s->window[str];
      UPDATE_HASH(s, s->ins_h, s->window[str + 1]);
      while (s->insert) {
        UPDATE_HASH(s, s->ins_h, s->window[str + MIN_MATCH - 1]);
        s->prev[str & s->w_mask] = s->head[s->ins_h];
        s->head[s->ins_h] = (uint16_t)str;
        str++;
        s->insert--;
        if (s->lookahead + s->insert < MIN_MATCH) break;
      }
    }
  } while (s->lookahead < MIN_LOOKAHEAD && s->avail_in != 0);
}

static unsigned longest_match(Deflate *s, unsigned cur_match) {
  unsigned chain_length = s->max_chain_length;
  uint8_t *scan = s->window + s->strstart;
  int best_len = (int)s->prev_length;
  int nice_match = s->nice_match;
  unsigned limit = s->strstart > MAX_DIST(s) ? s->strstart - MAX_DIST(s) : 0;
  uint16_t *prev = s->prev;
  unsigned wmask = s->w_mask;
  uint8_t *strend = s->window + s->strstart + MAX_MATCH;
  uint8_t scan_end1 = scan[best_len - 1];
  uint8_t scan_end = scan[best_len];
  if (s->prev_length >= s->good_match) chain_length >>= 2;
  if ((unsigned)nice_match > s->lookahead) nice_match = (int)s->lookahead;
  do {
    uint8_t *match = s->window + cur_match;
    if (match[best_len] != scan_end || match[best_len - 1] != scan_end1 || *match != *scan || *++match != scan[1])
      continue;
    scan += 2, match++;
    do {
    } while (*++scan == *++match && *++scan == *++match && *++scan == *++match && *++scan == *++match &&
             *++scan == *++match && *++scan == *++match && *++scan == *++match && *++scan == *++match &&
             scan < strend);
    int len = MAX_MATCH - (int)(strend - scan);
    scan = strend - MAX_MATCH;
    if (len > best_len) {
      s->match_start = cur_match;
      best_len = len;
      if (len >= nice_match) break;
      scan_end1 = scan[best_len - 1];
      scan_end = scan[best_len];
    }
  } while ((cur_match = prev[cur_match & wmask]) > limit && --chain_length != 0);
  if ((unsigned)best_len <= s->lookahead) return (unsigned)best_len;
  return s->lookahead;
}

static void flush_block(Deflate *s, int last) {
  tr_flush_block(s, s->block_start >= 0 ? &s->window[(unsigned)s->block_start] : NULL,
                 (unsigned long)((long)s->strstart - s->block_start), last);
  s->block_start = (long)s->strstart;
}

static void deflate_finish_tail(Deflate *s, int final) {
  s->insert = s->strstart < MIN_MATCH - 1 ? s->strstart : MIN_MATCH - 1;
  if (final) {
    flush_block(s, 1);
    return;
  }
  if (s->sym_next) flush_block(s, 0);
}

static void deflate_fast(Deflate *s, int final) {
  for (;;) {
    if (s->lookahead < MIN_LOOKAHEAD) {
      fill_window(s);
      if (s->lookahead == 0) break;
    }
    unsigned hash_head = 0;
    if (s->lookahead >= MIN_MATCH) INSERT_STRING(s, s->strstart, hash_head);
    if (hash_head != 0 && s->strstart - hash_head <= MAX_DIST(s)) s->match_length = longest_match(s, hash_head);
    int bflush;
    if (s->match_length >= MIN_MATCH) {
      bflush = tr_tally(s, s->strstart - s->match_start, s->match_length - MIN_MATCH);
      s->lookahead -= s->match_length;
      if (s->match_length <= s->max_lazy_match && s->lookahead >= MIN_MATCH) {
        s->match_length--;
        do {
          s->strstart++;
          INSERT_STRING(s, s->strstart, hash_head);
        } while (--s->match_length != 0);
        s->strstart++;
      } else {
        s->strstart += s->match_length;
        s->match_length = 0;
        s->ins_h = s->window[s->strstart];
        UPDATE_HASH(s, s->ins_h, s->window[s->strstart + 1]);
      }
    } else {
      bflush = tr_tally(s, 0, s->window[s->strstart]);
      s->lookahead--;
      s->strstart++;
    }
    if (bflush) flush_block(s, 0);
  }
  deflate_finish_tail(s, final);
}

static void deflate_slow(Deflate *s, int final) {
  for (;;) {
    if (s->lookahead < MIN_LOOKAHEAD) {
      fill_window(s);
      if (s->lookahead == 0) break;
    }
    unsigned hash_head = 0;
    if (s->lookahead >= MIN_MATCH) INSERT_STRING(s, s->strstart, hash_head);
    s->prev_length = s->match_length, s->prev_match = s->match_start;
    s->match_length = MIN_MATCH - 1;
    if (hash_head != 0 && s->prev_length < s->max_lazy_match && s->strstart - hash_head <= MAX_DIST(s)) {
      s->match_length = longest_match(s, hash_head);
      if (s->match_length <= 5 &&
          (s->strategy == Z_FILTERED || (s->match_length == MIN_MATCH && s->strstart - s->match_start > TOO_FAR))) {
        s->match_length = MIN_MATCH - 1;
      }
    }
    if (s->prev_length >= MIN_MATCH && s->match_length <= s->prev_length) {
      unsigned max_insert = s->strstart + s->lookahead - MIN_MATCH;
      int bflush = tr_tally(s, s->strstart - 1 - s->prev_match, s->prev_length - MIN_MATCH);
      s->lookahead -= s->prev_length - 1;
      s->prev_length -= 2;
      do {
        if (++s->strstart <= max_insert) INSERT_STRING(s, s->strstart, hash_head);
      } while (--s->prev_length != 0);
      s->match_available = 0;
      s->match_length = MIN_MATCH - 1;
      s->strstart++;
      if (bflush) flush_block(s, 0);
    } else if (s->match_available) {
      int bflush = tr_tally(s, 0, s->window[s->strstart - 1]);
      if (bflush) flush_block(s, 0);
      s->strstart++;
      s->lookahead--;
    } else {
      s->match_available = 1;
      s->strstart++;
      s->lookahead--;
    }
  }
  if (s->match_available) {
    tr_tally(s, 0, s->window[s->strstart - 1]);
    s->match_available = 0;
  }
  deflate_finish_tail(s, final);
}

static void deflate_rle(Deflate *s, int final) {
  for (;;) {
    if (s->lookahead <= MAX_MATCH) {
      fill_window(s);
      if (s->lookahead == 0) break;
    }
    s->match_length = 0;
    if (s->lookahead >= MIN_MATCH && s->strstart > 0) {
      uint8_t *scan = s->window + s->strstart - 1;
      uint8_t prev = *scan;
      if (prev == *++scan && prev == *++scan && prev == *++scan) {
        uint8_t *strend = s->window + s->strstart + MAX_MATCH;
        do {
        } while (prev == *++scan && prev == *++scan && prev == *++scan && prev == *++scan && prev == *++scan &&
                 prev == *++scan && prev == *++scan && prev == *++scan && scan < strend);
        s->match_length = MAX_MATCH - (unsigned)(strend - scan);
        if (s->match_length > s->lookahead) s->match_length = s->lookahead;
      }
    }
    int bflush;
    if (s->match_length >= MIN_MATCH) {
      bflush = tr_tally(s, 1, s->match_length - MIN_MATCH);
      s->lookahead -= s->match_length;
      s->strstart += s->match_length;
      s->match_length = 0;
    } else {
      bflush = tr_tally(s, 0, s->window[s->strstart]);
      s->lookahead--;
      s->strstart++;
    }
    if (bflush) flush_block(s, 0);
  }
  s->insert = 0;
  if (final) {
    flush_block(s, 1);
    return;
  }
  if (s->sym_next) flush_block(s, 0);
}

static void deflate_huff(Deflate *s, int final) {
  for (;;) {
    if (s->lookahead == 0) {
      fill_window(s);
      if (s->lookahead == 0) break;
    }
    s->match_length = 0;
    int bflush = tr_tally(s, 0, s->window[s->strstart]);
    s->lookahead--;
    s->strstart++;
    if (bflush) flush_block(s, 0);
  }
  s->insert = 0;
  if (final) {
    flush_block(s, 1);
    return;
  }
  if (s->sym_next) flush_block(s, 0);
}

uint8_t *z_deflate_raw(const uint8_t *in, size_t n, int level, int wbits, int mem_level, int strategy, int final,
                       size_t *out_len) {
  tr_static_init();
  if (level < 0) level = 6;
  Deflate *s = calloc(1, sizeof *s);
  if (!s) abort();
  s->in = in;
  s->avail_in = n;
  s->level = level;
  s->strategy = strategy;
  s->w_size = 1u << wbits;
  s->w_mask = s->w_size - 1;
  s->window_size = 2 * s->w_size;
  s->hash_size = 1u << (mem_level + 7);
  s->hash_mask = s->hash_size - 1;
  s->hash_shift = (unsigned)((mem_level + 7 + MIN_MATCH - 1) / MIN_MATCH);
  s->window = calloc(s->window_size + MAX_MATCH + 8, 1);
  s->prev = calloc(s->w_size, sizeof(uint16_t));
  s->head = calloc(s->hash_size, sizeof(uint16_t));
  s->lit_bufsize = 1u << (mem_level + 6);
  s->d_buf = calloc(s->lit_bufsize, sizeof(uint16_t));
  s->l_buf = calloc(s->lit_bufsize, 1);
  if (!s->window || !s->prev || !s->head || !s->d_buf || !s->l_buf) abort();
  s->sym_end = s->lit_bufsize - 1;
  s->l_desc = (TreeDesc){s->dyn_ltree, 0, static_ltree, extra_lbits, LITERALS + 1, L_CODES, MAX_BITS};
  s->d_desc = (TreeDesc){s->dyn_dtree, 0, static_dtree, extra_dbits, 0, D_CODES, MAX_BITS};
  s->bl_desc = (TreeDesc){s->bl_tree, 0, NULL, extra_blbits, 0, BL_CODES, MAX_BL_BITS};
  const Config *c = &CONFIG[level];
  s->max_lazy_match = c->lazy;
  s->good_match = c->good;
  s->nice_match = c->nice;
  s->max_chain_length = c->chain;
  s->match_length = s->prev_length = MIN_MATCH - 1;
  init_block(s);
  if (level == 0) {
    /* stored blocks of at most 65535 bytes */
    size_t pos = 0;
    do {
      size_t take = n - pos > 65535 ? 65535 : n - pos;
      int last = final && pos + take == n;
      tr_stored_block(s, in + pos, take, last);
      pos += take;
    } while (pos < n);
    if (!final) tr_stored_block(s, in, 0, 0);
  } else {
    if (strategy == Z_HUFFMAN_ONLY) deflate_huff(s, final);
    else if (strategy == Z_RLE) deflate_rle(s, final);
    else if (c->fast) deflate_fast(s, final);
    else deflate_slow(s, final);
    if (!final) {
      tr_stored_block(s, NULL, 0, 0);  /* empty stored block: sync flush */
    }
  }
  if (final) bi_windup(s);
  uint8_t *res = s->out;
  *out_len = s->out_len;
  if (!res) res = malloc(1);
  free(s->window);
  free(s->prev);
  free(s->head);
  free(s->d_buf);
  free(s->l_buf);
  free(s);
  return res;
}
