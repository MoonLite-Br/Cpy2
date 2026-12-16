/* cpy2 - entry point. Phase 0 stub: the interpreter core lands in phase 1 (see SPEC.md). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ast.h"
#include "version.h"
#include "vm.h"

static int usage(FILE *out) {
  fputs("usage: cpy2 [-h] [-v] [file.cpi]\n"
        "  -h, --help      show this help\n"
        "  -v, -V, --version  print the version\n"
        "  --dump-ast FILE print the syntax tree of FILE\n", out);
  return out == stdout ? 0 : 2;
}

/* cpy2 --dump-ast FILE: parse FILE and print its tree; errors go to stderr as FILE:LINE:COL: KIND: message. */
static int dump_ast_file(const char *path) {
  char *src = file_read_all(path);
  if (!src) {
    fprintf(stderr, "cpy2: cannot read %s\n", path);
    return 1;
  }
  Arena *arena = arena_new();
  Module m;
  ParseError err;
  bool ok = parse_module(arena, src, &m, &err);
  if (ok) ast_dump(&m, stdout);
  else fprintf(stderr, "%s:%d:%d: %s: %s\n", path, err.line, err.col + 1, err.kind, err.message);
  arena_free(arena);
  free(src);
  return ok ? 0 : 1;
}

int main(int argc, char **argv) {
  if (argc == 3 && !strcmp(argv[1], "--dump-ast")) return dump_ast_file(argv[2]);
  if (argc >= 2 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) return usage(stdout);
  if (argc >= 2 && (!strcmp(argv[1], "-v") || !strcmp(argv[1], "-V") || !strcmp(argv[1], "--version"))) {
    puts("cpy2 " CPY2_VERSION);
    return 0;
  }
  if (argc >= 2) {
    char *src = file_read_all(argv[1]);
    if (!src) {
      fprintf(stderr, "cpy2: cannot read %s\n", argv[1]);
      return 1;
    }
    VM *vm = vm_new();
    vm_set_argv(vm, argc - 1, argv + 1);
    int rc = vm_run_source(vm, src, argv[1]);
    fflush(stdout);
    vm_free(vm);
    free(src);
    return rc;
  }
  return usage(stderr);
}
