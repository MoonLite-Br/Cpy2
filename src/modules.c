/* modules.c - the import system: native module registry, source module loader, import opcodes' runtime. */
#include <errno.h>
#include <string.h>
#include <sys/stat.h>

#include "ast.h"
#include "buf.h"
#include "types.h"
#include "thread.h"
#include "vm_internal.h"
#include "stdlib_data.h"

/* ---- helpers shared with native modules ---- */

void mod_set(VM *vm, Value mod, const char *name, Value v) {
  (void)vm;
  Value key = str_from_cstr(name);
  dict_set_str(((ModuleObj *)mod.u.o)->dict, as_str(key), v);
  val_decref(key);
  val_decref(v);
}

/* Natives of these modules take bytes-like arguments; a memoryview passed to one of them is read as bytes. */
static bool defining_bytes_module;

void mod_def(VM *vm, Value mod, const char *name, NativeFn fn) {
  Value b = builtin_new(name, fn);
  ((Builtin *)b.u.o)->bytes_args = defining_bytes_module;
  mod_set(vm, mod, name, b);
}

static Value new_module(const char *name) {
  Value n = str_from_cstr(name);
  Value m = module_new(as_str(n));
  val_decref(n);
  return m;
}

Value mod_create(VM *vm, const char *name) {
  (void)vm;
  static const char *const bytes_modules[] = {"posix", "_hashlib", "_zlib", "_socket"};
  defining_bytes_module = false;
  for (size_t i = 0; i < sizeof bytes_modules / sizeof *bytes_modules; i++) {
    if (strcmp(name, bytes_modules[i]) == 0) defining_bytes_module = true;
  }
  Value m = new_module(name);
  mod_set(vm, m, "__name__", str_from_cstr(name));
  return m;
}

/* Reads the whole file.  On failure returns NULL and sets *err to the errno (EISDIR for directories). */
char *file_read_bytes(const char *path, size_t *len, int *err) {
  FILE *f = fopen(path, "rb");
  if (!f) {
    *err = errno;
    return NULL;
  }
  size_t cap = 4096, n = 0;
  char *buf = xmalloc(cap);
  for (;;) {
    size_t got = fread(buf + n, 1, cap - n - 1, f);
    n += got;
    if (ferror(f)) {
      *err = errno ? errno : EIO;
      fclose(f);
      free(buf);
      return NULL;
    }
    if (n + 1 < cap) break;
    cap *= 2;
    buf = xrealloc(buf, cap);
  }
  fclose(f);
  buf[n] = '\0';
  *len = n;
  return buf;
}

static bool is_file(const char *path) {
  struct stat st;
  return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* ---- native module registry ---- */

typedef struct NativeModule {
  const char *name;
  Value (*init)(VM *vm);
} NativeModule;

static const NativeModule native_modules[] = {
    {"_math", mod_math_init},
    {"builtins", mod_builtins_init},
    {"sys", mod_sys_init},
    {"posix", mod_posix_init},
    {"_time", mod_time_init},
    {"_random", mod_random_init},
    {"_re", mod_re_init},
    {"_fp", mod_fp_init},
    {"_hashlib", mod_hashlib_init},
    {"_zlib", mod_zlib_init},
    {"_weakref", mod_weakref_init},
    {"_thread", mod_thread_init},
    {"_ssl", mod_ssl_init},
    {"_signal", mod_signal_init},
    {"_select", mod_select_init},
    {"_pwd", mod_pwd_init},
    {"gc", mod_gc_init},
    {"_dictparts", mod_dictparts_init},
    {"_socket", mod_socket_init},
    {"_grp", mod_grp_init},
};

static Value find_native(VM *vm, const char *name) {
  for (size_t i = 0; i < sizeof native_modules / sizeof *native_modules; i++) {
    if (strcmp(native_modules[i].name, name) == 0) return native_modules[i].init(vm);
  }
  return VAL_ERR;
}

/* ---- loading ---- */

static Value get_cstr(Dict *d, const char *key) {
  Value k = str_from_cstr(key);
  Value v = dict_get_str(d, as_str(k));
  val_decref(k);
  return v;
}

static Value module_not_found(VM *vm, const char *name, const char *extra) {
  Value r = vm_raise(vm, EXC_ModuleNotFoundError, "No module named '%s'%s", name, extra);
  return r;
}

/* Runs the source module at `path` into a fresh module registered under `full`. */
static Value exec_source(VM *vm, const char *full, const char *path, bool is_package, const char *dir) {
  size_t src_len;
  int read_err = 0;
  char *src = file_read_bytes(path, &src_len, &read_err);
  if (!src) return vm_raise(vm, EXC_ImportError, "cannot read '%s': %s", path, strerror(read_err));
  if (memchr(src, 0, src_len)) {
    free(src);
    return vm_raise(vm, EXC_SyntaxError, "source code cannot contain null bytes (%s)", path);
  }
  Arena *arena = arena_new();
  Module mod;
  ParseError perr;
  if (!parse_module(arena, src, &mod, &perr)) {
    Value r = vm_raise(vm, EXC_SyntaxError, "%s (%s, line %d)", perr.message, path, perr.line);
    arena_free(arena);
    free(src);
    return r;
  }
  CompileError cerr;
  Value code = compile_module(vm, &mod, path, &cerr);
  arena_free(arena);
  free(src);
  if (val_is_err(code)) return vm_raise(vm, EXC_SyntaxError, "%s (%s, line %d)", cerr.message, path, cerr.line);

  Value m = new_module(full);
  Dict *d = ((ModuleObj *)m.u.o)->dict;
  mod_set(vm, m, "__name__", str_from_cstr(full));
  mod_set(vm, m, "__file__", str_from_cstr(path));
  if (is_package) {
    mod_set(vm, m, "__package__", str_from_cstr(full));
    Value p = list_new(1);
    list_append(as_list(p), str_from_cstr(dir));
    mod_set(vm, m, "__path__", p);
  } else {
    const char *dot = strrchr(full, '.');
    Value pkg = dot ? str_new(full, (size_t)(dot - full)) : str_from_cstr("");
    mod_set(vm, m, "__package__", pkg);
  }
  Value key = str_from_cstr(full);
  dict_set_str(vm->modules, as_str(key), m);  /* registered first so circular imports see the partial module */
  Value r = vm_run_code(vm, as_code(code), d, d);
  val_decref(code);
  if (val_is_err(r)) {
    dict_del(vm, vm->modules, key);
    val_decref(key);
    val_decref(m);
    return VAL_ERR;
  }
  val_decref(r);
  val_decref(key);
  return m;
}

/* Looks for `leaf` in the directories of `dirs` (a list of str). */
static Value find_source(VM *vm, const char *full, const char *leaf, Value dirs) {
  for (size_t i = 0; i < as_list(dirs)->n; i++) {
    Value dv = as_list(dirs)->items[i];
    if (!val_is_str(dv)) continue;
    const char *dir = as_str(dv)->data;
    const char *sep = *dir ? "/" : "";
    char path[4096];
    snprintf(path, sizeof path, "%s%s%s/__init__.cpi", dir, sep, leaf);
    if (is_file(path)) {
      char pdir[4096];
      snprintf(pdir, sizeof pdir, "%s%s%s", dir, sep, leaf);
      return exec_source(vm, full, path, true, pdir);
    }
    snprintf(path, sizeof path, "%s%s%s.cpi", dir, sep, leaf);
    if (is_file(path)) return exec_source(vm, full, path, false, dir);
  }
  return VAL_ERR;
}

/* Load a stdlib module compiled into the binary (tools/gen_stdlib.py). */
static Value find_embedded(VM *vm, const char *full) {
  const StdlibModule *em = cpy2_stdlib_find(full);
  if (!em) return VAL_ERR;
  char vpath[256];
  snprintf(vpath, sizeof vpath, "<stdlib:%s>", full);
  Arena *arena = arena_new();
  Module mod;
  ParseError perr;
  if (!parse_module(arena, em->src, &mod, &perr)) {
    Value r = vm_raise(vm, EXC_SyntaxError, "%s (%s, line %d)", perr.message, vpath, perr.line);
    arena_free(arena);
    return r;
  }
  CompileError cerr;
  Value code = compile_module(vm, &mod, vpath, &cerr);
  arena_free(arena);
  if (val_is_err(code)) return vm_raise(vm, EXC_SyntaxError, "%s (%s, line %d)", cerr.message, vpath, cerr.line);

  Value m = new_module(full);
  Dict *d = ((ModuleObj *)m.u.o)->dict;
  mod_set(vm, m, "__name__", str_from_cstr(full));
  mod_set(vm, m, "__file__", str_from_cstr(vpath));
  if (cpy2_stdlib_is_package(full)) {
    mod_set(vm, m, "__package__", str_from_cstr(full));
    Value pth = list_new(1);
    list_append(as_list(pth), str_from_cstr("<stdlib>"));
    mod_set(vm, m, "__path__", pth);
  } else {
    const char *dot = strrchr(full, '.');
    Value pkg = dot ? str_new(full, (size_t)(dot - full)) : str_from_cstr("");
    mod_set(vm, m, "__package__", pkg);
  }
  Value key = str_from_cstr(full);
  dict_set_str(vm->modules, as_str(key), m);
  Value r = vm_run_code(vm, as_code(code), d, d);
  val_decref(code);
  if (val_is_err(r)) {
    dict_del(vm, vm->modules, key);
    val_decref(key);
    val_decref(m);
    return VAL_ERR;
  }
  val_decref(r);
  val_decref(key);
  return m;
}

/* Imports exactly the module `full` (parent already imported); returns a new reference. */
static Value load_one(VM *vm, const char *full, Value parent) {
  Value key = str_from_cstr(full);
  Value cached = dict_get_str(vm->modules, as_str(key));
  if (!val_is_err(cached)) {
    val_decref(key);
    return val_incref(cached);
  }
  val_decref(key);
  const char *leaf = strrchr(full, '.');
  leaf = leaf ? leaf + 1 : full;
  Value m = VAL_ERR;
  if (val_is_err(parent)) {
    m = find_native(vm, full);
    if (!val_is_err(m)) {
      Value k2 = str_from_cstr(full);
      dict_set_str(vm->modules, as_str(k2), m);
      val_decref(k2);
    } else {
      m = find_embedded(vm, full);
      if (val_is_err(m) && val_is_err(vm->exc))
        m = find_source(vm, full, leaf, vm->path_list);
    }
  } else {
    Value path = get_cstr(((ModuleObj *)parent.u.o)->dict, "__path__");
    if (val_is_err(path)) {
      char extra[300];
      char pname[256];
      snprintf(pname, sizeof pname, "%.*s", (int)(leaf - full - 1), full);
      snprintf(extra, sizeof extra, "; '%s' is not a package", pname);
      return module_not_found(vm, full, extra);
    }
    m = find_embedded(vm, full);
    if (val_is_err(m) && val_is_err(vm->exc))
      m = find_source(vm, full, leaf, path);
  }
  if (val_is_err(m)) {
    if (!val_is_err(vm->exc)) return VAL_ERR;
    return module_not_found(vm, full, "");
  }
  if (!val_is_err(parent)) {
    Value lk = str_from_cstr(leaf);
    dict_set_str(((ModuleObj *)parent.u.o)->dict, as_str(lk), m);
    val_decref(lk);
  }
  return m;
}

/* Imports the dotted name `full`; *top receives the first component's module. Returns the leaf (new ref). */
static Value load_dotted(VM *vm, const char *full, Value *top) {
  size_t len = strlen(full);
  Value parent = VAL_ERR;
  size_t pos = 0;
  *top = VAL_ERR;
  for (;;) {
    size_t end = pos;
    while (end < len && full[end] != '.') end++;
    char *prefix = xmalloc(end + 1);
    memcpy(prefix, full, end);
    prefix[end] = '\0';
    Value m = load_one(vm, prefix, parent);
    free(prefix);
    if (val_is_err(m)) {
      val_decref(parent);
      val_decref(*top);
      *top = VAL_ERR;
      return VAL_ERR;
    }
    if (val_is_err(*top)) *top = val_incref(m);
    val_decref(parent);
    parent = m;
    if (end >= len) return parent;
    pos = end + 1;
  }
}

/* Resolves a relative import against the importing module's package. Returns a heap string or NULL (error raised). */
static char *resolve_relative(VM *vm, const char *name, int64_t level, Dict *globals) {
  Value pkg = get_cstr(globals, "__package__");
  if (val_is_err(pkg) || !val_is_str(pkg) || as_str(pkg)->len == 0) {
    vm_raise(vm, EXC_ImportError, "attempted relative import with no known parent package");
    return NULL;
  }
  Str *p = as_str(pkg);
  size_t keep = p->len;
  for (int64_t i = 1; i < level; i++) {
    const char *dot = NULL;
    for (size_t k = keep; k-- > 0;) {
      if (p->data[k] == '.') {
        dot = p->data + k;
        break;
      }
    }
    if (!dot) {
      vm_raise(vm, EXC_ImportError, "attempted relative import beyond top-level package");
      return NULL;
    }
    keep = (size_t)(dot - p->data);
  }
  size_t nlen = name ? strlen(name) : 0;
  char *out = xmalloc(keep + nlen + 2);
  memcpy(out, p->data, keep);
  out[keep] = '\0';
  if (nlen) {
    out[keep] = '.';
    memcpy(out + keep + 1, name, nlen + 1);
  }
  return out;
}

Value import_name(VM *vm, const char *name, int64_t level, Value fromlist, Dict *globals) {
  char *abs = NULL;
  const char *full = name;
  if (level > 0) {
    abs = resolve_relative(vm, name[0] ? name : NULL, level, globals);
    if (!abs) return VAL_ERR;
    full = abs;
  }
  Value top;
  thread_import_lock(vm);  /* another thread must not see a module that is still being executed */
  Value leaf = load_dotted(vm, full, &top);
  thread_import_unlock();
  if (val_is_err(leaf)) {
    free(abs);
    return VAL_ERR;
  }
  bool want_leaf = fromlist.tag != V_NONE || level > 0;
  if (fromlist.tag != V_NONE && val_is_obj(fromlist, K_TUPLE)) {
    /* from package import submodule: make sure submodules named in the list are loaded */
    Value path = get_cstr(((ModuleObj *)leaf.u.o)->dict, "__path__");
    if (!val_is_err(path)) {
      for (size_t i = 0; i < as_tuple(fromlist)->n; i++) {
        Value item = as_tuple(fromlist)->items[i];
        if (!val_is_str(item) || strcmp(as_str(item)->data, "*") == 0) continue;
        if (!val_is_err(dict_get_str(((ModuleObj *)leaf.u.o)->dict, as_str(item)))) continue;
        char sub[1024];
        snprintf(sub, sizeof sub, "%s.%s", full, as_str(item)->data);
        Value m = load_one(vm, sub, leaf);
        if (val_is_err(m)) {
          if (!val_is_err(vm->exc) && vm_exc_matches(vm, vm->exc, val_obj(vm->exc_class[EXC_ModuleNotFoundError]))) {
            vm_clear_error(vm);  /* not a submodule: IMPORT_FROM reports the missing name */
          } else {
            val_decref(leaf);
            val_decref(top);
            free(abs);
            return VAL_ERR;
          }
        } else {
          val_decref(m);
        }
      }
    }
  }
  free(abs);
  if (want_leaf) {
    val_decref(top);
    return leaf;
  }
  val_decref(leaf);
  return top;
}

Value import_from(VM *vm, Value mod, Str *name) {
  if (val_is_obj(mod, K_MODULE)) {
    Value v = dict_get_str(((ModuleObj *)mod.u.o)->dict, name);
    if (!val_is_err(v)) return val_incref(v);
    Value hook = dict_get_cstr(((ModuleObj *)mod.u.o)->dict, "__getattr__");  /* PEP 562 */
    if (!val_is_err(hook)) {
      Value r = vm_call1(vm, hook, val_obj(name));
      if (!val_is_err(r)) return r;
      if (!val_isinstance(vm, vm->exc, vm->exc_class[EXC_AttributeError])) return VAL_ERR;
      vm_clear_error(vm);
    }
    /* a submodule that was imported without being bound as an attribute */
    char full[1024];
    snprintf(full, sizeof full, "%s.%s", ((ModuleObj *)mod.u.o)->name->data, name->data);
    Value key = str_from_cstr(full);
    Value sub = dict_get_str(vm->modules, as_str(key));
    val_decref(key);
    if (!val_is_err(sub)) return val_incref(sub);
    Value file = get_cstr(((ModuleObj *)mod.u.o)->dict, "__file__");
    return vm_raise(vm, EXC_ImportError, "cannot import name '%s' from '%s' (%s)", name->data, ((ModuleObj *)mod.u.o)->name->data,
                    val_is_str(file) ? as_str(file)->data : "unknown location");
  }
  return val_getattr(vm, mod, name);
}

int import_star(VM *vm, Value mod, Dict *into) {
  Dict *src = ((ModuleObj *)mod.u.o)->dict;
  Value all = get_cstr(src, "__all__");
  if (!val_is_err(all)) {
    Value it = val_iter(vm, all);
    if (val_is_err(it)) return -1;
    for (;;) {
      Value n = val_next(vm, it);
      if (val_is_err(n)) break;
      Value v = val_is_str(n) ? dict_get_str(src, as_str(n)) : VAL_ERR;
      if (val_is_err(v)) {
        val_decref(n);
        val_decref(it);
        vm_raise(vm, EXC_AttributeError, "module has no attribute listed in __all__");
        return -1;
      }
      dict_set_str(into, as_str(n), v);
      val_decref(n);
    }
    val_decref(it);
    return val_is_err(vm->exc) ? 0 : -1;
  }
  for (size_t i = 0; i < src->nentries; i++) {
    DictEntry *e = &src->entries[i];
    if (val_is_err(e->key) || !val_is_str(e->key)) continue;
    if (as_str(e->key)->data[0] == '_') continue;
    dict_set_str(into, as_str(e->key), e->value);
  }
  return 0;
}
