/* gbstate.c - save states of a GbSys, and rewinding. */
#include "gbstate.h"
#include "gbvideo.h"
#include <stdlib.h>
#include <string.h>

/* Saving and loading are the same list of fields, so they can't disagree. A
   loaded number is kept in its range: a damaged file mustn't break anything. */
typedef struct { uint8_t *out; const uint8_t *in; size_t n; } Io;

static void mem(Io *x, uint8_t *p, size_t n) {
    if (x->out) memcpy(x->out + x->n, p, n);
    else if (x->in) memcpy(p, x->in + x->n, n);
    x->n += n;
}
static uint64_t raw(Io *x, uint64_t v, int n) {
    uint8_t b[8];
    for (int i = 0; i < n; i++) b[i] = (uint8_t)(v >> 8 * i);
    mem(x, b, (size_t)n);
    v = 0;
    while (n--) v = v << 8 | b[n];
    return v;
}
static void i32(Io *x, int *v, int lo, int hi) {
    int64_t r = (int64_t)raw(x, (uint32_t)*v, 4);
    if (r > 0x7FFFFFFF) r -= (int64_t)1 << 32;
    if (x->in) *v = (int)(r < lo ? lo : r > hi ? hi : r);
}
static void u32(Io *x, uint32_t *v, uint32_t hi) { uint32_t r = (uint32_t)raw(x, *v, 4); if (x->in) *v = r > hi ? hi : r; }
static void u16(Io *x, uint16_t *v) { uint16_t r = (uint16_t)raw(x, *v, 2); if (x->in) *v = r; }
static void u64(Io *x, uint64_t *v) { uint64_t r = raw(x, *v, 8); if (x->in) *v = r >> 46 ? 0 : r; }     /* (half a year) */
static void f32(Io *x, float *v) {
    uint32_t bits;
    float f;
    memcpy(&bits, v, 4);
    bits = (uint32_t)raw(x, bits, 4);
    memcpy(&f, &bits, 4);
    if (x->in) *v = f > -1e5f && f < 1e5f ? f : 0;             /* and not NaN */
}

static void channel(Io *x, GbChannel *c) {
    i32(x, &c->enabled, 0, 1); i32(x, &c->dac, 0, 1);
    i32(x, &c->length, 0, 256); i32(x, &c->length_en, 0, 1);
    i32(x, &c->timer, -(1 << 16), 1 << 30); i32(x, &c->freq, 0, 2047);
    i32(x, &c->duty, 0, 3); i32(x, &c->duty_pos, 0, 7);
    i32(x, &c->vol, 0, 15); i32(x, &c->env_init, 0, 15); i32(x, &c->env_up, 0, 1);
    i32(x, &c->env_period, 0, 7); i32(x, &c->env_timer, -8, 8); i32(x, &c->env_stopped, 0, 1);
    i32(x, &c->triggered, 0, 1);
    i32(x, &c->sw_period, 0, 7); i32(x, &c->sw_down, 0, 1); i32(x, &c->sw_shift, 0, 7); i32(x, &c->sw_timer, -8, 8);
    i32(x, &c->sw_en, 0, 1); i32(x, &c->sw_shadow, 0, 2047); i32(x, &c->sw_negated, 0, 1);
    i32(x, &c->wave_pos, 0, 31); i32(x, &c->wave_shift, 0, 4); i32(x, &c->wave_sample, 0, 15);
    u64(x, &c->wave_read_at); u16(x, &c->lfsr);
    if (x->in && c->enabled && c->timer < 1) c->timer = 1;     /* time must not go back */
    i32(x, &c->width7, 0, 1); i32(x, &c->div, 0, 7); i32(x, &c->shift, 0, 15);
}

static void sound(Io *x, GbApu *a, int same_rate) {
    for (int i = 0; i < 4; i++) channel(x, &a->ch[i]);
    mem(x, a->regs, sizeof a->regs); mem(x, a->wave, sizeof a->wave);
    i32(x, &a->power, 0, 1); i32(x, &a->fs_timer, 1, 8192); i32(x, &a->fs_step, 0, 7);
    u64(x, &a->clock);
    uint64_t pos = a->pos;                                     /* less than a sample */
    u64(x, &pos);
    if (x->in) a->pos = same_rate ? pos & 0xFFFFFFFFu : 0;
    i32(x, &a->last_l, -480, 480); i32(x, &a->last_r, -480, 480);
    for (int c = 0; c < 2; c++) {
        for (int i = 0; i < GB_BLIP_WIDTH; i++) f32(x, &a->buf[c][i]);
        f32(x, &a->integ[c]); f32(x, &a->hp[c]);
    }
    if (x->in) for (int c = 0; c < 2; c++) memset(a->buf[c] + GB_BLIP_WIDTH, 0, sizeof a->buf[c] - GB_BLIP_WIDTH * sizeof(float));
}

static void machine(Io *x, GbSys *s) {
    GbCpu *c = &s->cpu;
    uint8_t *const r[] = { &c->a, &c->f, &c->b, &c->c, &c->d, &c->e, &c->h, &c->l };
    int last = s->banks > 0 ? s->banks - 1 : 0, rate = s->sample_rate;
    for (int i = 0; i < 8; i++) mem(x, r[i], 1);
    u16(x, &c->sp); u16(x, &c->pc);
    i32(x, &c->ime, 0, 1); i32(x, &c->ime_next, 0, 1); i32(x, &c->halted, 0, 1); i32(x, &c->halt_bug, 0, 1);
    u64(x, &c->clocks);

    i32(x, &s->rom_bank, 0, last); i32(x, &s->bank_lo, 0, 255); i32(x, &s->bank_hi, 0, 255); i32(x, &s->ram_bank, 0, 15);
    i32(x, &s->low_bank, 0, last); i32(x, &s->mbc1_mode, 0, 1); i32(x, &s->ram_on, 0, 1); i32(x, &s->rumble, 0, 8);
    mem(x, s->vram, sizeof s->vram); mem(x, s->wram, sizeof s->wram);
    mem(x, s->eram, (size_t)s->ram_banks * 0x2000);
    mem(x, s->oam, sizeof s->oam); mem(x, s->hram, sizeof s->hram); mem(x, s->io, sizeof s->io);
    mem(x, &s->ie, 1); mem(x, &s->keys, 1);
    mem(x, s->rtc, 5); mem(x, s->rtc_latch, 5); u64(x, &s->rtc_at);

    u16(x, &s->div); mem(x, &s->tima, 1); mem(x, &s->tma, 1); mem(x, &s->tac, 1); i32(x, &s->tima_state, 0, 2);
    u32(x, &s->lcd_clock, GB_FRAME_CLOCKS - 1); u32(x, &s->lcd_next, GB_FRAME_CLOCKS); u32(x, &s->mode_at, GB_FRAME_CLOCKS);
    i32(x, &s->ly, 0, 153); i32(x, &s->mode, 0, 3); i32(x, &s->old_mode, 0, 3);
    i32(x, &s->lyc_hit, 0, 1); i32(x, &s->stat_line, 0, 1 << 8);
    u64(x, &s->real_clock);
    i32(x, &s->cgb, 0, 1); i32(x, &s->color, 0, 1); i32(x, &s->double_speed, 0, 1); i32(x, &s->key1_armed, 0, 1);
    mem(x, s->bg_pal, sizeof s->bg_pal); mem(x, s->obj_pal, sizeof s->obj_pal);
    u16(x, &s->hdma_from); u16(x, &s->hdma_to); i32(x, &s->hdma_left, 0, 128); i32(x, &s->hdma_on, 0, 1);
    u16(x, &s->dma_from); i32(x, &s->dma_at, 0, 161); i32(x, &s->dma_wait, 0, 1); i32(x, &s->dma_again, 0, 1);
    i32(x, &s->stall, 0, 1 << 16);
    for (int i = 0; i < 10; i++) { GbObj *o = &s->obj[i]; mem(x, &o->x, 1); mem(x, &o->attr, 1); mem(x, &o->lo, 1); mem(x, &o->hi, 1); }
    i32(x, &s->n_obj, 0, 10); i32(x, &s->drawn, 0, GB_SCREEN_W); i32(x, &s->blank, 0, 1);
    i32(x, &s->win_seen, 0, 1); i32(x, &s->win_x, GB_NO_WINDOW, GB_SCREEN_W); i32(x, &s->win_row, 0, GB_SCREEN_H);
    i32(x, &rate, 0, 1 << 24);
    sound(x, &s->apu, rate == s->sample_rate);
}

/* ---------------- states ---------------- */
#define HEADER 20
static const uint8_t MAGIC[8] = { 'S', '8', 'S', 'T', 'A', 'T', 'E', '1' };

static uint32_t rom_id(GbSys *s) {
    if (!s->rom_id) {
        uint32_t h = 2166136261u;
        for (size_t i = 0; i < s->rom_size; i++) h = (h ^ s->rom[i]) * 16777619u;
        s->rom_id = h ? h : 1;
    }
    return s->rom_id;
}
static void header(GbSys *s, uint8_t *h, size_t size) {
    Io x = { h, NULL, 0 };
    uint8_t magic[8];
    memcpy(magic, MAGIC, 8);
    mem(&x, magic, 8);
    raw(&x, s->rom_size, 4); raw(&x, rom_id(s), 4); raw(&x, size, 4);
}

size_t gb_state_save(GbSys *s, uint8_t *out) {
    if (!s->rom || s->is_gbs || s->ripped) return 0;
    Io x = { NULL, NULL, HEADER };
    if (!out) { machine(&x, s); return x.n; }
    size_t size = gb_state_save(s, NULL);
    gb_sys_run(s, NULL, 0);                                    /* the sound up to now */
    header(s, out, size);
    x.out = out;
    machine(&x, s);
    return size;
}

int gb_state_load(GbSys *s, const uint8_t *data, size_t size) {
    uint8_t h[HEADER];
    size_t want = gb_state_save(s, NULL);
    if (!want || size < HEADER || memcmp(data, MAGIC, 8)) return -1;
    header(s, h, want);
    if (memcmp(data + 8, h + 8, 8)) return -2;
    if (size != want || memcmp(data, h, HEADER)) return -1;
    Io x = { NULL, data, HEADER };
    machine(&x, s);
    s->color = s->cgb && (s->rom[0x143] & 0x80);
    gb_apu_set_model(&s->apu, s->cgb ? GB_MODEL_CGB : GB_MODEL_DMG);
    s->ram_on |= s->ram_always;
    if (s->rtc_at > s->real_clock) s->rtc_at = s->real_clock;
    s->frames_done = s->real_clock * (uint64_t)s->sample_rate / GB_CPU_HZ;
    s->pcm_len = 0;
    s->ram_dirty = 1;
    return 0;
}

/* ---------------- rewinding ---------------- */
/* ring: records of length, data, length, so they can be taken off at both ends.
   The data turns a state into the one before: counts of equal and different
   bytes (7 bits each, low first), with the XOR of the different ones */
static void put(GbRewind *r, size_t at, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; ) {
        size_t to = (r->start + at + i) % r->cap, k = r->cap - to < n - i ? r->cap - to : n - i;
        memcpy(r->ring + to, p + i, k);
        i += k;
    }
}
static void get(const GbRewind *r, size_t at, uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; ) {
        size_t from = (r->start + at + i) % r->cap, k = r->cap - from < n - i ? r->cap - from : n - i;
        memcpy(p + i, r->ring + from, k);
        i += k;
    }
}
static size_t length_at(const GbRewind *r, size_t at) {
    uint8_t b[4];
    get(r, at, b, 4);
    return b[0] | (size_t)b[1] << 8 | (size_t)b[2] << 16 | (size_t)b[3] << 24;
}
static size_t count(uint8_t *p, size_t v) {
    size_t n = 0;
    for (; v > 127; v >>= 7) p[n++] = (uint8_t)(v | 128);
    p[n++] = (uint8_t)v;
    return n;
}

/* the difference between r->cur and now, into out (2 * size + 16 is enough) */
static size_t difference(const uint8_t *a, const uint8_t *b, size_t size, uint8_t *out) {
    size_t n = 0;
    for (size_t i = 0; i < size; ) {
        size_t same = i;
        while (i + 64 <= size && !memcmp(a + i, b + i, 64)) i += 64;
        while (i < size && a[i] == b[i]) i++;
        size_t from = i, gap = 0;
        for (; i < size && gap < 4; i++) gap = a[i] == b[i] ? gap + 1 : 0;      /* short gaps aren't worth a new count */
        size_t len = i - from - gap;
        if (!len) break;
        n += count(out + n, from - same);
        n += count(out + n, len);
        for (size_t k = 0; k < len; k++) out[n++] = a[from + k] ^ b[from + k];
        i = from + len;
    }
    return n;
}
static size_t number(const uint8_t *p, size_t n, size_t *at) {
    size_t v = 0;
    for (int shift = 0; *at < n; shift += 7) {
        uint8_t b = p[(*at)++];
        v |= (size_t)(b & 127) << shift;
        if (b < 128) break;
    }
    return v;
}
static void apply(uint8_t *state, size_t size, const uint8_t *d, size_t n) {
    for (size_t at = 0, i = 0; at < n; ) {
        i += number(d, n, &at);
        for (size_t len = number(d, n, &at); len && i < size && at < n; len--) state[i++] ^= d[at++];
    }
}

int gb_rewind_init(GbRewind *r, size_t memory) {
    memset(r, 0, sizeof *r);
    r->ring = malloc(memory);
    r->cap = memory;
    return r->ring ? 0 : -1;
}
void gb_rewind_clear(GbRewind *r) { r->start = r->used = 0; r->have = 0; }
void gb_rewind_free(GbRewind *r) {
    free(r->ring); free(r->cur); free(r->work);
    memset(r, 0, sizeof *r);
}

void gb_rewind_push(GbRewind *r, GbSys *s) {
    size_t size = gb_state_save(s, NULL);
    if (!size || !r->ring) return;
    if (size != r->size) {                                     /* another game */
        free(r->cur); free(r->work);
        r->cur = malloc(size);
        r->work = malloc(3 * size + 16);                       /* a state, then a difference */
        r->size = r->cur && r->work ? size : 0;
        gb_rewind_clear(r);
        if (!r->size) return;
    }
    if (!r->have) { gb_state_save(s, r->cur); r->have = 1; return; }
    gb_state_save(s, r->work);
    uint8_t *d = r->work + size, b[4];
    size_t n = difference(r->cur, r->work, size, d);
    if (n + 8 > r->cap) gb_rewind_clear(r);
    else {
        while (r->used + n + 8 > r->cap) {                     /* forget the oldest */
            size_t old = length_at(r, 0) + 8;
            r->start = (r->start + old) % r->cap;
            r->used -= old;
        }
        for (int i = 0; i < 4; i++) b[i] = (uint8_t)(n >> 8 * i);
        put(r, r->used, b, 4); put(r, r->used + 4, d, n); put(r, r->used + 4 + n, b, 4);
        r->used += n + 8;
    }
    memcpy(r->cur, r->work, size);
    r->have = 1;
}

int gb_rewind_pop(GbRewind *r, GbSys *s) {
    if (!r->have || gb_state_load(s, r->cur, r->size)) return -1;
    if (!r->used) return 0;
    size_t n = length_at(r, r->used - 4);
    get(r, r->used - 4 - n, r->work, n);
    apply(r->cur, r->size, r->work, n);
    r->used -= n + 8;
    return 1;
}
