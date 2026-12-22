/* mod_pwd.c - _pwd and _grp: the user and group databases for lib/pwd.cpi and lib/grp.cpi.
 * Lookups return plain tuples (None when absent); the Python wrappers build the named tuples and the KeyErrors. */
#define _XOPEN_SOURCE 700 /* setpwent/getpwent/getgrent are XSI */
#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "types.h"
#include "vm_internal.h"

static Value pw_tuple(const struct passwd *p) {
  Value t = tuple_new(7);
  Tuple *tp = as_tuple(t);
  tp->items[0] = str_from_cstr(p->pw_name);
  tp->items[1] = str_from_cstr(p->pw_passwd ? p->pw_passwd : "");
  tp->items[2] = val_int((int64_t)p->pw_uid);
  tp->items[3] = val_int((int64_t)p->pw_gid);
#ifdef __ANDROID__
  tp->items[4] = str_from_cstr("");
#else
  tp->items[4] = str_from_cstr(p->pw_gecos ? p->pw_gecos : "");
#endif
  tp->items[5] = str_from_cstr(p->pw_dir ? p->pw_dir : "");
  tp->items[6] = str_from_cstr(p->pw_shell ? p->pw_shell : "");
  return t;
}

static Value gr_tuple(const struct group *g) {
  Value t = tuple_new(4);
  Tuple *tp = as_tuple(t);
  tp->items[0] = str_from_cstr(g->gr_name);
  tp->items[1] = str_from_cstr(g->gr_passwd ? g->gr_passwd : "");
  tp->items[2] = val_int((int64_t)g->gr_gid);
  Value members = list_new(0);
  for (char **m = g->gr_mem; m && *m; m++) list_append(as_list(members), str_from_cstr(*m));
  tp->items[3] = members;
  return t;
}

static Value pw_getpwnam(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_getpwnam", 1, 1) < 0) return VAL_ERR;
  if (!val_is_obj(a->pos[0], K_STR)) return vm_raise(vm, EXC_TypeError, "getpwnam() argument must be str, not %s", val_type_name(vm, a->pos[0]));
  const char *name = as_str(a->pos[0])->data;
  if (strlen(name) != as_str(a->pos[0])->len) return vm_raise(vm, EXC_ValueError, "embedded null character%s", "");
  errno = 0;
  const struct passwd *p = getpwnam(name);
  return p ? pw_tuple(p) : VAL_NONE;
}

static Value pw_getpwuid(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_getpwuid", 1, 1) < 0) return VAL_ERR;
  int64_t uid;
  if (val_as_index(vm, a->pos[0], &uid) < 0) return VAL_ERR;
  if (uid < 0 || uid > 0xffffffffLL) return VAL_NONE;
  const struct passwd *p = getpwuid((uid_t)uid);
  return p ? pw_tuple(p) : VAL_NONE;
}

static Value pw_getpwall(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_getpwall", 0, 0) < 0) return VAL_ERR;
  Value out = list_new(0);
#ifdef __ANDROID__
  /* bionic has no getpwent(): probe the uid space instead (names come from the system and the app's own entry). */
  for (uid_t uid = 0; uid <= 65535; uid++) {
    const struct passwd *p = getpwuid(uid);
    if (p) list_append(as_list(out), pw_tuple(p));
  }
  if (getuid() > 65535) {
    const struct passwd *p = getpwuid(getuid());
    if (p) list_append(as_list(out), pw_tuple(p));
  }
#else
  setpwent();
  const struct passwd *p;
  while ((p = getpwent()) != NULL) list_append(as_list(out), pw_tuple(p));
  endpwent();
#endif
  return out;
}

static Value gr_getgrnam(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_getgrnam", 1, 1) < 0) return VAL_ERR;
  if (!val_is_obj(a->pos[0], K_STR)) return vm_raise(vm, EXC_TypeError, "getgrnam() argument must be str, not %s", val_type_name(vm, a->pos[0]));
  const char *name = as_str(a->pos[0])->data;
  if (strlen(name) != as_str(a->pos[0])->len) return vm_raise(vm, EXC_ValueError, "embedded null character%s", "");
  const struct group *g = getgrnam(name);
  return g ? gr_tuple(g) : VAL_NONE;
}

static Value gr_getgrgid(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_getgrgid", 1, 1) < 0) return VAL_ERR;
  int64_t gid;
  if (val_as_index(vm, a->pos[0], &gid) < 0) return VAL_ERR;
  if (gid < 0 || gid > 0xffffffffLL) return VAL_NONE;
  const struct group *g = getgrgid((gid_t)gid);
  return g ? gr_tuple(g) : VAL_NONE;
}

static Value gr_getgrall(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "_getgrall", 0, 0) < 0) return VAL_ERR;
  Value out = list_new(0);
#ifdef __ANDROID__
  /* bionic has no getgrent(): probe gids (same approach as getpwall). */
  for (gid_t gid = 0; gid <= 65535; gid++) {
    const struct group *g = getgrgid(gid);
    if (g) list_append(as_list(out), gr_tuple(g));
  }
  if (getgid() > 65535) {
    const struct group *g = getgrgid(getgid());
    if (g) list_append(as_list(out), gr_tuple(g));
  }
#else
  setgrent();
  const struct group *g;
  while ((g = getgrent()) != NULL) list_append(as_list(out), gr_tuple(g));
  endgrent();
#endif
  return out;
}

Value mod_pwd_init(VM *vm) {
  Value m = mod_create(vm, "_pwd");
  mod_def(vm, m, "_getpwnam", pw_getpwnam);
  mod_def(vm, m, "_getpwuid", pw_getpwuid);
  mod_def(vm, m, "_getpwall", pw_getpwall);
  return m;
}

Value mod_grp_init(VM *vm) {
  Value m = mod_create(vm, "_grp");
  mod_def(vm, m, "_getgrnam", gr_getgrnam);
  mod_def(vm, m, "_getgrgid", gr_getgrgid);
  mod_def(vm, m, "_getgrall", gr_getgrall);
  return m;
}
