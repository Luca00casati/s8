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
    SDL_Texture  *font;                       /* the glyphs, white, in one row */
    int scale;                                /* font pixels per screen pixel */
    int cw, ch;                               /* a character cell */
    /* input, for this frame */
    int mx, my;                               /* mouse, in layout pixels */
    float zoom;                               /* window pixels a layout pixel (1, or less on a small window) */
    int down, rdown;                          /* buttons held */
    int pressed, rpressed, released, rreleased;   /* this frame */
    int wheel;                                /* + up, - down */
    int shift, ctrl;
    int active;                               /* the widget being dragged, or 0 */
    int clicked_on;                           /* a widget took this frame's click */
} Ui;

/* colours: 0xRRGGBB */
enum {
    C_BG = 0x16181d, C_PANEL = 0x1f2229, C_PANEL2 = 0x262a33, C_LINE = 0x343945,
    C_TEXT = 0xd8dce4, C_DIM = 0x8a90a0, C_ACCENT = 0x6cc4ff, C_WARN = 0xffb454,
    C_BUTTON = 0x2e3440, C_HOVER = 0x3a4252, C_ON = 0x3d6a8f
};

int  ui_init(Ui *ui, SDL_Renderer *r, int scale);
void ui_free(Ui *ui);
void ui_event(Ui *ui, const SDL_Event *e);    /* feed every event */
void ui_end_frame(Ui *ui);                    /* after drawing: clears this frame's clicks */

int  ui_in(const Ui *ui, Rect r);             /* the mouse is over r */
void ui_fill(Ui *ui, Rect r, uint32_t rgb);
void ui_box(Ui *ui, Rect r, uint32_t rgb);    /* outline */
int  ui_text(Ui *ui, int x, int y, const char *s, uint32_t rgb);   /* returns the width */
int  ui_textf(Ui *ui, int x, int y, uint32_t rgb, const char *fmt, ...);
int  ui_text_w(const Ui *ui, const char *s);
void ui_text_in(Ui *ui, Rect r, const char *s, uint32_t rgb);       /* centred, clipped */
void ui_clip(Ui *ui, const Rect *r);          /* NULL: none */

/* 1 when clicked. `on` draws it pressed in (a toggle that is on). */
int  ui_button(Ui *ui, Rect r, const char *label, int on);
/* drag (or wheel) to change *v in lo..hi; 1 when it changed. `shown` is the
   value's text, or NULL for the number. id: unique, not 0. */
int  ui_slider(Ui *ui, int id, Rect r, const char *label, int *v, int lo, int hi, const char *shown);

/* studio_os.c: the system's dialog to open (save = 0) or save a file with
 * the extension ext ("s8"), starting at `start` (may be NULL). 0 and the
 * path in out; -1 if cancelled; -2 if there is no dialog to show. */
int  os_file_dialog(SDL_Window *w, int save, const char *ext, const char *start, char *out, int size);
void os_title_theme(SDL_Window *w);           /* the title bar in the system's dark or light theme */
int  os_theme_changed(const SDL_Event *e);    /* 1: the system's theme changed (call os_title_theme) */

static inline Rect rect(int x, int y, int w, int h) { Rect r = { x, y, w, h }; return r; }
#endif
