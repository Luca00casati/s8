/* studio_os.c - what the studio asks the system for: the files in a folder,
 * and on Windows a window without the system's title bar that still
 * maximizes to the free part of the screen.
 */
#define _DEFAULT_SOURCE
#include "studio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* a growing list of files */
typedef struct { OsFile *f; int n, cap; } List;

static int list_add(List *l, const char *name, int dir) {
    size_t len = strlen(name);
    if (len >= sizeof l->f->name) return 0;
    if (l->n == l->cap) {
        int cap = l->cap ? 2 * l->cap : 64;
        OsFile *f = realloc(l->f, (size_t)cap * sizeof *f);
        if (!f) return -1;
        l->f = f;
        l->cap = cap;
    }
    memcpy(l->f[l->n].name, name, len + 1);
    l->f[l->n++].dir = dir;
    return 0;
}

static int by_name(const void *a, const void *b) {      /* folders first */
    const OsFile *x = a, *y = b;
    if (x->dir != y->dir) return y->dir - x->dir;
    int c = SDL_strcasecmp(x->name, y->name);
    return c ? c : strcmp(x->name, y->name);
}

/* ext: one, or several with spaces between ("wav gb") */
static int has_ext(const char *name, const char *ext) {
    const char *dot = strrchr(name, '.');
    if (!dot) return 0;
    for (const char *e = ext; *e; ) {
        size_t n = strcspn(e, " ");
        if (strlen(dot + 1) == n && !SDL_strncasecmp(dot + 1, e, n)) return 1;
        e += n;
        while (*e == ' ') e++;
    }
    return 0;
}

static int list_end(List *l, OsFile **out) {
    if (l->n) qsort(l->f, (size_t)l->n, sizeof *l->f, by_name);
    *out = l->f;
    return l->n;
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <SDL_syswm.h>

/* file names are in the system's code page, as fopen takes them */
int os_list(const char *dir, const char *ext, OsFile **out) {
    List l = { NULL, 0, 0 };
    if (!dir[0]) {                                /* the drives */
        DWORD have = GetLogicalDrives();
        char d[4] = "A:\\";
        for (int i = 0; i < 26; i++, d[0]++) if (have >> i & 1) list_add(&l, d, 1);
        return list_end(&l, out);
    }
    char pat[1100];
    WIN32_FIND_DATAA e;
    snprintf(pat, sizeof pat, "%s*", dir);
    HANDLE h = FindFirstFileA(pat, &e);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND ? list_end(&l, out) : -1;
    do {
        int d = (e.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (e.cFileName[0] == '.' || (e.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) continue;
        if ((d || has_ext(e.cFileName, ext)) && list_add(&l, e.cFileName, d)) break;
    } while (FindNextFileA(h, &e));
    FindClose(h);
    return list_end(&l, out);
}

int os_kind(const char *path) {
    DWORD a = GetFileAttributesA(path);
    return a == INVALID_FILE_ATTRIBUTES ? 0 : a & FILE_ATTRIBUTE_DIRECTORY ? OS_FOLDER : OS_FILE;
}

void os_folder(const char *path, char *dir, int size) {
    char *name = NULL;
    DWORD n = GetFullPathNameA(path[0] ? path : ".\\", (DWORD)size, dir, &name);
    if (!n || n >= (DWORD)size) { snprintf(dir, (size_t)size, ".\\"); return; }
    if (name) *name = 0;                          /* the file's name, after the last separator */
}

void os_up(char *dir) {
    size_t n = strlen(dir);
    int seps = 0;
    for (size_t i = 0; i < n; i++) seps += dir[i] == '\\';
    /* from C:\ or \\server\share\ : the drives */
    if (n <= 3 || (dir[0] == '\\' && dir[1] == '\\' && seps <= 4)) { dir[0] = 0; return; }
    for (n--; n > 0 && dir[n - 1] != '\\'; n--) {}
    dir[n] = 0;
}

void os_typed(const char *utf8, char *out, int size) {
    wchar_t w[1024];
    if (!MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, 1024)
        || !WideCharToMultiByte(CP_ACP, 0, w, -1, out, size, NULL, NULL)) out[0] = 0;
}

void os_backspace(char *s) {
    char *last = s;
    for (char *p = s; *p; p = CharNextA(p)) last = p;
    *last = 0;
}

/* a maximized window without a title bar would lie over the taskbar, its
   edges off the screen (and Windows would take it for a full screen one, and
   hide the taskbar): it gets the screen's free area, all of it ours to draw */
static WNDPROC sdl_proc;
static LRESULT CALLBACK frame_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    MONITORINFO mi;
    mi.cbSize = sizeof mi;
    if (msg == WM_NCCALCSIZE && wp && IsZoomed(h)) return 0;     /* no frame */
    LRESULT r = CallWindowProc(sdl_proc, h, msg, wp, lp);
    if (msg == WM_GETMINMAXINFO && GetMonitorInfoA(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi)) {
        MINMAXINFO *m = (MINMAXINFO *)lp;
        m->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
        m->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
        m->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
        m->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
        return 0;
    }
    return r;
}

void os_own_frame(SDL_Window *w) {
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (sdl_proc || !SDL_GetWindowWMInfo(w, &info)) return;
    HWND h = info.info.win.window;
    sdl_proc = (WNDPROC)GetWindowLongPtr(h, GWLP_WNDPROC);
    SetWindowLongPtr(h, GWLP_WNDPROC, (LONG_PTR)frame_proc);
}
#else
#include <dirent.h>
#include <sys/stat.h>

void os_own_frame(SDL_Window *w) { (void)w; }

int os_kind(const char *path) {
    struct stat s;
    return stat(path, &s) ? 0 : S_ISDIR(s.st_mode) ? OS_FOLDER : OS_FILE;
}

int os_list(const char *dir, const char *ext, OsFile **out) {
    List l = { NULL, 0, 0 };
    DIR *d = opendir(dir[0] ? dir : "/");
    struct dirent *e;
    if (!d) return -1;
    while ((e = readdir(d))) {
        char full[1400];
        if (e->d_name[0] == '.') continue;
        if (snprintf(full, sizeof full, "%s%s", dir, e->d_name) >= (int)sizeof full) continue;
        int k = os_kind(full);
        if ((k == OS_FOLDER || (k == OS_FILE && has_ext(e->d_name, ext))) && list_add(&l, e->d_name, k == OS_FOLDER)) break;
    }
    closedir(d);
    return list_end(&l, out);
}

void os_folder(const char *path, char *dir, int size) {
    char part[1024];
    snprintf(part, sizeof part, "%s", path);
    char *slash = strrchr(part, '/');
    if (slash) slash[1] = 0; else snprintf(part, sizeof part, ".");
    char *full = realpath(part, NULL);
    const char *s = full ? full : part;
    snprintf(dir, (size_t)size, "%s%s", s, s[0] && s[strlen(s) - 1] == '/' ? "" : "/");
    free(full);
}

void os_up(char *dir) {
    size_t n = strlen(dir);
    if (n <= 1) return;
    for (n--; n > 0 && dir[n - 1] != '/'; n--) {}
    dir[n] = 0;
}

void os_typed(const char *utf8, char *out, int size) { snprintf(out, (size_t)size, "%s", utf8); }

void os_backspace(char *s) {                      /* a whole UTF-8 character */
    size_t n = strlen(s);
    while (n > 0 && ((unsigned char)s[n - 1] & 0xC0) == 0x80) n--;
    s[n ? n - 1 : 0] = 0;
}
#endif
