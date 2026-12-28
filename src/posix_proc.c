/* posix_proc.c - process creation and waiting for the posix module: spawn, waitpid, poll. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "types.h"
#include "vm_internal.h"
#include "thread.h"

/* Converts a list of str into a NULL-terminated char* array (pointers into the Str objects, which the list keeps alive). */
static char **str_array(VM *vm, Value list, const char *what) {
  if (!val_is_obj(list, K_LIST)) {
    vm_raise(vm, EXC_TypeError, "%s must be a list of str", what);
    return NULL;
  }
  List *l = as_list(list);
  char **out = xcalloc((l->n + 1) * sizeof *out);
  for (size_t i = 0; i < l->n; i++) {
    if (!val_is_str(l->items[i]) || strlen(as_str(l->items[i])->data) != as_str(l->items[i])->len) {
      free(out);
      vm_raise(vm, EXC_ValueError, "embedded null byte in %s", what);
      return NULL;
    }
    out[i] = as_str(l->items[i])->data;
  }
  return out;
}

static int fd_arg(VM *vm, Value v, int *out) {
  int64_t x;
  if (val_as_index(vm, v, &x) < 0) return -1;
  *out = (int)x;
  return 0;
}

/* Child side: only async-signal-safe calls from here on. Never returns. */
static void child_exec(char **argv, char **envp, const char *cwd, const int fds[3], int errfd, int close_fds, int new_session,
                       char **path_dirs, size_t ndirs, int search) {
  int tmp[3];
  char stage = 'E';
  signal(SIGPIPE, SIG_DFL);
  if (new_session) setsid();
  for (int i = 0; i < 3; i++) {
    tmp[i] = fds[i];
    if (tmp[i] >= 0 && tmp[i] < 3) {
      tmp[i] = fcntl(tmp[i], F_DUPFD, 3);
      if (tmp[i] < 0) goto fail;
    }
  }
  for (int i = 0; i < 3; i++) {
    if (tmp[i] < 0) continue;
    if (dup2(tmp[i], i) < 0) goto fail;
  }
  for (int i = 0; i < 3; i++)
    if (tmp[i] >= 3) close(tmp[i]);
  if (close_fds) {
    long mx = sysconf(_SC_OPEN_MAX);
    if (mx < 0 || mx > 65536) mx = 65536;
    for (int fd = 3; fd < mx; fd++)
      if (fd != errfd) close(fd);
  }
  sigset_t none;  /* a thread other than the main one has signals blocked; the program must not */
  sigemptyset(&none);
  sigprocmask(SIG_SETMASK, &none, NULL);
  if (cwd && chdir(cwd) != 0) {
    stage = 'C';
    goto fail;
  }
  if (!search || strchr(argv[0], '/')) {
    execve(argv[0], argv, envp);
  } else {
    int eacces = 0;
    char buf[4096];
    for (size_t i = 0; i < ndirs; i++) {
      size_t dl = strlen(path_dirs[i]), al = strlen(argv[0]);
      if (dl + al + 2 > sizeof buf) continue;
      memcpy(buf, path_dirs[i], dl);
      buf[dl] = '/';
      memcpy(buf + dl + 1, argv[0], al + 1);
      execve(buf, argv, envp);
      if (errno == EACCES) eacces = 1;
      else if (errno != ENOENT && errno != ENOTDIR) break;
    }
    errno = eacces ? EACCES : ENOENT;
  }
fail:;
  int e = errno;
  ssize_t w = write(errfd, &stage, 1);
  w += write(errfd, &e, sizeof e);
  (void)w;
  _exit(127);
}

/* spawn(argv, env|None, cwd|None, stdin_fd, stdout_fd, stderr_fd, close_fds, new_session, search) -> pid */
static Value px_spawn(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "spawn", 9, 9) < 0) return VAL_ERR;
  signal(SIGPIPE, SIG_IGN); /* writes to a dead child must fail with EPIPE, not kill us (the child restores the default) */
  char **argv = str_array(vm, a->pos[0], "argv");
  if (!argv) return VAL_ERR;
  if (!argv[0]) {
    free(argv);
    return vm_raise(vm, EXC_ValueError, "argv must not be empty%s", "");
  }
  char **envp = NULL;
  if (!val_is_none(a->pos[1])) {
    envp = str_array(vm, a->pos[1], "env");
    if (!envp) {
      free(argv);
      return VAL_ERR;
    }
  }
  const char *cwd = NULL;
  if (!val_is_none(a->pos[2])) {
    if (!val_is_str(a->pos[2])) {
      free(argv);
      free(envp);
      return vm_raise(vm, EXC_TypeError, "cwd must be str or None%s", "");
    }
    cwd = as_str(a->pos[2])->data;
  }
  int fds[3], close_fds, new_session, search;
  for (size_t i = 0; i < 3; i++) {
    if (fd_arg(vm, a->pos[3 + i], &fds[i]) < 0) goto bad;
  }
  if (fd_arg(vm, a->pos[6], &close_fds) < 0 || fd_arg(vm, a->pos[7], &new_session) < 0 || fd_arg(vm, a->pos[8], &search) < 0) goto bad;

  /* PATH directories, split before fork so the child needs no allocation. */
  const char *pe = getenv("PATH");
  if (!pe) pe = "/usr/local/bin:/usr/bin:/bin";
  char *pcopy = strdup(pe);
  size_t nd = 1;
  for (char *c = pcopy; *c; c++)
    if (*c == ':') nd++;
  char **dirs = xcalloc((nd + 1) * sizeof *dirs);
  size_t k = 0;
  for (char *s = pcopy;; s++) {
    char *start = s;
    while (*s && *s != ':') s++;
    int last = *s == 0;
    *s = 0;
    dirs[k++] = *start ? start : (char *)".";
    if (last) break;
  }

  int ep[2];
  if (pipe(ep) != 0) {
    int e = errno;
    free(dirs);
    free(pcopy);
    free(argv);
    free(envp);
    return vm_raise_oserror(vm, e, NULL);
  }
  fcntl(ep[0], F_SETFD, FD_CLOEXEC);
  fcntl(ep[1], F_SETFD, FD_CLOEXEC);
  pid_t pid = fork();
  if (pid < 0) {
    int e = errno;
    close(ep[0]);
    close(ep[1]);
    free(dirs);
    free(pcopy);
    free(argv);
    free(envp);
    return vm_raise_oserror(vm, e, NULL);
  }
  if (pid == 0) {
    close(ep[0]);
    extern char **environ;
    child_exec(argv, envp ? envp : environ, cwd, fds, ep[1], close_fds, new_session, dirs, k, search);
  }
  close(ep[1]);
  char stage = 0;
  int err = 0;
  ssize_t n;
  do n = read(ep[0], &stage, 1);
  while (n < 0 && errno == EINTR);
  if (n == 1) {
    size_t got = 0;
    while (got < sizeof err) {
      ssize_t r = read(ep[0], (char *)&err + got, sizeof err - got);
      if (r < 0 && errno == EINTR) continue;
      if (r <= 0) break;
      got += (size_t)r;
    }
  }
  close(ep[0]);
  Value res;
  if (n == 1) {
    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    res = vm_raise_oserror(vm, err, stage == 'C' ? cwd : argv[0]);
  } else {
    res = val_int(pid);
  }
  free(dirs);
  free(pcopy);
  free(argv);
  free(envp);
  return res;
bad:
  free(argv);
  free(envp);
  return VAL_ERR;
}

/* waitpid(pid, options) -> (pid, status) */
static Value px_waitpid(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "waitpid", 2, 2) < 0) return VAL_ERR;
  int64_t pid, opt;
  if (val_as_index(vm, a->pos[0], &pid) < 0 || val_as_index(vm, a->pos[1], &opt) < 0) return VAL_ERR;
  int st = 0;
  pid_t r;
  for (;;) {
    thread_allow_begin(vm);
    r = waitpid((pid_t)pid, &st, (int)opt);
    thread_allow_end(vm);
    if (r >= 0 || errno != EINTR) break;
    if (signal_pending_flag && signal_dispatch(vm) < 0) return VAL_ERR;
  }
  if (r < 0) return vm_raise_oserror(vm, errno, NULL);
  Value t = tuple_new(2);
  as_tuple(t)->items[0] = val_int(r);
  as_tuple(t)->items[1] = val_int(st);
  return t;
}

/* waitstatus_to_exitcode(status): exit code, or -signal */
static Value px_waitstatus(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "waitstatus_to_exitcode", 1, 1) < 0) return VAL_ERR;
  int64_t st;
  if (val_as_index(vm, a->pos[0], &st) < 0) return VAL_ERR;
  int s = (int)st;
  if (WIFEXITED(s)) return val_int(WEXITSTATUS(s));
  if (WIFSIGNALED(s)) return val_int(-WTERMSIG(s));
  return vm_raise(vm, EXC_ValueError, "invalid wait status: %d", s);
}

/* poll([(fd, events), ...], timeout_ms) -> [(fd, revents), ...] for the ready descriptors */
static Value px_poll(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "poll", 2, 2) < 0) return VAL_ERR;
  if (!val_is_obj(a->pos[0], K_LIST)) return vm_raise(vm, EXC_TypeError, "poll() expects a list%s", "");
  List *l = as_list(a->pos[0]);
  int64_t to;
  if (val_as_index(vm, a->pos[1], &to) < 0) return VAL_ERR;
  struct pollfd *p = xcalloc((l->n + 1) * sizeof *p);
  for (size_t i = 0; i < l->n; i++) {
    int64_t fd, ev;
    Value it = l->items[i];
    if (!val_is_obj(it, K_TUPLE) || as_tuple(it)->n != 2) {
      free(p);
      return vm_raise(vm, EXC_TypeError, "poll() expects (fd, events) tuples%s", "");
    }
    if (val_as_index(vm, as_tuple(it)->items[0], &fd) < 0 || val_as_index(vm, as_tuple(it)->items[1], &ev) < 0) {
      free(p);
      return VAL_ERR;
    }
    p[i].fd = (int)fd;
    p[i].events = (short)ev;
  }
  int r;
  for (;;) {
    thread_allow_begin(vm);
    r = poll(p, (nfds_t)l->n, (int)to);  /* l is not used again: another thread may change it */
    thread_allow_end(vm);
    if (r >= 0 || errno != EINTR) break;
    if (signal_pending_flag && signal_dispatch(vm) < 0) {
      free(p);
      return VAL_ERR;
    }
  }
  if (r < 0) {
    int e = errno;
    free(p);
    return vm_raise_oserror(vm, e, NULL);
  }
  Value out = list_new(4);
  for (size_t i = 0; i < l->n; i++) {
    if (!p[i].revents) continue;
    Value t = tuple_new(2);
    as_tuple(t)->items[0] = val_int(p[i].fd);
    as_tuple(t)->items[1] = val_int(p[i].revents);
    list_append(as_list(out), t);
  }
  free(p);
  return out;
}

void posix_proc_init(VM *vm, Value m) {
  mod_def(vm, m, "spawn", px_spawn);
  mod_def(vm, m, "waitpid", px_waitpid);
  mod_def(vm, m, "waitstatus_to_exitcode", px_waitstatus);
  mod_def(vm, m, "poll", px_poll);
  static const struct {
    const char *name;
    int64_t v;
  } consts[] = {{"POLLIN", POLLIN}, {"POLLOUT", POLLOUT}, {"POLLERR", POLLERR}, {"POLLHUP", POLLHUP}, {"POLLNVAL", POLLNVAL}};
  for (size_t i = 0; i < sizeof consts / sizeof *consts; i++) mod_set(vm, m, consts[i].name, val_int(consts[i].v));
}
