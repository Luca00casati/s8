/* studio.h - the little immediate-mode UI the studio draws with (studio_ui.c):
 * rectangles, text in the built-in font, buttons and sliders. SDL2.
 */
#ifndef S8_STUDIO_H
#define S8_STUDIO_H
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <stdint.h>

typedef struct { int x, y, w, h; } Rect;

typedef struct {
    SDL_Renderer *r;
    int scale;                                /* layout pixels a font pixel */
    int w, right;                             /* the layout's width; where text has to end (ui_clip) */
    int cw, ch;                               /* a character cell */
    /* input, for this frame */
    int mx, my;                               /* mouse, in layout pixels */
    float ratio;                              /* window pixels a mouse unit (2 on a Mac's Retina screen) */
    float zoom;                               /* window pixels a layout pixel: the text size */
    int down, rdown;                          /* buttons held */
    int pressed, rpressed, released, rreleased;   /* this frame */
    int twice;                                /* the press is a double click's second */
    int wheel, wheel_x;                                /* + up, - down */
    int shift, ctrl;
    int active;                               /* the widget being dragged, or 0 */
    int clicked_on;                           /* a widget took this frame's click */
} Ui;

/* colours: 0xRRGGBB */
enum {
    C_BG = 0x16181d, C_PANEL = 0x1f2229, C_PANEL2 = 0x262a33, C_LINE = 0x343945,
    C_TEXT = 0xd8dce4, C_DIM = 0x8a90a0, C_ACCENT = 0x6cc4ff, C_WARN = 0xffb454,
    C_BUTTON = 0x2e3440, C_HOVER = 0x3a4252, C_ON = 0x3d6a8f, C_CLOSE = 0xc4453c
};

int  ui_init(Ui *ui, SDL_Renderer *r, int scale);
void ui_free(Ui *ui);
void ui_event(Ui *ui, const SDL_Event *e);    /* feed every event */
void ui_end_frame(Ui *ui);                    /* after drawing: clears this frame's clicks */

int  ui_in(const Ui *ui, Rect r);             /* the mouse is over r */
void ui_fill(Ui *ui, Rect r, uint32_t rgb);
void ui_box(Ui *ui, Rect r, uint32_t rgb);    /* outline */
/* Text that is too long for its place is drawn smaller, down to half, and
 * only then cut short (".."). ui_text's place ends where ui_clip's does. */
int  ui_text(Ui *ui, int x, int y, const char *s, uint32_t rgb);   /* returns the width */
int  ui_text_fit(Ui *ui, int x, int y, int w, const char *s, uint32_t rgb);   /* at most w wide */
int  ui_textf(Ui *ui, int x, int y, uint32_t rgb, const char *fmt, ...);
int  ui_text_w(const Ui *ui, const char *s);
void ui_text_in(Ui *ui, Rect r, const char *s, uint32_t rgb);       /* centred, fitted */
void ui_clip(Ui *ui, const Rect *r);          /* NULL: none */

/* 1 when clicked. `on` draws it pressed in (a toggle that is on). */
int  ui_button(Ui *ui, Rect r, const char *label, int on);
/* drag (or wheel) to change *v in lo..hi; 1 when it changed. `shown` is the
   value's text, or NULL for the number. id: unique, not 0. */
int  ui_slider(Ui *ui, int id, Rect r, const char *label, int *v, int lo, int hi, const char *shown);

/* a button with a picture, for title bars; 1 when the mouse lets go on it.
   id: as a slider's. hover: its colour under the mouse. */
enum { ICON_MIN, ICON_MAX, ICON_RESTORE, ICON_CLOSE };
int  ui_icon(Ui *ui, int id, Rect r, int icon, uint32_t hover);
void ui_field(Ui *ui, Rect r, const char *text);   /* a line being typed, its end in view */
/* a dialog w x h in the middle of area (dimmed), with a title bar: returns
   the place for what is in it. *closed: its X was clicked. */
Rect ui_dialog(Ui *ui, Rect area, int w, int h, const char *title, int *closed);

/* studio_dialog.c: the dialog to open or save a file with the extension ext
 * ("s8"), beginning in the folder of `start` (NULL: the current one).
 * fd_draw (every frame) and fd_key return 1 when fd_path() was chosen, -1
 * when cancelled, else 0. */
void fd_open(int save, const char *ext, const char *start);
int  fd_draw(Ui *ui, Rect area);
int  fd_key(const SDL_KeyboardEvent *k);
void fd_text(const char *utf8);               /* typed text */
const char *fd_path(void);

/* studio_os.c. Folders end in a separator; "" is the list of drives (Windows). */
#ifdef _WIN32
#define OS_SEP '\\'
#else
#define OS_SEP '/'
#endif
typedef struct { char name[256]; int dir; } OsFile;
enum { OS_FILE = 1, OS_FOLDER };
int  os_list(const char *dir, const char *ext, OsFile **out);   /* folders, and files with ext: how many (free *out), or -1 */
int  os_kind(const char *path);               /* OS_FILE, OS_FOLDER, or 0: not there */
void os_folder(const char *path, char *dir, int size);   /* the whole path of the folder path is in */
void os_up(char *dir);                        /* the folder dir is in */
void os_typed(const char *utf8, char *out, int size);    /* typed text as file names are written */
void os_backspace(char *s);                   /* takes a file name's last character away */
void os_own_frame(SDL_Window *w);             /* the window draws its own title bar */

static inline Rect rect(int x, int y, int w, int h) { Rect r = { x, y, w, h }; return r; }
#endif
