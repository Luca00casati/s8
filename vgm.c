/* vgm.c - play Game Boy VGM / VGZ files. */
#include "vgm.h"
#include "inflate.h"
#include <stdlib.h>
#include <string.h>

#define VGM_RATE 44100

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* UTF-16LE string at *p (NUL terminated) -> UTF-8; advances *p */
static void gd3_string(const uint8_t **p, const uint8_t *end, char *out, size_t size) {
    size_t o = 0;
    while (*p + 1 < end) {
        unsigned c = (*p)[0] | (*p)[1] << 8;
        *p += 2;
        if (!c) break;
        if (c >= 0xD800 && c < 0xDC00 && *p + 1 < end) {        /* surrogate pair */
            unsigned lo = (*p)[0] | (*p)[1] << 8;
            *p += 2;
            c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
        }
        char u[4];
        int n = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (n == 1) u[0] = (char)c;
        else if (n == 2) { u[0] = (char)(0xC0 | c >> 6); u[1] = (char)(0x80 | (c & 63)); }
        else if (n == 3) { u[0] = (char)(0xE0 | c >> 12); u[1] = (char)(0x80 | (c >> 6 & 63)); u[2] = (char)(0x80 | (c & 63)); }
        else { u[0] = (char)(0xF0 | c >> 18); u[1] = (char)(0x80 | (c >> 12 & 63)); u[2] = (char)(0x80 | (c >> 6 & 63)); u[3] = (char)(0x80 | (c & 63)); }
        if (o + (size_t)n < size) { memcpy(out + o, u, (size_t)n); o += (size_t)n; }
    }
    out[o] = 0;
}

static void read_gd3(VgmPlayer *v) {
    uint32_t rel = le32(v->data + 0x14);
    if (!rel) return;
    size_t off = 0x14 + (size_t)rel;
    if (off + 12 > v->size || memcmp(v->data + off, "Gd3 ", 4)) return;
    size_t len = le32(v->data + off + 8);
    const uint8_t *p = v->data + off + 12, *end = p + len;
    if (end > v->data + v->size) end = v->data + v->size;
    char skip[128];
    gd3_string(&p, end, v->title, sizeof v->title);     /* track name (en) */
    gd3_string(&p, end, skip, sizeof skip);             /* (jp) */
    gd3_string(&p, end, v->game, sizeof v->game);
    gd3_string(&p, end, skip, sizeof skip);
    gd3_string(&p, end, v->system, sizeof v->system);
    gd3_string(&p, end, skip, sizeof skip);
    gd3_string(&p, end, v->author, sizeof v->author);
    gd3_string(&p, end, skip, sizeof skip);
    gd3_string(&p, end, v->date, sizeof v->date);
    gd3_string(&p, end, v->ripper, sizeof v->ripper);
}

int vgm_load(VgmPlayer *v, const uint8_t *data, size_t size, int sample_rate) {
    memset(v, 0, sizeof *v);
    if (gz_is_gzip(data, size)) {
        if (gz_decompress(data, size, &v->data, &v->size, (size_t)64 << 20)) return -1;
    } else {
        v->data = malloc(size ? size : 1);
        if (!v->data) return -1;
        memcpy(v->data, data, size);
        v->size = size;
    }
    const uint8_t *d = v->data;
    if (v->size < 0x40 || memcmp(d, "Vgm ", 4)) { vgm_free(v); return -1; }
    v->version = le32(d + 8);
    if (v->version < 0x161 || v->size < 0x84 || !le32(d + 0x80)) { vgm_free(v); return -1; }  /* no DMG */
    v->end = 4 + (size_t)le32(d + 4);
    if (v->end > v->size || v->end < 0x40) v->end = v->size;
    uint32_t data_rel = le32(d + 0x34);
    v->start = data_rel ? 0x34 + (size_t)data_rel : 0x40;
    uint32_t loop_rel = le32(d + 0x1C);
    v->loop = loop_rel ? 0x1C + (size_t)loop_rel : 0;
    if (v->start >= v->end || (v->loop && (v->loop < v->start || v->loop >= v->end))) { vgm_free(v); return -1; }
    v->total_samples = le32(d + 0x18);
    v->loop_samples = le32(d + 0x20);
    v->frames_per_sample = (double)sample_rate / VGM_RATE;
    read_gd3(v);
    gb_apu_init(&v->apu, sample_rate);
    vgm_restart(v);
    return 0;
}

void vgm_restart(VgmPlayer *v) {
    int rate = v->apu.sample_rate;
    gb_apu_init(&v->apu, rate);
    v->pos = v->start;
    v->wait = 0;
    v->ended = 0;
    v->loops = 0;
}

/* run commands until the next wait; returns samples (44.1 kHz) to wait */
static uint32_t step(VgmPlayer *v) {
    const uint8_t *d = v->data;
    int jumps = 0;                                   /* a loop with no waits must not spin */
    for (;;) {
        if (v->pos >= v->end) goto end;
        uint8_t cmd = d[v->pos];
        size_t left = v->end - v->pos;
        switch (cmd) {
        case 0x61: if (left < 3) goto end; v->pos += 3; return (uint32_t)(d[v->pos - 2] | d[v->pos - 1] << 8);
        case 0x62: v->pos++; return 735;
        case 0x63: v->pos++; return 882;
        case 0x66: goto end;
        case 0xB3: {                                 /* Game Boy DMG write: aa dd */
            if (left < 3) goto end;
            uint8_t reg = d[v->pos + 1], val = d[v->pos + 2];
            v->pos += 3;
            /* a log records what reached the chip: wave RAM writes apply even
               while channel 3 plays (as in other VGM players) */
            if (reg & 0x80) continue;                /* second chip: not played */
            if (reg >= 0x20 && reg <= 0x2F) gb_apu_poke_wave(&v->apu, reg - 0x20, val);
            else if (reg <= 0x1F) gb_apu_write(&v->apu, (uint16_t)(0xFF10 + reg), val);
            continue;
        }
        case 0x67: {                                 /* data block: 67 66 tt ssssssss */
            if (left < 7) goto end;
            v->pos += 7 + (size_t)(le32(d + v->pos + 3) & 0x7FFFFFFF);
            continue;
        }
        case 0x68: v->pos += 12; continue;           /* PCM RAM write */
        case 0x90: case 0x91: case 0x95: v->pos += 5; continue;   /* DAC stream control */
        case 0x92: v->pos += 6; continue;
        case 0x93: v->pos += 11; continue;
        case 0x94: v->pos += 2; continue;
        }
        if (cmd >= 0x70 && cmd <= 0x7F) { v->pos++; return (uint32_t)(cmd - 0x6F); }
        if (cmd >= 0x80 && cmd <= 0x8F) { v->pos++; return (uint32_t)(cmd - 0x80); }
        /* other chips: skip by the command's length class */
        if (cmd >= 0x30 && cmd <= 0x3F) v->pos += 2;
        else if ((cmd >= 0x40 && cmd <= 0x4E) || (cmd >= 0x51 && cmd <= 0x5F) || (cmd >= 0xA0 && cmd <= 0xBF)) v->pos += 3;
        else if (cmd == 0x4F || cmd == 0x50) v->pos += 2;
        else if (cmd >= 0xC0 && cmd <= 0xDF) v->pos += 4;
        else if (cmd >= 0xE0) v->pos += 5;
        else v->pos++;                               /* unknown: skip one byte */
        continue;
    end:
        if (v->loop && ++jumps < 2) { v->pos = v->loop; v->loops++; if (!v->loop_samples) return 735; continue; }
        v->ended = 1;
        return 0;
    }
}

void vgm_render(VgmPlayer *v, int16_t *out, int frames) {
    long idle = 0;                                   /* steps in a row that took no time */
    while (frames > 0) {
        if (v->ended) { gb_apu_render(&v->apu, out, frames); return; }
        if (v->wait < 1) {
            uint32_t s = step(v);
            v->wait += s * v->frames_per_sample;
            /* a loop of only zero waits would never advance: stop (found by the fuzzer) */
            if (s == 0 && ++idle > (1L << 22)) v->ended = 1;
            else if (s) idle = 0;
            continue;
        }
        int n = (int)v->wait;
        if (n > frames) n = frames;
        gb_apu_render(&v->apu, out, n);
        out += 2 * n; frames -= n; v->wait -= n;
    }
}

void vgm_free(VgmPlayer *v) {
    free(v->data);
    v->data = NULL;
    v->size = 0;
}
