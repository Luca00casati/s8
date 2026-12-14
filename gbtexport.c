/* gbtexport.c - export a tracker song as .vgm or .gbs.
 *
 * The song is rendered with every sound register write logged (with its
 * clock). VGM is that log at 44.1 kHz timing. GBS is the log replayed by a
 * small sound driver in Game Boy machine code (below): a 512 Hz timer
 * interrupt calls it, and each call performs one slot's writes. Songs play
 * once through and then loop.
 */
#include "gbtrack.h"
#include <stdlib.h>
#include <string.h>

/* ---------------- capture ---------------- */
typedef struct { uint64_t clock; uint16_t addr; uint8_t value; } Write;
typedef struct { Write *w; size_t n, cap; int failed; } Log;

static void log_write(void *user, uint64_t clock, uint16_t addr, uint8_t value) {
    Log *l = user;
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 4096;
        Write *p = realloc(l->w, cap * sizeof *p);
        if (!p) { l->failed = 1; return; }
        l->w = p; l->cap = cap;
    }
    l->w[l->n].clock = clock; l->w[l->n].addr = addr; l->w[l->n].value = value;
    l->n++;
}

/* does a phrase the song can reach use a kit instrument? */
int gbt_song_uses_kits(const GbtSong *s) {
    for (int row = 0; row < GBT_SONG_ROWS; row++)
        for (int ch = 0; ch < GBT_CHANNELS; ch++) {
            int c = s->song[row][ch];
            if (c >= GBT_NUM_CHAINS) continue;
            for (int k = 0; k < GBT_ROWS; k++) {
                int p = s->chains[c].phrase[k];
                if (p >= GBT_NUM_PHRASES) continue;
                for (int r = 0; r < GBT_ROWS; r++) {
                    int in = s->phrases[p].row[r].instr;
                    if (in < GBT_NUM_INSTR && s->instr[in].kit < GBT_NUM_KITS) return 1;
                }
            }
        }
    return 0;
}

/* Render the song once through with logging. The power-on writes come
   first at clock 0, then the song from *song_start (index) at clock 0;
   *end_clock is the end of the pass. Returns 0 or -1. */
static int capture(const GbtSong *s, Log *log, size_t *song_start, uint64_t *end_clock) {
    GbtPlayer *p = malloc(sizeof *p);
    if (!p) return -1;
    memset(log, 0, sizeof *log);
    gbt_init_logged(p, s, 44100, log_write, log);
    uint64_t play_clock = p->apu.clock;
    *song_start = log->n;
    gbt_play(p, 0);
    static int16_t scratch[2 * 1024];
    long frames = 0, max = 44100L * 600;
    while (gbt_loops(p) < 1 && frames < max) { gbt_render(p, scratch, 1024); frames += 1024; }
    *end_clock = p->apu.clock - play_clock;
    free(p);
    for (size_t i = 0; i < log->n; i++)                  /* song time starts at 0 */
        log->w[i].clock = i < *song_start ? 0 : log->w[i].clock - play_clock;
    return log->failed ? -1 : 0;
}

/* ---------------- byte buffer ---------------- */
typedef struct { uint8_t *b; size_t n, cap; int failed; } Buf;
static void emit(Buf *o, uint8_t v) {
    if (o->n == o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 65536;
        uint8_t *p = realloc(o->b, cap);
        if (!p) { o->failed = 1; return; }
        o->b = p; o->cap = cap;
    }
    o->b[o->n++] = v;
}
static void emit32(Buf *o, uint32_t v) { for (int i = 0; i < 4; i++) emit(o, (uint8_t)(v >> 8 * i)); }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i); }

static int save(const char *path, const Buf *o) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int ok = fwrite(o->b, 1, o->n, f) == o->n;
    if (fclose(f)) ok = 0;
    return ok ? 0 : -1;
}

/* ---------------- VGM ---------------- */
static uint64_t to_samples(uint64_t clock) { return clock * 44100 / GB_CPU_HZ; }

static void vgm_wait(Buf *o, uint64_t n) {
    while (n) {
        if (n <= 16) { emit(o, (uint8_t)(0x70 + n - 1)); return; }
        uint32_t w = n > 65535 ? 65535 : (uint32_t)n;
        emit(o, 0x61); emit(o, (uint8_t)w); emit(o, (uint8_t)(w >> 8));
        n -= w;
    }
}

static void gd3_str(Buf *o, const char *s) {            /* ASCII/UTF-8 subset -> UTF-16LE */
    for (; s && *s; s++) { emit(o, (uint8_t)*s); emit(o, 0); }
    emit(o, 0); emit(o, 0);
}

int gbt_export_vgm(const GbtSong *s, const char *path, const char *title) {
    Log log;
    size_t song_start;
    uint64_t end_clock;
    if (capture(s, &log, &song_start, &end_clock)) { free(log.w); return -1; }
    Buf o = {0};
    for (int i = 0; i < 0x100; i++) emit(&o, 0);
    memcpy(o.b, "Vgm ", 4);
    put32(o.b + 0x08, 0x171);
    put32(o.b + 0x34, 0x100 - 0x34);
    put32(o.b + 0x80, GB_CPU_HZ);                        /* Game Boy DMG */
    uint64_t now = 0;
    size_t loop_off = 0;
    for (size_t i = 0; i < log.n; i++) {
        if (i == song_start) loop_off = o.n;
        uint64_t t = to_samples(log.w[i].clock);
        if (t > now) { vgm_wait(&o, t - now); now = t; }
        emit(&o, 0xB3); emit(&o, (uint8_t)(log.w[i].addr - 0xFF10)); emit(&o, log.w[i].value);
    }
    if (!loop_off) loop_off = o.n;
    uint64_t end = to_samples(end_clock);
    if (end > now) vgm_wait(&o, end - now);
    emit(&o, 0x66);
    size_t gd3 = o.n;
    emit32(&o, 0x20336447); emit32(&o, 0x100); emit32(&o, 0);   /* "Gd3 ", version, length */
    size_t gstart = o.n;
    const char *tags[11] = { title ? title : "s8 song", "", "", "", "Game Boy", "", "", "", "", "s8", "Made with s8" };
    for (int t = 0; t < 11; t++) gd3_str(&o, tags[t]);
    if (o.failed) { free(o.b); free(log.w); return -1; }
    put32(o.b + gd3 + 8, (uint32_t)(o.n - gstart));
    put32(o.b + 0x04, (uint32_t)(o.n - 4));
    put32(o.b + 0x14, (uint32_t)(gd3 - 0x14));
    put32(o.b + 0x18, (uint32_t)end);
    put32(o.b + 0x1C, (uint32_t)(loop_off - 0x1C));
    put32(o.b + 0x20, (uint32_t)end);
    int r = save(path, &o);
    free(o.b); free(log.w);
    return r;
}

/* ---------------- GBS ---------------- */
#define SLOT_CLOCKS 8192            /* 512 Hz: TAC 4 (4096 Hz) with TMA 248 */
#define LOAD        0x0400
#define DATA_ROM    0x4000          /* slot data starts in bank 1 */
#define RAM_WAIT    0xC000
#define RAM_BANK    0xC001
#define RAM_PTR     0xC002

/* tiny assembler: bytes + forward JR fixups */
typedef struct { uint8_t b[256]; int n; int label[16]; int fix_at[16], fix_label[16], nfix; } Asm;
static void B(Asm *a, int v) { a->b[a->n++] = (uint8_t)v; }
static void W16(Asm *a, int v) { B(a, v & 0xFF); B(a, v >> 8 & 0xFF); }
static void L(Asm *a, int id) { a->label[id] = a->n; }
static void JR(Asm *a, int op, int id) { B(a, op); a->fix_at[a->nfix] = a->n; a->fix_label[a->nfix++] = id; B(a, 0); }
static void resolve(Asm *a) {
    for (int i = 0; i < a->nfix; i++) a->b[a->fix_at[i]] = (uint8_t)(a->label[a->fix_label[i]] - (a->fix_at[i] + 1));
}

enum { L_READB, L_PLAY, L_GO, L_NEXT, L_W, L_DONE, L_SKIP, L_LOOP };

/* The driver, assembled at LOAD. Returns init/play addresses; the loop
   target (bank, address) is patched in by the caller at *loop_patch. */
static int driver(Asm *a, int *init, int *play, int *loop_patch) {
    memset(a, 0, sizeof *a);
    *init = LOAD;                                   /* init: start of the data */
    B(a, 0xAF);                                                      /* xor a */
    B(a, 0xEA); W16(a, RAM_WAIT);                                    /* ld [wait],a */
    B(a, 0x3E); B(a, DATA_ROM / 0x4000);                             /* ld a,bank */
    B(a, 0xEA); W16(a, RAM_BANK);                                    /* ld [bank],a */
    B(a, 0xEA); W16(a, 0x2000);                                      /* ld [2000],a */
    B(a, 0xAF);                                                      /* xor a */
    B(a, 0xEA); W16(a, RAM_PTR);                                     /* ld [ptr],a */
    B(a, 0x3E); B(a, 0x40);                                          /* ld a,$40 */
    B(a, 0xEA); W16(a, RAM_PTR + 1);                                 /* ld [ptr+1],a */
    B(a, 0xC9);                                                      /* ret */

    L(a, L_READB);                  /* readb: a = [hl+], crossing banks at $8000 */
    B(a, 0x2A);                                                      /* ld a,[hl+] */
    B(a, 0xCB); B(a, 0x7C);                                          /* bit 7,h */
    B(a, 0xC8);                                                      /* ret z */
    B(a, 0xF5);                                                      /* push af */
    B(a, 0x26); B(a, 0x40);                                          /* ld h,$40 */
    B(a, 0xFA); W16(a, RAM_BANK);                                    /* ld a,[bank] */
    B(a, 0x3C);                                                      /* inc a */
    B(a, 0xEA); W16(a, RAM_BANK);                                    /* ld [bank],a */
    B(a, 0xEA); W16(a, 0x2000);                                      /* ld [2000],a */
    B(a, 0xF1);                                                      /* pop af */
    B(a, 0xC9);                                                      /* ret */
    int readb = LOAD + a->label[L_READB];

    L(a, L_PLAY);                   /* play: one slot */
    *play = LOAD + a->n;
    B(a, 0xFA); W16(a, RAM_WAIT);                                    /* ld a,[wait] */
    B(a, 0xB7);                                                      /* or a */
    JR(a, 0x28, L_GO);                                               /* jr z,.go */
    B(a, 0x3D);                                                      /* dec a */
    B(a, 0xEA); W16(a, RAM_WAIT);                                    /* ld [wait],a */
    B(a, 0xC9);                                                      /* ret */
    L(a, L_GO);
    B(a, 0xFA); W16(a, RAM_BANK);                                    /* ld a,[bank] */
    B(a, 0xEA); W16(a, 0x2000);                                      /* ld [2000],a */
    B(a, 0xFA); W16(a, RAM_PTR);                                     /* ld a,[ptr] */
    B(a, 0x6F);                                                      /* ld l,a */
    B(a, 0xFA); W16(a, RAM_PTR + 1);                                 /* ld a,[ptr+1] */
    B(a, 0x67);                                                      /* ld h,a */
    L(a, L_NEXT);
    B(a, 0xCD); W16(a, readb);                                       /* call readb */
    B(a, 0xFE); B(a, 0xFF);                                          /* cp $FF */
    JR(a, 0x28, L_LOOP);                                             /* jr z,.loop */
    B(a, 0xCB); B(a, 0x7F);                                          /* bit 7,a */
    JR(a, 0x20, L_SKIP);                                             /* jr nz,.skip */
    B(a, 0xB7);                                                      /* or a */
    JR(a, 0x28, L_DONE);                                             /* jr z,.done */
    B(a, 0x47);                                                      /* ld b,a */
    L(a, L_W);
    B(a, 0xCD); W16(a, readb);                                       /* call readb */
    B(a, 0x4F);                                                      /* ld c,a */
    B(a, 0xCD); W16(a, readb);                                       /* call readb */
    B(a, 0xE2);                                                      /* ld [$ff00+c],a */
    B(a, 0x05);                                                      /* dec b */
    JR(a, 0x20, L_W);                                                /* jr nz,.w */
    L(a, L_DONE);
    B(a, 0x7D);                                                      /* ld a,l */
    B(a, 0xEA); W16(a, RAM_PTR);                                     /* ld [ptr],a */
    B(a, 0x7C);                                                      /* ld a,h */
    B(a, 0xEA); W16(a, RAM_PTR + 1);                                 /* ld [ptr+1],a */
    B(a, 0xC9);                                                      /* ret */
    L(a, L_SKIP);                   /* $80|k: this slot and k-1 more are empty */
    B(a, 0xE6); B(a, 0x7F);                                          /* and $7f */
    B(a, 0x3D);                                                      /* dec a */
    B(a, 0xEA); W16(a, RAM_WAIT);                                    /* ld [wait],a */
    JR(a, 0x18, L_DONE);                                             /* jr .done */
    L(a, L_LOOP);                   /* $FF: back to the loop point */
    B(a, 0x3E); *loop_patch = a->n; B(a, 0);                         /* ld a,LOOPBANK */
    B(a, 0xEA); W16(a, RAM_BANK);                                    /* ld [bank],a */
    B(a, 0xEA); W16(a, 0x2000);                                      /* ld [2000],a */
    B(a, 0x2E); B(a, 0);                                             /* ld l,LOOPLO */
    B(a, 0x26); B(a, 0);                                             /* ld h,LOOPHI */
    JR(a, 0x18, L_NEXT);                                             /* jr .next */
    resolve(a);
    return 0;
}

/* Encode the log as slots. On a DMG the CPU can't write wave RAM while
   channel 3 plays, so a wave change is wrapped the way real drivers do it:
   DAC off, write, DAC on, retrigger. */
static void encode_slots(const Log *log, size_t song_start, uint64_t end_clock, Buf *d, size_t *loop_at) {
    uint64_t end_slot = end_clock / SLOT_CLOCKS + 1;
    size_t i = 0;
    int ch3_on = 0, nr34 = 0x80;
    uint8_t pending[1024];
    for (uint64_t slot = 0; slot <= end_slot; slot++) {
        if (slot == 1) *loop_at = d->n;                  /* slot 0 = power-on, song from slot 1 */
        int np = 0;
        while (i < log->n && (i < song_start ? 0 : 1 + log->w[i].clock / SLOT_CLOCKS) <= slot) {
            const Write *w = &log->w[i];
            if (w->addr >= 0xFF30 && ch3_on) {           /* a wave RAM group while playing */
                pending[np++] = 0x1A; pending[np++] = 0x00;
                while (i < log->n && log->w[i].addr >= 0xFF30 && log->w[i].clock == w->clock) {
                    pending[np++] = (uint8_t)(log->w[i].addr & 0xFF); pending[np++] = log->w[i].value;
                    i++;
                }
                pending[np++] = 0x1A; pending[np++] = 0x80;
                pending[np++] = 0x1E; pending[np++] = (uint8_t)(nr34 | 0x80);
                continue;
            }
            if (w->addr == 0xFF1A && !(w->value & 0x80)) ch3_on = 0;
            if (w->addr == 0xFF1E) { nr34 = w->value & 0x47; if (w->value & 0x80) ch3_on = 1; }
            pending[np++] = (uint8_t)(w->addr & 0xFF); pending[np++] = w->value;
            i++;
            if (np >= (int)sizeof pending - 16) break;
        }
        if (!np) {                                       /* run of empty slots */
            uint64_t k = 1;
            while (slot + k <= end_slot && k < 126 &&   /* 0x80|127 would be 0xFF, the loop marker */
                   !(i < log->n && (i < song_start ? 0 : 1 + log->w[i].clock / SLOT_CLOCKS) <= slot + k)) k++;
            if (slot == 0) k = 1;
            emit(d, (uint8_t)(0x80 | k));
            slot += k - 1;
            continue;
        }
        for (int at = 0; at < np; ) {                    /* at most 127 writes per count byte */
            int n = (np - at) / 2 > 127 ? 127 : (np - at) / 2;
            emit(d, (uint8_t)n);
            for (int k = 0; k < 2 * n; k++) emit(d, pending[at + k]);
            at += 2 * n;
        }
    }
    emit(d, 0xFF);
}

static void str32(uint8_t *dst, const char *s) {
    memset(dst, 0, 32);
    for (int i = 0; s && s[i] && i < 31; i++) dst[i] = (uint8_t)s[i];
}

int gbt_export_gbs(const GbtSong *s, const char *path, const char *title) {
    Log log;
    size_t song_start;
    uint64_t end_clock;
    if (capture(s, &log, &song_start, &end_clock)) { free(log.w); return -1; }
    Buf data = {0};
    size_t loop_at = 0;
    encode_slots(&log, song_start, end_clock, &data, &loop_at);
    free(log.w);
    if (data.failed) { free(data.b); return -1; }

    Asm a;
    int init, play, loop_patch;
    driver(&a, &init, &play, &loop_patch);
    size_t loop_rom = DATA_ROM + loop_at;
    a.b[loop_patch] = (uint8_t)(loop_rom / 0x4000);
    a.b[loop_patch + 4 + 3 + 1] = (uint8_t)(0x4000 + loop_rom % 0x4000);          /* ld l,LO */
    a.b[loop_patch + 4 + 3 + 3] = (uint8_t)((0x4000 + loop_rom % 0x4000) >> 8);   /* ld h,HI */

    size_t rom_size = DATA_ROM + data.n;
    Buf o = {0};
    for (size_t i = 0; i < 0x70 + (rom_size - LOAD); i++) emit(&o, 0);
    if (o.failed) { free(o.b); free(data.b); return -1; }
    uint8_t *h = o.b;
    memcpy(h, "GBS", 3);
    h[3] = 1; h[4] = 1; h[5] = 1;                       /* version, 1 song, first 1 */
    h[6] = LOAD & 0xFF; h[7] = LOAD >> 8;
    h[8] = (uint8_t)init; h[9] = (uint8_t)(init >> 8);
    h[10] = (uint8_t)play; h[11] = (uint8_t)(play >> 8);
    h[12] = 0xFE; h[13] = 0xFF;                         /* SP */
    h[14] = 256 - 8; h[15] = 0x04;                      /* 4096 Hz / 8 = 512 Hz */
    str32(h + 0x10, title ? title : "s8 song");
    str32(h + 0x30, "s8 tracker");
    str32(h + 0x50, "");
    memcpy(o.b + 0x70, a.b, (size_t)a.n);
    memcpy(o.b + 0x70 + (DATA_ROM - LOAD), data.b, data.n);
    int r = save(path, &o);
    free(o.b); free(data.b);
    return r;
}
