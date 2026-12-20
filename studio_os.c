/* studio_os.c - the system's file dialogs for the studio: Windows' own,
 * zenity or kdialog on Linux and the BSDs, AppleScript on macOS.
 */
#define _DEFAULT_SOURCE
#include "studio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <SDL_syswm.h>

int os_file_dialog(SDL_Window *w, int save, const char *ext, const char *start, char *out, int size) {
    char file[MAX_PATH] = "", filter[128];
    OPENFILENAMEA o;
    SDL_SysWMinfo info;
    memset(&o, 0, sizeof o);
    SDL_VERSION(&info.version);
    if (w && SDL_GetWindowWMInfo(w, &info)) o.hwndOwner = info.info.win.window;
    if (start) snprintf(file, sizeof file, "%s", start);
    for (char *p = file; *p; p++) if (*p == '/') *p = '\\';
    /* "Songs (*.s8)\0*.s8\0All files\0*.*\0\0" */
    int n = snprintf(filter, sizeof filter, "%s (*.%s)%c*.%s%cAll files%c*.*%c", !strcmp(ext, "s8") ? "Songs" : "Sounds",
                     ext, 0, ext, 0, 0, 0);
    if (n < 0 || n + 1 >= (int)sizeof filter) return -1;
    filter[n + 1] = 0;
    o.lStructSize = sizeof o;
    o.lpstrFilter = filter;
    o.lpstrFile = file;
    o.nMaxFile = sizeof file;
    o.lpstrDefExt = ext;
    o.Flags = OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST);
    if (!(save ? GetSaveFileNameA(&o) : GetOpenFileNameA(&o))) return -1;
    snprintf(out, (size_t)size, "%s", file);
    return 0;
}
#else
#include <sys/wait.h>

/* 'text' for the shell, with any ' in it closed and reopened */
static void quote(char *buf, size_t size, const char *s) {
    size_t n = 0;
    if (size < 3) { if (size) buf[0] = 0; return; }
    buf[n++] = '\'';
    for (; *s && n + 6 < size; s++) {
        if (*s == '\'') { memcpy(buf + n, "'\\''", 4); n += 4; }
        else buf[n++] = *s;
    }
    buf[n++] = '\'';
    buf[n] = 0;
}

/* the first line a command prints: 0, -1 if nothing (cancelled), -2 if
   the command isn't there */
static int ask(const char *cmd, char *out, int size) {
    FILE *f = popen(cmd, "r");
    if (!f) return -2;
    if (!fgets(out, size, f)) out[0] = 0;
    int status = pclose(f);
    out[strcspn(out, "\r\n")] = 0;
    if (out[0]) return 0;
    return status == -1 || (WIFEXITED(status) && WEXITSTATUS(status) == 127) ? -2 : -1;
}

int os_file_dialog(SDL_Window *w, int save, const char *ext, const char *start, char *out, int size) {
    char cmd[2400], q[1100], pat[32];
    (void)w;
    quote(q, sizeof q, start && *start ? start : save ? "song.s8" : ".");
    snprintf(pat, sizeof pat, "*.%s", ext);
#ifdef __APPLE__
    if (save) snprintf(cmd, sizeof cmd, "osascript -e 'POSIX path of (choose file name default name \"song.%s\")' 2>/dev/null", ext);
    else snprintf(cmd, sizeof cmd, "osascript -e 'POSIX path of (choose file)' 2>/dev/null");
    int r = ask(cmd, out, size);
    if (r == 0 && save && !strchr(strrchr(out, '/') ? strrchr(out, '/') : out, '.')) {
        size_t n = strlen(out);
        snprintf(out + n, (size_t)size - n, ".%s", ext);
    }
    return r;
#else
    snprintf(cmd, sizeof cmd, "zenity --file-selection %s --filename=%s --file-filter='%s' --file-filter='*' 2>/dev/null",
             save ? "--save --confirm-overwrite" : "", q, pat);
    int r = ask(cmd, out, size);
    if (r != -2) return r;
    snprintf(cmd, sizeof cmd, "kdialog %s %s '%s' 2>/dev/null", save ? "--getsavefilename" : "--getopenfilename", q, pat);
    return ask(cmd, out, size);
#endif
}
#endif
