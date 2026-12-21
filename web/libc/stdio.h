#ifndef S8W_STDIO_H
#define S8W_STDIO_H
#include <stddef.h>
#include <stdarg.h>
/* no files in the browser: the player gets bytes from JavaScript */
typedef struct FILE FILE;
#define EOF (-1)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
FILE  *fopen(const char *path, const char *mode);
int    fclose(FILE *f);
size_t fread(void *p, size_t size, size_t n, FILE *f);
size_t fwrite(const void *p, size_t size, size_t n, FILE *f);
int    fseek(FILE *f, long off, int whence);
long   ftell(FILE *f);
int    ferror(FILE *f);
int    rename(const char *from, const char *to);
int    remove(const char *path);
int    fputc(int c, FILE *f);
int    fputs(const char *s, FILE *f);
int    fprintf(FILE *f, const char *fmt, ...);
int    snprintf(char *buf, size_t size, const char *fmt, ...);
int    vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
#endif
