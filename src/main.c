/* cpy2 - command line entry point. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <string.h>

#include "ast.h"
#include "version.h"
#include "vm.h"
#include "thread.h"
#include <unistd.h>

static int usage(FILE *out) {
  fputs("usage: cpy2 [options] [file.cpi [args...]]\n"
        "       cpy2 [options] -c CODE [args...]\n"
        "  -h, --help         show this help\n"
        "  -v, -V, --version  print the version\n"
        "  -c CODE            run CODE as the program\n"
        "  --dump-ast FILE    print the syntax tree of FILE\n"
        "  --                 end of options\n"
        "exit status: 0 ok, 1 uncaught exception, 2 command line or file error, 3 syntax error,\n"
        "             130 interrupted; SystemExit uses its own code\n", out);
  return out == stdout ? EXIT_OK : EXIT_USAGE;
}

static int usage_error(const char *fmt, const char *arg) {
  fputs("cpy2: ", stderr);
  fprintf(stderr, fmt, arg);
  fputs("\nTry 'cpy2 --help'.\n", stderr);
  return EXIT_USAGE;
}

/* Reads a program file; on failure prints why (missing, permission, directory...) and returns NULL. */
static char *read_program(const char *path, size_t *len) {
  int err = 0;
  char *src = file_read_bytes(path, len, &err);
  if (!src) fprintf(stderr, "cpy2: cannot read '%s': %s\n", path, err == EISDIR ? "is a directory" : strerror(err));
  return src;
}

/* Line number (1-based) of the first NUL byte, for the error message. */
static int nul_line(const char *src, size_t pos) {
  int line = 1;
  for (size_t i = 0; i < pos; i++)
    if (src[i] == '\n') line++;
  return line;
}

static bool reject_nul(const char *src, size_t len, const char *name) {
  const char *nul = memchr(src, 0, len);
  if (!nul) return false;
  fprintf(stderr, "  File \"%s\", line %d\nSyntaxError: source code cannot contain null bytes\n", name, nul_line(src, (size_t)(nul - src)));
  return true;
}

/* cpy2 --dump-ast FILE: parse FILE and print its tree; errors go to stderr as FILE:LINE:COL: KIND: message. */
static int dump_ast_file(const char *path) {
  size_t len;
  char *src = read_program(path, &len);
  if (!src) return EXIT_USAGE;
  if (reject_nul(src, len, path)) {
    free(src);
    return EXIT_SYNTAX;
  }
  Arena *arena = arena_new();
  Module m;
  ParseError err;
  bool ok = parse_module(arena, src, &m, &err);
  if (ok) ast_dump(&m, stdout);
  else fprintf(stderr, "%s:%d:%d: %s: %s\n", path, err.line, err.col + 1, err.kind, err.message);
  arena_free(arena);
  free(src);
  return ok ? EXIT_OK : EXIT_SYNTAX;
}

static int run(char *src, const char *name, int argc, char **argv) {
  VM *vm = vm_new();
  vm_set_argv(vm, argc, argv);
  signal_install_default(vm);
  int rc = vm_run_source(vm, src, name);
  fflush(stdout);
  if (thread_running_count() > 0) {  /* daemon threads are still inside the interpreter: leave without tearing it down */
    io_flush_idle();  /* not fflush(NULL): that waits for a stream a daemon is blocked reading */
    _exit(rc);
  }
  bool interrupted = vm->interrupted;
  vm_free(vm);
  free(src);
  if (interrupted) {  /* die of SIGINT, so that a shell script running us stops too */
    fflush(stdout);
    signal(SIGINT, SIG_DFL);
    raise(SIGINT);
  }
  return rc;
}

int main(int argc, char **argv) {
  int i = 1;
  const char *code = NULL;
  for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
    const char *a = argv[i];
    if (!strcmp(a, "--")) {
      i++;
      break;
    }
    if (!strcmp(a, "-h") || !strcmp(a, "--help")) return usage(stdout);
    if (!strcmp(a, "-v") || !strcmp(a, "-V") || !strcmp(a, "--version")) {
      puts("cpy2 " CPY2_VERSION);
      return EXIT_OK;
    }
    if (!strcmp(a, "--dump-ast")) {
      if (i + 2 != argc) return usage_error("--dump-ast needs exactly one file%s", "");
      return dump_ast_file(argv[i + 1]);
    }
    if (!strcmp(a, "-c")) {
      if (i + 1 >= argc) return usage_error("option -c needs an argument%s", "");
      code = argv[++i];
      i++;
      break;
    }
    return usage_error("unknown option '%s'", a);
  }
  if (code) {
    char **args = argv + i - 1;
    args[0] = (char *)"-c";
    return run(strdup(code), "<string>", argc - i + 1, args);
  }
  if (i >= argc) return usage(stderr);
  size_t len;
  char *src = read_program(argv[i], &len);
  if (!src) return EXIT_USAGE;
  if (reject_nul(src, len, argv[i])) {
    free(src);
    return EXIT_SYNTAX;
  }
  return run(src, argv[i], argc - i, argv + i);
}
