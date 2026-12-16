/* mod_os.c - the os and os.path modules (POSIX subset). */
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "buf.h"
#include "types.h"
#include "vm_internal.h"

extern char **environ;

static Str *path_arg(VM *vm, const CallArgs *a, size_t i, const char *fname) {
  if (i >= a->npos) {
    vm_raise(vm, EXC_TypeError, "%s() missing required argument 'path' (pos %zu)", fname, i + 1);
    return NULL;
  }
  Str *s = arg_str(vm, a->pos[i], fname);
  return s;
}

/* ---- os ---- */

static Value os_getenv(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "getenv", 1, 2) < 0) return VAL_ERR;
  Str *k = path_arg(vm, a, 0, "getenv");
  if (!k) return VAL_ERR;
  const char *v = getenv(k->data);
  if (v) return str_from_cstr(v);
  return a->npos == 2 ? val_incref(a->pos[1]) : VAL_NONE;
}

static Value os_getcwd(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "getcwd", 0, 0) < 0) return VAL_ERR;
  char buf[PATH_MAX];
  if (!getcwd(buf, sizeof buf)) return vm_raise_oserror(vm, errno, NULL);
  return str_from_cstr(buf);
}

static Value os_chdir(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "chdir", 1, 1) < 0) return VAL_ERR;
  Str *p = path_arg(vm, a, 0, "chdir");
  if (!p) return VAL_ERR;
  return chdir(p->data) == 0 ? VAL_NONE : vm_raise_oserror(vm, errno, p->data);
}

static Value os_remove(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "remove", 1, 1) < 0) return VAL_ERR;
  Str *p = path_arg(vm, a, 0, "remove");
  if (!p) return VAL_ERR;
  return unlink(p->data) == 0 ? VAL_NONE : vm_raise_oserror(vm, errno, p->data);
}

static Value os_rmdir(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "rmdir", 1, 1) < 0) return VAL_ERR;
  Str *p = path_arg(vm, a, 0, "rmdir");
  if (!p) return VAL_ERR;
  return rmdir(p->data) == 0 ? VAL_NONE : vm_raise_oserror(vm, errno, p->data);
}

static Value os_rename(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "rename", 2, 2) < 0) return VAL_ERR;
  Str *s = path_arg(vm, a, 0, "rename"), *d = path_arg(vm, a, 1, "rename");
  if (!s || !d) return VAL_ERR;
  return rename(s->data, d->data) == 0 ? VAL_NONE : vm_raise_oserror(vm, errno, s->data);
}

static Value os_mkdir(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "mkdir", 1, 2) < 0) return VAL_ERR;
  Str *p = path_arg(vm, a, 0, "mkdir");
  if (!p) return VAL_ERR;
  int64_t mode = 0777;
  if (a->npos == 2 && val_as_index(vm, a->pos[1], &mode) < 0) return VAL_ERR;
  return mkdir(p->data, (mode_t)mode) == 0 ? VAL_NONE : vm_raise_oserror(vm, errno, p->data);
}

static bool is_dir(const char *p) {
  struct stat st;
  return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static Value os_makedirs(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "makedirs", 1, 3) < 0) return VAL_ERR;
  Str *p = path_arg(vm, a, 0, "makedirs");
  if (!p) return VAL_ERR;
  Value ev = args_get(a, 2, "exist_ok");
  bool exist_ok = !val_is_err(ev) && val_truthy(vm, ev) > 0;
  int64_t mode = 0777;
  if (a->npos >= 2 && val_as_index(vm, a->pos[1], &mode) < 0) return VAL_ERR;
  char *tmp = xmalloc(p->len + 1);
  memcpy(tmp, p->data, p->len + 1);
  for (size_t i = 1; i <= p->len; i++) {
    if (tmp[i] != '/' && tmp[i] != '\0') continue;
    char saved = tmp[i];
    tmp[i] = '\0';
    bool last = saved == '\0';
    if (mkdir(tmp, (mode_t)mode) != 0) {
      int err = errno;
      if (!(err == EEXIST && is_dir(tmp) && (!last || exist_ok))) {
        free(tmp);
        return vm_raise_oserror(vm, err, p->data);
      }
    }
    tmp[i] = saved;
  }
  free(tmp);
  return VAL_NONE;
}

static int cmp_names(const void *x, const void *y) { return strcmp(*(char *const *)x, *(char *const *)y); }

static Value os_listdir(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "listdir", 0, 1) < 0) return VAL_ERR;
  const char *path = ".";
  if (a->npos == 1) {
    Str *p = path_arg(vm, a, 0, "listdir");
    if (!p) return VAL_ERR;
    path = p->data;
  }
  DIR *d = opendir(path);
  if (!d) return vm_raise_oserror(vm, errno, path);
  size_t n = 0, cap = 16;
  char **names = xmalloc(cap * sizeof *names);
  struct dirent *e;
  while ((e = readdir(d)) != NULL) {
    if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
    if (n == cap) {
      cap *= 2;
      names = xrealloc(names, cap * sizeof *names);
    }
    names[n++] = strdup(e->d_name);
  }
  closedir(d);
  /* CPython returns directory order; sorting keeps results reproducible across file systems */
  qsort(names, n, sizeof *names, cmp_names);
  Value out = list_new(n);
  for (size_t i = 0; i < n; i++) {
    list_append(as_list(out), str_from_cstr(names[i]));
    free(names[i]);
  }
  free(names);
  return out;
}

static Value os_getpid(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "getpid", 0, 0) < 0) return VAL_ERR;
  return val_int(getpid());
}

/* ---- os.path ---- */

static Value p_join(VM *vm, const CallArgs *a) {
  if (a->npos < 1) return vm_raise(vm, EXC_TypeError, "join() missing 1 required positional argument: 'a'%s", "");
  Buf b = {0};
  for (size_t i = 0; i < a->npos; i++) {
    Str *s = arg_str(vm, a->pos[i], "join");
    if (!s) {
      buf_free(&b);
      return VAL_ERR;
    }
    if (s->len && s->data[0] == '/') b.len = 0;
    else if (b.len && b.p[b.len - 1] != '/') buf_putc(&b, '/');
    buf_add(&b, s->data, s->len);
  }
  return buf_to_str(&b);
}

static bool stat_path(VM *vm, const CallArgs *a, const char *fname, struct stat *st, Value *err, bool follow) {
  *err = VAL_NONE;
  if (args_count(vm, a, fname, 1, 1) < 0) {
    *err = VAL_ERR;
    return false;
  }
  Str *p = path_arg(vm, a, 0, fname);
  if (!p) {
    *err = VAL_ERR;
    return false;
  }
  return (follow ? stat(p->data, st) : lstat(p->data, st)) == 0;
}

static Value p_exists(VM *vm, const CallArgs *a) {
  struct stat st;
  Value err;
  bool ok = stat_path(vm, a, "exists", &st, &err, true);
  return val_is_err(err) ? err : val_bool(ok);
}
static Value p_isfile(VM *vm, const CallArgs *a) {
  struct stat st;
  Value err;
  bool ok = stat_path(vm, a, "isfile", &st, &err, true);
  return val_is_err(err) ? err : val_bool(ok && S_ISREG(st.st_mode));
}
static Value p_isdir(VM *vm, const CallArgs *a) {
  struct stat st;
  Value err;
  bool ok = stat_path(vm, a, "isdir", &st, &err, true);
  return val_is_err(err) ? err : val_bool(ok && S_ISDIR(st.st_mode));
}
static Value p_islink(VM *vm, const CallArgs *a) {
  struct stat st;
  Value err;
  bool ok = stat_path(vm, a, "islink", &st, &err, false);
  return val_is_err(err) ? err : val_bool(ok && S_ISLNK(st.st_mode));
}
static Value p_getsize(VM *vm, const CallArgs *a) {
  struct stat st;
  Value err;
  if (!stat_path(vm, a, "getsize", &st, &err, true)) return val_is_err(err) ? err : vm_raise_oserror(vm, errno, as_str(a->pos[0])->data);
  return val_int((int64_t)st.st_size);
}

/* Index just after the last '/', i.e. where the basename starts. */
static size_t base_start(const Str *s) {
  size_t i = s->len;
  while (i > 0 && s->data[i - 1] != '/') i--;
  return i;
}

static Value p_basename(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "basename", 1, 1) < 0) return VAL_ERR;
  Str *s = path_arg(vm, a, 0, "basename");
  if (!s) return VAL_ERR;
  size_t i = base_start(s);
  return str_new(s->data + i, s->len - i);
}

static Value p_dirname(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "dirname", 1, 1) < 0) return VAL_ERR;
  Str *s = path_arg(vm, a, 0, "dirname");
  if (!s) return VAL_ERR;
  size_t i = base_start(s), end = i;
  while (end > 1 && s->data[end - 1] == '/') end--;
  return str_new(s->data, end);
}

static Value p_split(VM *vm, const CallArgs *a) {
  Value d = p_dirname(vm, a);
  if (val_is_err(d)) return d;
  Value b = p_basename(vm, a);
  if (val_is_err(b)) {
    val_decref(d);
    return b;
  }
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = d;
  as_tuple(t)->items[1] = b;
  return t;
}

static Value p_splitext(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "splitext", 1, 1) < 0) return VAL_ERR;
  Str *s = path_arg(vm, a, 0, "splitext");
  if (!s) return VAL_ERR;
  size_t bs = base_start(s), dot = s->len;
  for (size_t i = s->len; i > bs; i--) {
    if (s->data[i - 1] == '.') {
      dot = i - 1;
      break;
    }
  }
  /* leading dots belong to the name (".bashrc" has no extension) */
  size_t lead = bs;
  while (lead < s->len && s->data[lead] == '.') lead++;
  if (dot < lead) dot = s->len;
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = str_new(s->data, dot);
  as_tuple(t)->items[1] = str_new(s->data + dot, s->len - dot);
  return t;
}

static Value p_isabs(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "isabs", 1, 1) < 0) return VAL_ERR;
  Str *s = path_arg(vm, a, 0, "isabs");
  return s ? val_bool(s->len && s->data[0] == '/') : VAL_ERR;
}

static Value normalize(const char *path) {
  size_t n = strlen(path);
  bool abs = n && path[0] == '/';
  char **parts = xmalloc((n / 2 + 2) * sizeof *parts);
  size_t np = 0;
  char *copy = strdup(path);
  char *save = NULL;
  for (char *tok = strtok_r(copy, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
    if (strcmp(tok, ".") == 0 || !*tok) continue;
    if (strcmp(tok, "..") == 0) {
      if (np && strcmp(parts[np - 1], "..") != 0) {
        np--;
        continue;
      }
      if (abs) continue;
    }
    parts[np++] = tok;
  }
  Buf b = {0};
  if (abs) buf_putc(&b, '/');
  for (size_t i = 0; i < np; i++) {
    if (i) buf_putc(&b, '/');
    buf_cstr(&b, parts[i]);
  }
  if (!b.len) buf_putc(&b, '.');
  free(parts);
  free(copy);
  return buf_to_str(&b);
}

static Value p_normpath(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "normpath", 1, 1) < 0) return VAL_ERR;
  Str *s = path_arg(vm, a, 0, "normpath");
  return s ? normalize(s->data) : VAL_ERR;
}

static Value p_abspath(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "abspath", 1, 1) < 0) return VAL_ERR;
  Str *s = path_arg(vm, a, 0, "abspath");
  if (!s) return VAL_ERR;
  if (s->data[0] == '/') return normalize(s->data);
  char cwd[PATH_MAX];
  if (!getcwd(cwd, sizeof cwd)) return vm_raise_oserror(vm, errno, NULL);
  Buf b = {0};
  buf_cstr(&b, cwd);
  buf_putc(&b, '/');
  buf_cstr(&b, s->data);
  Value joined = buf_to_str(&b);
  Value r = normalize(as_str(joined)->data);
  val_decref(joined);
  return r;
}

static Value p_expanduser(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "expanduser", 1, 1) < 0) return VAL_ERR;
  Str *s = path_arg(vm, a, 0, "expanduser");
  if (!s) return VAL_ERR;
  if (s->len == 0 || s->data[0] != '~' || (s->len > 1 && s->data[1] != '/')) return val_incref(val_obj(s));
  const char *home = getenv("HOME");
  if (!home) return val_incref(val_obj(s));
  Buf b = {0};
  buf_cstr(&b, home);
  buf_cstr(&b, s->data + 1);
  return buf_to_str(&b);
}

Value mod_os_init(VM *vm) {
  Value m = mod_create(vm, "os");
  static const MethodDef fns[] = {
      {"getenv", os_getenv}, {"getcwd", os_getcwd}, {"chdir", os_chdir},   {"remove", os_remove}, {"unlink", os_remove},
      {"rmdir", os_rmdir},   {"rename", os_rename}, {"mkdir", os_mkdir},   {"makedirs", os_makedirs},
      {"listdir", os_listdir}, {"getpid", os_getpid},
  };
  for (size_t i = 0; i < sizeof fns / sizeof *fns; i++) mod_def(vm, m, fns[i].name, fns[i].fn);
  mod_set(vm, m, "name", str_from_cstr("posix"));
  mod_set(vm, m, "sep", str_from_cstr("/"));
  mod_set(vm, m, "linesep", str_from_cstr("\n"));
  mod_set(vm, m, "curdir", str_from_cstr("."));
  mod_set(vm, m, "pardir", str_from_cstr(".."));

  Value env = dict_new();
  for (char **e = environ; e && *e; e++) {
    const char *eq = strchr(*e, '=');
    if (!eq) continue;
    Value k = str_new(*e, (size_t)(eq - *e)), v = str_from_cstr(eq + 1);
    dict_set_str(as_dict(env), as_str(k), v);
    val_decref(k);
    val_decref(v);
  }
  mod_set(vm, m, "environ", env);

  Value p = mod_create(vm, "os.path");
  static const MethodDef pfns[] = {
      {"join", p_join},       {"exists", p_exists},   {"isfile", p_isfile},   {"isdir", p_isdir},     {"islink", p_islink},
      {"getsize", p_getsize}, {"basename", p_basename}, {"dirname", p_dirname}, {"split", p_split},   {"splitext", p_splitext},
      {"isabs", p_isabs},     {"normpath", p_normpath}, {"abspath", p_abspath}, {"expanduser", p_expanduser},
  };
  for (size_t i = 0; i < sizeof pfns / sizeof *pfns; i++) mod_def(vm, p, pfns[i].name, pfns[i].fn);
  mod_set(vm, p, "sep", str_from_cstr("/"));
  Value key = str_from_cstr("os.path");
  dict_set_str(vm->modules, as_str(key), p);
  val_decref(key);
  mod_set(vm, m, "path", p);
  return m;
}
