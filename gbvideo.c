/* gbvideo.c - Game Boy and Game Boy Color picture unit.
 *
 * A line is drawn from left to right as time passes: when the game changes a
 * register in the middle of a line, what the beam already drew stays. Nothing
 * is computed per dot, only at mode changes and register writes.
 */
#include "gbvideo.h"

enum { LCDC = 0x40, STAT, SCY, SCX, LY_, LYC, DMA, BGP, OBP0, OBP1, WY, WX };

/* ---------------- interrupts ---------------- */
static void stat_level(GbSys *s, int level) {
    if (level && !s->stat_line) s->io[0x0F] |= 0x02;
    s->stat_line = level;
}

void gb_video_stat(GbSys *s) {
    static const uint8_t ENABLE[4] = { 0x08, 0x10, 0x20, 0 };
    int en = s->io[STAT];
    if (s->is_gbs || !(s->io[LCDC] & 0x80)) return;
    s->lyc_hit = s->ly == s->io[LYC];
    stat_level(s, ((en & 0x40) && s->lyc_hit) || (en & ENABLE[s->mode]));
}

/* interrupts come first; the CPU reads the new mode 4 clocks later */
int gb_video_status(const GbSys *s) {
    if (!(s->io[LCDC] & 0x80) || s->lcd_clock - s->mode_at >= 4) return s->lyc_hit << 2 | s->mode;
    int new_line = s->mode == 2 || (s->mode == 1 && s->old_mode == 0);
    return (new_line ? 0 : s->lyc_hit << 2) | s->old_mode;
}
static void set_mode(GbSys *s, int mode) { s->old_mode = s->mode; s->mode = mode; s->mode_at = s->lcd_next; }

/* ---------------- objects ---------------- */
/* the (up to) 10 objects of this line, in order of priority; returns how many
   dots fetching them adds to mode 3 */
static int find_objects(GbSys *s) {
    int h = s->io[LCDC] & 4 ? 16 : 8, extra = 0;
    uint32_t tiles = 0;                                        /* background tiles already waited for */
    s->n_obj = 0;
    for (int i = 0; i < 40 && s->n_obj < 10; i++) {
        const uint8_t *o = s->oam + i * 4;
        int row = s->ly + 16 - o[0];
        if (row < 0 || row >= h) continue;
        int tile = h == 16 ? o[2] & 0xFE : o[2], attr = o[3];
        if (attr & 0x40) row = h - 1 - row;
        const uint8_t *t = s->vram + (s->color && (attr & 8) ? 0x2000 : 0) + tile * 16 + row * 2;
        GbObj n = { o[1], (uint8_t)attr, t[0], t[1] };
        int at = s->n_obj++;
        if (!s->color || (s->io[0x6C] & 1))                    /* DMG: the leftmost is on top */
            for (; at > 0 && s->obj[at - 1].x > n.x; at--) s->obj[at] = s->obj[at - 1];
        s->obj[at] = n;
    }
    if (!s->color && !(s->io[LCDC] & 2)) return 0;
    for (int i = 0; i < s->n_obj; i++) {
        int x = s->obj[i].x, in = (x + s->io[SCX]) & 7, tile = ((x + s->io[SCX]) & 0xFF) >> 3;
        if (x >= 168) continue;
        extra += 6;
        if (!(tiles >> tile & 1) && in < 5) extra += 5 - in;
        tiles |= 1u << tile;
    }
    return extra;
}

/* ---------------- pixels ---------------- */
static uint16_t color_of(const uint8_t *pal, int n) { return (uint16_t)((pal[n * 2] | pal[n * 2 + 1] << 8) & 0x7FFF); }

static void draw(GbSys *s, int to) {
    const uint8_t *io = s->io;
    if (s->ly >= GB_SCREEN_H) return;
    int lcdc = io[LCDC], color = s->color;
    uint16_t *out = s->screen + s->ly * GB_SCREEN_W;
    int tile_at = -1, attr = 0, lo = 0, hi = 0;                /* the background tile row in use */
    for (int x = s->drawn; x < to; x++) {
        int bg = 0, window = 0, px = 0, py = 0;
        if ((lcdc & 0x20) && s->win_seen && (color || (lcdc & 1))) {
            if (s->win_x == GB_NO_WINDOW && x + 7 >= io[WX] && io[WX] < 167) { s->win_x = io[WX] - 7; s->win_row++; }
            if (s->win_x != GB_NO_WINDOW) { window = 1; px = x - s->win_x; py = s->win_row - 1; }
        }
        if (!window) { px = (x + io[SCX]) & 255; py = (s->ly + io[SCY]) & 255; }
        if (color || (lcdc & 1)) {
            int map = (lcdc & (window ? 0x40 : 8) ? 0x1C00 : 0x1800) + (py >> 3) * 32 + (px >> 3);
            if (map != tile_at) {
                int n = s->vram[map], row = py & 7;
                tile_at = map;
                attr = color ? s->vram[0x2000 + map] : 0;
                if (attr & 0x40) row = 7 - row;
                const uint8_t *t = s->vram + (lcdc & 0x10 || n > 127 ? 0 : 0x1000) + n * 16 + row * 2 + (attr & 8 ? 0x2000 : 0);
                lo = t[0]; hi = t[1];
            }
            int bit = attr & 0x20 ? px & 7 : 7 - (px & 7);
            bg = (lo >> bit & 1) | (hi >> bit & 1) << 1;
        }
        const GbObj *o = NULL;
        int ob = 0;
        if (lcdc & 2)
            for (int i = 0; i < s->n_obj; i++) {
                int col = x + 8 - s->obj[i].x;
                if (col < 0 || col > 7) continue;
                int bit = s->obj[i].attr & 0x20 ? col : 7 - col;
                ob = (s->obj[i].lo >> bit & 1) | (s->obj[i].hi >> bit & 1) << 1;
                if (ob) { o = &s->obj[i]; break; }
            }
        if (o && bg && (color ? (lcdc & 1) && ((attr | o->attr) & 0x80) : o->attr & 0x80)) o = NULL;
        if (color) out[x] = o ? color_of(s->obj_pal + (o->attr & 7) * 8, ob) : color_of(s->bg_pal + (attr & 7) * 8, bg);
        else if (o) out[x] = s->dmg_colors[o->attr & 0x10 ? 2 : 1][io[o->attr & 0x10 ? OBP1 : OBP0] >> ob * 2 & 3];
        else out[x] = s->dmg_colors[0][lcdc & 1 ? io[BGP] >> bg * 2 & 3 : 0];
    }
    s->drawn = to;
}

void gb_video_sync(GbSys *s) {
    if (!s->screen || s->mode != 3 || s->blank) return;
    int x = (int)(s->lcd_clock % GB_LINE_CLOCKS) - 80 - 12 - (s->io[SCX] & 7);
    if (x > GB_SCREEN_W) x = GB_SCREEN_W;
    if (x > s->drawn) draw(s, x);
}

/* x^e for 0 <= x, without libm: exp(e ln x) as series */
static double power(double x, double e) {
    if (x <= 0) return 0;
    int k = 0;
    while (x > 2) { x /= 2; k++; }
    while (x < 1) { x *= 2; k--; }
    double y = (x - 1) / (x + 1), y2 = y * y, t = y, ln = 0;
    for (int i = 1; i < 40; i += 2) { ln += t / i; t *= y2; }
    double v = e * (2 * ln + k * 0.6931471805599453), s = 1;
    int halves = 0;
    while (v > 0.5 || v < -0.5) { v /= 2; halves++; }
    t = 1;
    for (int i = 1; i < 20; i++) { t *= v / i; s += t; }
    while (halves--) s *= s;
    return s;
}

/* the GBA's screen: dark (gamma 4 against the usual 2.2), colours mixed */
static uint32_t gba_rgb(uint32_t r, uint32_t g, uint32_t b) {
    double lr = r / 31.0, lg = g / 31.0, lb = b / 31.0, out[3];
    lr *= lr; lr *= lr; lg *= lg; lg *= lg; lb *= lb; lb *= lb;
    double mix[3] = { (255 * lr + 50 * lg) / 255, (10 * lr + 230 * lg + 30 * lb) / 255, (50 * lr + 10 * lg + 220 * lb) / 255 };
    for (int i = 0; i < 3; i++) {
        out[i] = power(mix[i], 1 / 2.2) * 255 * 255 / 280 + 0.5;
        if (out[i] > 255) out[i] = 255;
    }
    return (uint32_t)out[0] << 16 | (uint32_t)out[1] << 8 | (uint32_t)out[2];
}

uint32_t gb_sys_rgb(uint16_t color, int lcd) {
    uint32_t r = color & 31, g = color >> 5 & 31, b = color >> 10 & 31;
    if (lcd == 2) return gba_rgb(r, g, b);
    if (!lcd) return (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2);
    uint32_t R = r * 26 + g * 4 + b * 2, G = g * 24 + b * 8, B = r * 6 + g * 4 + b * 22;
    if (R > 960) R = 960;
    if (G > 960) G = 960;
    if (B > 960) B = 960;
    return (R >> 2) << 16 | (G >> 2) << 8 | B >> 2;
}

static void white(GbSys *s) {
    uint16_t c = s->color ? 0x7FFF : s->dmg_colors[0][0];
    if (s->screen) for (int i = 0; i < GB_SCREEN_W * GB_SCREEN_H; i++) s->screen[i] = c;
}

/* ---------------- modes and lines ---------------- */
void gb_video_event(GbSys *s) {
    if (s->lcd_clock >= GB_FRAME_CLOCKS) { s->lcd_clock -= GB_FRAME_CLOCKS; s->lcd_next = 0; }
    int line = (int)(s->lcd_next / GB_LINE_CLOCKS), dot = (int)(s->lcd_next % GB_LINE_CLOCKS);
    uint32_t start = (uint32_t)line * GB_LINE_CLOCKS;
    if (line < 144 && dot == 0) {                              /* a line begins: looking for objects */
        if (line == 0) { s->win_seen = 0; s->win_row = 0; }
        s->ly = line; set_mode(s, 2);
        if (line == s->io[WY]) s->win_seen = 1;
        s->lcd_next = start + 80;
    } else if (line < 144 && dot == 80) {                      /* drawing */
        set_mode(s, 3); s->drawn = 0; s->win_x = GB_NO_WINDOW;
        int len = 172 + (s->io[SCX] & 7) + (find_objects(s) & ~3);
        if ((s->io[LCDC] & 0x20) && s->win_seen && s->io[WX] < 167 && (s->color || (s->io[LCDC] & 1))) len += 6;
        if (len > 289) len = 289;
        s->lcd_next = start + 80 + (uint32_t)len;
    } else if (line < 144) {                                   /* horizontal blank */
        if (s->screen && !s->blank) draw(s, GB_SCREEN_W);
        set_mode(s, 0);
        s->lcd_next = start + GB_LINE_CLOCKS;
        if (s->hdma_on) gb_sys_hblank_dma(s);
    } else if (line == 144) {                                  /* vertical blank */
        s->ly = line;
        s->io[0x0F] |= 0x01;
        s->video_frames++;
        s->blank = 0;
        if (s->io[STAT] & 0x20 && !s->is_gbs) stat_level(s, 1);    /* "mode 2" fires here too */
        set_mode(s, 1);
        s->lcd_next = start + GB_LINE_CLOCKS;
    } else if (line == 153 && dot == 0) {                      /* 153 shows for a moment, then 0 */
        s->ly = 153;
        s->lcd_next = start + 4;
    } else {
        s->ly = line == 153 ? 0 : line;
        s->lcd_next = start + GB_LINE_CLOCKS;
    }
    gb_video_stat(s);
}

void gb_video_place(GbSys *s) {
    uint32_t at = s->lcd_clock % GB_FRAME_CLOCKS, start = at - at % GB_LINE_CLOCKS;
    int line = (int)(at / GB_LINE_CLOCKS), dot = (int)(at % GB_LINE_CLOCKS);
    s->lcd_clock = at;
    s->ly = line == 153 && dot >= 4 ? 0 : line;
    s->mode_at = start;
    s->old_mode = s->mode = line >= 144 ? 1 : dot < 80 ? 2 : dot < 252 ? 3 : 0;
    s->lcd_next = start + (line == 153 && dot < 4 ? 4 : s->mode == 2 ? 80 : s->mode == 3 ? 252 : GB_LINE_CLOCKS);
    s->drawn = 0; s->n_obj = 0; s->win_x = GB_NO_WINDOW;
}

void gb_video_power(GbSys *s, int on) {
    s->ly = s->mode = s->old_mode = 0;
    s->lcd_clock = s->mode_at = 0;
    if (on) {                                                  /* the first line has no mode 2 */
        s->lcd_clock = 4;
        s->lcd_next = 80;
        s->win_seen = s->io[WY] == 0; s->win_row = 0;
        s->blank = 1;                                          /* and the first frame isn't shown */
        gb_video_stat(s);
    } else {
        s->stat_line = s->lyc_hit && (s->io[STAT] & 0x40);
        white(s);
    }
}
