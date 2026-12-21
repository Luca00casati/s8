/* studio_dialog.c - the studio's own dialog to open or save a file (see
 * studio.h): the folder's files in a list, and a line to type a name in.
 */
#define _DEFAULT_SOURCE
#include "studio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PATH_LEN 1024

static struct {
    int save, replace;                           /* replace: asking to write over pick */
    char ext[32];                                /* one, or several: "wav gb"; a name gets the first */
    char dir[PATH_LEN];                          /* ends in a separator; "" lists the drives (Windows) */
    OsFile *f;
    int n, sel, top, rows;                       /* the list: files, the chosen one or -1, the first shown, how many fit */
    char name[256], err[96];
    char pick[PATH_LEN];
} fd;

static int has_ext(const char *name) {             /* one of fd.ext's */
    const char *dot = strrchr(name, '.');
    if (!dot) return 0;
    for (const char *e = fd.ext; *e; ) {
        size_t n = strcspn(e, " ");
        if (strlen(dot + 1) == n && !SDL_strncasecmp(dot + 1, e, n)) return 1;
        e += n;
        while (*e == ' ') e++;
    }
    return 0;
}

static int is_sep(char c) { return c == '/' || (c == '\\' && OS_SEP == '\\'); }

static const char *file_part(const char *path) {
    const char *n = path;
    for (const char *p = path; *p; p++) if (is_sep(*p)) n = p + 1;
    return n;
}

static int go(const char *dir) {
    char full[PATH_LEN] = "";
    OsFile *f = NULL;
    if (*dir) os_folder(dir, full, sizeof full);
    int n = os_list(full, fd.ext, &f);
    if (n < 0) { snprintf(fd.err, sizeof fd.err, "can't read that folder"); return -1; }
    free(fd.f);
    fd.f = f;
    fd.n = n;
    fd.sel = -1;
    fd.top = 0;
    fd.err[0] = 0;
    memcpy(fd.dir, full, sizeof full);
    return 0;
}

static void go_up(void) {
    char up[PATH_LEN];
    memcpy(up, fd.dir, sizeof up);
    os_up(up);
    if (strcmp(up, fd.dir)) go(up);
}

/* a + b (and a separator, if sep) into out; -1 if too long */
static int join(char *out, const char *a, const char *b, int sep) {
    size_t na = strlen(a), nb = strlen(b), n = na + nb;
    if (n + 2 > PATH_LEN) { snprintf(fd.err, sizeof fd.err, "that name is too long"); return -1; }
    memcpy(out, a, na);
    memcpy(out + na, b, nb + 1);
    if (sep && n && !is_sep(out[n - 1])) { out[n] = OS_SEP; out[n + 1] = 0; }
    return 0;
}

void fd_open(int save, const char *ext, const char *start) {
    fd.save = save;
    fd.replace = 0;
    fd.name[0] = fd.pick[0] = 0;
    snprintf(fd.ext, sizeof fd.ext, "%s", ext);
    char dir[PATH_LEN];
    os_folder(start ? start : "", dir, sizeof dir);
    if (go(dir)) {                               /* that folder is gone: the current one */
        os_folder("", dir, sizeof dir);
        if (go(dir)) { free(fd.f); fd.f = NULL; fd.n = 0; fd.sel = -1; fd.dir[0] = 0; }
    }
    if (save && start) snprintf(fd.name, sizeof fd.name, "%.255s", file_part(start));
}

const char *fd_path(void) { return fd.pick; }

static void choose(int i) {
    if (i < 0) i = 0;
    if (i >= fd.n) i = fd.n - 1;
    fd.sel = i;
    fd.err[0] = 0;
    if (i < 0) return;
    if (!fd.f[i].dir) memcpy(fd.name, fd.f[i].name, sizeof fd.name);
    else if (!fd.save) fd.name[0] = 0;
    if (fd.rows > 0) {                           /* keep it in view */
        if (i < fd.top) fd.top = i;
        if (i >= fd.top + fd.rows) fd.top = i - fd.rows + 1;
    }
}

/* Open or Save: 1 when fd_path() is the answer */
static int accept_name(void) {
    char full[PATH_LEN], other[PATH_LEN], dotted[16];
    fd.err[0] = 0;
    if (fd.sel >= 0 && fd.f[fd.sel].dir) {
        if (!join(full, fd.dir, fd.f[fd.sel].name, 1)) go(full);
        return 0;
    }
    if (!fd.name[0]) { snprintf(fd.err, sizeof fd.err, "%s", fd.save ? "type a name" : "choose a file"); return 0; }
    int absolute = is_sep(fd.name[0]) || (OS_SEP == '\\' && fd.name[1] == ':');
    if (!absolute && !fd.dir[0]) { snprintf(fd.err, sizeof fd.err, "choose a drive"); return 0; }
    if (join(full, absolute ? "" : fd.dir, fd.name, 0)) return 0;
    int kind = os_kind(full);
    if (kind == OS_FOLDER) {
        if (!join(other, full, "", 1) && !go(other)) fd.name[0] = 0;
        return 0;
    }
    snprintf(dotted, sizeof dotted, ".%.*s", (int)strcspn(fd.ext, " "), fd.ext);
    if ((fd.save || !kind) && !has_ext(full)) {
        if (join(other, full, dotted, 0)) return 0;
        memcpy(full, other, sizeof full);
        kind = os_kind(full);
    }
    if (kind == OS_FOLDER) { snprintf(fd.err, sizeof fd.err, "that is a folder"); return 0; }
    if (!fd.save && !kind) { snprintf(fd.err, sizeof fd.err, "there is no such file"); return 0; }
    memcpy(fd.pick, full, sizeof full);
    if (fd.save && kind) { fd.replace = 1; return 0; }
    return 1;
}

void fd_text(const char *utf8) {
    char t[256];
    if (fd.replace) return;
    os_typed(utf8, t, sizeof t);
    size_t n = strlen(fd.name), m = strlen(t);
    if (n + m >= sizeof fd.name) return;
    memcpy(fd.name + n, t, m + 1);
    fd.sel = -1;
    fd.err[0] = 0;
}

int fd_key(const SDL_KeyboardEvent *k) {
    SDL_Keycode c = k->keysym.sym;
    if (fd.replace) {
        if (k->repeat) return 0;
        if (c == SDLK_r) return 1;
        if (c == SDLK_ESCAPE || c == SDLK_RETURN || c == SDLK_KP_ENTER) fd.replace = 0;
        return 0;
    }
    switch (c) {
    case SDLK_ESCAPE: return -1;
    case SDLK_RETURN: case SDLK_KP_ENTER: return k->repeat ? 0 : accept_name();
    case SDLK_UP: choose(fd.sel - 1); break;
    case SDLK_DOWN: choose(fd.sel + 1); break;
    case SDLK_PAGEUP: choose(fd.sel - fd.rows); break;
    case SDLK_PAGEDOWN: choose(fd.sel + fd.rows); break;
    case SDLK_BACKSPACE:
        if (fd.name[0]) { os_backspace(fd.name); fd.sel = -1; fd.err[0] = 0; }
        else if (!k->repeat) go_up();
        break;
    }
    return 0;
}

static int draw_replace(Ui *ui, Rect area) {
    int h = ui->ch + 8, closed;
    Rect r = ui_dialog(ui, area, 620, 150, "Save the song", &closed);
    int y = r.y + r.h - h;
    ui_textf(ui, r.x, r.y, C_TEXT, "%.49s", file_part(fd.pick));
    ui_text(ui, r.x, r.y + ui->ch + 4, "is there already. Replace it?", C_TEXT);
    ui_text(ui, r.x, y + 4, "r: replace  esc: cancel", C_DIM);
    if (ui_button(ui, rect(r.x + r.w - 214, y, 110, h), "Replace", 0)) return 1;
    if (ui_button(ui, rect(r.x + r.w - 100, y, 100, h), "Cancel", 1) || closed) fd.replace = 0;
    return 0;
}

int fd_draw(Ui *ui, Rect area) {
    int h = ui->ch + 8, closed, opened = 0;
    if (fd.replace) return draw_replace(ui, area);
    Rect r = ui_dialog(ui, area, 760, 520, fd.save ? (strcmp(fd.ext, "s8") ? "Export the song: .wav, or .gb, .gbs, .vgm" : "Save the song") : !strcmp(fd.ext, "s8") ? "Open a song" : "Load a sound", &closed);
    if (closed) return -1;

    /* the folder */
    int y = r.y, fit = (r.w - 76) / ui->cw;
    if (ui_button(ui, rect(r.x, y, 60, h), "up", 0)) go_up();
    const char *shown = fd.dir[0] ? fd.dir : "This computer";
    if ((int)strlen(shown) > fit) shown += (int)strlen(shown) - fit;
    ui_text(ui, r.x + 72, y + 4, shown, C_DIM);
    y += h + 8;

    /* what is in it */
    int below = 2 * (h + 10), row = ui->ch + 4;
    Rect list = rect(r.x, y, r.w, (r.y + r.h - below - y) / row * row);
    fd.rows = list.h / row;
    int max = fd.n > fd.rows ? fd.n - fd.rows : 0, bar_w = max ? 12 : 0;
    ui_fill(ui, list, C_BG);
    if (ui_in(ui, list)) fd.top -= 3 * ui->wheel;
    Rect bar = rect(list.x + list.w - bar_w, list.y, bar_w, list.h);
    int kh = max ? bar.h * fd.rows / fd.n : 0;   /* the scroll bar's handle */
    if (max && kh < 16) kh = 16;
    if (max && ui_in(ui, bar) && ui->pressed && !ui->clicked_on) { ui->active = 95; ui->clicked_on = 1; }
    if (max && ui->active == 95 && ui->down) fd.top = (ui->my - bar.y - kh / 2) * max / (bar.h - kh);
    if (fd.top > max) fd.top = max;
    if (fd.top < 0) fd.top = 0;
    if (max) {
        ui_fill(ui, bar, C_PANEL);
        ui_fill(ui, rect(bar.x + 2, bar.y + (bar.h - kh) * fd.top / max, 8, kh), ui->active == 95 ? C_ON : C_HOVER);
    }
    if (!fd.n) ui_textf(ui, list.x + 8, list.y + 6, C_DIM, "no %s files here", fd.ext);
    ui_clip(ui, &list);
    for (int i = fd.top; i < fd.n && i < fd.top + fd.rows; i++) {
        Rect it = rect(list.x, list.y + (i - fd.top) * row, list.w - bar_w, row);
        int hover = ui_in(ui, it) && !ui->active;
        if (hover && ui->pressed && !ui->clicked_on) {
            ui->clicked_on = 1;
            if (ui->twice && fd.sel == i) opened = 1;
            choose(i);
        }
        if (i == fd.sel) ui_fill(ui, it, C_ON);
        else if (hover) ui_fill(ui, it, C_HOVER);
        ui_textf(ui, it.x + 8, it.y + 3, i == fd.sel ? 0xffffff : fd.f[i].dir ? C_ACCENT : C_TEXT, "%.200s%s",
                 fd.f[i].name, fd.f[i].dir && fd.dir[0] ? "/" : "");
    }
    ui_clip(ui, NULL);

    /* the name, and the buttons */
    y = r.y + r.h - 2 * h - 10;
    ui_text(ui, r.x, y + 4, "Name", C_DIM);
    ui_field(ui, rect(r.x + 60, y, r.w - 60, h), fd.name);
    y += h + 10;
    if (fd.err[0]) ui_text(ui, r.x, y + 4, fd.err, C_WARN);
    else ui_text(ui, r.x, y + 4, fd.save ? "enter: save  esc: cancel" : "enter: open  esc: cancel", C_DIM);
    if (ui_button(ui, rect(r.x + r.w - 204, y, 100, h), fd.save ? "Save" : "Open", 1)) opened = 1;
    if (ui_button(ui, rect(r.x + r.w - 100, y, 100, h), "Cancel", 0)) return -1;
    return opened ? accept_name() : 0;
}
