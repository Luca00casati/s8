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
typedef struct { uint8_t b[1024]; int n; int label[64]; int fix_at[128], fix_label[128], nfix, bad; } Asm;
static void B(Asm *a, int v) { a->b[a->n++] = (uint8_t)v; }
static void W16(Asm *a, int v) { B(a, v & 0xFF); B(a, v >> 8 & 0xFF); }
static void L(Asm *a, int id) { a->label[id] = a->n; }
static void JR(Asm *a, int op, int id) { B(a, op); a->fix_at[a->nfix] = a->n; a->fix_label[a->nfix++] = id; B(a, 0); }
static void resolve(Asm *a) {                  /* bad: a JR out of range */
    for (int i = 0; i < a->nfix; i++) {
        int d = a->label[a->fix_label[i]] - (a->fix_at[i] + 1);
        if (d < -128 || d > 127) a->bad = 1;
        a->b[a->fix_at[i]] = (uint8_t)d;
    }
}

enum { L_READB, L_PLAY, L_GO, L_NEXT, L_W, L_DONE, L_SKIP, L_LOOP };

/* The driver, assembled at `base`. Returns init/play addresses; the loop
   target (bank, address) is patched in by the caller at *loop_patch. With
   a hook address, every register write also calls it (c = register, a =
   value): the ROM's screen uses it to see notes. */
static int driver(Asm *a, int base, int hook, int *init, int *play, int *loop_patch) {
    memset(a, 0, sizeof *a);
    *init = base;                                   /* init: start of the data */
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
    int readb = base + a->label[L_READB];

    L(a, L_PLAY);                   /* play: one slot */
    *play = base + a->n;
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
    if (hook) { B(a, 0xCD); W16(a, hook); }                          /* call hook */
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


/* ---------------- ROM screen ---------------- */
#define HOOK        0x0068          /* register-write hook, after the vectors */
#define SCR_MAP     0x1000          /* background map image, 32x18 */
#define SCR_TILES   0x1400          /* tiles: blank, 4 meter tiles, the font */
#define RAM_FRAME   0xC004          /* frame counter; C005-C008 meter levels */
#define RAM_MIRROR  0xC100          /* last value written to each register */
#define T_FONT      5
#define METER_X(ch) (2 + 5 * (ch))  /* meters: 2 tiles wide, rows 6-13 */
#define METER_BOTTOM 13

/* An original 5x7 font: capitals, digits, a little punctuation. */
static const char FONT_CHARS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!',-.:?()&";
static const uint8_t FONT[][7] = {   /* 5x7, one row per byte */
    { 0x38, 0x44, 0x44, 0x7C, 0x44, 0x44, 0x44 },  /* A */
    { 0x78, 0x44, 0x44, 0x78, 0x44, 0x44, 0x78 },  /* B */
    { 0x38, 0x44, 0x40, 0x40, 0x40, 0x44, 0x38 },  /* C */
    { 0x78, 0x44, 0x44, 0x44, 0x44, 0x44, 0x78 },  /* D */
    { 0x7C, 0x40, 0x40, 0x78, 0x40, 0x40, 0x7C },  /* E */
    { 0x7C, 0x40, 0x40, 0x78, 0x40, 0x40, 0x40 },  /* F */
    { 0x38, 0x44, 0x40, 0x5C, 0x44, 0x44, 0x3C },  /* G */
    { 0x44, 0x44, 0x44, 0x7C, 0x44, 0x44, 0x44 },  /* H */
    { 0x38, 0x10, 0x10, 0x10, 0x10, 0x10, 0x38 },  /* I */
    { 0x1C, 0x08, 0x08, 0x08, 0x08, 0x48, 0x30 },  /* J */
    { 0x44, 0x48, 0x50, 0x60, 0x50, 0x48, 0x44 },  /* K */
    { 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x7C },  /* L */
    { 0x44, 0x6C, 0x54, 0x54, 0x44, 0x44, 0x44 },  /* M */
    { 0x44, 0x44, 0x64, 0x54, 0x4C, 0x44, 0x44 },  /* N */
    { 0x38, 0x44, 0x44, 0x44, 0x44, 0x44, 0x38 },  /* O */
    { 0x78, 0x44, 0x44, 0x78, 0x40, 0x40, 0x40 },  /* P */
    { 0x38, 0x44, 0x44, 0x44, 0x54, 0x48, 0x34 },  /* Q */
    { 0x78, 0x44, 0x44, 0x78, 0x50, 0x48, 0x44 },  /* R */
    { 0x3C, 0x40, 0x40, 0x38, 0x04, 0x04, 0x78 },  /* S */
    { 0x7C, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10 },  /* T */
    { 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x38 },  /* U */
    { 0x44, 0x44, 0x44, 0x44, 0x44, 0x28, 0x10 },  /* V */
    { 0x44, 0x44, 0x44, 0x54, 0x54, 0x54, 0x28 },  /* W */
    { 0x44, 0x44, 0x28, 0x10, 0x28, 0x44, 0x44 },  /* X */
    { 0x44, 0x44, 0x28, 0x10, 0x10, 0x10, 0x10 },  /* Y */
    { 0x7C, 0x04, 0x08, 0x10, 0x20, 0x40, 0x7C },  /* Z */
    { 0x38, 0x44, 0x4C, 0x54, 0x64, 0x44, 0x38 },  /* 0 */
    { 0x10, 0x30, 0x10, 0x10, 0x10, 0x10, 0x38 },  /* 1 */
    { 0x38, 0x44, 0x04, 0x08, 0x10, 0x20, 0x7C },  /* 2 */
    { 0x7C, 0x08, 0x10, 0x08, 0x04, 0x44, 0x38 },  /* 3 */
    { 0x08, 0x18, 0x28, 0x48, 0x7C, 0x08, 0x08 },  /* 4 */
    { 0x7C, 0x40, 0x78, 0x04, 0x04, 0x44, 0x38 },  /* 5 */
    { 0x18, 0x20, 0x40, 0x78, 0x44, 0x44, 0x38 },  /* 6 */
    { 0x7C, 0x04, 0x08, 0x10, 0x20, 0x20, 0x20 },  /* 7 */
    { 0x38, 0x44, 0x44, 0x38, 0x44, 0x44, 0x38 },  /* 8 */
    { 0x38, 0x44, 0x44, 0x3C, 0x04, 0x08, 0x30 },  /* 9 */
    { 0x10, 0x10, 0x10, 0x10, 0x10, 0x00, 0x10 },  /* ! */
    { 0x10, 0x10, 0x20, 0x00, 0x00, 0x00, 0x00 },  /* ' */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x20 },  /* , */
    { 0x00, 0x00, 0x00, 0x7C, 0x00, 0x00, 0x00 },  /* - */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10 },  /* . */
    { 0x00, 0x10, 0x00, 0x00, 0x00, 0x10, 0x00 },  /* : */
    { 0x38, 0x44, 0x04, 0x08, 0x10, 0x00, 0x10 },  /* ? */
    { 0x08, 0x10, 0x20, 0x20, 0x20, 0x10, 0x08 },  /* ( */
    { 0x20, 0x10, 0x08, 0x08, 0x08, 0x10, 0x20 },  /* ) */
    { 0x30, 0x48, 0x50, 0x20, 0x54, 0x48, 0x34 },  /* & */
};
#define SCR_TILES_LEN ((T_FONT + (int)sizeof FONT / 7) * 16)

static int font_tile(char ch) {
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
    if (ch == '_') ch = ' ';
    const char *p = ch && ch != ' ' ? strchr(FONT_CHARS, ch) : NULL;
    return p ? T_FONT + (int)(p - FONT_CHARS) : 0;
}

static void put_text(uint8_t *map, int row, const char *s, int n) {
    int x = (20 - n) / 2;                            /* centred on the 20-tile screen */
    for (int i = 0; i < n; i++) map[row * 32 + x + i] = (uint8_t)font_tile(s[i]);
}

/* tiles and background map, stored in bank 0 and copied at start */
static void rom_screen(uint8_t *rom, const char *title) {
    uint8_t *t = rom + SCR_TILES;
    for (int y = 0; y < 8; y++) {                    /* meter tiles in shade 2: half and full, */
        int on = y >= 4;                             /* left (1 px gap left) and right (gap right) */
        t[16 * 1 + 2 * y + 1] = on ? 0x7F : 0;
        t[16 * 2 + 2 * y + 1] = on ? 0xFE : 0;
        t[16 * 3 + 2 * y + 1] = y < 7 ? 0x7F : 0;    /* full: 1 px gap between steps */
        t[16 * 4 + 2 * y + 1] = y < 7 ? 0xFE : 0;
    }
    for (size_t g = 0; g < sizeof FONT / 7; g++)     /* font in shade 3: both planes */
        for (int y = 0; y < 7; y++)
            t[16 * (T_FONT + (int)g) + 2 * y] = t[16 * (T_FONT + (int)g) + 2 * y + 1] = FONT[g][y];

    uint8_t *map = rom + SCR_MAP;                    /* tile 0 (blank) everywhere else */
    const char *s = title ? title : "";
    int len = (int)strlen(s);
    if (len <= 18) put_text(map, 2, s, len);
    else {                                           /* two lines, split at a space */
        int cut = 18;
        while (cut > 8 && s[cut] != ' ' && s[cut] != '_') cut--;
        if (cut == 8) cut = 18;
        put_text(map, 1, s, cut);
        const char *r = s + cut + (s[cut] == ' ' || s[cut] == '_');
        int rl = (int)strlen(r);
        put_text(map, 3, r, rl > 18 ? 18 : rl);
    }
    static const char *const label[4] = { "PU1", "PU2", "WAV", "NOI" };
    for (int ch = 0; ch < 4; ch++)
        for (int i = 0; i < 3; i++) map[(METER_BOTTOM + 2) * 32 + METER_X(ch) + i] = (uint8_t)font_tile(label[ch][i]);
}

/* hl = src; de = dst; bc = len; copy */
static void copy_block(Asm *a, int src, int dst, int len, int lbl) {
    B(a, 0x21); W16(a, src);                         /* ld hl,src */
    B(a, 0x11); W16(a, dst);                         /* ld de,dst */
    B(a, 0x01); W16(a, len);                         /* ld bc,len */
    L(a, lbl);
    B(a, 0x2A);                                      /* ld a,[hl+] */
    B(a, 0x12);                                      /* ld [de],a */
    B(a, 0x13);                                      /* inc de */
    B(a, 0x0B);                                      /* dec bc */
    B(a, 0x78);                                      /* ld a,b */
    B(a, 0xB1);                                      /* or c */
    JR(a, 0x20, lbl);                                /* jr nz */
}

/* One channel's meter, run in vblank: a note (trigger bit in the mirrored
   NRx4) sets the level to the channel's volume, then it falls one step
   every 4 frames; drawn as a bar of half-tile steps, 0-15. */
static void meter(Asm *a, int ch, int lb) {
    static const int TRIG[4] = { 0x14, 0x19, 0x1E, 0x23 }, VOL[4] = { 0x12, 0x17, 0x1C, 0x21 };
    enum { DECAY, DRAW, ZERO, SET, ROW, PART, PUT, NC };
    int lvl = RAM_FRAME + 1 + ch;
    B(a, 0xFA); W16(a, RAM_MIRROR + TRIG[ch]);       /* ld a,[NRx4 mirror] */
    B(a, 0xCB); B(a, 0x7F);                          /* bit 7,a: a note? */
    JR(a, 0x28, lb + DECAY);                         /* jr z,.decay */
    B(a, 0xCB); B(a, 0xBF);                          /* res 7,a: seen */
    B(a, 0xEA); W16(a, RAM_MIRROR + TRIG[ch]);       /* ld [NRx4 mirror],a */
    B(a, 0xFA); W16(a, RAM_MIRROR + VOL[ch]);        /* ld a,[volume register] */
    if (ch == 2) {                                   /* wave: NR32 output level */
        B(a, 0xE6); B(a, 0x60);                      /* and $60 */
        JR(a, 0x28, lb + SET);                       /* jr z: muted, a = 0 */
        B(a, 0xFE); B(a, 0x20);                      /* cp $20 */
        B(a, 0x3E); B(a, 15);                        /* ld a,15 (100%) */
        JR(a, 0x28, lb + SET);
        B(a, 0x3E); B(a, 8);                         /* ld a,8 (50%, 25%) */
    } else {
        B(a, 0xCB); B(a, 0x37);                      /* swap a */
        B(a, 0xE6); B(a, 0x0F);                      /* and $0F: initial volume */
    }
    L(a, lb + SET);
    B(a, 0xEA); W16(a, lvl);                         /* ld [level],a */
    JR(a, 0x18, lb + DRAW);
    L(a, lb + DECAY);
    B(a, 0xFA); W16(a, RAM_FRAME);                   /* ld a,[frame] */
    B(a, 0xE6); B(a, 3);                             /* and 3 */
    JR(a, 0x20, lb + DRAW);
    B(a, 0xFA); W16(a, lvl);                         /* ld a,[level] */
    B(a, 0xB7);                                      /* or a */
    JR(a, 0x28, lb + DRAW);
    B(a, 0x3D);                                      /* dec a */
    B(a, 0xEA); W16(a, lvl);                         /* ld [level],a */
    L(a, lb + DRAW);
    B(a, 0xFA); W16(a, lvl);                         /* ld a,[level] */
    B(a, 0x47);                                      /* ld b,a: half-tiles left */
    B(a, 0x21); W16(a, 0x9800 + METER_BOTTOM * 32 + METER_X(ch));   /* ld hl,bottom */
    B(a, 0x0E); B(a, 8);                             /* ld c,8 rows */
    L(a, lb + ROW);
    B(a, 0x78);                                      /* ld a,b */
    B(a, 0xFE); B(a, 2);                             /* cp 2 */
    JR(a, 0x38, lb + PART);                          /* jr c: 0 or 1 left */
    B(a, 0x05); B(a, 0x05);                          /* dec b; dec b */
    B(a, 0x3E); B(a, 3);                             /* ld a,3: full tile */
    JR(a, 0x18, lb + PUT);
    L(a, lb + PART);
    B(a, 0x06); B(a, 0);                             /* ld b,0  (a = 0 blank, 1 half) */
    L(a, lb + PUT);
    B(a, 0x22);                                      /* ld [hl+],a: left tile */
    B(a, 0xB7);                                      /* or a */
    JR(a, 0x28, lb + NC);                            /* jr z: blank on the right too */
    B(a, 0x3C);                                      /* inc a: right tile */
    L(a, lb + NC);
    B(a, 0x32);                                      /* ld [hl-],a */
    B(a, 0x7D);                                      /* ld a,l */
    B(a, 0xD6); B(a, 32);                            /* sub 32: up a row */
    B(a, 0x6F);                                      /* ld l,a */
    B(a, 0x30); B(a, 1);                             /* jr nc,+1 */
    B(a, 0x25);                                      /* dec h */
    B(a, 0x0D);                                      /* dec c */
    JR(a, 0x20, lb + ROW);                           /* jr nz,.row */
}

/* Nintendo's boot logo: the boot ROM refuses cartridges without it, so every
   Game Boy homebrew tool writes it into the header (as RGBDS's rgbfix does). */
static const uint8_t BOOT_LOGO[48] = {
    0xCE,0xED,0x66,0x66,0xCC,0x0D,0x00,0x0B,0x03,0x73,0x00,0x83,0x00,0x0C,0x00,0x0D,
    0x00,0x08,0x11,0x1F,0x88,0x89,0x00,0x0E,0xDC,0xCC,0x6E,0xE6,0xDD,0xDD,0xD9,0x99,
    0xBB,0xBB,0x67,0x63,0x6E,0x0E,0xEC,0xCC,0xDD,0xDC,0x99,0x9F,0xBB,0xB9,0x33,0x3E };

int gbt_export_rom(const GbtSong *s, const char *path, const char *title) {
    Log log;
    size_t song_start;
    uint64_t end_clock;
    if (capture(s, &log, &song_start, &end_clock)) { free(log.w); return -1; }
    Buf data = {0};
    size_t loop_at = 0;
    encode_slots(&log, song_start, end_clock, &data, &loop_at);
    free(log.w);
    if (data.failed) { free(data.b); return -1; }

    size_t size = 0x8000;                               /* power of two, >= 32 KB */
    while (size < DATA_ROM + data.n) size *= 2;
    if (size > (size_t)8 << 20) { free(data.b); return -1; }   /* MBC5 maximum */
    uint8_t *rom = calloc(1, size);
    if (!rom) { free(data.b); return -1; }

    /* the screen: title, and a meter per channel that jumps on each note */
    rom_screen(rom, title);

    /* start code at $0150, interrupt handler, then the driver */
    Asm st;
    memset(&st, 0, sizeof st);
    enum { L_WAIT = 0, L_COPY = 1, L_CLR = 2, L_MAIN = 3, L_VB = 4, L_LEAVE = 5 };
    B(&st, 0xF3);                                       /* di */
    B(&st, 0x31); W16(&st, 0xDFFF);                     /* ld sp,$DFFF */
    L(&st, L_WAIT);
    B(&st, 0xF0); B(&st, 0x44);                         /* ldh a,[LY] */
    B(&st, 0xFE); B(&st, 144);                          /* cp 144 */
    JR(&st, 0x38, L_WAIT);                              /* jr c,.wait */
    B(&st, 0xAF);                                       /* xor a */
    B(&st, 0xE0); B(&st, 0x40);                         /* ldh [LCDC],a: LCD off in vblank */
    copy_block(&st, SCR_TILES, 0x8000, SCR_TILES_LEN, L_COPY);
    copy_block(&st, SCR_MAP, 0x9800, 32 * 18, 6);
    B(&st, 0x21); W16(&st, RAM_MIRROR);                 /* ld hl,mirror: clear it */
    B(&st, 0xAF);                                       /* xor a */
    B(&st, 0x06); B(&st, 0);                            /* ld b,0 (256) */
    L(&st, L_CLR);
    B(&st, 0x22);                                       /* ld [hl+],a */
    B(&st, 0x05);                                       /* dec b */
    JR(&st, 0x20, L_CLR);                               /* jr nz */
    for (int ch = 0; ch < 5; ch++) { B(&st, 0xEA); W16(&st, RAM_FRAME + ch); }   /* frame, levels = 0 */
    B(&st, 0x3E); B(&st, 0xE4);                         /* ld a,$E4 */
    B(&st, 0xE0); B(&st, 0x47);                         /* ldh [BGP],a: 4 shades */
    B(&st, 0x3E); B(&st, 0x91);                         /* ld a,$91 */
    B(&st, 0xE0); B(&st, 0x40);                         /* ldh [LCDC],a: on */
    int call_init = st.n;
    B(&st, 0xCD); W16(&st, 0);                          /* call init (patched) */
    B(&st, 0x3E); B(&st, 256 - 8);                      /* ld a,248 */
    B(&st, 0xE0); B(&st, 0x06);                         /* ldh [TMA],a */
    B(&st, 0x3E); B(&st, 0x04);                         /* ld a,4: 4096 Hz -> 512 Hz */
    B(&st, 0xE0); B(&st, 0x07);                         /* ldh [TAC],a */
    B(&st, 0x3E); B(&st, 0x04);                         /* ld a,4 */
    B(&st, 0xE0); B(&st, 0xFF);                         /* ldh [IE],a: timer */
    B(&st, 0xAF);                                       /* xor a */
    B(&st, 0xE0); B(&st, 0x0F);                         /* ldh [IF],a */
    B(&st, 0xFB);                                       /* ei */
    /* main loop: once per frame, in vblank, update the meters */
    L(&st, L_MAIN);
    L(&st, L_VB);
    B(&st, 0xF0); B(&st, 0x44);                         /* ldh a,[LY] */
    B(&st, 0xFE); B(&st, 144);                          /* cp 144 */
    JR(&st, 0x38, L_VB);                                /* jr c: not in vblank yet */
    B(&st, 0x21); W16(&st, RAM_FRAME);                  /* ld hl,frame */
    B(&st, 0x34);                                       /* inc [hl] */
    B(&st, 0xF3);                                       /* di: VRAM writes stay in vblank */
    for (int ch = 0; ch < 4; ch++) meter(&st, ch, 8 + ch * 8);
    B(&st, 0xFB);                                       /* ei */
    L(&st, L_LEAVE);
    B(&st, 0xF0); B(&st, 0x44);                         /* ldh a,[LY] */
    B(&st, 0xFE); B(&st, 144);                          /* cp 144 */
    JR(&st, 0x30, L_LEAVE);                             /* jr nc: still in vblank */
    B(&st, 0xC3); W16(&st, 0x150 + st.label[L_MAIN]);  /* jp main (too far for jr) */
    int isr = 0x150 + st.n;
    B(&st, 0xF5); B(&st, 0xC5); B(&st, 0xD5); B(&st, 0xE5);   /* push af bc de hl */
    int call_play = st.n;
    B(&st, 0xCD); W16(&st, 0);                          /* call play (patched) */
    B(&st, 0xE1); B(&st, 0xD1); B(&st, 0xC1); B(&st, 0xF1);   /* pop hl de bc af */
    B(&st, 0xD9);                                       /* reti */
    resolve(&st);
    int drv_base = 0x150 + st.n;
    Asm a;
    int init, play, loop_patch;
    driver(&a, drv_base, HOOK, &init, &play, &loop_patch);
    if (st.bad || a.bad || drv_base + a.n > SCR_MAP) { free(rom); free(data.b); return -1; }
    size_t loop_rom = DATA_ROM + loop_at;
    a.b[loop_patch] = (uint8_t)(loop_rom / 0x4000);
    a.b[loop_patch + 8] = (uint8_t)(0x4000 + loop_rom % 0x4000);
    a.b[loop_patch + 10] = (uint8_t)((0x4000 + loop_rom % 0x4000) >> 8);
    st.b[call_init + 1] = (uint8_t)init; st.b[call_init + 2] = (uint8_t)(init >> 8);
    st.b[call_play + 1] = (uint8_t)play; st.b[call_play + 2] = (uint8_t)(play >> 8);
    /* hook: mirror each register write into RAM (c = register, a = value) */
    static const uint8_t hook[] = { 0xE5, 0x26, RAM_MIRROR >> 8, 0x69, 0x77, 0xE1, 0xC9 };
    memcpy(rom + HOOK, hook, sizeof hook);           /* push hl; ld h,$C1; ld l,c; ld [hl],a; pop hl; ret */

    for (int v = 0x40; v <= 0x60; v += 8) rom[v] = 0xD9;   /* unused interrupts: reti */
    rom[0x50] = 0xC3; rom[0x51] = (uint8_t)isr; rom[0x52] = (uint8_t)(isr >> 8);   /* timer */
    rom[0x100] = 0x00; rom[0x101] = 0xC3; rom[0x102] = 0x50; rom[0x103] = 0x01;     /* nop; jp $150 */
    memcpy(rom + 0x104, BOOT_LOGO, sizeof BOOT_LOGO);
    for (int i = 0; i < 15 && title && title[i]; i++) {   /* title: upper-case ASCII */
        char ch = title[i];
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
        rom[0x134 + i] = (uint8_t)(ch >= 32 && ch < 127 ? ch : ' ');
    }
    rom[0x143] = 0x00;                                  /* DMG game */
    rom[0x147] = 0x19;                                  /* MBC5 */
    int code = 0;
    while (((size_t)0x8000 << code) < size) code++;
    rom[0x148] = (uint8_t)code;
    rom[0x14A] = 0x01;                                  /* non-Japanese */
    memcpy(rom + 0x150, st.b, (size_t)st.n);
    memcpy(rom + drv_base, a.b, (size_t)a.n);
    memcpy(rom + DATA_ROM, data.b, data.n);
    free(data.b);
    uint8_t x = 0;                                      /* header checksum (checked by the boot ROM) */
    for (int i = 0x134; i <= 0x14C; i++) x = (uint8_t)(x - rom[i] - 1);
    rom[0x14D] = x;
    unsigned sum = 0;                                   /* global checksum (not checked) */
    for (size_t i = 0; i < size; i++) if (i != 0x14E && i != 0x14F) sum += rom[i];
    rom[0x14E] = (uint8_t)(sum >> 8); rom[0x14F] = (uint8_t)sum;

    Buf o = { rom, size, size, 0 };
    int r = save(path, &o);
    free(rom);
    return r;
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
    driver(&a, LOAD, 0, &init, &play, &loop_patch);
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
