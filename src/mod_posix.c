/* mod_posix.c - the posix module: thin wrappers over POSIX system calls, used by lib/os.cpi and friends. */
#include <pthread.h>
#include <signal.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include "bytes.h"
#include "types.h"
#include "vm_internal.h"
#include "thread.h"

extern char **environ;

/* A path argument: a str, or an object with __fspath__ returning one. *hold owns the resulting Str. */
static const char *path_of(VM *vm, Value v, Value *hold, const char *fname) {
  *hold = VAL_NONE;
  if (val_is_str(v)) return as_str(v)->data;
  if (val_is_obj(v, K_INSTANCE)) {
    Value m = class_lookup_cstr(((Instance *)v.u.o)->cls, "__fspath__");
    if (!val_is_err(m)) {
      Value r = vm_call1(vm, m, v);
      if (val_is_err(r)) return NULL;
      if (!val_is_str(r)) {
        vm_raise(vm, EXC_TypeError, "expected %s.__fspath__() to return str, not %s", val_type_name(vm, v), val_type_name(vm, r));
        val_decref(r);
        return NULL;
      }
      *hold = r;
      return as_str(r)->data;
    }
  }
  if (val_is_bytes_like(v)) {
    Bytes *b = as_bytes(v);
    *hold = str_new((const char *)b->data, b->len);
    return as_str(*hold)->data;
  }
  vm_raise(vm, EXC_TypeError, "%s: path should be string, bytes or os.PathLike, not %s", fname, val_type_name(vm, v));
  return NULL;
}

#define PATH(var, idx, fname) \
  Value var##_hold; \
  const char *var = path_of(vm, a->pos[idx], &var##_hold, fname); \
  if (!var) return VAL_ERR;
#define PATH_DONE(var) val_decref(var##_hold)

static Value finish(VM *vm, int rc, const char *path, Value hold) {
  int err = errno;
  Value r = rc == 0 ? VAL_NONE : vm_raise_oserror(vm, err, path);
  val_decref(hold);
  return r;
}

static int int_arg(VM *vm, const CallArgs *a, size_t i, int64_t dflt, int64_t *out) {
  *out = dflt;
  if (i >= a->npos || val_is_none(a->pos[i])) return 0;
  return val_as_index(vm, a->pos[i], out);
}

/* ---- files and directories ---- */

static Value stat_tuple(const struct stat *st) {
  Value t = tuple_new(13);
  Value *it = as_tuple(t)->items;
  int64_t v[13] = {(int64_t)st->st_mode,  (int64_t)st->st_ino,  (int64_t)st->st_dev,   (int64_t)st->st_nlink,
                   (int64_t)st->st_uid,   (int64_t)st->st_gid,  (int64_t)st->st_size,
                   (int64_t)st->st_atim.tv_sec, (int64_t)st->st_mtim.tv_sec, (int64_t)st->st_ctim.tv_sec,
                   (int64_t)st->st_atim.tv_sec * 1000000000LL + st->st_atim.tv_nsec,
                   (int64_t)st->st_mtim.tv_sec * 1000000000LL + st->st_mtim.tv_nsec,
                   (int64_t)st->st_ctim.tv_sec * 1000000000LL + st->st_ctim.tv_nsec};
  for (int i = 0; i < 13; i++) it[i] = val_int(v[i]);
  return t;
}

/* stat(path, follow=True) -> 13-tuple */
static Value px_stat(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "stat", 1, 2) < 0) return VAL_ERR;
  PATH(p, 0, "stat")
  bool follow = a->npos < 2 || val_truthy(vm, a->pos[1]) > 0;
  struct stat st;
  int rc = follow ? stat(p, &st) : lstat(p, &st);
  if (rc != 0) return finish(vm, rc, p, p_hold);
  PATH_DONE(p);
  return stat_tuple(&st);
}

static Value px_fstat(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "fstat", 1, 1) < 0) return VAL_ERR;
  int64_t fd;
  if (val_as_index(vm, a->pos[0], &fd) < 0) return VAL_ERR;
  struct stat st;
  if (fstat((int)fd, &st) != 0) return vm_raise_oserror(vm, errno, NULL);
  return stat_tuple(&st);
}

typedef struct Ent {
  char *name;
  int type;
  int64_t ino;
} Ent;

static int cmp_ent(const void *x, const void *y) { return strcmp(((const Ent *)x)->name, ((const Ent *)y)->name); }

static Value read_dir(VM *vm, const char *path, bool detail) {
  DIR *d = opendir(path);
  if (!d) return vm_raise_oserror(vm, errno, path);
  size_t n = 0, cap = 16;
  Ent *es = xmalloc(cap * sizeof *es);
  struct dirent *e;
  while ((e = readdir(d)) != NULL) {
    if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
    if (n == cap) {
      cap *= 2;
      es = xrealloc(es, cap * sizeof *es);
    }
    es[n].name = strdup(e->d_name);
    es[n].type = 0;
    if (detail) {  /* d_type is not exposed under strict POSIX feature macros: classify with lstat */
      size_t pl = strlen(path), nl = strlen(e->d_name);
      char *full = xmalloc(pl + nl + 2);
      memcpy(full, path, pl);
      full[pl] = '/';
      memcpy(full + pl + 1, e->d_name, nl + 1);
      struct stat st;
      if (lstat(full, &st) == 0) es[n].type = S_ISDIR(st.st_mode) ? 4 : S_ISREG(st.st_mode) ? 8 : S_ISLNK(st.st_mode) ? 10 : 1;
      free(full);
    }
    es[n].ino = (int64_t)e->d_ino;
    n++;
  }
  closedir(d);
  /* CPython returns directory order; sorting keeps results reproducible across file systems */
  qsort(es, n, sizeof *es, cmp_ent);
  Value out = list_new(n);
  for (size_t i = 0; i < n; i++) {
    Value name = str_from_cstr(es[i].name);
    if (detail) {
      Value t = tuple_new(3);
      as_tuple(t)->items[0] = name;
      as_tuple(t)->items[1] = val_int(es[i].type);
      as_tuple(t)->items[2] = val_int(es[i].ino);
      list_append(as_list(out), t);
    } else {
      list_append(as_list(out), name);
    }
    free(es[i].name);
  }
  free(es);
  return out;
}

static Value px_listdir(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "listdir", 0, 1) < 0) return VAL_ERR;
  if (a->npos == 0 || val_is_none(a->pos[0])) return read_dir(vm, ".", false);
  PATH(p, 0, "listdir")
  Value r = read_dir(vm, p, false);
  PATH_DONE(p);
  return r;
}

/* scandir(path) -> list of (name, d_type, inode) sorted by name */
static Value px_scandir(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "scandir", 0, 1) < 0) return VAL_ERR;
  if (a->npos == 0 || val_is_none(a->pos[0])) return read_dir(vm, ".", true);
  PATH(p, 0, "scandir")
  Value r = read_dir(vm, p, true);
  PATH_DONE(p);
  return r;
}

static Value px_getcwd(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "getcwd", 0, 0) < 0) return VAL_ERR;
  char buf[PATH_MAX];
  if (!getcwd(buf, sizeof buf)) return vm_raise_oserror(vm, errno, NULL);
  return str_from_cstr(buf);
}

static Value px_chdir(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "chdir", 1, 1) < 0) return VAL_ERR;
  PATH(p, 0, "chdir")
  return finish(vm, chdir(p), p, p_hold);
}

static Value px_unlink(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "unlink", 1, 1) < 0) return VAL_ERR;
  PATH(p, 0, "unlink")
  return finish(vm, unlink(p), p, p_hold);
}

static Value px_rmdir(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "rmdir", 1, 1) < 0) return VAL_ERR;
  PATH(p, 0, "rmdir")
  return finish(vm, rmdir(p), p, p_hold);
}

static Value px_rename(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "rename", 2, 2) < 0) return VAL_ERR;
  PATH(s, 0, "rename")
  PATH(d, 1, "rename")
  int rc = rename(s, d);
  int err = errno;
  Value r = rc == 0 ? VAL_NONE : vm_raise_oserror(vm, err, s);
  PATH_DONE(s);
  PATH_DONE(d);
  return r;
}

static Value px_mkdir(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "mkdir", 1, 2) < 0) return VAL_ERR;
  PATH(p, 0, "mkdir")
  int64_t mode;
  if (int_arg(vm, a, 1, 0777, &mode) < 0) return VAL_ERR;
  return finish(vm, mkdir(p, (mode_t)mode), p, p_hold);
}

static Value px_symlink(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "symlink", 2, 2) < 0) return VAL_ERR;
  PATH(s, 0, "symlink")
  PATH(d, 1, "symlink")
  int rc = symlink(s, d);
  int err = errno;
  Value r = rc == 0 ? VAL_NONE : vm_raise_oserror(vm, err, d);
  PATH_DONE(s);
  PATH_DONE(d);
  return r;
}

static Value px_link(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "link", 2, 2) < 0) return VAL_ERR;
  PATH(s, 0, "link")
  PATH(d, 1, "link")
  int rc = link(s, d);
  int err = errno;
  Value r = rc == 0 ? VAL_NONE : vm_raise_oserror(vm, err, s);
  PATH_DONE(s);
  PATH_DONE(d);
  return r;
}

static Value px_readlink(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "readlink", 1, 1) < 0) return VAL_ERR;
  PATH(p, 0, "readlink")
  char buf[PATH_MAX + 1];
  ssize_t n = readlink(p, buf, PATH_MAX);
  if (n < 0) return finish(vm, -1, p, p_hold);
  PATH_DONE(p);
  return str_new(buf, (size_t)n);
}

static Value px_chmod(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "chmod", 2, 2) < 0) return VAL_ERR;
  PATH(p, 0, "chmod")
  int64_t mode;
  if (val_as_index(vm, a->pos[1], &mode) < 0) {
    PATH_DONE(p);
    return VAL_ERR;
  }
  return finish(vm, chmod(p, (mode_t)mode), p, p_hold);
}

static Value px_chown(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "chown", 3, 3) < 0) return VAL_ERR;
  PATH(p, 0, "chown")
  int64_t u, g;
  if (val_as_index(vm, a->pos[1], &u) < 0 || val_as_index(vm, a->pos[2], &g) < 0) {
    PATH_DONE(p);
    return VAL_ERR;
  }
  return finish(vm, chown(p, (uid_t)u, (gid_t)g), p, p_hold);
}

/* utime(path, atime_ns, mtime_ns) */
static Value px_utime(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "utime", 3, 3) < 0) return VAL_ERR;
  PATH(p, 0, "utime")
  int64_t at, mt;
  if (val_as_index(vm, a->pos[1], &at) < 0 || val_as_index(vm, a->pos[2], &mt) < 0) {
    PATH_DONE(p);
    return VAL_ERR;
  }
  struct timespec ts[2] = {{(time_t)(at / 1000000000LL), (long)(at % 1000000000LL)},
                           {(time_t)(mt / 1000000000LL), (long)(mt % 1000000000LL)}};
  return finish(vm, utimensat(AT_FDCWD, p, ts, 0), p, p_hold);
}

static Value px_access(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "access", 2, 2) < 0) return VAL_ERR;
  PATH(p, 0, "access")
  int64_t mode;
  if (val_as_index(vm, a->pos[1], &mode) < 0) {
    PATH_DONE(p);
    return VAL_ERR;
  }
  int rc = access(p, (int)mode);
  PATH_DONE(p);
  return val_bool(rc == 0);
}

static Value px_truncate(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "truncate", 2, 2) < 0) return VAL_ERR;
  PATH(p, 0, "truncate")
  int64_t n;
  if (val_as_index(vm, a->pos[1], &n) < 0) {
    PATH_DONE(p);
    return VAL_ERR;
  }
  return finish(vm, truncate(p, (off_t)n), p, p_hold);
}

/* statvfs(path) -> (bsize, frsize, blocks, bfree, bavail, files, ffree, favail, flag, namemax) */
static Value px_statvfs(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "statvfs", 1, 1) < 0) return VAL_ERR;
  PATH(p, 0, "statvfs")
  struct statvfs sv;
  if (statvfs(p, &sv) != 0) return finish(vm, -1, p, p_hold);
  PATH_DONE(p);
  int64_t v[10] = {(int64_t)sv.f_bsize, (int64_t)sv.f_frsize, (int64_t)sv.f_blocks, (int64_t)sv.f_bfree,
                   (int64_t)sv.f_bavail, (int64_t)sv.f_files, (int64_t)sv.f_ffree, (int64_t)sv.f_favail,
                   (int64_t)sv.f_flag, (int64_t)sv.f_namemax};
  Value t = tuple_new(10);
  for (int i = 0; i < 10; i++) as_tuple(t)->items[i] = val_int(v[i]);
  return t;
}

static Value px_umask(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "umask", 1, 1) < 0) return VAL_ERR;
  int64_t m;
  if (val_as_index(vm, a->pos[0], &m) < 0) return VAL_ERR;
  return val_int((int64_t)umask((mode_t)m));
}

/* ---- file descriptors ---- */

static Value px_open(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "open", 2, 3) < 0) return VAL_ERR;
  PATH(p, 0, "open")
  int64_t flags, mode;
  if (val_as_index(vm, a->pos[1], &flags) < 0 || int_arg(vm, a, 2, 0777, &mode) < 0) {
    PATH_DONE(p);
    return VAL_ERR;
  }
  int fd = open(p, (int)flags | O_CLOEXEC, (mode_t)mode);
  int err = errno;
  Value r = fd >= 0 ? val_int(fd) : vm_raise_oserror(vm, err, p);
  PATH_DONE(p);
  return r;
}

static Value px_close(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "close", 1, 1) < 0) return VAL_ERR;
  int64_t fd;
  if (val_as_index(vm, a->pos[0], &fd) < 0) return VAL_ERR;
  return close((int)fd) == 0 ? VAL_NONE : vm_raise_oserror(vm, errno, NULL);
}

static Value px_read(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "read", 2, 2) < 0) return VAL_ERR;
  int64_t fd, n;
  if (val_as_index(vm, a->pos[0], &fd) < 0 || val_as_index(vm, a->pos[1], &n) < 0) return VAL_ERR;
  if (n < 0) return vm_raise(vm, EXC_ValueError, "negative buffersize in read%s", "");
  if (!mem_check(vm, 2 * (size_t)n)) return VAL_ERR;
  uint8_t *buf = xmalloc((size_t)n + 1);
  thread_allow_begin(vm);
  ssize_t got = read((int)fd, buf, (size_t)n);
  int err = errno;
  thread_allow_end(vm);
  if (got < 0 && err == EINTR && signal_pending_flag && signal_dispatch(vm) < 0) {
    free(buf);
    return VAL_ERR;
  }
  Value r = got < 0 ? vm_raise_oserror(vm, err, NULL) : bytes_new(buf, (size_t)got, false);
  free(buf);
  return r;
}

static Value px_write(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "write", 2, 2) < 0) return VAL_ERR;
  int64_t fd;
  if (val_as_index(vm, a->pos[0], &fd) < 0) return VAL_ERR;
  if (!val_is_bytes_like(a->pos[1])) {
    return vm_raise(vm, EXC_TypeError, "a bytes-like object is required, not '%s'", val_type_name(vm, a->pos[1]));
  }
  Bytes *b = as_bytes(a->pos[1]);
  Value pin = bytes_new(b->data, b->len, false);  /* a bytearray may change while the GIL is free */
  thread_allow_begin(vm);
  ssize_t n = write((int)fd, as_bytes(pin)->data, as_bytes(pin)->len);
  int err = errno;
  thread_allow_end(vm);
  val_decref(pin);
  if (n < 0 && err == EINTR && signal_pending_flag && signal_dispatch(vm) < 0) return VAL_ERR;
  return n < 0 ? vm_raise_oserror(vm, err, NULL) : val_int((int64_t)n);
}

static Value px_lseek(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "lseek", 3, 3) < 0) return VAL_ERR;
  int64_t fd, off, wh;
  if (val_as_index(vm, a->pos[0], &fd) < 0 || val_as_index(vm, a->pos[1], &off) < 0 || val_as_index(vm, a->pos[2], &wh) < 0)
    return VAL_ERR;
  off_t r = lseek((int)fd, (off_t)off, (int)wh);
  return r < 0 ? vm_raise_oserror(vm, errno, NULL) : val_int((int64_t)r);
}

static Value px_pipe(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "pipe", 0, 0) < 0) return VAL_ERR;
  int fds[2];
  if (pipe(fds) != 0) return vm_raise_oserror(vm, errno, NULL);
  fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  fcntl(fds[1], F_SETFD, FD_CLOEXEC);
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = val_int(fds[0]);
  as_tuple(t)->items[1] = val_int(fds[1]);
  return t;
}

#define FD_FN(name, expr) \
  static Value px_##name(VM *vm, const CallArgs *a) { \
    if (args_count(vm, a, #name, 1, 1) < 0) return VAL_ERR; \
    int64_t fd; \
    if (val_as_index(vm, a->pos[0], &fd) < 0) return VAL_ERR; \
    return (expr); \
  }

static Value px_dup(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "dup", 1, 1) < 0) return VAL_ERR;
  int64_t fd;
  if (val_as_index(vm, a->pos[0], &fd) < 0) return VAL_ERR;
  int r = dup((int)fd);
  return r < 0 ? vm_raise_oserror(vm, errno, NULL) : val_int(r);
}
FD_FN(fsync, (fsync((int)fd) == 0 ? VAL_NONE : vm_raise_oserror(vm, errno, NULL)))
FD_FN(isatty, val_bool(isatty((int)fd)))

static Value px_dup2(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "dup2", 2, 2) < 0) return VAL_ERR;
  int64_t x, y;
  if (val_as_index(vm, a->pos[0], &x) < 0 || val_as_index(vm, a->pos[1], &y) < 0) return VAL_ERR;
  int r = dup2((int)x, (int)y);
  return r < 0 ? vm_raise_oserror(vm, errno, NULL) : val_int(r);
}

static Value px_ftruncate(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "ftruncate", 2, 2) < 0) return VAL_ERR;
  int64_t fd, n;
  if (val_as_index(vm, a->pos[0], &fd) < 0 || val_as_index(vm, a->pos[1], &n) < 0) return VAL_ERR;
  return ftruncate((int)fd, (off_t)n) == 0 ? VAL_NONE : vm_raise_oserror(vm, errno, NULL);
}

static Value px_get_terminal_size(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "get_terminal_size", 0, 1) < 0) return VAL_ERR;
  int64_t fd;
  if (int_arg(vm, a, 0, 1, &fd) < 0) return VAL_ERR;
  struct winsize ws;
  if (ioctl((int)fd, TIOCGWINSZ, &ws) != 0) return vm_raise_oserror(vm, errno, NULL);
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = val_int(ws.ws_col);
  as_tuple(t)->items[1] = val_int(ws.ws_row);
  return t;
}

/* ---- process and environment ---- */

#define ID_FN(name, call) \
  static Value px_##name(VM *vm, const CallArgs *a) { \
    if (args_count(vm, a, #name, 0, 0) < 0) return VAL_ERR; \
    return val_int((int64_t)(call)); \
  }
ID_FN(getpid, getpid())
ID_FN(getppid, getppid())
ID_FN(getuid, getuid())
ID_FN(geteuid, geteuid())
ID_FN(getgid, getgid())
ID_FN(getegid, getegid())

static Value px_kill(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "kill", 2, 2) < 0) return VAL_ERR;
  int64_t pid, sig;
  if (val_as_index(vm, a->pos[0], &pid) < 0 || val_as_index(vm, a->pos[1], &sig) < 0) return VAL_ERR;
  return kill((pid_t)pid, (int)sig) == 0 ? VAL_NONE : vm_raise_oserror(vm, errno, NULL);
}

static Value px_urandom(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "urandom", 1, 1) < 0) return VAL_ERR;
  int64_t n;
  if (val_as_index(vm, a->pos[0], &n) < 0) return VAL_ERR;
  if (n < 0) return vm_raise(vm, EXC_ValueError, "negative argument not allowed%s", "");
  if (!mem_check(vm, 2 * (size_t)n)) return VAL_ERR;
  uint8_t *buf = xmalloc((size_t)n + 1);
  int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  size_t got = 0;
  while (fd >= 0 && got < (size_t)n) {
    ssize_t r = read(fd, buf + got, (size_t)n - got);
    if (r <= 0) break;
    got += (size_t)r;
  }
  if (fd >= 0) close(fd);
  Value r = got == (size_t)n ? bytes_new(buf, (size_t)n, false) : vm_raise_oserror(vm, errno ? errno : EIO, NULL);
  free(buf);
  return r;
}

static Value px_uname(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "uname", 0, 0) < 0) return VAL_ERR;
  struct utsname u;
  if (uname(&u) != 0) return vm_raise_oserror(vm, errno, NULL);
  const char *f[5] = {u.sysname, u.nodename, u.release, u.version, u.machine};
  Value t = tuple_new(5);
  for (int i = 0; i < 5; i++) as_tuple(t)->items[i] = str_from_cstr(f[i]);
  return t;
}

static Value px_cpu_count(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "cpu_count", 0, 0) < 0) return VAL_ERR;
  long n = sysconf(_SC_NPROCESSORS_ONLN);
  return n > 0 ? val_int(n) : VAL_NONE;
}

static Value px_strerror(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "strerror", 1, 1) < 0) return VAL_ERR;
  int64_t e;
  if (val_as_index(vm, a->pos[0], &e) < 0) return VAL_ERR;
  return str_from_cstr(strerror((int)e));
}

static Value px_system(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "system", 1, 1) < 0) return VAL_ERR;
  PATH(c, 0, "system")
  sigset_t none, old;  /* see posix_proc.c: the new program must not inherit a thread's blocked signals */
  sigemptyset(&none);
  thread_allow_begin(vm);
  pthread_sigmask(SIG_SETMASK, &none, &old);
  int rc = system(c);
  pthread_sigmask(SIG_SETMASK, &old, NULL);
  thread_allow_end(vm);
  PATH_DONE(c);
  return val_int(rc);
}

static Value px_exit(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_exit", 1, 1) < 0) return VAL_ERR;
  int64_t c;
  if (val_as_index(vm, a->pos[0], &c) < 0) return VAL_ERR;
  _exit((int)c);
}

static Value px_environ_items(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "environ_items", 0, 0) < 0) return VAL_ERR;
  Value out = list_new(16);
  for (char **e = environ; e && *e; e++) {
    const char *eq = strchr(*e, '=');
    if (!eq) continue;
    Value t = tuple_new(2);
    as_tuple(t)->items[0] = str_new(*e, (size_t)(eq - *e));
    as_tuple(t)->items[1] = str_from_cstr(eq + 1);
    list_append(as_list(out), t);
  }
  return out;
}

static Value px_putenv(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "putenv", 2, 2) < 0) return VAL_ERR;
  Str *k = arg_str(vm, a->pos[0], "putenv"), *v = arg_str(vm, a->pos[1], "putenv");
  if (!k || !v) return VAL_ERR;
  if (k->len == 0 || strchr(k->data, '=')) return vm_raise(vm, EXC_ValueError, "illegal environment variable name%s", "");
  return setenv(k->data, v->data, 1) == 0 ? VAL_NONE : vm_raise_oserror(vm, errno, NULL);
}

static Value px_unsetenv(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "unsetenv", 1, 1) < 0) return VAL_ERR;
  Str *k = arg_str(vm, a->pos[0], "unsetenv");
  if (!k) return VAL_ERR;
  return unsetenv(k->data) == 0 ? VAL_NONE : vm_raise_oserror(vm, errno, NULL);
}

Value mod_posix_init(VM *vm) {
  Value m = mod_create(vm, "posix");
  static const MethodDef fns[] = {
      {"stat", px_stat},     {"fstat", px_fstat},     {"listdir", px_listdir}, {"scandir", px_scandir},
      {"getcwd", px_getcwd}, {"chdir", px_chdir},     {"unlink", px_unlink},   {"rmdir", px_rmdir},
      {"rename", px_rename}, {"mkdir", px_mkdir},     {"symlink", px_symlink}, {"link", px_link},
      {"readlink", px_readlink}, {"chmod", px_chmod}, {"chown", px_chown},     {"utime", px_utime},
      {"access", px_access}, {"statvfs", px_statvfs}, {"truncate", px_truncate}, {"umask", px_umask},   {"open", px_open},
      {"close", px_close},   {"read", px_read},       {"write", px_write},     {"lseek", px_lseek},
      {"pipe", px_pipe},     {"dup", px_dup},         {"dup2", px_dup2},       {"fsync", px_fsync},
      {"isatty", px_isatty}, {"ftruncate", px_ftruncate}, {"get_terminal_size", px_get_terminal_size},
      {"getpid", px_getpid}, {"getppid", px_getppid}, {"getuid", px_getuid},   {"geteuid", px_geteuid},
      {"getgid", px_getgid}, {"getegid", px_getegid}, {"kill", px_kill},       {"urandom", px_urandom},
      {"uname", px_uname},   {"cpu_count", px_cpu_count}, {"strerror", px_strerror}, {"system", px_system},
      {"_exit", px_exit},    {"environ_items", px_environ_items}, {"putenv", px_putenv}, {"unsetenv", px_unsetenv},
  };
  for (size_t i = 0; i < sizeof fns / sizeof *fns; i++) mod_def(vm, m, fns[i].name, fns[i].fn);
  static const struct {
    const char *name;
    int64_t v;
  } consts[] = {
      {"O_RDONLY", O_RDONLY}, {"O_WRONLY", O_WRONLY}, {"O_RDWR", O_RDWR},   {"O_CREAT", O_CREAT}, {"O_EXCL", O_EXCL},
      {"O_TRUNC", O_TRUNC},   {"O_APPEND", O_APPEND}, {"O_NONBLOCK", O_NONBLOCK}, {"O_CLOEXEC", O_CLOEXEC},
      {"O_DIRECTORY", O_DIRECTORY}, {"O_NOFOLLOW", O_NOFOLLOW}, {"O_SYNC", O_SYNC},
      {"F_OK", F_OK}, {"R_OK", R_OK}, {"W_OK", W_OK}, {"X_OK", X_OK},
      {"SEEK_SET", SEEK_SET}, {"SEEK_CUR", SEEK_CUR}, {"SEEK_END", SEEK_END},
      {"WNOHANG", WNOHANG}, {"DT_UNKNOWN", 0}, {"DT_DIR", 4}, {"DT_REG", 8}, {"DT_LNK", 10},
  };
  for (size_t i = 0; i < sizeof consts / sizeof *consts; i++) mod_set(vm, m, consts[i].name, val_int(consts[i].v));
  posix_proc_init(vm, m);
  return m;
}
