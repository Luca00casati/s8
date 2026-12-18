/* gbrip.c - find the music inside a Game Boy ROM: see gbrip.h. */
#include "gbrip.h"
#include "gbvideo.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FRAME        70224
#define TRACE_FRAMES 5400             /* 90 s of the game */
#define TRY_FRAMES   90               /* a number's first try */
#define LONG_FRAMES  1200             /* then 20 s of what worked */
#define RETURN_TO    0xFEA0           /* where routines return to: nothing is there */
#define MAX_FN       4096
#define SHOTS        3                /* snapshots of the game, at: */
static const int SHOT_AT[SHOTS] = { 1500, 2600, 4200 };
#define MAX_CAND     24
#define MAX_TRACKS   512

/* a function the game called: bank << 16 | address */
typedef struct {
    int used, key, calls, depth;      /* depth: of its first call */
    long sound, vars;                 /* sound writes inside it; player variables set inside it */
    unsigned sound_mark, var_mark;
    uint8_t seen[8][32];              /* values each register (a f b c d e h l) was called with */
    uint8_t r[8];                     /* registers (a f b c d e h l) and bank of the last call */
    int bank;
} Fn;

typedef struct { uint32_t *at; int n; } Reads;       /* ROM bytes a track read, sorted by time */

typedef struct {
    GbSys g, snap, shot[SHOTS];
    uint8_t *rom;
    void (*bus_write)(void *, uint16_t, uint8_t);
    uint8_t (*bus_read)(void *, uint16_t);
    void (*log)(void *, const char *);
    void *log_user;
    /* tracing the game */
    Fn fn[MAX_FN];
    struct { Fn *f; uint16_t sp; } stack[256];
    int depth, player, inside;        /* player: key, or -1; inside: its stack index, or -1 */
    long sound, player_calls;
    unsigned mark;
    uint8_t player_r[8];
    int player_bank;
    uint64_t player_at;
    int n_shot;
    uint8_t var[65536];               /* 1 = the player reads it, 2 = and the game writes it */
    uint8_t value_seen[65536];        /* number of different values the game wrote */
    uint8_t value[65536];
    uint8_t not_bank[65536];          /* ever different from the bank of the sound code */
    int sound_bank;                   /* bank that wrote sound in this call of the player */
    uint32_t gap[4096];               /* clocks between calls of the player */
    int n_gap;
    uint16_t lo[256], hi[256];        /* extent of the code that writes sound, per bank */
    uint8_t *code;                    /* per ROM byte: executed */
    /* experiments */
    uint8_t *known, *now;             /* per ROM byte: read with no song started; read in this one */
    Reads got;
    int stop, learn, frame, notes, last_note, channels, odd, code_reads;
    int rich;
    int bank_var, need_bank;          /* need_bank: notes from another bank don't count */
    int lax;                          /* the player itself reads odd places */
} Rip;

/* call a function, with the song's number in register reg (0 a, 2 b ... 7 l), or set a variable */
typedef struct { int call, at, bank; uint8_t r[8]; int score, reg; } Trigger;
typedef struct { uint8_t id, trig; int bank, music, notes, frames, drop; Reads reads; } Found;

/* what a GbSys needs to play the result */
struct GbRipped {
    GbSys snap;
    int player, n, music, bank_var;
    uint32_t period;                  /* clocks between calls of the player */
    uint64_t next;
    uint8_t r[8];
    int rbank;
    Trigger trig[4];
    struct { uint8_t id, trig; int bank; char name[64]; } track[MAX_TRACKS];
};

static void say(Rip *x, const char *fmt, ...) {
    char line[200];
    va_list ap;
    if (!x->log) return;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    x->log(x->log_user, line);
}

static int is_ram(uint16_t a) { return (a >= 0xA000 && a < 0xE000) || (a >= 0xFF80 && a < 0xFFFF); }
static int bank_of(const GbSys *g, uint16_t pc) { return pc < 0x4000 ? 0 : pc < 0x8000 ? g->rom_bank : 255; }
static size_t rom_at(const GbSys *g, uint16_t a) { return a < 0x4000 ? a : (size_t)g->rom_bank * 0x4000 + (a - 0x4000); }
static int on_stack(const GbSys *g, uint16_t a) { return a >= (uint16_t)(g->cpu.sp - 2) && a <= g->cpu.sp + 1; }
static void get_regs(const GbCpu *c, uint8_t *r) {
    r[0] = c->a; r[1] = c->f; r[2] = c->b; r[3] = c->c; r[4] = c->d; r[5] = c->e; r[6] = c->h; r[7] = c->l;
}
static void set_regs(GbCpu *c, const uint8_t *r) {
    c->a = r[0]; c->f = r[1]; c->b = r[2]; c->c = r[3]; c->d = r[4]; c->e = r[5]; c->h = r[6]; c->l = r[7];
}

/* ---------------- 1. watch the game ---------------- */
static Fn *fn_get(Rip *x, int key) {
    unsigned h = (unsigned)key * 2654435761u >> 20;
    for (int i = 0; i < MAX_FN; i++, h = (h + 1) & (MAX_FN - 1)) {
        if (!x->fn[h].used) { x->fn[h].used = 1; x->fn[h].key = key; return &x->fn[h]; }
        if (x->fn[h].key == key) return &x->fn[h];
    }
    return NULL;
}

static void trace_sound(void *user, uint16_t a, uint8_t v) {
    Rip *x = user;
    (void)a; (void)v;
    x->sound++; x->mark++;
    for (int i = 0; i < x->depth; i++) {
        Fn *f = x->stack[i].f;
        if (f && f->sound_mark != x->mark) { f->sound_mark = x->mark; f->sound++; }
    }
    if (x->inside >= 0 && x->g.cpu.pc >= 0x150) {
        int b = bank_of(&x->g, x->g.cpu.pc) & 255;
        if (!x->hi[b] || x->g.cpu.pc < x->lo[b]) x->lo[b] = x->g.cpu.pc;
        if (x->g.cpu.pc > x->hi[b]) x->hi[b] = x->g.cpu.pc;
        if (b && b < 255) x->sound_bank = b;
    }
}

static uint8_t trace_read(void *user, uint16_t a) {
    Rip *x = (Rip *)user;                              /* GbSys is its first member */
    uint16_t pc = x->g.cpu.pc;
    if (a == pc && a < 0x8000 && rom_at(&x->g, a) < x->g.rom_size) x->code[rom_at(&x->g, a)] = 1;
    if (x->inside >= 0 && is_ram(a) && !on_stack(&x->g, a)) {
        int b = bank_of(&x->g, pc) & 255;              /* read by code near the code that writes sound */
        if (x->hi[b] && pc + 0x600 >= x->lo[b] && pc <= x->hi[b] + 0x600) x->var[a] |= 1;
    }
    return x->bus_read(user, a);
}

static void trace_write(void *user, uint16_t a, uint8_t v) {
    Rip *x = (Rip *)user;
    if (x->player >= 0 && x->inside < 0 && is_ram(a) && (x->var[a] & 1) && !on_stack(&x->g, a)) {
        if (!(x->var[a] & 2)) { x->var[a] |= 2; x->value_seen[a] = 1; }
        else if (x->value[a] != v && x->value_seen[a] < 255) x->value_seen[a]++;
        x->value[a] = v;
        x->mark++;
        for (int i = 0; i < x->depth; i++) {
            Fn *f = x->stack[i].f;
            if (f && f->var_mark != x->mark) { f->var_mark = x->mark; f->vars++; }
        }
    }
    x->bus_write(user, a, v);
}

static int buttons(uint64_t frame) {                   /* start, A, and now and then a direction */
    static const uint8_t MOVE[4] = { GB_KEY_DOWN, GB_KEY_RIGHT, GB_KEY_UP, GB_KEY_LEFT };
    int ph = (int)(frame % 60);
    if (frame < 720) return 0;                         /* let the intro and title play */
    if (ph < 5) return frame / 60 % 3 == 2 ? MOVE[frame / 180 % 4] : GB_KEY_START;
    return ph >= 30 && ph < 35 ? GB_KEY_A : 0;
}

/* one instruction of the game, keeping track of calls and returns */
static void trace_step(Rip *x) {
    GbSys *g = &x->g;
    GbCpu *c = &g->cpu;
    uint16_t pc = c->pc, sp = c->sp;
    int ime = c->ime, asleep = c->halted;
    uint8_t op = asleep ? 0 : x->bus_read(g, pc);
    gb_cpu_step(c);
    while (x->depth && c->sp > x->stack[x->depth - 1].sp) {
        x->depth--;
        if (x->depth == x->inside) {
            x->inside = -1;
            if (x->n_shot < SHOTS && g->real_clock / FRAME >= (uint64_t)SHOT_AT[x->n_shot]) x->shot[x->n_shot++] = *g;
            if (x->sound_bank)                         /* which variables always name this bank? */
                for (int a = 0xC000; a < 0xFFFF; a = a == 0xDFFF ? 0xFF80 : a + 1)
                    if (!x->not_bank[a] && x->bus_read(g, (uint16_t)a) != x->sound_bank) x->not_bank[a] = 1;
        }
    }
    if (c->sp != (uint16_t)(sp - 2)) return;
    int irq = ime && !c->ime && op != 0xF3 && c->pc >= 0x40 && c->pc <= 0x60 && !(c->pc & 7);
    if (!irq && op != 0xCD && (op & 0xE7) != 0xC4 && (op & 0xC7) != 0xC7) return;
    if (x->depth == (int)(sizeof x->stack / sizeof x->stack[0])) return;
    Fn *f = fn_get(x, bank_of(g, c->pc) << 16 | c->pc);
    if (f) {
        if (!f->calls++) f->depth = x->depth;
        get_regs(c, f->r);
        for (int k = 0; k < 8; k++) f->seen[k][f->r[k] >> 3] |= (uint8_t)(1 << (f->r[k] & 7));
        f->bank = g->rom_bank;
        if (f->key == x->player && x->inside < 0) {
            x->inside = x->depth;
            x->sound_bank = 0;
            if (x->player_calls && x->n_gap < 4096) x->gap[x->n_gap++] = (uint32_t)(g->real_clock - x->player_at);
            if (!x->player_calls++) { get_regs(c, x->player_r); x->player_bank = g->rom_bank; }
            x->player_at = g->real_clock;
        }
    }
    x->stack[x->depth].f = f; x->stack[x->depth++].sp = c->sp;
}

/* a game for both machines is searched as a Game Boy one: less to get wrong */
static int machine(const uint8_t *rom) { return (rom[0x143] & 0xC0) == 0xC0 ? 1 : -1; }

static void boot(Rip *x) {
    x->g.cgb_pref = machine(x->rom);
    gb_sys_load_rom(&x->g, x->rom, x->g.rom_size, 8000);
    x->g.sound_write = trace_sound; x->g.sound_user = x;
    x->bus_read = x->g.cpu.read; x->bus_write = x->g.cpu.write;
    x->g.cpu.read = trace_read; x->g.cpu.write = trace_write;
    x->depth = 0; x->inside = -1; x->sound = x->player_calls = 0;
    memset(x->fn, 0, sizeof x->fn);
}

static void run_game(Rip *x, int until) {
    while (x->g.real_clock < (uint64_t)until * FRAME) {
        x->g.keys = (uint8_t)buttons(x->g.real_clock / FRAME);
        trace_step(x);
    }
}

/* ---------------- 2. experiments from a snapshot ---------------- */
static void try_sound(void *user, uint16_t a, uint8_t v) {
    Rip *x = user;
    int r = a - 0xFF10;
    if ((r == 4 || r == 9 || r == 14 || r == 19) && (v & 0x80)) {
        x->notes++; x->last_note = x->frame; x->channels |= 1 << r / 5;
        if (x->need_bank > 0 && bank_of(&x->g, x->g.cpu.pc) != x->need_bank) x->stop = 1;
    }
}

static uint8_t try_read(void *user, uint16_t a) {
    Rip *x = (Rip *)user;
    if (a < 0x8000 && a != x->g.cpu.pc) {              /* data, not instructions */
        size_t at = rom_at(&x->g, a);
        if (at < x->g.rom_size && !x->now[at]) {
            x->now[at] = 1;
            if (x->learn) x->known[at] = 1;
            else if (!x->known[at]) {
                if (x->got.n < 16384) x->got.at[x->got.n++] = (uint32_t)at;
                if (x->code[at]) x->code_reads++;
                if (at < 0x150) x->odd++;
            }
        }
    } else if ((a >= 0x8000 && a < 0xA000) || (a >= 0xE000 && a < 0xFF00)) x->odd++;
    return x->bus_read(user, a);
}

/* call a routine of the game; 0, or -1 if it doesn't come back */
static int call(Rip *x, int key, long budget) {
    GbSys *g = &x->g;
    GbCpu *c = &g->cpu;
    uint16_t to = (uint16_t)key, sp = c->sp;
    if (to >= 0x4000 && to < 0x8000) g->rom_bank = key >> 16;
    c->ime = c->ime_next = c->halted = 0;
    g->ie = 0;
    c->sp = (uint16_t)(sp - 2);
    x->bus_write(g, c->sp, RETURN_TO & 0xFF);
    x->bus_write(g, (uint16_t)(c->sp + 1), RETURN_TO >> 8);
    c->pc = to;
    for (uint64_t end = c->clocks + (uint64_t)budget; c->pc != RETURN_TO; ) {
        gb_cpu_step(c);
        if (c->clocks > end || c->halted) return -1;
    }
    return c->sp == sp ? 0 : -1;
}

static void fresh(Rip *x, const GbSys *from) {
    x->g = *from;
    x->g.sound_write = try_sound; x->g.sound_user = x;
    x->g.cpu.read = try_read; x->g.cpu.write = x->bus_write;
    memset(x->now, 0, x->g.rom_size);
    x->got.n = x->frame = x->notes = x->last_note = x->channels = x->odd = x->code_reads = x->stop = 0;
    x->need_bank = 0;
}

static int play_frames(Rip *x, int n) {
    for (int end = x->frame + n; x->frame < end; x->frame++) {
        x->g.lcd_clock = 144 * 456; gb_video_place(&x->g);
        x->g.io[0x0F] = 0;
        set_regs(&x->g.cpu, x->player_r);
        if (x->player_bank) x->g.rom_bank = x->player_bank;
        if (call(x, x->player, 3 * FRAME << x->g.double_speed) || x->stop || (x->odd && !x->lax && !x->learn)) return -1;
        if (n > TRY_FRAMES && x->frame - x->last_note > 240) break;          /* over */
    }
    return 0;
}

static int start_song(Rip *x, const Trigger *t, int id, int bank) {
    if (bank >= 0) x->bus_write(&x->g, (uint16_t)x->bank_var, (uint8_t)bank);
    if (!t->call) { x->bus_write(&x->g, (uint16_t)t->at, (uint8_t)id); return 0; }
    uint8_t r[8];
    memcpy(r, t->r, 8);
    r[t->reg] = (uint8_t)id;
    set_regs(&x->g.cpu, r);
    x->g.rom_bank = t->bank;
    return call(x, t->at, 400000);
}

static uint32_t reads_hash(const Reads *r) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < r->n; i++) h = (h ^ r->at[i]) * 16777619u;
    return h;
}

/* does the number start something? */
static int try_id(Rip *x, const GbSys *from, const Trigger *t, int id, int bank, int frames) {
    fresh(x, from);
    x->need_bank = bank;
    if (start_song(x, t, id, bank) || play_frames(x, frames)) return 0;
    return x->got.n >= 6 && x->notes >= 1 && (x->lax || !x->odd) && x->code_reads * 20 <= x->got.n;
}

static int bits(const uint8_t *m) { int n = 0; for (int i = 0; i < 256; i++) n += m[i >> 3] >> (i & 7) & 1; return n; }

/* how many different things do these numbers start? (x->rich: of them, with
   several channels and notes, as music has) */
static int count_songs(Rip *x, const Trigger *t, int bank, const uint8_t *only, int step) {
    uint32_t seen[256];
    int n = 0;
    x->rich = 0;
    for (int id = 0; id < 256; id += step) {
        if (only && !(only[id >> 3] >> (id & 7) & 1)) continue;
        if (!try_id(x, &x->snap, t, id, bank, TRY_FRAMES)) continue;
        uint32_t h = reads_hash(&x->got);
        int k = 0;
        while (k < n && seen[k] != h) k++;
        if (k < n) continue;
        seen[n++] = h;
        x->rich += (x->channels & (x->channels - 1)) && x->notes >= 6;
    }
    return n;
}

static int by_score(const void *a, const void *b) {
    const Trigger *p = a, *q = b;
    return p->score != q->score ? q->score - p->score : (p->at > q->at) - (p->at < q->at);   /* no ties: the same everywhere */
}

/* do two functions start the same things? (judged by the numbers b was called with) */
static int same_songs(Rip *x, const Trigger *a, const Trigger *b) {
    const uint8_t *m = fn_get(x, b->at)->seen[b->reg];
    int same = 0, n = 0;
    for (int id = 0; id < 256; id++) {
        if (!(m[id >> 3] >> (id & 7) & 1) || !try_id(x, &x->snap, b, id, -1, TRY_FRAMES)) continue;
        uint32_t h = reads_hash(&x->got);
        n++;
        same += try_id(x, &x->snap, a, id, -1, TRY_FRAMES) && reads_hash(&x->got) == h;
    }
    return same * 2 >= n;
}

/* the ways the game may start songs, best first */
static int find_triggers(Rip *x, Trigger *t) {
    static const int REGS[7] = { 0, 5, 3, 7, 2, 4, 6 };       /* A, then E, C, L (DE, BC, HL), B, D, H */
    int n = 0, shared = 0;
    for (int i = 0; i < MAX_FN * 7; i++) {
        const Fn *f = &x->fn[i / 7];
        int reg = REGS[i % 7], seen = bits(f->seen[reg]);
        if (!f->used || !f->vars || f->calls > 600 || seen < 2 || f->vars / f->calls > 600 || f->key == x->player) continue;
        Trigger c = { 1, f->key, f->bank, {0}, 0, reg };
        memcpy(c.r, f->r, 8);
        int works = count_songs(x, &c, -1, f->seen[reg], 1);
        if (!works) continue;
        if (works < 3) {                                       /* hardly used yet: what would other numbers do? */
            int rich = x->rich;
            if (count_songs(x, &c, -1, NULL, 1) < 4 || x->rich < 4) { if (works < 2) continue; }
            else rich = 4;
            x->rich = rich;
        }
        c.score = (works + 2 * x->rich) * (f->key >> 16 ? 1 : 2);   /* a fixed-bank one reaches every bank's songs */
        say(x, "  call %02X:%04X, number in %c: %d of %d numbers play, %d rich, %d calls",
            f->key >> 16, f->key & 0xFFFF, "afbcdehl"[reg], works, seen, x->rich, f->calls);
        if (n < MAX_CAND) t[n++] = c;
    }
    qsort(t, (size_t)n, sizeof *t, by_score);
    if (n) return n;                                           /* functions: variables would only be their details */
    for (int a = 0; a < 65536; a++) shared += x->var[a] == 3;
    if (shared > 40) return 0;
    for (int a = 0; a < 65536; a++) {
        if (x->var[a] != 3 || x->value_seen[a] < 2) continue;
        Trigger c = { 0, a, 0, {0}, 0, 0 };
        if (count_songs(x, &c, -1, NULL, 5) < 2) continue;
        int works = count_songs(x, &c, -1, NULL, 1);
        c.score = works + 4 * x->rich;
        say(x, "  set %04X: %d play, %d rich", a, works, x->rich);
        if (works >= 4 && n < MAX_CAND) t[n++] = c;
    }
    qsort(t, (size_t)n, sizeof *t, by_score);
    return n;
}

/* keep the best few: music and effects may have one each; not wrappers */
static int pick_triggers(Rip *x, Trigger *t, int n) {
    int kept = 0;
    for (int i = 0; i < n && kept < 4; i++) {
        int same = 0;
        for (int k = 0; k < kept && !same && t[i].call; k++) same = same_songs(x, &t[k], &t[i]);
        if (!same) t[kept++] = t[i];
    }
    return kept;
}

/* ---------------- 3. the track list ---------------- */
static int inside(const Reads *a, const uint8_t *mark) {       /* percent of a's bytes marked */
    int in = 0;
    for (int i = 0; i < a->n; i++) in += mark[a->at[i]];
    return a->n ? 100 * in / a->n : 100;
}

static int list_tracks(Rip *x, const Trigger *t, int nt, const int *banks, int nb, Found *out, int max) {
    Found *all = calloc(1024, sizeof *all);
    int n = 0, kept = 0;
    if (!all) return 0;
    for (int k = 0; k < nt; k++)
        for (int b = 0; b < nb; b++) {
            uint32_t seen[256];
            int ns = 0, q;
            for (int id = 0; id < 256 && n < 1024; id++) {
                if (!try_id(x, &x->snap, &t[k], id, banks[b], TRY_FRAMES)) continue;
                uint32_t h = reads_hash(&x->got);
                for (q = 0; q < ns && seen[q] != h; q++) {}
                if (q < ns) continue;
                seen[ns++] = h;
                if (!try_id(x, &x->snap, &t[k], id, banks[b], LONG_FRAMES)) continue;
                Found *f = &all[n];
                f->id = (uint8_t)id; f->trig = (uint8_t)k; f->bank = banks[b];
                f->notes = x->notes; f->frames = x->last_note;
                f->music = (x->channels & 7) != 4 && (x->channels & (x->channels - 1)) && x->notes >= 8 && x->last_note >= 90;
                f->reads.n = x->got.n;
                f->reads.at = malloc((size_t)x->got.n * sizeof(uint32_t));
                if (!f->reads.at) break;
                memcpy(f->reads.at, x->got.at, (size_t)x->got.n * sizeof(uint32_t));
                n++;
            }
            say(x, "bank %d: %d numbers play", banks[b], ns);
        }
    /* drop numbers that only play part of another: the same data, or some of its channels */
    uint8_t *mark = x->now;
    memset(mark, 0, x->g.rom_size);
    /* numbers past the end of the song table: their entry is other songs' data */
    for (int i = 0; i < n; i++) {
        const Reads *r = &all[i].reads;
        if (i && (all[i].trig != all[i - 1].trig || all[i].bank != all[i - 1].bank)) memset(mark, 0, x->g.rom_size);
        all[i].drop = mark[r->at[0]] && mark[r->at[1]];
        for (int q = 2; q < r->n && !all[i].drop; q++) mark[r->at[q]] = 1;
    }
    memset(mark, 0, x->g.rom_size);
    for (int j = 0; j < n; j++) {
        const Reads *big = &all[j].reads;
        if (all[j].drop == 1) continue;
        for (int q = 0; q < big->n; q++) mark[big->at[q]] = 1;
        for (int i = 0; i < n; i++) {
            if (i == j || all[i].drop || big->n < all[i].reads.n || (big->n == all[i].reads.n && j > i)) continue;
            all[i].drop = inside(&all[i].reads, mark) >= 85 ? 2 : 0;
        }
        for (int q = 0; q < big->n; q++) mark[big->at[q]] = 0;
    }
    for (int i = 0; i < n; i++)
        if (!all[i].drop && kept < max) out[kept++] = all[i];
    for (int i = 0; i < n; i++) free(all[i].reads.at);
    free(all);
    return kept;
}

/* Games whose sound code exists in several banks keep the current one in a
   variable: find it, and the banks with songs. banks[0] = -1: no such thing. */
static int find_banks(Rip *x, const Trigger *t, int *banks, int max) {
    int used = 0, best = 0, tried = 0;
    x->bank_var = -1;
    banks[0] = -1;
    for (int b = 1; b < 255; b++) used += x->hi[b] != 0;
    if (used < 2) return 1;
    for (int a = 0xC000; a < 0xFFFF && tried < 4; a = a == 0xDFFF ? 0xFF80 : a + 1) {
        int n = 0, list[64], was = x->bank_var;
        if (x->not_bank[a]) continue;
        tried++;
        x->bank_var = a;
        for (int b = 1; b < x->g.banks && b < 255 && n < max && n < 64; b++)
            if (count_songs(x, t, b, NULL, 5) >= 6) list[n++] = b;
        if (n > best) { best = n; memcpy(banks, list, (size_t)n * sizeof *list); }
        else x->bank_var = was;
    }
    return best ? best : 1;
}

/* learn what the player reads and does when left alone; its notes, or -1 */
static int learn(Rip *x) {
    memset(x->known, 0, x->g.rom_size);
    fresh(x, &x->snap);
    x->learn = 1; x->lax = 0;
    int r = play_frames(x, LONG_FRAMES);
    x->learn = 0;
    x->lax = x->odd > 0;
    return r ? -1 : x->notes;
}

/* if music is playing in the snapshot, find the number that stops it */
static int silence(Rip *x, const Trigger *t) {
    int lax = x->lax;
    for (int pass = 0; pass < 3; pass++)
        for (int id = 0; id < 256; id++) {
            int seen = t->call && fn_get(x, t->at)->seen[t->reg][id >> 3] >> (id & 7) & 1;
            /* the usual numbers for it first, then those the game used */
            if (pass != (id == 0 || id == 255 ? 0 : seen ? 1 : 2)) continue;
            fresh(x, &x->snap);
            x->lax = 1;                                        /* no judging */
            int ok = !start_song(x, t, id, -1) && !play_frames(x, 60);
            if (ok) {
                GbSys quiet = x->g;
                x->notes = 0;
                ok = !play_frames(x, 240) && !x->notes;
                if (ok) {
                    GbSys was = x->snap;
                    x->snap = quiet;
                    if (learn(x) == 0 && count_songs(x, t, -1, NULL, 1) >= 2) {   /* and songs still start */
                        say(x, "number %d is silence", id);
                        return 1;
                    }
                    x->snap = was;
                    learn(x);
                }
            }
            x->lax = lax;
        }
    return 0;
}

/* ---------------- playing what was found ---------------- */
/* let time pass with the CPU idle: all at once if the timer is off */
static void idle(GbSys *s, uint32_t clocks) {
    if (s->tac & 4 || s->double_speed) clocks = 4;
    if (clocks <= 4) { s->cpu.clocks += 4; s->cpu.tick(s, 4); return; }
    clocks &= ~3u;
    s->cpu.clocks += clocks; s->real_clock += clocks;
    s->div = (uint16_t)(s->div + clocks);
    s->lcd_clock = (s->lcd_clock + clocks) % FRAME;
    gb_video_place(s);
}

/* one step of a GbSys that plays a rip: the player once per period, and time
   passing in between */
static void rip_step(GbSys *s) {
    struct GbRipped *p = s->ripped;
    GbCpu *c = &s->cpu;
    if (c->pc != RETURN_TO) { gb_cpu_step(c); return; }
    if (s->real_clock < p->next) { idle(s, (uint32_t)(p->next - s->real_clock)); return; }
    p->next += p->period;
    if (p->next < s->real_clock) p->next = s->real_clock;      /* the player took too long */
    s->lcd_clock = 144 * 456; gb_video_place(s);
    s->io[0x0F] = s->ie = 0;
    set_regs(c, p->r);
    if (p->rbank) s->rom_bank = p->rbank;
    if ((p->player & 0xFFFF) >= 0x4000 && (p->player & 0xFFFF) < 0x8000) s->rom_bank = p->player >> 16;
    c->ime = c->ime_next = c->halted = 0;
    c->write(s, --c->sp, RETURN_TO >> 8);
    c->write(s, --c->sp, RETURN_TO & 0xFF);
    c->pc = (uint16_t)p->player;
}

static void rip_start(GbSys *s, int track) {
    struct GbRipped *p = s->ripped;
    GbSys old = *s;
    if (track < 0) track = 0;
    if (track >= p->n) track = p->n - 1;
    *s = p->snap;
    s->rom = old.rom; s->seen = old.seen; s->pcm = old.pcm; s->pcm_cap = old.pcm_cap;
    s->ripped = p; s->rip_start = rip_start; s->rip_step = rip_step;
    s->sample_rate = old.sample_rate; s->gbs = old.gbs;
    s->cgb_pref = old.cgb_pref; s->cgb = s->color || s->cgb_pref > 0;
    s->screen = old.screen;
    s->cpu.user = s;
    s->pcm_len = 0; s->frames_done = s->real_clock = s->new_at = 0;
    if (s->seen) memset(s->seen, 0, s->rom_size / 8 + 1);

    gb_apu_init(&s->apu, s->sample_rate);                      /* the sound registers as the game left them */
    if (s->cgb) gb_apu_set_model(&s->apu, GB_MODEL_CGB);
    gb_apu_write(&s->apu, 0xFF26, 0x80);
    for (int r = 0x30; r < 0x40; r++) gb_apu_write(&s->apu, (uint16_t)(0xFF00 + r), s->io[r]);
    for (int r = 0x10; r < 0x26; r++) {
        int trigger = r == 0x14 || r == 0x19 || r == 0x1E || r == 0x23;
        gb_apu_write(&s->apu, (uint16_t)(0xFF00 + r), trigger ? s->io[r] & 0x7F : s->io[r]);
    }

    const Trigger *t = &p->trig[p->track[track].trig];
    GbCpu *c = &s->cpu;
    s->io[0x0F] = s->ie = 0;
    c->ime = c->ime_next = c->halted = 0;
    c->pc = RETURN_TO;
    p->next = 0;
    if (p->track[track].bank >= 0) c->write(s, (uint16_t)p->bank_var, (uint8_t)p->track[track].bank);
    if (!t->call) { c->write(s, (uint16_t)t->at, p->track[track].id); return; }
    uint8_t r[8];
    memcpy(r, t->r, 8);
    r[t->reg] = p->track[track].id;
    set_regs(c, r);
    s->rom_bank = t->bank;
    if ((t->at & 0xFFFF) >= 0x4000 && (t->at & 0xFFFF) < 0x8000) s->rom_bank = t->at >> 16;
    c->write(s, --c->sp, RETURN_TO >> 8);                      /* runs before the player's first call */
    c->write(s, --c->sp, RETURN_TO & 0xFF);
    c->pc = (uint16_t)t->at;
}

/* make s play p; takes p over unless it fails */
static int install(GbSys *s, const uint8_t *rom, size_t size, int sample_rate, struct GbRipped *p) {
    gb_sys_free(s);
    if (gb_sys_load_rom(s, rom, size, sample_rate)) return -1;
    s->seen = calloc(1, size / 8 + 1);
    s->ripped = p;
    memset(&s->gbs, 0, sizeof s->gbs);
    for (int i = 0; i < 16; i++) {
        uint8_t c = rom[0x134 + i];
        if (c < 0x20 || c > 0x7E) break;
        s->gbs.title[i] = (char)c;
    }
    s->gbs.tracks = p->n;
    rip_start(s, 0);
    return 0;
}

int gb_rip_music(const GbSys *s) { return s->ripped ? s->ripped->music : 0; }
int gb_rip_id(const GbSys *s, int track, int *bank) {
    if (!s->ripped || track < 0 || track >= s->ripped->n) return -1;
    if (bank) *bank = s->ripped->track[track].bank;
    return s->ripped->track[track].id;
}

/* ---------------- all of it ---------------- */
/* routines that make (nearly) all the sound about once a frame, best first */
static int find_players(Rip *x, int *keys, int max) {
    int n = 0;
    while (n < max) {
        const Fn *best = NULL;
        for (int i = 0; i < MAX_FN; i++) {
            const Fn *f = &x->fn[i];
            int again = 0;
            if (!f->used || f->sound * 10 < x->sound * 9 || f->calls < TRACE_FRAMES / 2 || f->calls > TRACE_FRAMES * 5) continue;
            for (int k = 0; k < n; k++) again |= keys[k] == f->key;
            if (again) continue;
            if (!best) { best = f; continue; }
            int fi = f->key < 0x100, bi = best->key < 0x100;   /* interrupt handlers: only if need be */
            int fo = f->calls > TRACE_FRAMES * 21 / 20, bo = best->calls > TRACE_FRAMES * 21 / 20;
            long df = f->sound * 100 / x->sound, db = best->sound * 100 / x->sound;
            if (fi != bi ? fi < bi : fo != bo ? fo < bo : df != db ? df > db : f->depth < best->depth) best = f;
        }
        if (!best) break;
        keys[n++] = best->key;
    }
    return n;
}

static int by_value(const void *a, const void *b) {
    uint32_t p = *(const uint32_t *)a, q = *(const uint32_t *)b;
    return (p > q) - (p < q);
}

static int rip(Rip *x, GbSys *s, int sample_rate) {
    int keys[4], banks[64], n = 0, nt = 0, nb;
    Trigger trig[MAX_CAND];
    Found *found = calloc(MAX_TRACKS, sizeof *found);
    struct GbRipped *p = calloc(1, sizeof *p);
    if (!found || !p) { free(found); free(p); return 0; }

    x->player = -1;
    boot(x);
    run_game(x, TRACE_FRAMES);
    int players = x->sound ? find_players(x, keys, 4) : 0;
    if (!players) say(x, "no routine plays the music once a frame");
    for (int k = 0; k < players && !n; k++) {
        say(x, "the player may be %02X:%04X", keys[k] >> 16, keys[k] & 0xFFFF);
        x->player = keys[k];
        x->n_shot = x->n_gap = 0;
        memset(x->var, 0, sizeof x->var);
        memset(x->value_seen, 0, sizeof x->value_seen);
        memset(x->not_bank, 0, sizeof x->not_bank);
        memset(x->lo, 0, sizeof x->lo);
        memset(x->hi, 0, sizeof x->hi);
        boot(x);
        run_game(x, TRACE_FRAMES);
        for (int i = 0; i < x->n_shot && !nt; i++) {
            x->snap = x->shot[i];
            if (learn(x) >= 0) nt = find_triggers(x, trig);
        }
        if (!nt) continue;
        /* with the game's own music stopped, what starts songs is clearer */
        if (learn(x) > 0)
            for (int i = 0; i < nt; i++)
                if (silence(x, &trig[i])) { nt = find_triggers(x, trig); break; }
        nt = pick_triggers(x, trig, nt);
        nb = find_banks(x, &trig[0], banks, 64);
        if (x->bank_var >= 0) say(x, "and the sound bank is at %04X (%d banks)", x->bank_var, nb);
        if (x->bank_var >= 0) {                                /* then one bank's function is a part of trig[0] */
            int kept = 1;
            for (int i = 1; i < nt; i++) if (!trig[i].call || !(trig[i].at >> 16)) trig[kept++] = trig[i];
            nt = kept;
        }
        for (int i = 0; i < nt; i++)
            say(x, trig[i].call ? "songs are started by calling %02X:%04X" : "songs are started by setting %02X:%04X",
                trig[i].at >> 16, trig[i].at & 0xFFFF);
        n = list_tracks(x, trig, nt, banks, nb, found, MAX_TRACKS);
        if (!n) nt = 0;
    }
    if (n) {
        p->snap = x->snap;
        p->snap.cpu.read = x->bus_read; p->snap.cpu.write = x->bus_write;
        p->snap.sound_write = NULL; p->snap.sound_user = NULL;
        p->player = x->player; p->bank_var = x->bank_var; p->rbank = x->player_bank;
        memcpy(p->r, x->player_r, 8);
        memcpy(p->trig, trig, (size_t)nt * sizeof *trig);
        qsort(x->gap, (size_t)x->n_gap, sizeof *x->gap, by_value);
        p->period = x->n_gap ? x->gap[x->n_gap / 2] : FRAME;
        if (p->period > FRAME - FRAME / 50 && p->period < FRAME + FRAME / 50) p->period = FRAME;
        /* when one way of starting sounds mostly plays music, another that mostly
           plays effects (the game's routine for them) plays only effects: its
           long ones with several channels are jingles */
        int songs[4] = { 0 }, all[4] = { 0 }, has_music = 0;
        for (int i = 0; i < n; i++) { all[found[i].trig]++; songs[found[i].trig] += found[i].music; }
        for (int k = 0; k < nt; k++) has_music |= songs[k] * 2 > all[k];
        for (int k = 0; k < nt && has_music; k++)
            if (songs[k] * 2 < all[k])
                for (int i = 0; i < n; i++) if (found[i].trig == k) found[i].music = 0;
        for (int music = 1; music >= 0; music--)
            for (int i = 0; i < n; i++) {
                if (found[i].music != music) continue;
                p->track[p->n].id = found[i].id; p->track[p->n].trig = found[i].trig; p->track[p->n++].bank = found[i].bank;
                p->music += music;
            }
        if (install(s, x->rom, x->g.rom_size, sample_rate, p)) n = 0;
        else p = NULL;
    }
    free(p); free(found);
    return n;
}

int gb_rip(GbSys *s, const uint8_t *rom, size_t size, int sample_rate,
           void (*log)(void *, const char *), void *user) {
    if (size < 0x8000) return -1;
    Rip *x = calloc(1, sizeof *x);
    if (!x) return 0;
    int n = 0;
    x->log = log; x->log_user = user;
    x->rom = malloc(size);
    x->code = calloc(1, size); x->known = calloc(1, size); x->now = calloc(1, size);
    x->got.at = malloc(16384 * sizeof(uint32_t));
    if (x->rom && x->code && x->known && x->now && x->got.at) {
        memcpy(x->rom, rom, size);
        x->g.rom_size = size;
        n = rip(x, s, sample_rate);
    }
    gb_sys_free(&x->g);
    free(x->rom); free(x->code); free(x->known); free(x->now); free(x->got.at);
    free(x);
    return n;
}

const char *gb_rip_name(const GbSys *s, int track) {
    return s->ripped && track >= 0 && track < s->ripped->n ? s->ripped->track[track].name : "";
}

/* ---------------- the result as a text file ---------------- */
static uint32_t rom_hash(const uint8_t *rom, size_t size) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < size; i++) h = (h ^ rom[i]) * 16777619u;
    return h;
}

typedef struct { char *p; size_t n, cap; int bad; } Text;
static void add(Text *t, const char *fmt, ...) {
    va_list ap;
    if (t->bad) return;
    if (t->n + 256 > t->cap) {
        char *p = realloc(t->p, t->cap = t->cap * 2 + 4096);
        if (!p) { t->bad = 1; return; }
        t->p = p;
    }
    va_start(ap, fmt);
    t->n += (size_t)vsnprintf(t->p + t->n, 256, fmt, ap);      /* every piece is shorter */
    va_end(ap);
}
static void add_bytes(Text *t, const uint8_t *b, int n) { for (int i = 0; i < n; i++) add(t, "%02X", b[i]); }

/* the parts of the machine that a player can depend on */
static const char *const MEM_NAME[] = { "wram", "hram", "cart", "vram", "oam", "io" };
static uint8_t *mem_part(GbSys *g, int k, int *size) {
    uint8_t *at[] = { g->wram, g->hram, g->eram, g->vram, g->oam, g->io };
    const int n[] = { sizeof g->wram, sizeof g->hram, sizeof g->eram, sizeof g->vram, sizeof g->oam, sizeof g->io };
    *size = n[k];
    return at[k];
}

char *gb_rip_to_text(const GbSys *s) {
    struct GbRipped *p = s->ripped;
    if (!p) return NULL;
    GbSys *g = &p->snap;
    Text t = { NULL, 0, 0, 0 };
    int ways = 0;
    add(&t, "s8-songs 1\n");
    add(&t, "# The music found in this game's ROM, so that it isn't searched for again.\n");
    add(&t, "# You can write a name at the end of a song's or effect's line. Leave the rest\n");
    add(&t, "# as it is; delete this file to search again. All numbers are hexadecimal.\n");
    add(&t, "rom %X %X\n\n", (unsigned)s->rom_size, (unsigned)rom_hash(s->rom, s->rom_size));
    add(&t, "# number, way of starting it, bank (- = none), name\n");
    for (int i = 0; i < p->n; i++) {
        add(&t, i < p->music ? "song %02X %X " : "effect %02X %X ", p->track[i].id, p->track[i].trig);
        if (p->track[i].bank < 0) add(&t, "-"); else add(&t, "%X", (unsigned)p->track[i].bank);
        add(&t, p->track[i].name[0] ? " %s\n" : "\n", p->track[i].name);
        if (p->track[i].trig >= ways) ways = p->track[i].trig + 1;
    }
    add(&t, "\n# how the game plays them, and its memory\nplayer %X %X %X ", (unsigned)p->player, (unsigned)p->period, (unsigned)p->rbank);
    if (p->bank_var < 0) add(&t, "- "); else add(&t, "%X ", (unsigned)p->bank_var);
    add_bytes(&t, p->r, 8);
    add(&t, "\n");
    for (int i = 0; i < ways; i++) {
        add(&t, "%s %X %X ", p->trig[i].call ? "call" : "set", (unsigned)p->trig[i].at, (unsigned)p->trig[i].bank);
        add_bytes(&t, p->trig[i].r, 8);
        if (p->trig[i].call && p->trig[i].reg) add(&t, " %c", "afbcdehl"[p->trig[i].reg]);   /* the number's register; a if none */
        add(&t, "\n");
    }
    add(&t, "state %X %X %X %X %X %X %X %X %X %X %X\n", g->cpu.sp, (unsigned)g->rom_bank, (unsigned)g->bank_lo,
        (unsigned)g->bank_hi, (unsigned)g->ram_bank, g->keys, g->div, g->tima, g->tma, g->tac, (unsigned)g->lcd_clock);
    if (g->double_speed) add(&t, "double\n");
    for (int k = 0; k < 6; k++) {
        int size;
        const uint8_t *m = mem_part(g, k, &size);
        for (int at = 0; at < size; at += 32) {                /* rows of zeros are left out */
            int n = size - at < 32 ? size - at : 32, any = 0;
            for (int i = 0; i < n; i++) any |= m[at + i];
            if (!any) continue;
            add(&t, "%s %X ", MEM_NAME[k], (unsigned)at);
            add_bytes(&t, m + at, n);
            add(&t, "\n");
        }
    }
    add(&t, "end\n");
    if (t.bad) { free(t.p); return NULL; }
    return t.p;
}

typedef struct { const char *p; int bad; } Line;
static int hex_digit(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}
static void blanks(Line *l) { while (*l->p == ' ' || *l->p == '\t') l->p++; }
static int word(Line *l, const char *w) {                      /* is this the next word? */
    size_t n = strlen(w);
    blanks(l);
    if (strncmp(l->p, w, n) || (l->p[n] && !strchr(" \t\r\n", l->p[n]))) return 0;
    l->p += n;
    return 1;
}
static uint32_t number(Line *l, uint32_t max) {
    uint32_t v = 0;
    int n = 0;
    blanks(l);
    for (; hex_digit(*l->p) >= 0; l->p++, n++) v = v << 4 | (uint32_t)hex_digit(*l->p);
    if (n < 1 || n > 8 || v > max) { l->bad = 1; return 0; }
    return v;
}
static int number_or_none(Line *l, uint32_t max) { return word(l, "-") ? -1 : (int)number(l, max); }
static void bytes(Line *l, uint8_t *out, int n) {
    blanks(l);
    for (int i = 0; i < n; i++, l->p += 2) {
        int hi = hex_digit(l->p[0]), lo = hi < 0 ? -1 : hex_digit(l->p[1]);
        if (lo < 0) { l->bad = 1; return; }
        out[i] = (uint8_t)(hi << 4 | lo);
    }
}

/* one line into p; seen: 1 rom, 2 player, 4 state, 8 end. 0 = fine */
static int read_line(struct GbRipped *p, Line *l, int *ways, int *seen) {
    GbSys *g = &p->snap;
    uint32_t banks = (uint32_t)g->banks;
    uint32_t key = (banks - 1) << 16 | 0xFFFF;
    int music;
    if ((music = word(l, "song")) || word(l, "effect")) {
        if (p->n == MAX_TRACKS || (music && p->music != p->n)) return -1;      /* songs come first */
        p->track[p->n].id = (uint8_t)number(l, 255);
        p->track[p->n].trig = (uint8_t)number(l, 3);
        p->track[p->n].bank = number_or_none(l, 255);
        blanks(l);
        char *name = p->track[p->n].name;
        size_t n = 0;
        for (; *l->p && *l->p != '\n' && *l->p != '\r'; l->p++)
            if (n + 1 < sizeof p->track[0].name) name[n++] = *l->p;
        if (n + 1 == sizeof p->track[0].name)                  /* not half of a UTF-8 character */
            while (n && ((uint8_t)name[n - 1] & 0xC0) == 0x80) n--;
        while (n && (name[n - 1] == ' ' || name[n - 1] == '\t' || (uint8_t)name[n - 1] >= 0xC0)) n--;
        name[n] = 0;
        p->n++; p->music += music;
    } else if (word(l, "player")) {
        p->player = (int)number(l, key);
        p->period = number(l, 16 * FRAME);
        p->rbank = (int)number(l, banks - 1);
        p->bank_var = number_or_none(l, 0xFFFE);
        bytes(l, p->r, 8);
        if (p->period < 1024 || (p->bank_var >= 0 && p->bank_var < 0xC000)) return -1;
        *seen |= 2;
    } else if (word(l, "call") || word(l, "set")) {
        if (*ways == 4) return -1;
        Trigger *t = &p->trig[(*ways)++];
        t->call = l->p[-1] == 'l';
        t->at = (int)number(l, t->call ? key : 0xFFFE);
        t->bank = (int)number(l, banks - 1);
        bytes(l, t->r, 8);
        blanks(l);
        t->reg = 0;
        for (int k = 2; k < 8 && t->call; k++) {
            char name[2];
            name[0] = "afbcdehl"[k]; name[1] = 0;
            if (word(l, name)) t->reg = k;
        }
        if (!t->call && !is_ram((uint16_t)t->at)) return -1;
    } else if (word(l, "state")) {
        g->cpu.sp = (uint16_t)number(l, 0xFFFF);
        g->rom_bank = (int)number(l, banks - 1);
        g->bank_lo = (int)number(l, 255); g->bank_hi = (int)number(l, 3); g->ram_bank = (int)number(l, 15);
        g->keys = (uint8_t)number(l, 255); g->div = (uint16_t)number(l, 0xFFFF);
        g->tima = (uint8_t)number(l, 255); g->tma = (uint8_t)number(l, 255); g->tac = (uint8_t)number(l, 255);
        g->lcd_clock = number(l, FRAME - 1);
        gb_video_place(g);
        g->ram_on = 1;
        *seen |= 4;
    } else if (word(l, "double")) g->double_speed = g->cgb;
    else if (word(l, "end")) *seen |= 8;
    else {
        int k = 0, size;
        while (k < 6 && !word(l, MEM_NAME[k])) k++;
        if (k == 6) return -1;
        uint8_t *m = mem_part(g, k, &size);
        int at = (int)number(l, (uint32_t)size - 1);
        bytes(l, m + at, size - at < 32 ? size - at : 32);
    }
    blanks(l);
    return l->bad || (*l->p && *l->p != '\r' && *l->p != '\n') ? -1 : 0;
}

int gb_rip_from_text(GbSys *s, const uint8_t *rom, size_t size, int sample_rate, const char *text) {
    int line = 0, seen = 0, ways = 0, r = 0;
    if (size < 0x8000) return 0;
    struct GbRipped *p = calloc(1, sizeof *p);
    GbSys *g = calloc(1, sizeof *g);
    if (g) g->cgb_pref = machine(rom);
    if (p && g && !gb_sys_load_rom(g, rom, size, sample_rate)) {
        p->snap = *g;                                          /* a machine with this cartridge... */
        memset(p->snap.io, 0, sizeof p->snap.io);              /* ...whose memory the file has */
        for (const char *at = text; !r && !(seen & 8) && *at; at += *at == '\n') {
            Line l = { at, 0 };
            line++;
            blanks(&l);
            if (line == 1) { if (!word(&l, "s8-songs") || number(&l, 1) != 1) r = -line; }
            else if (*l.p == '#' || *l.p == '\r' || *l.p == '\n' || !*l.p) {}
            else if (word(&l, "rom")) {
                uint32_t n = number(&l, 0xFFFFFFFF), h = number(&l, 0xFFFFFFFF);
                if (l.bad) r = -line;
                else if (n != size || h != rom_hash(rom, size)) break;      /* another ROM */
                seen |= 1;
            } else if (!(seen & 1) || read_line(p, &l, &ways, &seen)) r = -line;
            while (*at && *at != '\n') at++;
        }
        for (int i = 0; i < p->n; i++) if (p->track[i].trig >= ways) seen = 1;
        if (!r && (seen & 1) && (seen != 15 || !p->n)) r = -(line ? line : 1);      /* cut off */
        if (!r && !(seen & 1) && !line) r = -1;
        if (!r && seen == 15 && !install(s, rom, size, sample_rate, p)) { r = p->n; p = NULL; }
    }
    if (g) gb_sys_free(g);
    free(g); free(p);
    return r;
}

int gb_rip_take_names(GbSys *s, const char *text, int *total) {
    struct GbRipped *now = s->ripped, *old = calloc(1, sizeof *old);
    int ways = 0, seen = 0, same_rom = 0, taken = 0, all = 0;
    for (const char *at = text; now && old && *at; at += *at == '\n') {      /* what can be read of it */
        Line l = { at, 0 };
        old->snap.banks = s->banks;
        blanks(&l);
        if (word(&l, "rom")) {
            uint32_t n = number(&l, 0xFFFFFFFF), h = number(&l, 0xFFFFFFFF);
            same_rom = !l.bad && n == s->rom_size && h == rom_hash(s->rom, s->rom_size);
        } else if (*l.p != '#') {
            int n = old->n, music = old->music;
            if (read_line(old, &l, &ways, &seen) && old->n > n) { old->n = n; old->music = music; }
        }
        while (*at && *at != '\n') at++;
    }
    for (int i = 0; old && i < old->n; i++) {
        if (!old->track[i].name[0]) continue;
        all++;
        for (int k = 0; same_rom && k < now->n; k++) {
            const Trigger *a = &old->trig[old->track[i].trig], *b = &now->trig[now->track[k].trig];
            if (old->track[i].id != now->track[k].id || old->track[i].bank != now->track[k].bank ||
                old->track[i].trig >= ways || a->call != b->call || a->at != b->at || a->reg != b->reg) continue;
            memcpy(now->track[k].name, old->track[i].name, sizeof now->track[k].name);
            taken++;
            break;
        }
    }
    free(old);
    if (total) *total = all;
    return taken;
}

/* ---------------- a .gbs of the result ---------------- */
#define LOAD     0x400                /* .gbs files can't have the first 1 KB */
#define TRACE_S  120                  /* follow each track this long, or until it loops */
#define VERIFY_S 20
#define MAX_LOG  4096

typedef struct { int n; uint32_t at[MAX_LOG], note[MAX_LOG]; } Notes;
typedef struct {
    uint8_t (*read)(void *, uint16_t);
    uint8_t *used;                    /* per ROM byte: 1 read, 2 an instruction starts here */
    int cart_ram, rst;
    GbSys *s;
    Notes *notes;
} Watch;

static void watch_sound(void *user, uint16_t a, uint8_t v) {
    Watch *w = user;
    Notes *l = w->notes;
    int r = a - 0xFF10;
    if ((r != 4 && r != 9 && r != 14 && r != 19) || !(v & 0x80) || l->n == MAX_LOG) return;
    l->at[l->n] = (uint32_t)(w->s->real_clock / (FRAME / 4));
    l->note[l->n++] = (uint32_t)(r << 16 | (v & 7) << 8 | w->s->io[(a & 0x7F) - 1]);
}

static uint8_t watch_read(void *user, uint16_t a) {
    GbSys *s = user;
    Watch *w = s->sound_user;
    if (a < 0x8000 && rom_at(s, a) < s->rom_size) w->used[rom_at(s, a)] |= 1;
    else if (a >= 0xA000 && a < 0xC000) w->cart_ram = 1;
    return w->read(user, a);
}

/* play a track without sound, logging its notes; w->used: also what it uses */
static void watch_track(GbSys *s, Watch *w, int track, int seconds) {
    gb_sys_start_track(s, track);
    w->s = s; w->notes->n = 0;
    s->sound_write = watch_sound; s->sound_user = w;
    if (w->used) { w->read = s->cpu.read; s->cpu.read = watch_read; }
    while (s->real_clock < (uint64_t)seconds * GB_CPU_HZ) {
        uint16_t pc = s->cpu.pc;
        if (w->used && pc < 0x8000 && !s->cpu.halted) {
            uint8_t op = s->rom[rom_at(s, pc) % s->rom_size];
            w->used[rom_at(s, pc) % s->rom_size] |= 2;
            if ((op & 0xC7) == 0xC7) w->rst = 1;
        }
        uint32_t left = (144 * 456 + FRAME - s->lcd_clock) % FRAME;
        if (s->rip_step) s->rip_step(s);
        else if (s->cpu.halted && !(s->io[0x0F] & s->ie & 0x1F) && left > 8) idle(s, left - 4);
        else gb_cpu_step(&s->cpu);
        if (w->used && gb_sys_looped(s)) break;
    }
    s->sound_write = NULL; s->sound_user = NULL;
}

/* the same notes at the same times, from the first one on? (a frame of slack) */
static int same_notes(const Notes *a, const Notes *b) {
    int n = a->n < b->n ? a->n : b->n, max = a->n > b->n ? a->n : b->n, same = 0;
    for (int i = 0; i < n; i++) {
        int d = (int)(a->at[i] - a->at[0]) - (int)(b->at[i] - b->at[0]);
        same += a->note[i] == b->note[i] && d >= -4 && d <= 4;
    }
    return n && same * 100 >= max * 95;
}

typedef struct { uint8_t *p; int n; } Code;
static void put(Code *c, int v) { c->p[c->n++] = (uint8_t)v; }
static void put16(Code *c, int op, int v) { put(c, op); put(c, v & 0xFF); put(c, v >> 8 & 0xFF); }
static void put_bank(Code *c, int bank) { if (bank) { put(c, 0x3E); put(c, bank); put16(c, 0xEA, 0x2000); } }
/* id: the number is in B already, and goes into register `reg` (0 a, 2 b ... 7 l) */
static void put_regs(Code *c, const uint8_t *r, int id, int reg) {
    static const uint8_t LD_FROM_A[8] = { 0, 0, 0x47, 0x4F, 0x57, 0x5F, 0x67, 0x6F };
    if (id) put(c, 0x0E), put(c, r[1]);                        /* LD C,flags */
    else put16(c, 0x01, r[0] << 8 | r[1]);
    put(c, 0xC5); put(c, 0xF1);                                /* PUSH BC; POP AF: the flags; */
    put(c, 0x78);                                              /* LD A,B: libgme loses A there */
    put16(c, 0x01, r[2] << 8 | r[3]); put16(c, 0x11, r[4] << 8 | r[5]); put16(c, 0x21, r[6] << 8 | r[7]);
    if (id && reg) { put(c, LD_FROM_A[reg]); put(c, 0x3E); put(c, r[0]); }    /* LD reg,A; LD A,a: no flags change */
}

/* a piece of memory for the driver to restore: address, length, bytes */
static void segment(Code *c, GbSys *g, uint8_t (*read)(void *, uint16_t), int from, int to) {
    if (to <= from) return;
    put(c, from & 0xFF); put(c, from >> 8); put(c, (to - from) & 0xFF); put(c, (to - from) >> 8);
    for (int a = from; a < to; a++) {
        int v = a >= 0xFF10 && a < 0xFF40 ? g->io[a & 0x7F] : read(g, (uint16_t)a);
        put(c, a == 0xFF14 || a == 0xFF19 || a == 0xFF1E || a == 0xFF23 ? v & 0x7F : v);   /* no notes */
    }
}
static void memory(Code *c, GbSys *g, uint8_t (*read)(void *, uint16_t), int from, int to) {
    int sp = g->cpu.sp, lo = sp - 48;                          /* not over the driver's own stack */
    if (sp <= from || lo >= to) { segment(c, g, read, from, to); return; }
    segment(c, g, read, from, lo);
    segment(c, g, read, sp, to);
}

static int target(int a, int moved) { return (a & 0xFFFF) < LOAD ? (a & 0xFFFF) + moved : a & 0xFFFF; }
static int own_bank(int key, int bank) { return (key & 0xFFFF) >= 0x4000 && (key & 0xFFFF) < 0x8000 ? key >> 16 : bank; }

/* the file, with the tracks listed in `list`; NULL if there's no room */
static uint8_t *build_gbs(GbSys *s, const Watch *w, const int *list, int n, size_t *size) {
    const struct GbRipped *p = s->ripped;
    const uint8_t *used = w->used;
    int banks = (int)(s->rom_size / 0x4000), top = 0, data[2] = { 0, 0 }, need = w->cart_ram ? 2 : 1;
    uint8_t in_use[256] = { 1 };
    if (banks > 256) banks = 256;
    for (int b = 1; b < banks; b++)
        for (int i = 0; i < 0x4000 && !in_use[b]; i++) in_use[b] = used[b * 0x4000 + i] != 0;
    for (int i = 0; i < n; i++) {                              /* banks that are selected, if only for show */
        const Trigger *t = &p->trig[p->track[list[i]].trig];
        if (t->call && own_bank(t->at, t->bank) < banks) in_use[own_bank(t->at, t->bank)] = 1;
    }
    if (own_bank(p->player, p->rbank) < banks) in_use[own_bank(p->player, p->rbank)] = 1;
    for (int b = 0; b < banks; b++) if (in_use[b]) top = b;
    for (int k = 0, b = 1; k < need; b++) {                    /* for the memory: unused banks */
        if (b > 255) return NULL;
        if (b < banks && in_use[b]) continue;
        data[k++] = b;
        if (b > top) top = b;
    }

    int low = 0;                                               /* is there code in the first 1 KB? */
    for (int a = 0x40; a < LOAD; a++) low |= used[a];
    for (int k = 0; k < 4; k++) low |= p->trig[k].call && (p->trig[k].at & 0xFFFF) < LOAD;
    low |= p->player < LOAD;
    for (int a = LOAD; w->rst && a < LOAD + 0x40; a++) if (used[a]) return NULL;    /* RST n goes there */
    int room = 320 + (low ? LOAD : 0), best = 0, len = 0, hole = 0;
    for (int a = LOAD + 0x40; a <= 0x4000; a++) {
        if (a < 0x4000 && !used[a]) { len++; continue; }
        if (len > best) { best = len; hole = a - len; }
        len = 0;
    }
    if (best < room + 32) return NULL;
    hole += (best - room) / 2;                                 /* clear of what is used on either side */

    size_t body = (size_t)(top + 1) * 0x4000;
    uint8_t *out = calloc(1, body + 0x70);
    if (!out) return NULL;
#define FILE_AT(a) (out + 0x70 + ((size_t)(a) - LOAD))         /* what the file puts at a >= LOAD */
    for (int b = 0; b < banks && b <= top; b++) {
        if (!in_use[b]) continue;
        size_t from = b ? (size_t)b * 0x4000 : LOAD;
        memcpy(FILE_AT(from), s->rom + from, (size_t)(b + 1) * 0x4000 - from);
    }
    if (w->rst) memcpy(FILE_AT(LOAD), s->rom, 0x40);
    int moved = hole + 320;
    if (low) memcpy(FILE_AT(moved), s->rom, LOAD);
    for (size_t i = 0; low && i + 2 < s->rom_size; i++) {      /* calls and jumps into the moved part */
        if (!(used[i] & 2)) continue;
        uint8_t op = s->rom[i];
        int to = s->rom[i + 1] | s->rom[i + 2] << 8;
        if ((op != 0xC3 && op != 0xCD && (op & 0xE7) != 0xC2 && (op & 0xE7) != 0xC4) || to >= LOAD) continue;
        size_t at = i < LOAD ? i + (size_t)moved : i;
        FILE_AT(at)[1] = (uint8_t)(to + moved); FILE_AT(at)[2] = (uint8_t)((to + moved) >> 8);
    }

    /* the data banks: a table of tracks, then the memory */
    GbSys *g = malloc(sizeof *g);
    if (!g) { free(out); return NULL; }
    *g = p->snap;
    g->rom = s->rom;
    uint8_t (*read)(void *, uint16_t) = p->snap.cpu.read;
    Code d = { FILE_AT(data[0] * 0x4000), 0 };
    for (int i = 0; i < n; i++) {
        put(&d, p->track[list[i]].id); put(&d, p->track[list[i]].trig); put(&d, p->track[list[i]].bank);
    }
    d.n = 0x300;
    segment(&d, g, read, 0xFF30, 0xFF40);
    segment(&d, g, read, 0xFF10, 0xFF26);
    memory(&d, g, read, 0xC000, 0xE000);
    memory(&d, g, read, 0xFF80, 0xFFFF);
    if (need == 2) {
        Code e = { FILE_AT(data[1] * 0x4000), 0x300 };
        memory(&e, g, read, 0xA000, 0xC000);
    }
    int sp = g->cpu.sp;
    free(g);

    /* the driver */
    Code c = { FILE_AT(hole), 0 };
    static const uint8_t COPY[] = {                            /* A = bank: restore its memory */
        0xEA, 0x00, 0x20, 0x21, 0x00, 0x43,                    /* LD (2000),A; LD HL,4300 */
        0x2A, 0x5F, 0x2A, 0x57, 0xB7, 0xC8, 0x2A, 0x4F, 0x2A, 0x47,   /* DE = to (0: done), BC = length */
        0x2A, 0x12, 0x13, 0x0B, 0x78, 0xB1, 0x20, 0xF8, 0x18, 0xEC };
    int copy = hole, init, play;
    for (size_t i = 0; i < sizeof COPY; i++) put(&c, COPY[i]);
    init = hole + c.n;
    put(&c, 0xF5);                                             /* PUSH AF: the track */
    put(&c, 0x3E); put(&c, 0x80); put(&c, 0xE0); put(&c, 0x26);       /* sound on */
    for (int k = need - 1; k >= 0; k--) { put(&c, 0x3E); put(&c, data[k]); put16(&c, 0xCD, copy); }
    put(&c, 0xF1); put(&c, 0x5F); put(&c, 0x16); put(&c, 0);   /* POP AF; DE = track */
    put16(&c, 0x21, 0x4000); put(&c, 0x19); put(&c, 0x19); put(&c, 0x19);
    put(&c, 0x2A); put(&c, 0x47); put(&c, 0x2A); put(&c, 0x4F); put(&c, 0x7E);     /* B = number, C = way, A = bank */
    if (p->bank_var >= 0) put16(&c, 0xEA, p->bank_var);
    put(&c, 0xAF); put(&c, 0xE0); put(&c, 0x0F);               /* no interrupt waiting */
    int ways = 0;
    for (int i = 0; i < n; i++) if (p->track[list[i]].trig >= ways) ways = p->track[list[i]].trig + 1;
    for (int k = 0; k < ways; k++) {
        const Trigger *t = &p->trig[k];
        put(&c, 0x79); put(&c, 0xFE); put(&c, k); put(&c, 0x20);      /* LD A,C; CP k; JR NZ,next */
        int jr = c.n;
        put(&c, 0);
        if (t->call) {
            put_bank(&c, own_bank(t->at, t->bank));
            put_regs(&c, t->r, 1, t->reg);
            put16(&c, 0xC3, target(t->at, moved));
        } else { put(&c, 0x78); put16(&c, 0xEA, t->at); put(&c, 0xC9); }
        c.p[jr] = (uint8_t)(c.n - jr - 1);
    }
    put(&c, 0xC9);
    play = hole + c.n;
    put_bank(&c, own_bank(p->player, p->rbank));
    put_regs(&c, p->r, 0, 0);
    put16(&c, 0xC3, target(p->player, moved));

    memcpy(out, "GBS\x01", 4);
    out[4] = (uint8_t)n; out[5] = 1;
    const int words[4] = { LOAD, init, play, sp };
    for (int i = 0; i < 4; i++) { out[6 + 2 * i] = (uint8_t)words[i]; out[7 + 2 * i] = (uint8_t)(words[i] >> 8); }
    if (p->period != FRAME) {                                  /* not once a frame: the timer, as close as it gets */
        static const int DIV[4] = { 1024, 16, 64, 256 };
        uint32_t best_off = ~0u;
        for (int k = 0; k < 4; k++) {
            int ticks = (int)((p->period + (uint32_t)DIV[k] / 2) / (uint32_t)DIV[k]);
            if (ticks < 1 || ticks > 256) continue;
            uint32_t got = (uint32_t)(ticks * DIV[k]), off = got > p->period ? got - p->period : p->period - got;
            if (off < best_off) { best_off = off; out[14] = (uint8_t)(256 - ticks); out[15] = (uint8_t)(4 | k); }
        }
    }
    memcpy(out + 0x10, s->gbs.title, 32);
    *size = body + 0x70 - LOAD;
    return out;
}

uint8_t *gb_rip_gbs(GbSys *s, int tracks, size_t *size, int *kept, int *list,
                    void (*log)(void *, const char *), void *user) {
    struct GbRipped *p = s->ripped;
    if (kept) *kept = 0;
    if (!p) return NULL;
    if (tracks > p->n) tracks = p->n;
    if (tracks > 255) tracks = 255;
    int own_list[255], n = 0, good = 0, player = p->player;
    if (!list) list = own_list;
    char line[160];
    uint8_t *out = NULL;
    Watch w;
    memset(&w, 0, sizeof w);
    Notes *a = malloc(sizeof *a), *b = malloc(sizeof *b);
    GbSys *g = calloc(1, sizeof *g);
    w.used = calloc(1, s->rom_size);
    if (a && b && g && w.used && tracks > 0) {
        /* an interrupt vector that only jumps on: skip it */
        for (int k = 0; k < 4 && p->player < 0x100 && s->rom[p->player] == 0xC3; k++) {
            int to = s->rom[p->player + 1] | s->rom[p->player + 2] << 8;
            if (to >= 0x4000) break;
            p->player = to;
        }
        w.notes = a;
        for (int i = 0; i < tracks; i++) { watch_track(s, &w, i, TRACE_S); list[n++] = i; }
        out = build_gbs(s, &w, list, n, size);
        if (!out && log) log(user, "no room in this ROM for a .gbs driver");
        if (out && gb_sys_load_gbs(g, out, *size, 8000) == 0) {
            uint8_t *used = w.used;
            w.used = NULL;                                     /* only listen */
            for (int i = 0; i < n; i++) {
                w.notes = a; watch_track(s, &w, i, VERIFY_S);
                w.notes = b; watch_track(g, &w, i, VERIFY_S);
                if (same_notes(a, b)) { list[good++] = i; continue; }
                snprintf(line, sizeof line, "track %d doesn't play the same as a .gbs: left out", i + 1);
                if (log) log(user, line);
            }
            w.used = used;
        }
        if (good < n) {
            free(out);
            out = good ? build_gbs(s, &w, list, good, size) : NULL;
        }
        p->player = player;
        rip_start(s, 0);
    }
    if (g) gb_sys_free(g);
    free(a); free(b); free(g); free(w.used);
    if (kept) *kept = out ? good : 0;
    return out;
}
