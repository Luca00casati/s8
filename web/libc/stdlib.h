#ifndef S8W_STDLIB_H
#define S8W_STDLIB_H
#include <stddef.h>
void *malloc(size_t n);
void *calloc(size_t n, size_t size);
void *realloc(void *p, size_t n);
void  free(void *p);
long  strtol(const char *s, char **end, int base);
int   atoi(const char *s);
int   abs(int x);
void  qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));
#endif
