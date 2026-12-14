/* strlit.c - string literals: prefixes, escape processing, implicit concatenation and f-strings. */
#include <string.h>

#include "parse.h"

/* Accumulates the parts of one (possibly concatenated) string expression. */
typedef struct FPart {
  Vec parts;   /* Node * of kind E_STR and E_FORMATTED */
  ByteBuf lit; /* literal text not yet turned into an E_STR part */
} FPart;

/* State while scanning the body of one f-string token. */
typedef struct FStr {
  Parser *p;
  const Token *t;
  const char *s;
  size_t n;
  bool raw;
  size_t cur_off;  /* cursor used to turn body offsets into line/column */
  int cur_line;
  int cur_col;
} FStr;

static void fail_tok(Parser *p, const Token *t, const char *msg) { fail_at_token(p, t, msg); }

/* ---------- escapes ---------- */

static bool read_hex(const char *s, size_t n, size_t i, size_t count, uint32_t *out) {
  uint32_t v = 0;
  if (i + count > n) return false;
  for (size_t k = 0; k < count; k++) {
    char c = s[i + k];
    uint32_t d;
    if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
    else if (c >= 'a' && c <= 'f') d = (uint32_t)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') d = (uint32_t)(c - 'A' + 10);
    else return false;
    v = v * 16 + d;
  }
  *out = v;
  return true;
}

static void add_code_point(Parser *p, const Token *t, ByteBuf *out, uint32_t cp) {
  char tmp[4];
  if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) fail_tok(p, t, "illegal Unicode character in string literal");
  size_t k = utf8_encode(cp, tmp);
  buf_add(p->arena, out, tmp, k);
}

/* Adds a value from a numeric escape: a byte for bytes literals, a code point for str. */
static void add_value(Parser *p, const Token *t, ByteBuf *out, bool bytes, uint32_t v) {
  if (bytes) {
    char c = (char)(v & 0xFF);
    buf_add(p->arena, out, &c, 1);
  } else {
    add_code_point(p, t, out, v);
  }
}

static size_t escape_hex_like(Parser *p, const Token *t, const char *s, size_t n, size_t i, ByteBuf *out, bool bytes) {
  char kind = s[i + 1];
  size_t digits = kind == 'x' ? 2 : kind == 'u' ? 4 : 8;
  uint32_t v;
  if (!read_hex(s, n, i + 2, digits, &v)) {
    if (kind == 'x') fail_tok(p, t, "invalid \\x escape: 2 hex digits expected");
    fail_tok(p, t, kind == 'u' ? "invalid \\u escape: 4 hex digits expected" : "invalid \\U escape: 8 hex digits expected");
  }
  add_value(p, t, out, bytes, v);
  return i + 2 + digits;
}

/* Processes the escape sequence starting at the backslash s[i]; returns the index after it.
 * Unknown escapes stay as a backslash followed by the character, like Python. */
static size_t escape_one(Parser *p, const Token *t, const char *s, size_t n, size_t i, ByteBuf *out, bool bytes) {
  static const char simple[] = "abfnrtv";
  static const char values[] = {7, 8, 12, 10, 13, 9, 11};
  if (i + 1 >= n) {
    buf_add(p->arena, out, "\\", 1);
    return i + 1;
  }
  char c = s[i + 1];
  const char *hit = c ? strchr(simple, c) : NULL;
  if (hit) {
    buf_add(p->arena, out, &values[hit - simple], 1);
    return i + 2;
  }
  if (c == '\n') return i + 2;
  if (c == '\r') return (s[i + 2] == '\n' && i + 2 < n) ? i + 3 : i + 2;
  if (c == '\\' || c == '\'' || c == '"') {
    buf_add(p->arena, out, &c, 1);
    return i + 2;
  }
  if (c >= '0' && c <= '7') {
    uint32_t v = 0;
    size_t k = i + 1;
    while (k < n && k < i + 4 && s[k] >= '0' && s[k] <= '7') v = v * 8 + (uint32_t)(s[k++] - '0');
    add_value(p, t, out, bytes, v);
    return k;
  }
  if (c == 'x' || (!bytes && (c == 'u' || c == 'U'))) return escape_hex_like(p, t, s, n, i, out, bytes);
  if (c == 'N' && !bytes) fail_tok(p, t, "\\N{...} named unicode escapes are not supported");
  buf_add(p->arena, out, "\\", 1);
  return i + 1;
}

/* Appends literal source text, turning CRLF and CR line ends into LF. */
static void add_text(Parser *p, ByteBuf *out, const char *s, size_t n) {
  size_t i = 0;
  while (i < n) {
    const char *cr = memchr(s + i, '\r', n - i);
    size_t stop = cr ? (size_t)(cr - s) : n;
    buf_add(p->arena, out, s + i, stop - i);
    i = stop;
    if (i < n) {
      buf_add(p->arena, out, "\n", 1);
      i += (i + 1 < n && s[i + 1] == '\n') ? 2 : 1;
    }
  }
}

/* Decodes a non-f-string body into `out`. */
static void decode_plain(Parser *p, const Token *t, ByteBuf *out) {
  const char *s = t->u.str.body;
  size_t n = t->u.str.body_len;
  bool bytes = (t->u.str.flags & STR_BYTES) != 0;
  if (bytes) {
    for (size_t k = 0; k < n; k++) {
      if ((unsigned char)s[k] >= 0x80) fail_tok(p, t, "bytes can only contain ASCII literal characters");
    }
  }
  if (t->u.str.flags & STR_RAW) {
    add_text(p, out, s, n);
    return;
  }
  size_t i = 0;
  while (i < n) {
    const char *bs = memchr(s + i, '\\', n - i);
    size_t stop = bs ? (size_t)(bs - s) : n;
    add_text(p, out, s + i, stop - i);
    i = stop;
    if (i < n) i = escape_one(p, t, s, n, i, out, bytes);
  }
}

/* ---------- f-strings ---------- */

static void fstr_position(FStr *f, size_t off, int *line, int *col) {
  while (f->cur_off < off) {
    char c = f->s[f->cur_off++];
    if (c == '\n' || (c == '\r' && f->s[f->cur_off] != '\n')) {
      f->cur_line++;
      f->cur_col = 0;
    } else {
      f->cur_col++;
    }
  }
  *line = f->cur_line;
  *col = f->cur_col;
}

static void flush_literal(Parser *p, const Token *t, FPart *out) {
  if (out->lit.n == 0) return;
  Node *n = node_new(p, E_STR, t->line, t->col);
  n->u.str.data = out->lit.d;
  n->u.str.len = out->lit.n;
  vec_push(p->arena, &out->parts, &n, sizeof n);
  memset(&out->lit, 0, sizeof out->lit);
}

/* Index just past a string literal inside a field expression that starts at s[i] (a quote). */
static size_t skip_quoted(const char *s, size_t n, size_t i) {
  char q = s[i];
  bool triple = i + 2 < n && s[i + 1] == q && s[i + 2] == q;
  i += triple ? 3 : 1;
  while (i < n) {
    if (s[i] == '\\') {
      i += 2;
    } else if (s[i] == q && (!triple || (i + 2 < n && s[i + 1] == q && s[i + 2] == q))) {
      return i + (triple ? 3 : 1);
    } else {
      i++;
    }
  }
  return n;
}

/* Finds the end of a field expression: the first '!', ':', '}' or debug '=' outside brackets and strings. */
static size_t scan_field_expr(const FStr *f, size_t i, bool *debug) {
  const char *s = f->s;
  size_t n = f->n;
  int depth = 0;
  *debug = false;
  while (i < n) {
    char c = s[i];
    if (c == '\'' || c == '"') {
      i = skip_quoted(s, n, i);
      continue;
    }
    if (c == '(' || c == '[' || c == '{') {
      depth++;
    } else if (c == ')' || c == ']') {
      depth--;
    } else if (c == '}') {
      if (depth == 0) return i;
      depth--;
    } else if (depth == 0 && ((c == '!' && s[i + 1] != '=') || c == ':')) {
      return i;
    } else if (depth == 0 && c == '=') {
      if (s[i + 1] == '=') {
        i += 2;
        continue;
      }
      char prev = i > 0 ? s[i - 1] : '\0';
      if (prev != '=' && prev != '!' && prev != '<' && prev != '>') {
        *debug = true;
        return i;
      }
    }
    i++;
  }
  return n;
}

static void fstr_body(FStr *f, size_t *pi, bool in_spec, FPart *out);

static bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

/* After the expression: optional '!c', optional ':' spec, then '}'.  Builds the E_FORMATTED node. */
static Node *parse_field_tail(FStr *f, size_t *pi, Node *expr, bool debug) {
  Parser *p = f->p;
  const Token *t = f->t;
  size_t i = *pi;
  Node *n = node_new(p, E_FORMATTED, t->line, t->col);
  n->u.formatted.expr = expr;
  if (i < f->n && f->s[i] == '!') {
    char c = i + 1 < f->n ? f->s[i + 1] : '\0';
    if (c != 'r' && c != 's' && c != 'a') fail_tok(p, t, "f-string: invalid conversion character: expected 's', 'r', or 'a'");
    n->u.formatted.conversion = c;
    i += 2;
  }
  if (i < f->n && f->s[i] == ':') {
    FPart spec;
    memset(&spec, 0, sizeof spec);
    i++;
    fstr_body(f, &i, true, &spec);
    flush_literal(p, t, &spec);
    Node *sn = node_new(p, E_FSTRING, t->line, t->col);
    sn->u.fstring = vec_nodes(&spec.parts);
    n->u.formatted.spec = sn;
  }
  if (i >= f->n || f->s[i] != '}') fail_tok(p, t, "f-string: expecting '}'");
  if (debug && !n->u.formatted.conversion && !n->u.formatted.spec) n->u.formatted.conversion = 'r';
  *pi = i + 1;
  return n;
}

/* field: '{' expression ['='] ['!' conversion] [':' spec] '}'  (s[*pi] is the '{') */
static void fstr_field(FStr *f, size_t *pi, FPart *out) {
  size_t start = *pi + 1;
  bool debug;
  size_t end = scan_field_expr(f, start, &debug);
  if (end >= f->n) fail_tok(f->p, f->t, "f-string: expecting '}'");
  size_t a = start;
  while (a < end && is_blank(f->s[a])) a++;
  if (a == end) fail_tok(f->p, f->t, "f-string: empty expression not allowed");
  int line, col;
  fstr_position(f, start, &line, &col);
  Node *expr = parse_expr_source(f->p, f->s + start, end - start, line, col);
  size_t i = end;
  if (debug) {
    i++;
    while (i < f->n && is_blank(f->s[i])) i++;
    buf_add(f->p->arena, &out->lit, f->s + start, i - start);
  }
  Node *field = parse_field_tail(f, &i, expr, debug);
  flush_literal(f->p, f->t, out);
  vec_push(f->p->arena, &out->parts, &field, sizeof field);
  *pi = i;
}

/* Scans literal text and fields up to the end of the body (or, in a format spec, the closing '}'). */
static void fstr_body(FStr *f, size_t *pi, bool in_spec, FPart *out) {
  Parser *p = f->p;
  size_t i = *pi;
  parser_enter(p);
  while (i < f->n) {
    char c = f->s[i];
    if (c == '}' && in_spec) break;
    if (c == '{' && (in_spec || f->s[i + 1] != '{')) {
      fstr_field(f, &i, out);
    } else if (c == '{' || c == '}') {
      if (c == '}' && f->s[i + 1] != '}') fail_tok(p, f->t, "f-string: single '}' is not allowed");
      buf_add(p->arena, &out->lit, &c, 1);
      i += 2;
    } else if (c == '\\' && !f->raw) {
      i = escape_one(p, f->t, f->s, f->n, i, &out->lit, false);
    } else if (c == '\r') {
      buf_add(p->arena, &out->lit, "\n", 1);
      i += (f->s[i + 1] == '\n') ? 2 : 1;
    } else {
      buf_add(p->arena, &out->lit, &c, 1);
      i++;
    }
  }
  parser_leave(p);
  *pi = i;
}

static void parse_fstring_token(Parser *p, const Token *t, FPart *out) {
  FStr f;
  memset(&f, 0, sizeof f);
  f.p = p;
  f.t = t;
  f.s = t->u.str.body;
  f.n = t->u.str.body_len;
  f.raw = (t->u.str.flags & STR_RAW) != 0;
  f.cur_line = t->u.str.body_line;
  f.cur_col = t->u.str.body_col;
  size_t i = 0;
  fstr_body(&f, &i, false, out);
}

/* ---------- concatenation ---------- */

/* atom: STRING+ ; adjacent literals are concatenated, an f-string makes the result an E_FSTRING. */
Node *parse_strings(Parser *p) {
  const Token *first = tok(p);
  bool is_bytes = (first->u.str.flags & STR_BYTES) != 0;
  bool any_f = false;
  FPart out;
  memset(&out, 0, sizeof out);
  while (tok(p)->kind == TK_STRING) {
    const Token *t = advance(p);
    if (((t->u.str.flags & STR_BYTES) != 0) != is_bytes) fail_tok(p, t, "cannot mix bytes and nonbytes literals");
    if (t->u.str.flags & STR_FSTRING) {
      any_f = true;
      parse_fstring_token(p, t, &out);
    } else {
      decode_plain(p, t, &out.lit);
    }
  }
  Node *n;
  if (any_f) {
    flush_literal(p, first, &out);
    n = node_new(p, E_FSTRING, first->line, first->col);
    n->u.fstring = vec_nodes(&out.parts);
    return n;
  }
  if (!out.lit.d) buf_add(p->arena, &out.lit, "", 0);
  n = node_new(p, is_bytes ? E_BYTES : E_STR, first->line, first->col);
  n->u.str.data = out.lit.d;
  n->u.str.len = out.lit.n;
  return n;
}
