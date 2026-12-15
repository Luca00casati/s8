/* msvc.h - the few POSIX things the programs use, for Microsoft's compiler. */
#ifndef S8_MSVC_H
#define S8_MSVC_H
#include <direct.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define strcasecmp _stricmp
#define isatty _isatty
#define fileno _fileno
#define mkdir  _mkdir
#ifndef S_ISDIR
#define S_ISDIR(mode) (((mode) & _S_IFMT) == _S_IFDIR)
#endif

struct dirent { char d_name[_MAX_PATH]; };
typedef struct { intptr_t h; int first; struct _finddata_t f; struct dirent e; } DIR;

static DIR *opendir(const char *path) {
    char pattern[2 * _MAX_PATH];
    DIR *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    snprintf(pattern, sizeof pattern, "%s/*", path);
    d->h = _findfirst(pattern, &d->f);
    d->first = 1;
    if (d->h == -1) { free(d); return NULL; }
    return d;
}
static struct dirent *readdir(DIR *d) {
    if (!d->first && _findnext(d->h, &d->f)) return NULL;
    d->first = 0;
    snprintf(d->e.d_name, sizeof d->e.d_name, "%s", d->f.name);
    return &d->e;
}
static int closedir(DIR *d) { _findclose(d->h); free(d); return 0; }
#endif
