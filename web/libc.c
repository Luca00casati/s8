/* web/libc.c - a freestanding C library for the WebAssembly player: string
 * functions, an arena allocator (reset for every file opened), snprintf
 * (%s %c %d %u %x %X with width, zero padding and precision), no files. */
#include <stdint.h>
#include "libc/string.h"
#include "libc/stdlib.h"
#include "libc/stdio.h"

void *memcpy(void *d, const void *s, size_t n) {
    unsigned char *a = d; const unsigned char *b = s;
    while (n--) *a++ = *b++;
    return d;
}
void *memmove(void *d, const void *s, size_t n) {
    unsigned char *a = d; const unsigned char *b = s;
    if (a < b) while (n--) *a++ = *b++;
    else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
void *memset(void *d, int c, size_t n) {
    unsigned char *a = d;
    while (n--) *a++ = (unsigned char)c;
    return d;
}
int memcmp(const void *x, const void *y, size_t n) {
    const unsigned char *a = x, *b = y;
    for (; n; n--, a++, b++) if (*a != *b) return *a - *b;
    return 0;
}
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}
int strncmp(const char *a, const char *b, size_t n) {
    for (; n; n--, a++, b++) { if (*a != *b) return (unsigned char)*a - (unsigned char)*b; if (!*a) return 0; }
    return 0;
}
char *strchr(const char *s, int c) {
    for (;; s++) { if (*s == (char)c) return (char *)s; if (!*s) return NULL; }
}
char *strrchr(const char *s, int c) {
    const char *r = NULL;
    for (;; s++) { if (*s == (char)c) r = s; if (!*s) return (char *)r; }
}
char *strstr(const char *h, const char *n) {
    size_t k = strlen(n);
    for (; *h; h++) if (!strncmp(h, n, k)) return (char *)h;
    return k ? NULL : (char *)h;
}
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) {} return r; }
char *strcat(char *d, const char *s) { strcpy(d + strlen(d), s); return d; }
int abs(int x) { return x < 0 ? -x : x; }

long strtol(const char *s, char **end, int base) {
    const char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    int neg = 0;
    if (*p == '-' || *p == '+') neg = *p++ == '-';
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { p += 2; base = 16; }
    if (base == 0) base = 10;
    long v = 0;
    const char *start = p;
    for (;; p++) {
        int d = *p >= '0' && *p <= '9' ? *p - '0' : *p >= 'a' && *p <= 'z' ? *p - 'a' + 10 :
                *p >= 'A' && *p <= 'Z' ? *p - 'A' + 10 : 99;
        if (d >= base) break;
        v = v * base + d;
    }
    if (end) *end = (char *)(p == start ? s : p);
    return neg ? -v : v;
}
/* shell sort: short lists only */
void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *)) {
    char *b = base;
    for (size_t gap = n / 2; gap; gap /= 2)
        for (size_t i = gap; i < n; i++)
            for (size_t j = i; j >= gap && cmp(b + (j - gap) * size, b + j * size) > 0; j -= gap)
                for (size_t k = 0; k < size; k++) {
                    char t = b[(j - gap) * size + k];
                    b[(j - gap) * size + k] = b[j * size + k]; b[j * size + k] = t;
                }
}
int atoi(const char *s) { return (int)strtol(s, NULL, 10); }

/* ---- arena: blocks carry their size (for realloc); free does nothing ---- */
extern unsigned char __heap_base;
static size_t heap_top;

void s8w_heap_reset(void) { heap_top = (size_t)&__heap_base; }

void *malloc(size_t n) {
    if (!heap_top) s8w_heap_reset();
    size_t at = (heap_top + 15) & ~(size_t)15;
    size_t end = at + 16 + n;
    size_t have = __builtin_wasm_memory_size(0) * 65536;
    if (end > have) {
        size_t pages = (end - have + 65535) / 65536;
        if (__builtin_wasm_memory_grow(0, pages) == (size_t)-1) return NULL;
    }
    *(size_t *)at = n;
    heap_top = end;
    return (void *)(at + 16);
}
void *calloc(size_t n, size_t size) {
    void *p = malloc(n * size);
    if (p) memset(p, 0, n * size);
    return p;
}
void free(void *p) { (void)p; }
void *realloc(void *p, size_t n) {
    if (!p) return malloc(n);
    size_t old = *(size_t *)((char *)p - 16);
    if ((size_t)p + old == heap_top) {                /* the last block: grow in place */
        heap_top = (size_t)p - 16;                    /* back to its header */
        void *q = malloc(n);                          /* same address, contents kept */
        if (!q) heap_top = (size_t)p + old;
        return q;
    }
    void *q = malloc(n);
    if (q) memcpy(q, p, old < n ? old : n);
    return q;
}

/* ---- snprintf ---- */
static void emit(char *buf, size_t size, size_t *n, char c) { if (*n + 1 < size) buf[*n] = c; (*n)++; }

int vsnprintf(char *buf, size_t size, const char *f, va_list ap) {
    size_t n = 0;
    for (; *f; f++) {
        if (*f != '%') { emit(buf, size, &n, *f); continue; }
        f++;
        int zero = 0, width = 0, prec = -1, lng = 0;
        if (*f == '-') f++;                           /* left-justify: not used */
        if (*f == '0') { zero = 1; f++; }
        while (*f >= '0' && *f <= '9') width = width * 10 + *f++ - '0';
        if (*f == '.') {
            f++;
            if (*f == '*') { prec = va_arg(ap, int); f++; }
            else { prec = 0; while (*f >= '0' && *f <= '9') prec = prec * 10 + *f++ - '0'; }
        }
        while (*f == 'l' || *f == 'z') { lng = 1; f++; }
        char tmp[24];
        const char *s = tmp;
        int len = 0;
        switch (*f) {
        case 's': s = va_arg(ap, const char *); if (!s) s = "(null)";
                  while (s[len] && (prec < 0 || len < prec)) len++; break;
        case 'c': tmp[0] = (char)va_arg(ap, int); len = 1; break;
        case 'd': case 'u': case 'x': case 'X': {
            unsigned long v; int neg = 0;
            if (*f == 'd') { long x = lng ? va_arg(ap, long) : va_arg(ap, int); neg = x < 0; v = neg ? (unsigned long)-x : (unsigned long)x; }
            else v = lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned);
            int b = *f == 'x' || *f == 'X' ? 16 : 10;
            const char *dig = *f == 'x' ? "0123456789abcdef" : "0123456789ABCDEF";
            char r[24]; int k = 0;
            do { r[k++] = dig[v % (unsigned)b]; v /= (unsigned)b; } while (v);
            if (neg) tmp[len++] = '-';
            while (k) tmp[len++] = r[--k];
            break;
        }
        case '%': tmp[0] = '%'; len = 1; break;
        default: tmp[0] = '?'; len = 1; break;
        }
        for (int i = len; i < width; i++) emit(buf, size, &n, zero ? '0' : ' ');
        for (int i = 0; i < len; i++) emit(buf, size, &n, s[i]);
    }
    if (size) buf[n < size ? n : size - 1] = 0;
    return (int)n;
}
int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return r;
}

/* ---- no files ---- */
FILE *fopen(const char *path, const char *mode) { (void)path; (void)mode; return NULL; }
int fclose(FILE *f) { (void)f; return 0; }
size_t fread(void *p, size_t s, size_t n, FILE *f) { (void)p; (void)s; (void)n; (void)f; return 0; }
size_t fwrite(const void *p, size_t s, size_t n, FILE *f) { (void)p; (void)s; (void)n; (void)f; return 0; }
int fseek(FILE *f, long o, int w) { (void)f; (void)o; (void)w; return -1; }
long ftell(FILE *f) { (void)f; return -1; }
int ferror(FILE *f) { (void)f; return 1; }
int rename(const char *from, const char *to) { (void)from; (void)to; return -1; }
int remove(const char *path) { (void)path; return -1; }
int fputc(int c, FILE *f) { (void)c; (void)f; return EOF; }
int fputs(const char *s, FILE *f) { (void)s; (void)f; return EOF; }
int fprintf(FILE *f, const char *fmt, ...) { (void)f; (void)fmt; return 0; }
