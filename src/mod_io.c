/* mod_io.c - text file objects and the open() builtin. */
#include <errno.h>
#include <ctype.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>

#include "buf.h"
#include "types.h"
#include "thread.h"
#include "vm_internal.h"

typedef struct File {
  Iter it;
  FILE *fp;
  bool readable, writable, closed, owned, binary;  /* owned: fclose() on close; the std streams are only flushed */
  /* A read of a pipe or terminal runs without the GIL and holds the FILE's own lock, so while busy > 0 no stdio call
   * that takes that lock may be made under the GIL: writers wait (wait_idle), close is left to the last reader. */
  int busy;
  bool close_pending;
  struct File *prev, *next;  /* every live file, for io_flush_idle */
  Str *name;
  Str *mode;
} File;

static File *open_files;  /* guarded by the GIL */

static void file_fin(Iter *it) {
  File *f = (File *)it;
  if (f->fp && !f->closed && f->owned) fclose(f->fp);
  if (f->prev) f->prev->next = f->next;
  else open_files = f->next;
  if (f->next) f->next->prev = f->prev;
  val_decref(val_obj(f->name));
  val_decref(val_obj(f->mode));
}

static Value file_readline(VM *vm, File *f, int64_t limit);

/* Turns the collected bytes into a str (text mode) or bytes (binary mode), releasing the buffer. */
static Value file_result(const File *f, Buf *b) {
  if (!f->binary) return buf_to_str(b);
  Value v = bytes_new(b->p ? b->p : "", b->len, false);
  buf_free(b);
  return v;
}

static bool result_empty(Value v) { return val_is_str(v) ? as_str(v)->len == 0 : as_bytes(v)->len == 0; }

static Value file_next(VM *vm, Iter *it) {
  File *f = (File *)it;
  if (f->closed) return vm_raise(vm, EXC_ValueError, "I/O operation on closed file.%s", "");
  if (!f->readable) return vm_raise(vm, EXC_OSError, "not readable%s", "");
  Value line = file_readline(vm, f, -1);
  if (val_is_err(line)) return line;
  if (result_empty(line)) {
    val_decref(line);
    return VAL_ERR;  /* exhausted */
  }
  return line;
}

static Value file_getattr(VM *vm, Iter *it, Str *name) {
  (void)vm;
  File *f = (File *)it;
  if (strcmp(name->data, "closed") == 0) return val_bool(f->closed);
  if (strcmp(name->data, "name") == 0) return val_incref(val_obj(f->name));
  if (strcmp(name->data, "mode") == 0) return val_incref(val_obj(f->mode));
  if (strcmp(name->data, "encoding") == 0 && !f->binary) return str_from_cstr("utf-8");
  return VAL_ERR;
}

static Value file_make(VM *vm, FILE *fp, const char *name, const char *mode, bool readable, bool writable, bool owned) {
  File *f = obj_alloc(sizeof(File), K_ITER);
  f->it.next = file_next;
  f->it.fin = file_fin;
  f->it.cls = vm->file_class;
  f->it.getattr = file_getattr;
  f->it.src = VAL_NONE;
  f->it.aux = VAL_NONE;
  f->fp = fp;
  f->readable = readable;
  f->writable = writable;
  f->owned = owned;
  f->name = (Str *)str_from_cstr(name).u.o;
  f->mode = (Str *)str_from_cstr(mode).u.o;
  f->prev = NULL;
  f->next = open_files;
  if (open_files) open_files->prev = f;
  open_files = f;
  return val_obj(f);
}

Value io_std_stream(VM *vm, int fd) {
  if (fd == 0) return file_make(vm, stdin, "<stdin>", "r", true, false, false);
  return file_make(vm, fd == 1 ? stdout : stderr, fd == 1 ? "<stdout>" : "<stderr>", "w", false, true, false);
}

FILE *io_file_handle(Value v, bool *closed) {
  if (!val_is_obj(v, K_ITER) || ((Iter *)v.u.o)->next != file_next) return NULL;
  File *f = (File *)v.u.o;
  *closed = f->closed;
  return f->fp;
}

/* ---- open() ---- */

static Value open_impl(VM *vm, const CallArgs *a) {
  static const char *const params[] = {"file", "mode", "buffering", "encoding", "errors", "newline", "closefd", "opener"};
  Value argv[8];
  for (size_t i = 0; i < 8; i++) argv[i] = VAL_ERR;
  if (a->npos > 8) return vm_raise(vm, EXC_TypeError, "open() takes at most 8 arguments (%zu given)", a->npos);
  for (size_t i = 0; i < a->npos; i++) argv[i] = a->pos[i];
  for (size_t k = 0; k < a->nkw; k++) {
    size_t i = 0;
    while (i < 8 && strcmp(params[i], a->kwn[k]->data) != 0) i++;
    if (i == 8) return vm_raise(vm, EXC_TypeError, "open() got an unexpected keyword argument '%s'", a->kwn[k]->data);
    if (!val_is_err(argv[i])) return vm_raise(vm, EXC_TypeError, "argument for open() given by name ('%s') and position (%zu)", params[i], i + 1);
    argv[i] = a->kwv[k];
  }
  if (val_is_err(argv[0])) return vm_raise(vm, EXC_TypeError, "open() missing required argument 'file' (pos 1)%s", "");
  bool by_fd = argv[0].tag == V_INT;
  char fdname[24] = "";
  if (by_fd) snprintf(fdname, sizeof fdname, "%lld", (long long)argv[0].u.i);
  Str *path = by_fd ? NULL : arg_str(vm, argv[0], "open() argument 'file'");
  if (!by_fd && !path) return VAL_ERR;
  const char *mode = "r";
  if (!val_is_err(argv[1])) {
    Str *m = arg_str(vm, argv[1], "open() argument 'mode'");
    if (!m) return VAL_ERR;
    mode = m->data;
  }
  int nr = 0, nw = 0, na = 0, nx = 0, plus = 0, text = 0, bin = 0;
  for (const char *p = mode; *p; p++) {
    switch (*p) {
      case 'r': nr++; break;
      case 'w': nw++; break;
      case 'a': na++; break;
      case 'x': nx++; break;
      case '+': plus++; break;
      case 't': text++; break;
      case 'b': bin++; break;
      default: return vm_raise(vm, EXC_ValueError, "invalid mode: '%s'", mode);
    }
  }
  if (nr + nw + na + nx != 1 || plus > 1 || text > 1 || bin > 1 || (text && bin)) return vm_raise(vm, EXC_ValueError, "invalid mode: '%s'", mode);
  if (bin && ((argv[3].tag != V_ERR && argv[3].tag != V_NONE) || (argv[4].tag != V_ERR && argv[4].tag != V_NONE) ||
              (argv[5].tag != V_ERR && argv[5].tag != V_NONE))) {
    return vm_raise(vm, EXC_ValueError, "binary mode doesn't take an encoding argument%s", "");
  }
  const char *cmode = nr ? (plus ? "r+" : "r") : nw ? (plus ? "w+" : "w") : na ? (plus ? "a+" : "a") : (plus ? "w+x" : "wx");
  const char *name = by_fd ? fdname : path->data;
  struct stat st;
  FILE *fp;
  if (by_fd) {
    int closefd = argv[6].tag == V_ERR ? 1 : val_truthy(vm, argv[6]);
    if (closefd < 0) return VAL_ERR;
    int64_t n = argv[0].u.i;
    if (n < 0 || n > INT32_MAX) return vm_raise(vm, EXC_ValueError, "bad file descriptor%s", "");
    /* closefd=False: work on a duplicate, so that closing the file leaves the caller's descriptor open */
    int fd = closefd ? (int)n : dup((int)n);
    fp = fd < 0 ? NULL : fdopen(fd, cmode);
    if (!fp) {
      int err = errno;
      if (!closefd && fd >= 0) close(fd);
      return vm_raise_oserror(vm, err, NULL);
    }
  } else {
    if (stat(name, &st) == 0 && S_ISDIR(st.st_mode)) return vm_raise_oserror(vm, EISDIR, name);
    fp = fopen(name, cmode);
    if (!fp) return vm_raise_oserror(vm, errno, name);
  }
  Value fv = file_make(vm, fp, name, mode, nr || plus, !nr || plus, true);
  ((File *)fv.u.o)->binary = bin != 0;
  return fv;
}

/* The native text files are UTF-8 with strict errors. Another encoding, or a non-strict error handler, is served by
 * io._open_text (lib/io.cpi) on top of the codecs module. */
static bool needs_codec_wrapper(const CallArgs *a) {
  const Value *mode = a->npos > 1 ? &a->pos[1] : NULL, *enc = a->npos > 3 ? &a->pos[3] : NULL,
              *errs = a->npos > 4 ? &a->pos[4] : NULL;
  for (size_t k = 0; k < a->nkw; k++) {
    if (strcmp(a->kwn[k]->data, "mode") == 0) mode = &a->kwv[k];
    else if (strcmp(a->kwn[k]->data, "encoding") == 0) enc = &a->kwv[k];
    else if (strcmp(a->kwn[k]->data, "errors") == 0) errs = &a->kwv[k];
  }
  if (mode && val_is_str(*mode) && strchr(as_str(*mode)->data, 'b')) return false;
  if (enc && val_is_str(*enc)) {
    char norm[16];
    size_t n = as_str(*enc)->len < sizeof norm - 1 ? as_str(*enc)->len : sizeof norm - 1;
    for (size_t i = 0; i < n; i++) {
      char c = (char)tolower((unsigned char)as_str(*enc)->data[i]);
      norm[i] = c == '_' ? '-' : c;
    }
    norm[n] = 0;
    if (as_str(*enc)->len >= sizeof norm || (strcmp(norm, "utf-8") && strcmp(norm, "utf8") && strcmp(norm, "u8"))) return true;
  }
  return errs && val_is_str(*errs) && strcmp(as_str(*errs)->data, "strict") != 0;
}

/* open() accepts os.PathLike objects: convert via __fspath__ and delegate. */
Value builtin_open(VM *vm, const CallArgs *a) {
  if (needs_codec_wrapper(a)) {
    Value mod = import_name(vm, "io", 0, VAL_NONE, NULL);
    if (val_is_err(mod)) return VAL_ERR;
    Value fname = str_from_cstr("_open_text");
    Value fn = val_getattr(vm, mod, as_str(fname));
    val_decref(fname);
    val_decref(mod);
    if (val_is_err(fn)) return VAL_ERR;
    Value r = vm_call(vm, fn, a->pos, a->npos, a->kwn, a->kwv, a->nkw);
    val_decref(fn);
    return r;
  }
  Value *slot = NULL;
  Value pos[8], kwv[8];
  if (a->npos > 8 || a->nkw > 8) return open_impl(vm, a);
  for (size_t i = 0; i < a->npos; i++) pos[i] = a->pos[i];
  for (size_t k = 0; k < a->nkw; k++) kwv[k] = a->kwv[k];
  if (a->npos > 0) {
    slot = &pos[0];
  } else {
    for (size_t k = 0; k < a->nkw; k++)
      if (strcmp(a->kwn[k]->data, "file") == 0) slot = &kwv[k];
  }
  if (!slot || !val_is_obj(*slot, K_INSTANCE)) return open_impl(vm, a);
  Value m = class_lookup_cstr(((Instance *)slot->u.o)->cls, "__fspath__");
  if (val_is_err(m)) return open_impl(vm, a);
  Value r = vm_call1(vm, m, *slot);
  if (val_is_err(r)) return VAL_ERR;
  if (!val_is_str(r) && !val_is_bytes_like(r)) {
    vm_raise(vm, EXC_TypeError, "expected %s.__fspath__() to return str or bytes, not %s", val_type_name(vm, *slot), val_type_name(vm, r));
    val_decref(r);
    return VAL_ERR;
  }
  if (val_is_bytes_like(r)) {
    Bytes *b = as_bytes(r);
    Value sv = str_new((const char *)b->data, b->len);
    val_decref(r);
    r = sv;
  }
  *slot = r;
  CallArgs b2 = {pos, a->npos, kwv, a->kwn, a->nkw};
  Value res = open_impl(vm, &b2);
  val_decref(r);
  return res;
}

/* ---- methods ---- */

static File *self_file(VM *vm, const CallArgs *a, const char *name) {
  if (a->npos < 1 || !val_is_obj(a->pos[0], K_ITER) || ((Iter *)a->pos[0].u.o)->next != file_next) {
    vm_raise(vm, EXC_TypeError, "descriptor '%s' requires a 'TextIOWrapper' object", name);
    return NULL;
  }
  return (File *)a->pos[0].u.o;
}

static bool check_open(VM *vm, File *f, bool need_read, bool need_write) {
  if (f->closed) {
    vm_raise(vm, EXC_ValueError, "I/O operation on closed file.%s", "");
    return false;
  }
  if (need_read && !f->readable) {
    vm_raise(vm, EXC_OSError, "not readable%s", "");
    return false;
  }
  if (need_write && !f->writable) {
    vm_raise(vm, EXC_OSError, "not writable%s", "");
    return false;
  }
  return true;
}

/* Reading a pipe or terminal can block for ever, so the GIL is released around it; regular files are read holding it. */
static bool may_block(const File *f) {
  struct stat st;
  return fstat(fileno(f->fp), &st) == 0 && !S_ISREG(st.st_mode);
}

static void begin_read(File *f, bool blocking) {
  if (blocking) f->busy++;
}

static void end_read(File *f, bool blocking) {
  if (!blocking || --f->busy > 0 || !f->close_pending) return;
  f->close_pending = false;
  fclose(f->fp);
}

/* Waits, without the GIL, until no thread is inside a blocking read of f. -1 with an exception pending. */
static int wait_idle(VM *vm, const File *f) {
  while (f->busy > 0) {
    if (signal_pending_flag && signal_dispatch(vm) < 0) return -1;
    struct timespec ms = {0, 1000000};
    thread_allow_begin(vm);
    nanosleep(&ms, NULL);
    thread_allow_end(vm);
  }
  if (!f->closed) return 0;
  vm_raise(vm, EXC_ValueError, "I/O operation on closed file.%s", "");
  return -1;
}

void io_flush_idle(void) {
  for (File *f = open_files; f; f = f->next) {
    if (!f->closed && !f->busy && f->writable) fflush(f->fp);
  }
  fflush(stdout);
  fflush(stderr);
}

static int read_char(VM *vm, File *f, bool blocking) {
  if (!blocking) return fgetc(f->fp);
  thread_allow_begin(vm);
  int c = fgetc(f->fp);
  thread_allow_end(vm);
  return c;
}

static size_t read_block(VM *vm, File *f, bool blocking, char *buf, size_t n) {
  if (!blocking) return fread(buf, 1, n, f->fp);
  thread_allow_begin(vm);
  size_t got = fread(buf, 1, n, f->fp);
  thread_allow_end(vm);
  return got;
}

static Value file_readline(VM *vm, File *f, int64_t limit) {
  if (f->closed) return vm_raise(vm, EXC_ValueError, "I/O operation on closed file.%s", "");
  bool blocking = may_block(f);
  begin_read(f, blocking);
  Buf b = {0};
  int c;
  while ((limit < 0 || (int64_t)b.len < limit) && (c = read_char(vm, f, blocking)) != EOF) {
    buf_putc(&b, (char)c);
    if (c == '\n') break;
  }
  if (ferror(f->fp)) {
    int err = errno;
    clearerr(f->fp);
    buf_free(&b);
    end_read(f, blocking);
    if (err == EINTR && signal_pending_flag && signal_dispatch(vm) < 0) return VAL_ERR;
    return vm_raise_oserror(vm, err, NULL);
  }
  end_read(f, blocking);
  return file_result(f, &b);
}

static Value f_read(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "read");
  if (!f || args_count(vm, a, "read", 1, 2) < 0 || !check_open(vm, f, true, false)) return VAL_ERR;
  int64_t n = -1;
  if (a->npos == 2 && a->pos[1].tag != V_NONE && val_as_index(vm, a->pos[1], &n) < 0) return VAL_ERR;
  Buf b = {0};
  int c;
  bool blocking = may_block(f);
  begin_read(f, blocking);
  if (n < 0) {
    char tmp[4096];
    size_t got;
    while ((got = read_block(vm, f, blocking, tmp, sizeof tmp)) > 0) {
      if (!buf_room(vm, &b, got)) goto fail;
      buf_add(&b, tmp, got);
    }
  } else if (f->binary) {
    char tmp[4096];
    while (n > 0) {
      size_t want = (uint64_t)n < sizeof tmp ? (size_t)n : sizeof tmp;
      size_t got = read_block(vm, f, blocking, tmp, want);
      if (got == 0) break;
      if (!buf_room(vm, &b, got)) goto fail;
      buf_add(&b, tmp, got);
      n -= (int64_t)got;
    }
  } else {
    for (int64_t chars = 0; chars < n && (c = read_char(vm, f, blocking)) != EOF; chars++) {
      if (!buf_room(vm, &b, 4)) goto fail;
      buf_putc(&b, (char)c);
      int extra = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 0;
      while (extra-- > 0 && (c = read_char(vm, f, blocking)) != EOF) buf_putc(&b, (char)c);
    }
  }
  if (ferror(f->fp)) {
    int err = errno;
    clearerr(f->fp);
    buf_free(&b);
    end_read(f, blocking);
    if (err == EINTR && signal_pending_flag && signal_dispatch(vm) < 0) return VAL_ERR;
    return vm_raise_oserror(vm, err, NULL);
  }
  end_read(f, blocking);
  return file_result(f, &b);
fail:
  buf_free(&b);
  end_read(f, blocking);
  return VAL_ERR;
}

static Value f_readline(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "readline");
  if (!f || args_count(vm, a, "readline", 1, 2) < 0 || !check_open(vm, f, true, false)) return VAL_ERR;
  int64_t limit = -1;
  if (a->npos == 2 && a->pos[1].tag != V_NONE && val_as_index(vm, a->pos[1], &limit) < 0) return VAL_ERR;
  return file_readline(vm, f, limit);
}

static Value f_readlines(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "readlines");
  if (!f || args_count(vm, a, "readlines", 1, 2) < 0 || !check_open(vm, f, true, false)) return VAL_ERR;
  Value out = list_new(8);
  for (;;) {
    Value line = file_readline(vm, f, -1);
    if (val_is_err(line)) {
      val_decref(out);
      return line;
    }
    if (result_empty(line)) {
      val_decref(line);
      return out;
    }
    list_append(as_list(out), line);
  }
}

static Value f_write(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "write");
  if (!f || args_count(vm, a, "write", 2, 2) < 0 || !check_open(vm, f, false, true)) return VAL_ERR;
  const char *data;
  size_t len, count;
  if (f->binary) {
    if (!val_is_bytes_like(a->pos[1])) return vm_raise(vm, EXC_TypeError, "a bytes-like object is required, not '%s'", val_type_name(vm, a->pos[1]));
    data = (const char *)as_bytes(a->pos[1])->data;
    len = count = as_bytes(a->pos[1])->len;
  } else {
    if (!val_is_str(a->pos[1])) return vm_raise(vm, EXC_TypeError, "write() argument must be str, not %s", val_type_name(vm, a->pos[1]));
    data = as_str(a->pos[1])->data;
    len = as_str(a->pos[1])->len;
    count = as_str(a->pos[1])->nchars;
  }
  if (wait_idle(vm, f) < 0) return VAL_ERR;
  if (f->fp == stderr) fflush(stdout);
  if (len && fwrite(data, 1, len, f->fp) != len) return vm_raise_oserror(vm, errno, NULL);
  return val_int((int64_t)count);
}

static Value f_writelines(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "writelines");
  if (!f || args_count(vm, a, "writelines", 2, 2) < 0 || !check_open(vm, f, false, true)) return VAL_ERR;
  Value it = val_iter(vm, a->pos[1]);
  if (val_is_err(it)) return it;
  for (;;) {
    Value line = val_next(vm, it);
    if (val_is_err(line)) break;
    bool ok = f->binary ? val_is_bytes_like(line) : val_is_str(line);
    if (!ok) {
      vm_raise(vm, EXC_TypeError, f->binary ? "a bytes-like object is required, not '%s'" : "write() argument must be str, not %s", val_type_name(vm, line));
      val_decref(line);
      val_decref(it);
      return VAL_ERR;
    }
    if (wait_idle(vm, f) < 0) {
      val_decref(line);
      val_decref(it);
      return VAL_ERR;
    }
    if (f->binary) fwrite(as_bytes(line)->data, 1, as_bytes(line)->len, f->fp);
    else fwrite(as_str(line)->data, 1, as_str(line)->len, f->fp);
    val_decref(line);
  }
  val_decref(it);
  return val_is_err(vm->exc) ? VAL_NONE : VAL_ERR;
}

static Value f_flush(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "flush");
  if (!f || !check_open(vm, f, false, false)) return VAL_ERR;
  if (f->busy && !f->writable) return VAL_NONE;  /* nothing to flush, and the reader holds the FILE lock */
  if (wait_idle(vm, f) < 0) return VAL_ERR;
  fflush(f->fp);
  return VAL_NONE;
}

static void close_file(File *f) {
  if (f->closed) return;
  f->closed = true;
  if (f->busy) f->close_pending = f->owned;
  else if (f->owned) fclose(f->fp);
  else fflush(f->fp);
}

static Value f_close(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "close");
  if (!f) return VAL_ERR;
  close_file(f);
  return VAL_NONE;
}

static Value f_enter(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "__enter__");
  if (!f || !check_open(vm, f, false, false)) return VAL_ERR;
  return val_incref(a->pos[0]);
}

static Value f_exit(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "__exit__");
  if (!f) return VAL_ERR;
  close_file(f);
  return val_bool(false);
}

static Value f_iter(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "__iter__");
  if (!f || !check_open(vm, f, false, false)) return VAL_ERR;
  return val_incref(a->pos[0]);
}

static Value f_next(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "__next__");
  if (!f) return VAL_ERR;
  Value r = file_next(vm, &f->it);
  if (val_is_err(r) && val_is_err(vm->exc)) return vm_raise_stop_iteration(vm);
  return r;
}

static Value f_seek(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "seek");
  if (!f || args_count(vm, a, "seek", 2, 3) < 0 || !check_open(vm, f, false, false)) return VAL_ERR;
  int64_t off, whence = 0;
  if (val_as_index(vm, a->pos[1], &off) < 0) return VAL_ERR;
  if (a->npos == 3 && val_as_index(vm, a->pos[2], &whence) < 0) return VAL_ERR;
  if (whence < 0 || whence > 2) return vm_raise(vm, EXC_ValueError, "invalid whence (%lld, should be 0, 1 or 2)", (long long)whence);
  if (wait_idle(vm, f) < 0) return VAL_ERR;
  if (fseek(f->fp, (long)off, whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END) != 0) return vm_raise_oserror(vm, errno, NULL);
  return val_int(ftell(f->fp));
}

static Value f_tell(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "tell");
  if (!f || !check_open(vm, f, false, false)) return VAL_ERR;
  if (wait_idle(vm, f) < 0) return VAL_ERR;
  long p = ftell(f->fp);
  return p < 0 ? vm_raise_oserror(vm, errno, NULL) : val_int(p);
}

static Value f_truncate(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "truncate");
  if (!f || args_count(vm, a, "truncate", 1, 2) < 0 || !check_open(vm, f, false, false)) return VAL_ERR;
  if (!f->writable) return vm_raise(vm, EXC_OSError, "File not open for writing%s", "");
  if (wait_idle(vm, f) < 0) return VAL_ERR;
  int64_t size = ftell(f->fp);
  if (a->npos == 2 && !val_is_none(a->pos[1]) && val_as_index(vm, a->pos[1], &size) < 0) return VAL_ERR;
  if (size < 0) return vm_raise(vm, EXC_ValueError, "negative size value %lld", (long long)size);
  if (fflush(f->fp) != 0 || ftruncate(fileno(f->fp), (off_t)size) != 0) return vm_raise_oserror(vm, errno, NULL);
  return val_int(size);
}

static Value f_fileno(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "fileno");
  return f && check_open(vm, f, false, false) ? val_int(fileno(f->fp)) : VAL_ERR;
}

static Value f_seekable(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "seekable");
  return f && check_open(vm, f, false, false) ? val_bool(fseek(f->fp, 0, SEEK_CUR) == 0) : VAL_ERR;
}

static Value f_readable(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "readable");
  return f && check_open(vm, f, false, false) ? val_bool(f->readable) : VAL_ERR;
}

static Value f_writable(VM *vm, const CallArgs *a) {
  File *f = self_file(vm, a, "writable");
  return f && check_open(vm, f, false, false) ? val_bool(f->writable) : VAL_ERR;
}

void types_io_init(VM *vm) {
  static const MethodDef defs[] = {
      {"read", f_read},       {"readline", f_readline}, {"readlines", f_readlines}, {"write", f_write},
      {"writelines", f_writelines}, {"flush", f_flush}, {"close", f_close},         {"__enter__", f_enter},
      {"__exit__", f_exit},   {"__iter__", f_iter},     {"__next__", f_next},       {"seek", f_seek},
      {"tell", f_tell},       {"readable", f_readable}, {"writable", f_writable},
      {"truncate", f_truncate}, {"fileno", f_fileno}, {"seekable", f_seekable},
  };
  register_methods(vm, vm->file_class, defs, sizeof defs / sizeof *defs);
}
