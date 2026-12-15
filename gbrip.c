/* gbrip.c - find the music inside a Game Boy ROM: see gbrip.h. */
#include "gbrip.h"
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
    uint8_t a_seen[32];               /* values of A it was called with */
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

typedef struct { int call, at, bank; uint8_t r[8]; int score; } Trigger;     /* call a function, or set a variable */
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
    struct { uint8_t id, trig; int bank; } track[MAX_TRACKS];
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
            if (x->n_shot < SHOTS && c->clocks / FRAME >= (uint64_t)SHOT_AT[x->n_shot]) x->shot[x->n_shot++] = *g;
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
        f->a_seen[c->a >> 3] |= (uint8_t)(1 << (c->a & 7));
        get_regs(c, f->r);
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

static void boot(Rip *x) {
    gb_sys_load_rom(&x->g, x->rom, x->g.rom_size, 8000);
    x->g.sound_write = trace_sound; x->g.sound_user = x;
    x->bus_read = x->g.cpu.read; x->bus_write = x->g.cpu.write;
    x->g.cpu.read = trace_read; x->g.cpu.write = trace_write;
    x->depth = 0; x->inside = -1; x->sound = x->player_calls = 0;
    memset(x->fn, 0, sizeof x->fn);
}

static void run_game(Rip *x, int until) {
    while (x->g.cpu.clocks < (uint64_t)until * FRAME) {
        x->g.keys = (uint8_t)buttons(x->g.cpu.clocks / FRAME);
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
        x->g.lcd_clock = 144 * 456;
        x->g.io[0x0F] = 0;
        set_regs(&x->g.cpu, x->player_r);
        if (x->player_bank) x->g.rom_bank = x->player_bank;
        if (call(x, x->player, 3 * FRAME) || x->stop || (x->odd && !x->lax && !x->learn)) return -1;
        if (n > TRY_FRAMES && x->frame - x->last_note > 240) break;          /* over */
    }
    return 0;
}

static int start_song(Rip *x, const Trigger *t, int id, int bank) {
    if (bank >= 0) x->bus_write(&x->g, (uint16_t)x->bank_var, (uint8_t)bank);
    if (!t->call) { x->bus_write(&x->g, (uint16_t)t->at, (uint8_t)id); return 0; }
    set_regs(&x->g.cpu, t->r);
    x->g.cpu.a = (uint8_t)id;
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

static int by_score(const void *a, const void *b) { return ((const Trigger *)b)->score - ((const Trigger *)a)->score; }

/* do two functions start the same things? (judged by the numbers b was called with) */
static int same_songs(Rip *x, const Trigger *a, const Trigger *b) {
    const uint8_t *m = fn_get(x, b->at)->a_seen;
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
    int n = 0, shared = 0;
    for (int i = 0; i < MAX_FN; i++) {
        const Fn *f = &x->fn[i];
        int seen = bits(f->a_seen);
        if (!f->used || !f->vars || f->calls > 600 || seen < 2 || f->vars / f->calls > 600 || f->key == x->player) continue;
        Trigger c = { 1, f->key, f->bank, {0}, 0 };
        memcpy(c.r, f->r, 8);
        int works = count_songs(x, &c, -1, f->a_seen, 1);
        if (!works) continue;
        if (works < 3) {                                       /* hardly used yet: what would other numbers do? */
            int rich = x->rich;
            if (count_songs(x, &c, -1, NULL, 1) < 4 || x->rich < 4) { if (works < 2) continue; }
            else rich = 4;
            x->rich = rich;
        }
        c.score = (works + 2 * x->rich) * (f->key >> 16 ? 1 : 2);   /* a fixed-bank one reaches every bank's songs */
        say(x, "  call %02X:%04X: %d of %d numbers play, %d rich, %d calls", f->key >> 16, f->key & 0xFFFF, works, seen, x->rich, f->calls);
        if (n < MAX_CAND) t[n++] = c;
    }
    qsort(t, (size_t)n, sizeof *t, by_score);
    if (n) return n;                                           /* functions: variables would only be their details */
    for (int a = 0; a < 65536; a++) shared += x->var[a] == 3;
    if (shared > 40) return 0;
    for (int a = 0; a < 65536; a++) {
        if (x->var[a] != 3 || x->value_seen[a] < 2) continue;
        Trigger c = { 0, a, 0, {0}, 0 };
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
            int seen = t->call && fn_get(x, t->at)->a_seen[id >> 3] >> (id & 7) & 1;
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
/* one step of a GbSys that plays a rip: the player once per period, and time
   passing in between */
static void rip_step(GbSys *s) {
    struct GbRipped *p = s->ripped;
    GbCpu *c = &s->cpu;
    if (c->pc != RETURN_TO) { gb_cpu_step(c); return; }
    if (s->real_clock < p->next) { c->clocks += 4; c->tick(s, 4); return; }
    p->next += p->period;
    if (p->next < s->real_clock) p->next = s->real_clock;      /* the player took too long */
    s->lcd_clock = 144 * 456;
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
    s->cgb_pref = s->cgb = old.cgb_pref;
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
    set_regs(c, t->r);
    c->a = p->track[track].id;
    s->rom_bank = t->bank;
    if ((t->at & 0xFFFF) >= 0x4000 && (t->at & 0xFFFF) < 0x8000) s->rom_bank = t->at >> 16;
    c->write(s, --c->sp, RETURN_TO >> 8);                      /* runs before the player's first call */
    c->write(s, --c->sp, RETURN_TO & 0xFF);
    c->pc = (uint16_t)t->at;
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
        for (int music = 1; music >= 0; music--)
            for (int i = 0; i < n; i++) {
                if (found[i].music != music) continue;
                p->track[p->n].id = found[i].id; p->track[p->n].trig = found[i].trig; p->track[p->n++].bank = found[i].bank;
                p->music += music;
            }
        gb_sys_free(s);
        gb_sys_load_rom(s, x->rom, x->g.rom_size, sample_rate);
        s->seen = calloc(1, s->rom_size / 8 + 1);
        s->ripped = p;
        memset(&s->gbs, 0, sizeof s->gbs);
        for (int i = 0; i < 16; i++) {
            uint8_t c = x->rom[0x134 + i];
            if (c < 0x20 || c > 0x7E) break;
            s->gbs.title[i] = (char)c;
        }
        s->gbs.tracks = p->n;
        rip_start(s, 0);
        p = NULL;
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
