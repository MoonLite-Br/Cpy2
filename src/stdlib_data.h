#ifndef CPY2_STDLIB_DATA_H
#define CPY2_STDLIB_DATA_H
typedef struct { const char *name; const char *src; } StdlibModule;
const StdlibModule *cpy2_stdlib_find(const char *name);
int cpy2_stdlib_is_package(const char *name);
#endif
