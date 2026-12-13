/* cpy2 - entry point. Phase 0 stub: the interpreter core lands in phase 1 (see SPEC.md). */
#include <stdio.h>
#include <string.h>
#include "version.h"

static int usage(FILE *out) {
  fputs("usage: cpy2 [-h] [-v] [file.cpi]\n"
        "  -h, --help      show this help\n"
        "  -v, -V, --version  print the version\n", out);
  return out == stdout ? 0 : 2;
}

int main(int argc, char **argv) {
  if (argc >= 2 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) return usage(stdout);
  if (argc >= 2 && (!strcmp(argv[1], "-v") || !strcmp(argv[1], "-V") || !strcmp(argv[1], "--version"))) {
    puts("cpy2 " CPY2_VERSION);
    return 0;
  }
  if (argc >= 2) {
    fprintf(stderr, "cpy2: error: the interpreter core is not implemented yet (phase 1)\n");
    return 1;
  }
  return usage(stderr);
}
