/* studio_ui.c - the studio's immediate-mode UI (see studio.h). */
#include "studio.h"
#include "font.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

int ui_init(Ui *ui, SDL_Renderer *r, int scale) {
    memset(ui, 0, sizeof *ui);
    ui->r = r;
    ui->scale = scale;
    ui->zoom = 1;
    ui->ratio = 1;
    ui->cw = 6 * scale;
    ui->ch = 9 * scale;
    return 0;
}

/* The font at the size it is drawn at, so it is sharp at any zoom: a texture
   with the glyphs in one row, each pixel as white as the letter covers it.
   A few are kept: the text's, and smaller ones for what has to fit. */
typedef struct { SDL_Texture *t; float unit; int w, h; unsigned used; } Font;   /* unit: window pixels a font pixel */
enum { N_FONTS = 16 };
static Font fonts[N_FONTS];
static unsigned uses;

static float covered(float a, float b, int cell) {   /* how much of a..b lies in cell..cell + 1 */
    float lo = a > cell ? a : (float)cell, hi = b < cell + 1 ? b : (float)(cell + 1);
    return hi > lo ? hi - lo : 0;
}

static const Font *font_at(Ui *ui, float u) {
    Font *f = &fonts[0];
    for (int i = 0; i < N_FONTS; i++) {
        if (fonts[i].t && fonts[i].unit == u) { fonts[i].used = ++uses; return &fonts[i]; }
        if (fonts[i].used < f->used) f = &fonts[i];  /* the one not used for longest makes room */
    }
    f->used = ++uses;
    if (f->t) SDL_DestroyTexture(f->t);
    f->t = NULL;
    f->unit = u;
    f->w = (int)(6 * u + 0.999f);
    f->h = (int)(8 * u + 0.999f);
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 95 * f->w, f->h, 32, SDL_PIXELFORMAT_RGBA32);
    if (!s) return NULL;
    SDL_LockSurface(s);
    for (int g = 0; g < 95; g++)
        for (int y = 0; y < f->h; y++)
            for (int x = 0; x < f->w; x++) {
                float x0 = x / u, x1 = (x + 1) / u, y0 = y / u - 1, y1 = (y + 1) / u - 1, sum = 0;
                for (int r = 0; r < 7; r++) {
                    float part = covered(y0, y1, r);
                    for (int c = 0; part > 0 && c < 5; c++)
                        if (FONT5X7[g][r] >> (4 - c) & 1) sum += part * covered(x0, x1, c);
                }
                int a = (int)(sum * u * u * 255 + 0.5f);
                ((Uint32 *)((Uint8 *)s->pixels + y * s->pitch))[g * f->w + x] = SDL_MapRGBA(s->format, 255, 255, 255, (Uint8)(a > 255 ? 255 : a));
            }
    SDL_UnlockSurface(s);
    f->t = SDL_CreateTextureFromSurface(ui->r, s);
    SDL_FreeSurface(s);
    if (f->t) SDL_SetTextureBlendMode(f->t, SDL_BLENDMODE_BLEND);
    return f->t ? f : NULL;
}

void ui_free(Ui *ui) {
    (void)ui;
    for (int i = 0; i < N_FONTS; i++) { if (fonts[i].t) SDL_DestroyTexture(fonts[i].t); fonts[i].t = NULL; }
}

/* layout pixels to the window's */
static int px(const Ui *ui, int v) { float f = v * ui->zoom; return (int)(f < 0 ? f - 0.5f : f + 0.5f); }

static SDL_Rect to_window(const Ui *ui, Rect r) {
    SDL_Rect s = { px(ui, r.x), px(ui, r.y), 0, 0 };
    s.w = px(ui, r.x + r.w) - s.x;
    s.h = px(ui, r.y + r.h) - s.y;
    if (r.w > 0 && s.w < 1) s.w = 1;                 /* a thin line stays */
    if (r.h > 0 && s.h < 1) s.h = 1;
    return s;
}

void ui_event(Ui *ui, const SDL_Event *e) {
    if (e->type == SDL_KEYDOWN || e->type == SDL_KEYUP || e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEWHEEL) {
        SDL_Keymod m = SDL_GetModState();         /* also with the mouse: a key let go in another window */
        ui->shift = (m & KMOD_SHIFT) != 0;
        ui->ctrl = (m & (KMOD_CTRL | KMOD_GUI)) != 0;
    }
    switch (e->type) {
    case SDL_MOUSEMOTION: ui->mx = (int)(e->motion.x * ui->ratio / ui->zoom); ui->my = (int)(e->motion.y * ui->ratio / ui->zoom); break;
    case SDL_MOUSEBUTTONDOWN:
        ui->mx = (int)(e->button.x * ui->ratio / ui->zoom); ui->my = (int)(e->button.y * ui->ratio / ui->zoom);
        if (e->button.button == SDL_BUTTON_LEFT) { ui->down = 1; ui->pressed = 1; ui->twice = e->button.clicks == 2; }
        if (e->button.button == SDL_BUTTON_RIGHT) { ui->rdown = 1; ui->rpressed = 1; }
        break;
    case SDL_MOUSEBUTTONUP:
        if (e->button.button == SDL_BUTTON_LEFT) { ui->down = 0; ui->released = 1; }
        if (e->button.button == SDL_BUTTON_RIGHT) { ui->rdown = 0; ui->rreleased = 1; }
        break;
    case SDL_MOUSEWHEEL: ui->wheel += e->wheel.y; ui->wheel_x += e->wheel.x; break;
    case SDL_WINDOWEVENT:
        if (e->window.event == SDL_WINDOWEVENT_FOCUS_LOST) { ui->down = ui->rdown = 0; ui->active = 0; }
        break;
    }
}

void ui_end_frame(Ui *ui) {
    ui->pressed = ui->rpressed = ui->released = ui->rreleased = 0;
    ui->wheel = ui->wheel_x = ui->twice = 0;
    ui->clicked_on = 0;
    if (!ui->down) ui->active = 0;
}

int ui_in(const Ui *ui, Rect r) { return ui->mx >= r.x && ui->mx < r.x + r.w && ui->my >= r.y && ui->my < r.y + r.h; }

static void color(Ui *ui, uint32_t rgb) {
    SDL_SetRenderDrawColor(ui->r, (Uint8)(rgb >> 16), (Uint8)(rgb >> 8), (Uint8)rgb, 255);
}

void ui_fill(Ui *ui, Rect r, uint32_t rgb) {
    SDL_Rect s = to_window(ui, r);
    color(ui, rgb);
    SDL_RenderFillRect(ui->r, &s);
}

void ui_box(Ui *ui, Rect r, uint32_t rgb) {
    SDL_Rect s = to_window(ui, r);
    color(ui, rgb);
    SDL_RenderDrawRect(ui->r, &s);
}

void ui_clip(Ui *ui, const Rect *r) {
    ui->right = r ? r->x + r->w : ui->w;
    if (!r) { SDL_RenderSetClipRect(ui->r, NULL); return; }
    SDL_Rect s = to_window(ui, *r);
    SDL_RenderSetClipRect(ui->r, &s);
}

int ui_text_w(const Ui *ui, const char *s) { return (int)strlen(s) * ui->cw; }

int ui_text_fit(Ui *ui, int x, int y, int w, const char *s, uint32_t rgb) {
    char cut[256];
    int len = (int)strlen(s), full = len * ui->cw;
    float u = ui->scale * ui->zoom, step = ui->cw * ui->zoom;   /* window pixels a font pixel, a letter */
    if (full > w && len) {
        float least = step * 0.5f, room = w * ui->zoom;
        step = (float)(int)(room / len);             /* whole pixels: evenly spaced */
        if (step < least) {                          /* too small to read: cut */
            step = (float)(int)(least + 0.999f);
            int fit = (int)(room / step);
            if (fit < 1) return 0;
            if (fit < len) {
                snprintf(cut, sizeof cut, "%.*s%s", fit > 2 ? (fit < 250 ? fit : 250) - 2 : fit, s, fit > 2 ? ".." : "");
                s = cut;
            }
        }
        y += (int)(4 * (ui->scale - step / 6 / ui->zoom));   /* in the middle of the line */
        u = step / 6;
    }
    const Font *f = font_at(ui, u);
    if (!f) return 0;
    SDL_SetTextureColorMod(f->t, (Uint8)(rgb >> 16), (Uint8)(rgb >> 8), (Uint8)rgb);
    int n = 0, x0 = px(ui, x), y0 = px(ui, y);
    for (; s[n]; n++) {
        unsigned c = (unsigned char)s[n];
        if (c <= 32 || c > 126) continue;
        SDL_Rect from = { (int)(c - 32) * f->w, 0, f->w, f->h }, to = { x0 + (int)(n * step + 0.5f), y0, f->w, f->h };
        SDL_RenderCopy(ui->r, f->t, &from, &to);
    }
    return (int)(n * step / ui->zoom + 0.5f);
}

int ui_text(Ui *ui, int x, int y, const char *s, uint32_t rgb) {
    int len = (int)strlen(s), w = len * ui->cw, room = ui->right - x - 4;
    return ui_text_fit(ui, x, y, len > 3 && room > 0 && w > room ? room : w, s, rgb);   /* the short ones are marks in the grid */
}

int ui_textf(Ui *ui, int x, int y, uint32_t rgb, const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return ui_text(ui, x, y, buf, rgb);
}

void ui_text_in(Ui *ui, Rect r, const char *s, uint32_t rgb) {
    int w = ui_text_w(ui, s), room = r.w - 4;
    if (w > room) {                                  /* smaller: how wide it gets, to centre it */
        float step = (float)(int)(room * ui->zoom / (float)strlen(s));
        w = step >= ui->cw * ui->zoom * 0.5f ? (int)(step * strlen(s) / ui->zoom) : room;
        ui_text_fit(ui, r.x + (r.w - w) / 2, r.y + (r.h - 8 * ui->scale) / 2, room, s, rgb);
    } else ui_text_fit(ui, r.x + (r.w - w) / 2, r.y + (r.h - 8 * ui->scale) / 2, w, s, rgb);
}

int ui_button(Ui *ui, Rect r, const char *label, int on) {
    int hover = ui_in(ui, r) && !ui->active;
    ui_fill(ui, r, on ? C_ON : hover ? C_HOVER : C_BUTTON);
    ui_text_in(ui, r, label, on ? 0xffffff : C_TEXT);
    if (hover && ui->pressed && !ui->clicked_on) { ui->clicked_on = 1; return 1; }
    return 0;
}

int ui_slider(Ui *ui, int id, Rect r, const char *label, int *v, int lo, int hi, const char *shown) {
    int old = *v, hover = ui_in(ui, r);
    if (hover && ui->pressed && !ui->clicked_on && !ui->active) { ui->active = id; ui->clicked_on = 1; }
    if (ui->active == id && (ui->down || ui->released) && r.w > 1) {   /* released: a tap within one frame */
        int n = lo + (int)(((long)(ui->mx - r.x) * (hi - lo) + r.w / 2) / (r.w - 1));
        *v = n < lo ? lo : n > hi ? hi : n;
    } else if (hover && ui->wheel && !ui->active) {
        int n = *v + (ui->wheel > 0 ? 1 : -1);
        *v = n < lo ? lo : n > hi ? hi : n;
    }
    ui_fill(ui, r, hover || ui->active == id ? C_HOVER : C_BUTTON);
    if (hi > lo) ui_fill(ui, rect(r.x, r.y, (int)((long)r.w * (*v - lo) / (hi - lo)), r.h), C_ON);
    char buf[64];
    if (shown) snprintf(buf, sizeof buf, "%s %s", label, shown);
    else snprintf(buf, sizeof buf, "%s %d", label, *v);
    ui_text_fit(ui, r.x + ui->cw / 2, r.y + (r.h - 8 * ui->scale) / 2, r.w - ui->cw / 2 - 3, buf, C_TEXT);
    return *v != old;
}

int ui_icon(Ui *ui, int id, Rect r, int icon, uint32_t hover) {
    static const uint8_t ICON[4][7] = {           /* 7x7, bit 6 the leftmost pixel */
        { 0x00, 0x00, 0x00, 0x7F, 0x00, 0x00, 0x00 },
        { 0x7F, 0x41, 0x41, 0x41, 0x41, 0x41, 0x7F },
        { 0x1F, 0x11, 0x7D, 0x45, 0x47, 0x44, 0x7C },
        { 0x41, 0x22, 0x14, 0x08, 0x14, 0x22, 0x41 },
    };
    int in = ui_in(ui, r), s = ui->scale;
    if (in && ui->pressed && !ui->clicked_on && !ui->active) { ui->active = id; ui->clicked_on = 1; }
    int lit = in && (!ui->active || ui->active == id);
    if (lit) ui_fill(ui, r, hover);
    int x0 = r.x + (r.w - 7 * s) / 2, y0 = r.y + (r.h - 7 * s) / 2;
    for (int y = 0; y < 7; y++)
        for (int x = 0; x < 7; x++)
            if (ICON[icon][y] >> (6 - x) & 1) ui_fill(ui, rect(x0 + x * s, y0 + y * s, s, s), lit ? 0xffffff : C_DIM);
    return in && ui->active == id && ui->released;
}

void ui_field(Ui *ui, Rect r, const char *text) {
    int fit = (r.w - 16) / ui->cw, len = (int)strlen(text);
    if (len > fit) text += len - fit;
    ui_fill(ui, r, C_BG);
    int x = r.x + 6 + ui_text(ui, r.x + 6, r.y + (r.h - 8 * ui->scale) / 2, text, C_TEXT);
    if (SDL_GetTicks() / 500 % 2) ui_fill(ui, rect(x + 1, r.y + 3, 2, r.h - 6), C_ACCENT);
}

Rect ui_dialog(Ui *ui, Rect area, int w, int h, const char *title, int *closed) {
    SDL_Rect all = to_window(ui, area);
    if (w > area.w - 8) w = area.w - 8;
    if (h > area.h - 8) h = area.h - 8;
    int bar = ui->ch + 10;
    Rect r = rect(area.x + (area.w - w) / 2, area.y + (area.h - h) / 2, w, h);
    SDL_SetRenderDrawBlendMode(ui->r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ui->r, 8, 9, 12, 170);
    SDL_RenderFillRect(ui->r, &all);
    SDL_SetRenderDrawBlendMode(ui->r, SDL_BLENDMODE_NONE);
    ui_fill(ui, r, C_PANEL2);
    ui_fill(ui, rect(r.x, r.y, w, bar), C_PANEL);
    ui_text_fit(ui, r.x + 12, r.y + 6, w - 60, title, C_TEXT);
    *closed = ui_icon(ui, 94, rect(r.x + w - 40, r.y, 40, bar), ICON_CLOSE, C_CLOSE);
    ui_fill(ui, rect(r.x, r.y + bar, w, 1), C_LINE);
    ui_box(ui, r, C_ACCENT);
    return rect(r.x + 12, r.y + bar + 12, w - 24, h - bar - 24);
}
