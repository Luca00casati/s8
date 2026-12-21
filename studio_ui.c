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
    ui->cw = 6 * scale;
    ui->ch = 9 * scale;
    /* the font as one texture: glyph c at x = (c - 32) * 6 */
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 95 * 6, 8, 32, SDL_PIXELFORMAT_RGBA32);
    if (!s) return -1;
    SDL_LockSurface(s);
    for (int g = 0; g < 95; g++)
        for (int y = 0; y < 7; y++)
            for (int x = 0; x < 5; x++) {
                Uint32 *px = (Uint32 *)((Uint8 *)s->pixels + (y + 1) * s->pitch) + g * 6 + x;
                *px = FONT5X7[g][y] >> (4 - x) & 1 ? SDL_MapRGBA(s->format, 255, 255, 255, 255) : 0;
            }
    SDL_UnlockSurface(s);
    ui->font = SDL_CreateTextureFromSurface(r, s);
    SDL_FreeSurface(s);
    if (!ui->font) return -1;
    SDL_SetTextureBlendMode(ui->font, SDL_BLENDMODE_BLEND);
    return 0;
}

void ui_free(Ui *ui) { if (ui->font) SDL_DestroyTexture(ui->font); ui->font = NULL; }

void ui_event(Ui *ui, const SDL_Event *e) {
    if (e->type == SDL_KEYDOWN || e->type == SDL_KEYUP || e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEWHEEL) {
        SDL_Keymod m = SDL_GetModState();         /* also with the mouse: a key let go in another window */
        ui->shift = (m & KMOD_SHIFT) != 0;
        ui->ctrl = (m & (KMOD_CTRL | KMOD_GUI)) != 0;
    }
    switch (e->type) {
    case SDL_MOUSEMOTION: ui->mx = (int)(e->motion.x / ui->zoom); ui->my = (int)(e->motion.y / ui->zoom); break;
    case SDL_MOUSEBUTTONDOWN:
        ui->mx = (int)(e->button.x / ui->zoom); ui->my = (int)(e->button.y / ui->zoom);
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
    SDL_Rect s = { r.x, r.y, r.w, r.h };
    color(ui, rgb);
    SDL_RenderFillRect(ui->r, &s);
}

void ui_box(Ui *ui, Rect r, uint32_t rgb) {
    SDL_Rect s = { r.x, r.y, r.w, r.h };
    color(ui, rgb);
    SDL_RenderDrawRect(ui->r, &s);
}

void ui_clip(Ui *ui, const Rect *r) {
    if (!r) { SDL_RenderSetClipRect(ui->r, NULL); return; }
    SDL_Rect s = { r->x, r->y, r->w, r->h };
    SDL_RenderSetClipRect(ui->r, &s);
}

int ui_text_w(const Ui *ui, const char *s) { return (int)strlen(s) * ui->cw; }

int ui_text(Ui *ui, int x, int y, const char *s, uint32_t rgb) {
    SDL_SetTextureColorMod(ui->font, (Uint8)(rgb >> 16), (Uint8)(rgb >> 8), (Uint8)rgb);
    int x0 = x;
    for (; *s; s++, x += ui->cw) {
        unsigned c = (unsigned char)*s;
        if (c <= 32 || c > 126) continue;
        SDL_Rect from = { (int)(c - 32) * 6, 0, 6, 8 }, to = { x, y, 6 * ui->scale, 8 * ui->scale };
        SDL_RenderCopy(ui->r, ui->font, &from, &to);
    }
    return x - x0;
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
    char buf[128];
    int fit = r.w / ui->cw;
    if (fit <= 0) return;
    snprintf(buf, sizeof buf, "%s", s);
    if ((int)strlen(buf) > fit && fit < (int)sizeof buf) buf[fit] = 0;
    ui_text(ui, r.x + (r.w - ui_text_w(ui, buf)) / 2, r.y + (r.h - 8 * ui->scale) / 2, buf, rgb);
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
    ui_text(ui, r.x + ui->cw / 2, r.y + (r.h - 8 * ui->scale) / 2, buf, C_TEXT);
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
    SDL_Rect all = { area.x, area.y, area.w, area.h };
    int bar = ui->ch + 10;
    Rect r = rect(area.x + (area.w - w) / 2, area.y + (area.h - h) / 2, w, h);
    SDL_SetRenderDrawBlendMode(ui->r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ui->r, 8, 9, 12, 170);
    SDL_RenderFillRect(ui->r, &all);
    SDL_SetRenderDrawBlendMode(ui->r, SDL_BLENDMODE_NONE);
    ui_fill(ui, r, C_PANEL2);
    ui_fill(ui, rect(r.x, r.y, w, bar), C_PANEL);
    ui_text(ui, r.x + 12, r.y + 6, title, C_TEXT);
    *closed = ui_icon(ui, 94, rect(r.x + w - 40, r.y, 40, bar), ICON_CLOSE, C_CLOSE);
    ui_fill(ui, rect(r.x, r.y + bar, w, 1), C_LINE);
    ui_box(ui, r, C_ACCENT);
    return rect(r.x + 12, r.y + bar + 12, w - 24, h - bar - 24);
}
