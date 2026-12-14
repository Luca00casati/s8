/* editor.c - the s8 tracker editor: LSDJ-style, in the terminal.
 *
 *   ./editor [song.s8]          (no file: starts from the built-in demo)
 *
 * Screens: SONG CHAIN PHRASE INSTR TABLE GROOVE WAVE KIT PROJECT.
 * Press ? inside the editor for all keys. Plain ANSI terminal, 80x24 min.
 */
#define _DEFAULT_SOURCE
#include "gbtrack.h"
#include "demo.h"
#include "s8audio.h"
#include "speech.h"
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/select.h>

#define RATE 44100
#undef CTRL
#define CTRL(c) ((c) & 0x1F)

/* ======================================================================
 * keyboard
 * ==================================================================== */
enum {
    K_NONE = -1,
    K_UP = 1000, K_DOWN, K_LEFT, K_RIGHT,
    K_S_UP, K_S_DOWN, K_S_LEFT, K_S_RIGHT,          /* shift + arrow */
    K_C_UP, K_C_DOWN, K_C_LEFT, K_C_RIGHT,          /* ctrl + arrow  */
    K_PGUP, K_PGDN, K_HOME, K_END, K_DEL, K_BTAB, K_ESC,
    K_F1, K_F2, K_F3, K_F4, K_F5, K_F6, K_F7, K_F8, K_F9, K_F10,
    K_BKSP = 8, K_TAB = 9, K_ENTER = 13
};

static int input_ready(int ms) {
    fd_set fds;
    struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    return select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) > 0;
}
static int rd(void) { unsigned char c; return read(STDIN_FILENO, &c, 1) == 1 ? c : -1; }

static int arrow(char f, int mod) {
    int base = f == 'A' ? 0 : f == 'B' ? 1 : f == 'D' ? 2 : 3;   /* up down left right */
    if (mod == 2) return K_S_UP + base;
    if (mod == 5 || mod == 6) return K_C_UP + base;
    return K_UP + base;
}

static int read_key(int timeout_ms) {
    if (!input_ready(timeout_ms)) return K_NONE;
    int c = rd();
    if (c == 127) return K_BKSP;
    if (c != 27) return c;
    if (!input_ready(40)) return K_ESC;
    int c2 = rd();
    if (c2 == 'O') {                                   /* SS3: F1-F4, some arrows */
        int c3 = input_ready(25) ? rd() : -1;
        switch (c3) {
        case 'P': return K_F1; case 'Q': return K_F2; case 'R': return K_F3; case 'S': return K_F4;
        case 'H': return K_HOME; case 'F': return K_END;
        case 'A': case 'B': case 'C': case 'D': return arrow((char)c3, 1);
        }
        return K_NONE;
    }
    if (c2 != '[') return K_NONE;                      /* alt+key: ignored */
    char seq[16];
    int n = 0;
    while (n < 15 && input_ready(25)) {
        int ch = rd();
        seq[n++] = (char)ch;
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '~') break;
    }
    seq[n] = 0;
    if (!n) return K_ESC;
    char f = seq[n - 1];
    int p1 = atoi(seq), mod = 1;
    const char *semi = strchr(seq, ';');
    if (semi) mod = atoi(semi + 1);
    if (f >= 'A' && f <= 'D') return arrow(f, mod);
    if (f == 'H') return K_HOME;
    if (f == 'F') return K_END;
    if (f == 'Z') return K_BTAB;
    if (f == '~') {
        switch (p1) {
        case 1: case 7: return K_HOME;
        case 4: case 8: return K_END;
        case 3: return K_DEL;
        case 5: return K_PGUP;
        case 6: return K_PGDN;
        case 11: return K_F1; case 12: return K_F2; case 13: return K_F3; case 14: return K_F4;
        case 15: return K_F5; case 17: return K_F6; case 18: return K_F7; case 19: return K_F8;
        case 20: return K_F9; case 21: return K_F10;
        }
    }
    return K_NONE;
}

/* ======================================================================
 * terminal + screen buffer
 * ==================================================================== */
static struct termios saved_tio;
static int term_raw;

static void term_restore(void) {
    if (!term_raw) return;
    const char *s = "\x1b[0m\x1b[?25h\x1b[?1049l";
    if (write(STDOUT_FILENO, s, strlen(s)) < 0) { /* nothing to do */ }
    tcsetattr(STDIN_FILENO, TCSANOW, &saved_tio);
    term_raw = 0;
}
static void on_fatal(int sig) { term_restore(); signal(sig, SIG_DFL); raise(sig); }

static void term_setup(void) {
    tcgetattr(STDIN_FILENO, &saved_tio);
    struct termios t = saved_tio;
    t.c_iflag &= (tcflag_t)~(IXON | ICRNL | INLCR | ISTRIP);
    t.c_lflag &= (tcflag_t)~(ICANON | ECHO | ISIG | IEXTEN);
    t.c_cc[VMIN] = 1; t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &t);
    term_raw = 1;
    atexit(term_restore);
    signal(SIGTERM, on_fatal); signal(SIGSEGV, on_fatal); signal(SIGABRT, on_fatal);
    signal(SIGHUP, on_fatal);
    const char *s = "\x1b[?1049h\x1b[?25l\x1b[2J";
    if (write(STDOUT_FILENO, s, strlen(s)) < 0) { /* ignore */ }
}

enum { A_NORM, A_DIM, A_CUR, A_HEAD, A_PLAY, A_TITLE, A_MSG, A_TAB, A_BAR, A_WARN, A_SEL, A_COUNT };
static const char *const ATTR_ESC[A_COUNT] = {
    "\x1b[0m", "\x1b[0;90m", "\x1b[0;7m", "\x1b[0;1m", "\x1b[0;1;32m",
    "\x1b[0;1;36m", "\x1b[0;33m", "\x1b[0;1;7;36m", "\x1b[0;36m", "\x1b[0;1;31m", "\x1b[0;30;46m" };

typedef struct { uint32_t ch; uint8_t attr; } Px;
static Px *scr, *prev;
static int W, H, prevW, prevH;

static void screen_size(void) {
    struct winsize ws;
    int w = 80, h = 24;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col && ws.ws_row) { w = ws.ws_col; h = ws.ws_row; }
    if (w > 300) w = 300;
    if (h > 120) h = 120;
    if (w != W || h != H || !scr) {
        W = w; H = h;
        free(scr);
        scr = calloc((size_t)W * H, sizeof *scr);
    }
    for (int i = 0; i < W * H; i++) { scr[i].ch = ' '; scr[i].attr = A_NORM; }
}

static void put_ch(int x, int y, uint32_t ch, int attr) {
    if (x < 0 || y < 0 || x >= W || y >= H) return;
    scr[y * W + x].ch = ch;
    scr[y * W + x].attr = (uint8_t)attr;
}
static void put(int x, int y, int attr, const char *s) {
    for (; *s; s++, x++) put_ch(x, y, (unsigned char)*s, attr);
}
static void putf(int x, int y, int attr, const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    put(x, y, attr, buf);
}

static char *out_buf;
static size_t out_len, out_cap;
static void out(const char *s, size_t n) {
    if (out_len + n > out_cap) {
        out_cap = (out_len + n) * 2 + 4096;
        out_buf = realloc(out_buf, out_cap);
    }
    memcpy(out_buf + out_len, s, n);
    out_len += n;
}
static void out_s(const char *s) { out(s, strlen(s)); }

static void flush_screen(void) {
    int full = !prev || prevW != W || prevH != H;
    if (full) {
        free(prev);
        prev = calloc((size_t)W * H, sizeof *prev);
        prevW = W; prevH = H;
        out_s("\x1b[0m\x1b[2J");
    }
    for (int y = 0; y < H; y++) {
        if (!full && !memcmp(&scr[y * W], &prev[y * W], (size_t)W * sizeof *scr)) continue;
        char pos[24];
        snprintf(pos, sizeof pos, "\x1b[%d;1H", y + 1);
        out_s(pos);
        int attr = -1;
        for (int x = 0; x < W; x++) {
            if (y == H - 1 && x == W - 1) break;          /* avoid scrolling */
            const Px *p = &scr[y * W + x];
            if (p->attr != attr) { attr = p->attr; out_s(ATTR_ESC[attr]); }
            char u[4];
            uint32_t c = p->ch;
            if (c < 0x80) { u[0] = (char)c; out(u, 1); }
            else if (c < 0x800) { u[0] = (char)(0xC0 | c >> 6); u[1] = (char)(0x80 | (c & 63)); out(u, 2); }
            else { u[0] = (char)(0xE0 | c >> 12); u[1] = (char)(0x80 | ((c >> 6) & 63)); u[2] = (char)(0x80 | (c & 63)); out(u, 3); }
        }
    }
    memcpy(prev, scr, (size_t)W * H * sizeof *scr);
    if (out_len) {
        size_t off = 0;
        while (off < out_len) {
            ssize_t n = write(STDOUT_FILENO, out_buf + off, out_len - off);
            if (n <= 0) break;
            off += (size_t)n;
        }
        out_len = 0;
    }
}

/* ======================================================================
 * editor state
 * ==================================================================== */
enum { SCR_SONG, SCR_CHAIN, SCR_PHRASE, SCR_INSTR, SCR_TABLE, SCR_GROOVE,
       SCR_WAVE, SCR_KIT, SCR_PROJECT, SCR_COUNT };
static const char *const SCR_NAME[SCR_COUNT] = {
    "SONG", "CHAIN", "PHRASE", "INSTR", "TABLE", "GROOVE", "WAVE", "KIT", "PROJECT" };
static const int SCR_ITEMS[SCR_COUNT] = {           /* item count per screen */
    0, GBT_NUM_CHAINS, GBT_NUM_PHRASES, GBT_NUM_INSTR, GBT_NUM_TABLES,
    GBT_NUM_GROOVES, GBT_NUM_WAVES, GBT_NUM_KITS, 0 };
static const char *const CH_NAME[GBT_CHANNELS] = { "PU1", "PU2", "WAV", "NOI" };

enum { P_NONE, P_OPEN, P_SAVE, P_EXPORT, P_STEMS, P_KITWAV, P_KITNAME, P_SAY };

static GbtSong song;                      /* the song being edited (UI thread) */
static GbtSong defsong;                   /* defaults, to find unused items   */
static GbtSong before;                    /* snapshot for undo                */
static S8Status st;

static struct {
    int screen;
    int row[SCR_COUNT], col[SCR_COUNT];
    int item[SCR_COUNT];
    int song_top;
    int back[16], nback;
    int channel, octave, last_instr;
    uint8_t model;
    char path[512];
    int dirty, just_loaded, quit, quit_armed, help, no_record, follow;
    char msg[160];
    int msg_warn;
    int prompt; char prompt_label[96]; char prompt_buf[512];
    int clip_kind, clip_len; uint8_t clip[512];
    int last_clip;                       /* CLIP_ITEM or CLIP_BLOCK: what Ctrl-V pastes */
    int sel, sel_screen, sel_item, sel_row, sel_col;    /* block selection anchor */
} ed;

static void message(int warn, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ed.msg, sizeof ed.msg, fmt, ap);
    va_end(ap);
    ed.msg_warn = warn;
}

/* ---------------- undo ---------------- */
#define UNDO_MAX 64
static GbtSong *undo_st[UNDO_MAX], *redo_st[UNDO_MAX];
static int undo_n, redo_n;

static GbtSong *song_dup(const GbtSong *s) {
    GbtSong *c = malloc(sizeof *c);
    if (c) *c = *s;
    return c;
}
static void stack_push(GbtSong **stk, int *n, GbtSong *s) {
    if (*n == UNDO_MAX) { free(stk[0]); memmove(stk, stk + 1, (UNDO_MAX - 1) * sizeof *stk); (*n)--; }
    stk[(*n)++] = s;
}
static void edit_begin(void) { before = song; }
static void edit_end(void) {
    if (ed.no_record) { ed.no_record = 0; return; }
    if (!memcmp(&before, &song, sizeof song)) return;
    GbtSong *c = song_dup(&before);
    if (c) stack_push(undo_st, &undo_n, c);
    while (redo_n) free(redo_st[--redo_n]);
    if (ed.just_loaded) ed.just_loaded = 0; else ed.dirty = 1;
}
static void undo(int redo) {
    GbtSong **from = redo ? redo_st : undo_st, **to = redo ? undo_st : redo_st;
    int *nf = redo ? &redo_n : &undo_n, *nt = redo ? &undo_n : &redo_n;
    if (!*nf) { message(0, redo ? "nothing to redo" : "nothing to undo"); return; }
    GbtSong *cur = song_dup(&song);
    if (cur) stack_push(to, nt, cur);
    GbtSong *s = from[--*nf];
    song = *s;
    free(s);
    ed.dirty = 1;
    ed.no_record = 1;
    message(0, redo ? "redo" : "undo");
}

/* ======================================================================
 * cells: one editable value on a screen
 * ==================================================================== */
enum { C_NONE, C_HEX, C_NOTE, C_CMD, C_ENUM, C_DEC, C_ACTION };

typedef struct {
    int type;
    uint8_t *p;            /* edited byte (cmd: its letter)            */
    int *ip;               /* int field (tempo)                        */
    int nib;               /* 1 = high nibble, 2 = low nibble          */
    int min, max, none_ok, wrap;
    const char *const *names; int nnames;
    int link;              /* screen opened by Enter, or -1            */
    uint8_t *param;        /* cmd: its parameter                       */
    uint8_t *owner;        /* parameter: its command letter (empty if 0) */
    const char *label, *help;
} Cell;

static const char *const PAN_NAMES[]  = { "OFF", "L", "R", "LR" };
static const char *const VIB_NAMES[]  = { "hf", "saw", "sine", "square" };
static const char *const LOOP_NAMES[] = { "once", "forward", "pingpong" };
static const char *const MODEL_NAMES[] = { "DMG", "CGB" };

typedef struct {
    const char *label; size_t off; int type, max, none_ok, wrap;
    const char *const *names; int nnames; int link; const char *help;
} InstrField;
#define IF(lbl, fld, ty, mx, no, wr, nm, nn, lk, hp) \
    { lbl, offsetof(GbtInstrument, fld), ty, mx, no, wr, nm, nn, lk, hp }
static const InstrField IFIELD[] = {
    IF("envelope",    envelope,    C_HEX,  255, 0, 0, NULL, 0, -1, "pulse/noise: vol<<4 | up<<3 | period (period 0 = constant)"),
    IF("volume",      volume,      C_HEX,  3,   0, 0, NULL, 0, -1, "wave: 0 mute, 1 100%, 2 50%, 3 25%"),
    IF("duty",        duty,        C_HEX,  3,   0, 0, NULL, 0, -1, "pulse: 0 12.5%, 1 25%, 2 50%, 3 75%"),
    IF("length",      length,      C_HEX,  255, 0, 0, NULL, 0, -1, "00 = unlimited, else 1/256 s (pulse/noise max 40)"),
    IF("sweep",       sweep,       C_HEX,  255, 0, 0, NULL, 0, -1, "PU1 only: NR10 (period<<4 | down<<3 | shift)"),
    IF("pan",         pan,         C_ENUM, 3,   0, 0, PAN_NAMES, 4, -1, "output: OFF, L, R, LR"),
    IF("finetune",    finetune,    C_HEX,  255, 0, 1, NULL, 0, -1, "signed, 1/256 semitone"),
    IF("vibrato",     vib_shape,   C_ENUM, 3,   0, 0, VIB_NAMES, 4, -1, "shape used by the V command"),
    IF("table",       table,       C_HEX,  GBT_NUM_TABLES - 1, 1, 0, NULL, 0, SCR_TABLE, "table started on every note (Enter: open)"),
    IF("table_step",  table_step,  C_HEX,  1,   0, 0, NULL, 0, -1, "0: table runs every tick, 1: every row"),
    IF("wave",        wave,        C_HEX,  255, 0, 0, NULL, 0, SCR_WAVE, "wave: first wave (Enter: open)"),
    IF("wave_frames", wave_frames, C_HEX,  255, 0, 0, NULL, 0, -1, "wave synth: frames to step through (0/1 static)"),
    IF("wave_speed",  wave_speed,  C_HEX,  255, 0, 0, NULL, 0, -1, "wave synth: ticks per frame"),
    IF("wave_loop",   wave_loop,   C_ENUM, 2,   0, 0, LOOP_NAMES, 3, -1, "wave synth: once, forward, pingpong"),
    IF("noise_7bit",  noise_7bit,  C_HEX,  1,   0, 0, NULL, 0, -1, "noise: 1 = metallic 7-bit LFSR"),
    IF("kit",         kit,         C_HEX,  GBT_NUM_KITS - 1, 1, 0, NULL, 0, SCR_KIT, "drum kit on WAV; notes pick samples, C-3 = slot 0"),
    IF("kit_loop",    kit_loop,    C_HEX,  1,   0, 0, NULL, 0, -1, "kit: loop the sample"),
    IF("kit2",        kit2,        C_HEX,  GBT_NUM_KITS - 1, 1, 0, NULL, 0, SCR_KIT, "kit: second kit layered 50/50"),
    IF("kit2_offset", kit2_offset, C_HEX,  255, 0, 1, NULL, 0, -1, "kit: signed slot offset of the layered sample"),
    IF("kit_grit",    kit_grit,    C_HEX,  1,   0, 0, NULL, 0, -1, "kit: restart every 32 samples like a DMG driver"),
};
#define N_IFIELD ((int)(sizeof IFIELD / sizeof IFIELD[0]))

static const char *const CMD_HELP[26] = {
    "A xx  run table xx", NULL, "C xy  chord: arpeggio 0, x, y semitones",
    "D xx  delay the row by xx ticks", "E xx  envelope (NRx2) / wave volume 0-3",
    "F xx  finetune, signed 1/256 semitone", "G xx  use groove xx",
    "H xx  hop: next phrase at row x / table row x", NULL, NULL,
    "K xx  kill note after xx ticks", "L xx  slide to this note over xx ticks",
    "M xy  master volume, left x right y (0-7)", NULL, "O xx  pan: 1 L, 2 R, 3 LR, 0 off",
    "P xx  pitch bend, signed, 1/64 semitone per tick", NULL,
    "R xy  retrigger every y ticks, volume -x", "S xx  PU1 sweep (NR10) / noise shape",
    "T xx  tempo in BPM", NULL, "V xy  vibrato: speed x, depth y",
    "W xx  pulse duty 0-3 / wave number", NULL, NULL,
    "Z xy  repeat last command, param + random(0..x)(0..y)" };

static int screen_rows(int s) {
    switch (s) {
    case SCR_SONG: return GBT_SONG_ROWS;
    case SCR_INSTR: return N_IFIELD;
    case SCR_WAVE: return 1;
    case SCR_KIT: return GBT_KIT_SLOTS;
    case SCR_PROJECT: return 2;
    default: return GBT_ROWS;
    }
}
static int screen_cols(int s) {
    switch (s) {
    case SCR_SONG: return 4;
    case SCR_CHAIN: return 2;
    case SCR_PHRASE: return 4;
    case SCR_TABLE: return 6;
    case SCR_WAVE: return 32;
    default: return 1;
    }
}

static Cell get_cell(int s, int row, int col) {
    Cell c;
    memset(&c, 0, sizeof c);
    c.link = -1;
    int it = ed.item[s];
    switch (s) {
    case SCR_SONG:
        c.type = C_HEX; c.p = &song.song[row][col]; c.max = GBT_NUM_CHAINS - 1; c.none_ok = 1;
        c.link = SCR_CHAIN; c.help = "chain  (Enter open, ^N new, ^K clone)";
        break;
    case SCR_CHAIN:
        if (col == 0) { c.type = C_HEX; c.p = &song.chains[it].phrase[row]; c.max = GBT_NUM_PHRASES - 1;
                        c.none_ok = 1; c.link = SCR_PHRASE; c.help = "phrase  (Enter open, ^N new, ^K clone)"; }
        else { c.type = C_HEX; c.p = (uint8_t *)&song.chains[it].transpose[row]; c.max = 255; c.wrap = 1;
               c.help = "transpose, signed semitones (F4 = -12)"; }
        break;
    case SCR_PHRASE: {
        GbtStep *stp = &song.phrases[it].row[row];
        if (col == 0) { c.type = C_NOTE; c.p = &stp->note; c.help = "note  (piano keys, F7/F8 octave)"; }
        else if (col == 1) { c.type = C_HEX; c.p = &stp->instr; c.max = GBT_NUM_INSTR - 1; c.none_ok = 1;
                             c.link = SCR_INSTR; c.help = "instrument  (Enter open, ^N new)"; }
        else if (col == 2) { c.type = C_CMD; c.p = (uint8_t *)&stp->cmd; c.param = &stp->param; }
        else { c.type = C_HEX; c.p = &stp->param; c.max = 255; c.wrap = 1; c.owner = (uint8_t *)&stp->cmd; }
        break;
    }
    case SCR_INSTR: {
        const InstrField *f = &IFIELD[row];
        c.type = f->type; c.p = (uint8_t *)&song.instr[it] + f->off; c.max = f->max;
        c.none_ok = f->none_ok; c.wrap = f->wrap; c.names = f->names; c.nnames = f->nnames;
        c.link = f->link; c.label = f->label; c.help = f->help;
        break;
    }
    case SCR_TABLE: {
        GbtTable *t = &song.tables[it];
        switch (col) {
        case 0: c.type = C_HEX; c.p = &t->vol[row]; c.max = 15; c.none_ok = 1; c.help = "volume 0-F, - = unchanged"; break;
        case 1: c.type = C_HEX; c.p = (uint8_t *)&t->transpose[row]; c.max = 255; c.wrap = 1;
                c.help = "transpose, signed semitones, relative to the note"; break;
        case 2: case 4: c.type = C_CMD; c.p = (uint8_t *)&t->cmd[col / 4][row]; c.param = &t->param[col / 4][row]; break;
        default: c.type = C_HEX; c.p = &t->param[col / 4][row]; c.max = 255; c.wrap = 1;
                 c.owner = (uint8_t *)&t->cmd[col / 4][row]; break;
        }
        break;
    }
    case SCR_GROOVE:
        c.type = C_HEX; c.p = &song.grooves[it].ticks[row]; c.max = 255;
        c.help = "ticks per row (00 ends the cycle; 6 = 1/16 notes)";
        break;
    case SCR_WAVE:
        c.type = C_HEX; c.p = &song.waves[it][col >> 1]; c.nib = (col & 1) ? 2 : 1; c.max = 15;
        c.help = "sample 0-F  (Up/Down change, s t w q shapes)";
        break;
    case SCR_KIT:
        c.type = C_ACTION;
        c.help = "Enter load .wav, w speak a word, n name, p preview, Del remove, b built-in, x clear kit";
        break;
    case SCR_PROJECT:
        if (row == 0) { c.type = C_DEC; c.ip = &song.tempo; c.min = 40; c.max = 400; c.label = "tempo";
                        c.help = "BPM (+/- 1, Shift+Up/Down 10)"; }
        else { c.type = C_ENUM; c.p = &ed.model; c.names = MODEL_NAMES; c.nnames = 2; c.label = "model";
               c.help = "DMG (original Game Boy) or CGB (Game Boy Color) sound"; }
        break;
    }
    return c;
}

static int cell_get(const Cell *c) {
    if (c->ip) return *c->ip;
    if (!c->p) return 0;
    uint8_t b = *c->p;
    return c->nib == 1 ? b >> 4 : c->nib == 2 ? (b & 15) : b;
}
static void cell_set(const Cell *c, int v) {
    if (c->ip) { *c->ip = v; return; }
    if (!c->p) return;
    if (c->nib == 1) *c->p = (uint8_t)((*c->p & 0x0F) | (v & 15) << 4);
    else if (c->nib == 2) *c->p = (uint8_t)((*c->p & 0xF0) | (v & 15));
    else *c->p = (uint8_t)v;
}

static void note_name(int n, char *buf) {
    static const char *const N[12] = {"C-","C#","D-","D#","E-","F-","F#","G-","G#","A-","A#","B-"};
    if (n < 12 || n > 127) strcpy(buf, "---"); else snprintf(buf, 8, "%s%d", N[n % 12], (n / 12 - 1) % 10);
}

/* text of a cell value */
static void cell_text(const Cell *c, char *buf) {
    int v = cell_get(c);
    switch (c->type) {
    case C_HEX:
        if (c->none_ok && v == GBT_NONE) strcpy(buf, c->max <= 15 ? "-" : "--");
        else sprintf(buf, c->max <= 15 ? "%X" : "%02X", v);
        break;
    case C_NOTE: note_name(v, buf); break;
    case C_CMD: buf[0] = v ? (char)v : '-'; buf[1] = 0; break;
    case C_ENUM: strcpy(buf, v < c->nnames ? c->names[v] : "?"); break;
    case C_DEC: sprintf(buf, "%d", v); break;
    default: buf[0] = 0;
    }
}

/* ======================================================================
 * item helpers
 * ==================================================================== */
static int chain_used(int c) {
    for (int r = 0; r < GBT_SONG_ROWS; r++)
        for (int ch = 0; ch < GBT_CHANNELS; ch++) if (song.song[r][ch] == c) return 1;
    return 0;
}
static int phrase_used(int p) {
    for (int c = 0; c < GBT_NUM_CHAINS; c++)
        for (int r = 0; r < GBT_ROWS; r++) if (song.chains[c].phrase[r] == p) return 1;
    return 0;
}
static int instr_used(int i) {
    for (int p = 0; p < GBT_NUM_PHRASES; p++)
        for (int r = 0; r < GBT_ROWS; r++) if (song.phrases[p].row[r].instr == i) return 1;
    return 0;
}
static int table_used(int t) {
    for (int i = 0; i < GBT_NUM_INSTR; i++) if (song.instr[i].table == t) return 1;
    return 0;
}

/* first unused item of the kind a screen edits, or -1 */
static int find_unused(int scr) {
    switch (scr) {
    case SCR_CHAIN:
        for (int i = 0; i < GBT_NUM_CHAINS; i++)
            if (!memcmp(&song.chains[i], &defsong.chains[i], sizeof song.chains[i]) && !chain_used(i)) return i;
        break;
    case SCR_PHRASE:
        for (int i = 0; i < GBT_NUM_PHRASES; i++)
            if (!memcmp(&song.phrases[i], &defsong.phrases[i], sizeof song.phrases[i]) && !phrase_used(i)) return i;
        break;
    case SCR_INSTR:
        for (int i = 0; i < GBT_NUM_INSTR; i++)
            if (!memcmp(&song.instr[i], &defsong.instr[i], sizeof song.instr[i]) && !instr_used(i)) return i;
        break;
    case SCR_TABLE:
        for (int i = 0; i < GBT_NUM_TABLES; i++)
            if (!memcmp(&song.tables[i], &defsong.tables[i], sizeof song.tables[i]) && !table_used(i)) return i;
        break;
    }
    return -1;
}

static void *item_ptr(int scr, int it, size_t *size) {
    switch (scr) {
    case SCR_CHAIN:  *size = sizeof(GbtChain);      return &song.chains[it];
    case SCR_PHRASE: *size = sizeof(GbtPhrase);     return &song.phrases[it];
    case SCR_INSTR:  *size = sizeof(GbtInstrument); return &song.instr[it];
    case SCR_TABLE:  *size = sizeof(GbtTable);      return &song.tables[it];
    case SCR_GROOVE: *size = sizeof(GbtGroove);     return &song.grooves[it];
    case SCR_WAVE:   *size = 16;                    return song.waves[it];
    }
    *size = 0;
    return NULL;
}

/* ^N (clone = 0) or ^K (clone = 1) on a cell that links to an item */
static void new_item(const Cell *c, int clone) {
    if (c->link < 0 || c->link == SCR_WAVE || c->link == SCR_KIT) { message(1, "nothing to create here"); return; }
    int src = cell_get(c);
    if (clone && (src == GBT_NONE || src >= SCR_ITEMS[c->link])) { message(1, "empty cell: nothing to clone"); return; }
    int n = find_unused(c->link);
    if (n < 0) { message(1, "no unused %s left", SCR_NAME[c->link]); return; }
    if (clone) {
        size_t sz;
        void *dst = item_ptr(c->link, n, &sz), *from = item_ptr(c->link, src, &sz);
        memcpy(dst, from, sz);
    }
    cell_set(c, n);
    message(0, "%s %s %02X", clone ? "cloned to" : "new", SCR_NAME[c->link], n);
}

/* ======================================================================
 * navigation
 * ==================================================================== */
static void go(int scr, int push) {
    if (scr < 0 || scr >= SCR_COUNT || scr == ed.screen) return;
    if (push && ed.nback < 16) ed.back[ed.nback++] = ed.screen;
    ed.screen = scr;
    if (ed.row[scr] >= screen_rows(scr)) ed.row[scr] = 0;
    if (ed.col[scr] >= screen_cols(scr)) ed.col[scr] = 0;
}
static void go_back(void) {
    if (ed.nback) { ed.screen = ed.back[--ed.nback]; return; }
    static const int parent[SCR_COUNT] = { SCR_SONG, SCR_SONG, SCR_CHAIN, SCR_PHRASE, SCR_INSTR,
                                           SCR_PROJECT, SCR_INSTR, SCR_INSTR, SCR_SONG };
    ed.screen = parent[ed.screen];
}

/* Enter on a link cell: open the item (creating one if the cell is empty) */
static void open_link(const Cell *c) {
    int v = cell_get(c);
    if (c->none_ok && v == GBT_NONE) {
        if (c->link == SCR_KIT) v = 0;
        else {
            int n = find_unused(c->link);
            if (n < 0) { message(1, "no unused %s left", SCR_NAME[c->link]); return; }
            cell_set(c, n);
            v = n;
            message(0, "new %s %02X", SCR_NAME[c->link], n);
        }
    }
    if (v >= SCR_ITEMS[c->link]) return;
    if (ed.screen == SCR_SONG) ed.channel = ed.col[SCR_SONG];
    if (c->link == SCR_INSTR) ed.last_instr = v;
    ed.item[c->link] = v;
    go(c->link, 1);
}

/* ======================================================================
 * file actions
 * ==================================================================== */
/* render with only the channels in mask audible; returns seconds or -1 */
static double export_one(const char *path, unsigned mask) {
    int16_t *pcm;
    int n = gbt_render_song(&song, RATE, ed.model, 1, mask, &pcm);
    if (n < 0) { message(1, "out of memory"); return -1; }
    int r = gbt_write_wav(path, pcm, n, RATE);
    free(pcm);
    if (r) { message(1, "cannot write %s", path); return -1; }
    return (double)n / RATE;
}

/* Ctrl-E: .vgm / .gbs by extension, otherwise .wav */
static void export_wav(const char *path) {
    size_t n = strlen(path);
    int vgm = n > 4 && !strcmp(path + n - 4, ".vgm"), gbs = n > 4 && !strcmp(path + n - 4, ".gbs");
    int rom = n > 3 && !strcmp(path + n - 3, ".gb");
    if (vgm || gbs || rom) {
        const char *base = strrchr(ed.path, '/');
        const char *title = ed.path[0] ? (base ? base + 1 : ed.path) : "s8 song";
        if ((vgm ? gbt_export_vgm : gbs ? gbt_export_gbs : gbt_export_rom)(&song, path, title)) {
            message(1, "cannot write %s", path);
            return;
        }
        message(gbt_song_uses_kits(&song), gbt_song_uses_kits(&song)
                ? "exported %s (drum kits can't be exported faithfully)" : "exported %s", path);
        return;
    }
    double sec = export_one(path, 0xF);
    if (sec >= 0) message(0, "exported %s (%.1f s)", path, sec);
}

/* base.wav -> base_pu1.wav, base_pu2.wav, base_wav.wav, base_noi.wav */
static void export_stems(const char *path) {
    static const char *const NAME[GBT_CHANNELS] = { "pu1", "pu2", "wav", "noi" };
    char base[512];
    snprintf(base, sizeof base, "%s", path);
    size_t len = strlen(base);
    if (len > 4 && !strcmp(base + len - 4, ".wav")) base[len - 4] = 0;
    double sec = 0;
    for (int ch = 0; ch < GBT_CHANNELS && sec >= 0; ch++) {
        char p[600];
        snprintf(p, sizeof p, "%s_%s.wav", base, NAME[ch]);
        sec = export_one(p, 1u << ch);
    }
    if (sec >= 0) message(0, "exported %s_pu1/pu2/wav/noi.wav (%.1f s each)", base, sec);
}

static void save_to(const char *path) {
    if (gbt_song_save(&song, path)) { message(1, "cannot save %s", path); return; }
    if (path != ed.path) snprintf(ed.path, sizeof ed.path, "%s", path);
    ed.dirty = 0;
    message(0, "saved %s", path);
}

static void open_file(const char *path) {
    static GbtSong tmp;
    char err[128];
    if (gbt_song_load(&tmp, path, err, sizeof err)) { message(1, "%s", err); return; }
    s8a_stop();
    song = tmp;
    snprintf(ed.path, sizeof ed.path, "%s", path);
    ed.dirty = 0;
    ed.just_loaded = 1;
    ed.song_top = 0;
    memset(ed.row, 0, sizeof ed.row);
    memset(ed.item, 0, sizeof ed.item);
    message(0, "opened %s", path);
}

static void start_prompt(int kind, const char *label, const char *initial) {
    ed.prompt = kind;
    snprintf(ed.prompt_label, sizeof ed.prompt_label, "%s", label);
    snprintf(ed.prompt_buf, sizeof ed.prompt_buf, "%s", initial ? initial : "");
}

static void prompt_key(int k) {
    size_t n = strlen(ed.prompt_buf);
    if (k == K_ESC) { ed.prompt = P_NONE; message(0, "cancelled"); return; }
    if (k == K_BKSP) { if (n) ed.prompt_buf[n - 1] = 0; return; }
    if (k == CTRL('U')) { ed.prompt_buf[0] = 0; return; }
    if (k >= 32 && k < 127) {
        if (n + 1 < sizeof ed.prompt_buf) { ed.prompt_buf[n] = (char)k; ed.prompt_buf[n + 1] = 0; }
        return;
    }
    if (k != K_ENTER) return;
    int kind = ed.prompt;
    ed.prompt = P_NONE;
    const char *s = ed.prompt_buf;
    if (!*s && kind != P_KITNAME) { message(0, "cancelled"); return; }
    switch (kind) {
    case P_OPEN:   open_file(s); break;
    case P_SAVE:   save_to(s); break;
    case P_EXPORT: export_wav(s); break;
    case P_STEMS:  export_stems(s); break;
    case P_KITWAV: {
        int kit = ed.item[SCR_KIT], slot = ed.row[SCR_KIT];
        if (gbt_kit_load_wav(&song, kit, slot, s)) message(1, "cannot load %s (PCM .wav? kit full?)", s);
        else message(0, "loaded %s into kit %X slot %X as %s", s, kit, slot, song.kits[kit].name[slot]);
        break;
    }
    case P_SAY: {                                 /* "hello", "HH AH L OW" or "hello @160" */
        char text[512], err[96];
        snprintf(text, sizeof text, "%s", s);
        int pitch = 110;
        char *at = strchr(text, '@');
        if (at) { pitch = atoi(at + 1); *at = 0; }
        int kit = ed.item[SCR_KIT], slot = ed.row[SCR_KIT];
        if (gbt_kit_speak(&song, kit, slot, text, pitch, err, sizeof err)) message(1, "%s", err);
        else message(0, "said it into kit %X slot %X (%.2f s): p to hear it", kit, slot,
                     song.kits[kit].length[slot] / (double)GBT_KIT_RATE);
        break;
    }
    case P_KITNAME:
        gbt_kit_name(&song, ed.item[SCR_KIT], ed.row[SCR_KIT], s);
        message(0, "slot %X named %s", ed.row[SCR_KIT], song.kits[ed.item[SCR_KIT]].name[ed.row[SCR_KIT]]);
        break;
    }
}

/* ======================================================================
 * key handling
 * ==================================================================== */
static int hexd(int k) {
    if (k >= '0' && k <= '9') return k - '0';
    if (k >= 'a' && k <= 'f') return k - 'a' + 10;
    if (k >= 'A' && k <= 'F') return k - 'A' + 10;
    return -1;
}

static int piano(int k) {                    /* key -> semitone from octave, or -1 */
    static const char lo[] = "zsxdcvgbhnjm,", hi[] = "q2w3er5t6y7ui";
    if (k <= 0 || k > 127) return -1;
    const char *p = strchr(lo, k);
    if (p && *p) return (int)(p - lo);
    p = strchr(hi, k);
    if (p && *p) return 12 + (int)(p - hi);
    return -1;
}

static int value_delta(int k) {
    switch (k) {
    case K_S_RIGHT: case '+': return 1;
    case K_S_LEFT:  case '-': return -1;
    case K_S_UP:    return 16;
    case K_S_DOWN:  return -16;
    }
    return 0;
}

static void preview(int note, int instr) {
    if (note > 0) s8a_preview(ed.channel, note, instr == GBT_NONE ? ed.last_instr : instr);
}

/* edit the cell under the cursor; returns 1 if the key was used */
static int edit_cell(const Cell *c, int k) {
    int v = cell_get(c), d = value_delta(k);
    switch (c->type) {
    case C_HEX: {
        int h = hexd(k);
        if (h >= 0) {
            int base = (c->none_ok && v == GBT_NONE) ? 0 : v;
            int nv = c->max <= 15 ? h : ((base << 4) | h) & 0xFF;
            if (nv > c->max) nv = h;
            if (nv <= c->max) cell_set(c, nv);
            return 1;
        }
        if (d) {
            int nv;
            if (c->none_ok && v == GBT_NONE) nv = 0;
            else if (c->wrap) nv = (v + d) & 0xFF;
            else { nv = v + d; nv = nv < 0 ? 0 : nv > c->max ? c->max : nv; }
            cell_set(c, nv);
            return 1;
        }
        if (k == K_DEL || k == K_BKSP) { cell_set(c, c->none_ok ? GBT_NONE : 0); return 1; }
        return 0;
    }
    case C_NOTE: {
        GbtStep *stp = &song.phrases[ed.item[SCR_PHRASE]].row[ed.row[SCR_PHRASE]];
        int semi = piano(k);
        if (semi >= 0) {
            int n = (ed.octave + 1) * 12 + semi;
            if (n > 127) n = 127;
            cell_set(c, n);
            if (stp->instr == GBT_NONE) stp->instr = (uint8_t)ed.last_instr;
            preview(n, stp->instr);
            if (ed.row[ed.screen] < GBT_ROWS - 1) ed.row[ed.screen]++;
            return 1;
        }
        if (d && v) {
            int n = v + (d == 16 ? 12 : d == -16 ? -12 : d);
            if (n >= 12 && n <= 127) { cell_set(c, n); preview(n, stp->instr); }
            return 1;
        }
        if (k == K_DEL || k == K_BKSP) { stp->note = 0; stp->instr = GBT_NONE; return 1; }
        return 0;
    }
    case C_CMD: {
        int L = k >= 'a' && k <= 'z' ? k - 32 : k;
        if (L >= 'A' && L <= 'Z') { cell_set(c, L); ed.col[ed.screen]++; return 1; }
        if (k == K_DEL || k == K_BKSP) { cell_set(c, 0); *c->param = 0; return 1; }
        return 0;
    }
    case C_ENUM:
        if (d) { cell_set(c, ((v + (d > 0 ? 1 : -1)) % c->nnames + c->nnames) % c->nnames); return 1; }
        return 0;
    case C_DEC:
        if (d) {
            int step = d == 16 ? 10 : d == -16 ? -10 : d;
            int nv = v + step;
            cell_set(c, nv < c->min ? c->min : nv > c->max ? c->max : nv);
            return 1;
        }
        return 0;
    }
    return 0;
}

static void move_cursor(int dr, int dc) {
    int s = ed.screen;
    int rows = screen_rows(s), cols = screen_cols(s);
    ed.row[s] += dr;
    ed.col[s] += dc;
    if (ed.row[s] < 0) ed.row[s] = 0;
    if (ed.row[s] >= rows) ed.row[s] = rows - 1;
    if (ed.col[s] < 0) ed.col[s] = 0;
    if (ed.col[s] >= cols) ed.col[s] = cols - 1;
    if (s == SCR_SONG) ed.channel = ed.col[s];
}

/* ---------------- block selection ---------------- */
enum { CLIP_NONE, CLIP_ITEM, CLIP_BLOCK };
#define BLOCK_MAX (GBT_SONG_ROWS * GBT_CHANNELS)

typedef struct { int type, max, none_ok, wrap, nib, val; } BlockCell;
static struct { int rows, cols; BlockCell cell[BLOCK_MAX]; } block;

static int sel_ok(int s) {
    return s == SCR_SONG || s == SCR_CHAIN || s == SCR_PHRASE || s == SCR_TABLE ||
           s == SCR_GROOVE || s == SCR_WAVE;
}
static int sel_live(void) {
    return ed.sel && ed.sel_screen == ed.screen && ed.sel_item == ed.item[ed.screen];
}
static void sel_rect(int *r0, int *r1, int *c0, int *c1) {
    int s = ed.screen;
    *r0 = ed.sel_row < ed.row[s] ? ed.sel_row : ed.row[s];
    *r1 = ed.sel_row < ed.row[s] ? ed.row[s] : ed.sel_row;
    *c0 = ed.sel_col < ed.col[s] ? ed.sel_col : ed.col[s];
    *c1 = ed.sel_col < ed.col[s] ? ed.col[s] : ed.sel_col;
}
static int in_sel(int row, int col) {
    if (!sel_live()) return 0;
    int r0, r1, c0, c1;
    sel_rect(&r0, &r1, &c0, &c1);
    return row >= r0 && row <= r1 && col >= c0 && col <= c1;
}
static void sel_start(void) {
    int s = ed.screen;
    if (!sel_ok(s)) { message(1, "no block selection on the %s screen", SCR_NAME[s]); return; }
    ed.sel = 1; ed.sel_screen = s; ed.sel_item = ed.item[s];
    ed.sel_row = ed.row[s]; ed.sel_col = ed.col[s];
    message(0, "selecting: move to extend, ^C copy, ^X cut, Del clear, +/- transpose, Esc cancel");
}
static void sel_all(void) {
    int s = ed.screen;
    if (!sel_ok(s)) { message(1, "no block selection on the %s screen", SCR_NAME[s]); return; }
    int last = screen_rows(s) - 1;
    if (s == SCR_SONG) {                       /* up to the last used song row */
        last = 0;
        for (int r = 0; r < GBT_SONG_ROWS; r++)
            for (int ch = 0; ch < GBT_CHANNELS; ch++) if (song.song[r][ch] != GBT_NONE) last = r;
    }
    ed.sel = 1; ed.sel_screen = s; ed.sel_item = ed.item[s];
    ed.sel_row = 0; ed.sel_col = 0;
    ed.row[s] = last; ed.col[s] = screen_cols(s) - 1;
    message(0, "selected all");
}

static int cell_empty(const Cell *c) {
    int v = cell_get(c);
    if (c->owner && !*c->owner) return 1;
    return (c->type == C_HEX && c->none_ok && v == GBT_NONE) ||
           (c->type == C_NOTE && !v) || (c->type == C_CMD && !v);
}
static void cell_clear(const Cell *c) {
    switch (c->type) {
    case C_HEX:  cell_set(c, c->none_ok ? GBT_NONE : 0); break;
    case C_NOTE: cell_set(c, 0); break;
    case C_CMD:  cell_set(c, 0); if (c->param) *c->param = 0; break;
    }
}
/* step a value by d (+-1, +-16; notes: +-1, +-12). Empty cells stay empty. */
static void cell_step(const Cell *c, int d) {
    if (cell_empty(c)) return;
    int v = cell_get(c);
    if (c->type == C_NOTE) {
        v += d == 16 ? 12 : d == -16 ? -12 : d;
        if (v >= 12 && v <= 127) cell_set(c, v);
    } else if (c->type == C_HEX) {
        if (c->wrap) v = (v + d) & 0xFF;
        else { v += d; v = v < 0 ? 0 : v > c->max ? c->max : v; }
        cell_set(c, v);
    }
}

static void block_copy(int cut) {
    int r0, r1, c0, c1, s = ed.screen;
    sel_rect(&r0, &r1, &c0, &c1);
    block.rows = r1 - r0 + 1; block.cols = c1 - c0 + 1;
    for (int r = 0; r < block.rows; r++)
        for (int k = 0; k < block.cols; k++) {
            Cell cl = get_cell(s, r0 + r, c0 + k);
            BlockCell *b = &block.cell[r * block.cols + k];
            b->type = cl.type; b->max = cl.max; b->none_ok = cl.none_ok; b->wrap = cl.wrap;
            b->nib = cl.nib != 0; b->val = cell_get(&cl);
            if (cut) cell_clear(&cl);
        }
    ed.last_clip = CLIP_BLOCK;
    ed.sel = 0;
    message(0, "%s %dx%d block", cut ? "cut" : "copied", block.rows, block.cols);
}

static void block_paste(void) {
    int s = ed.screen, n = 0;
    if (!sel_ok(s)) { message(1, "can't paste a block on the %s screen", SCR_NAME[s]); return; }
    for (int r = 0; r < block.rows; r++)
        for (int k = 0; k < block.cols; k++) {
            int tr = ed.row[s] + r, tc = ed.col[s] + k;
            if (tr >= screen_rows(s) || tc >= screen_cols(s)) continue;
            Cell cl = get_cell(s, tr, tc);
            const BlockCell *b = &block.cell[r * block.cols + k];
            if (cl.type != b->type || cl.max != b->max || cl.none_ok != b->none_ok ||
                cl.wrap != b->wrap || (cl.nib != 0) != b->nib) continue;   /* other kind of cell */
            cell_set(&cl, b->val);
            if (cl.type == C_CMD && !b->val && cl.param) *cl.param = 0;
            n++;
        }
    ed.sel = 0;
    if (n) message(0, "pasted %dx%d block", block.rows, block.cols);
    else message(1, "the block doesn't fit here (different kind of cells)");
}

/* +/- on a selection: transpose its notes; with no notes, step the values */
static void block_step(int d) {
    int r0, r1, c0, c1, s = ed.screen, notes = 0;
    sel_rect(&r0, &r1, &c0, &c1);
    for (int r = r0; r <= r1; r++)
        for (int k = c0; k <= c1; k++) { Cell cl = get_cell(s, r, k); if (cl.type == C_NOTE) notes = 1; }
    for (int r = r0; r <= r1; r++)
        for (int k = c0; k <= c1; k++) {
            Cell cl = get_cell(s, r, k);
            if (notes && cl.type != C_NOTE) continue;
            if (cl.type == C_CMD) continue;
            cell_step(&cl, d);
        }
    message(0, notes ? "transposed" : "values changed");
}

static void block_clear(void) {
    int r0, r1, c0, c1, s = ed.screen;
    sel_rect(&r0, &r1, &c0, &c1);
    for (int r = r0; r <= r1; r++)
        for (int k = c0; k <= c1; k++) { Cell cl = get_cell(s, r, k); cell_clear(&cl); }
    ed.sel = 0;
    message(0, "cleared block");
}

/* keys while a selection is active; returns 1 if used */
static int sel_key(int k) {
    int d = 0;
    switch (k) {
    case K_ESC: case CTRL('B'): ed.sel = 0; message(0, "selection cancelled"); return 1;
    case CTRL('C'): block_copy(0); return 1;
    case CTRL('X'): block_copy(1); return 1;
    case K_DEL: case K_BKSP: block_clear(); return 1;
    case '+': case K_S_RIGHT: d = 1; break;
    case '-': case K_S_LEFT:  d = -1; break;
    case K_S_UP:   d = 16; break;
    case K_S_DOWN: d = -16; break;
    case K_UP: case K_DOWN:
        if (ed.screen != SCR_WAVE) return 0;            /* wave: Up/Down change samples */
        d = k == K_UP ? 1 : -1;
        break;
    default: return 0;
    }
    block_step(d);
    return 1;
}

static void copy_paste(int paste) {
    int s = ed.screen;
    if (paste && ed.last_clip == CLIP_BLOCK) { block_paste(); return; }
    if (!paste) ed.last_clip = CLIP_ITEM;
    if (s == SCR_SONG) {
        uint8_t *row = song.song[ed.row[s]];
        if (!paste) { memcpy(ed.clip, row, 4); ed.clip_kind = s; ed.clip_len = 4; message(0, "copied song row"); }
        else if (ed.clip_kind == s) { memcpy(row, ed.clip, 4); message(0, "pasted song row"); }
        else message(1, "clipboard holds a %s", ed.clip_kind >= 0 ? SCR_NAME[ed.clip_kind] : "nothing");
        return;
    }
    size_t sz;
    void *p = SCR_ITEMS[s] ? item_ptr(s, ed.item[s], &sz) : NULL;
    if (!p || sz > sizeof ed.clip) { message(1, "nothing to copy here"); return; }
    if (!paste) {
        memcpy(ed.clip, p, sz); ed.clip_kind = s; ed.clip_len = (int)sz;
        message(0, "copied %s %02X", SCR_NAME[s], ed.item[s]);
    } else if (ed.clip_kind == s) {
        memcpy(p, ed.clip, sz);
        message(0, "pasted into %s %02X", SCR_NAME[s], ed.item[s]);
    } else message(1, "clipboard holds a %s", ed.clip_kind >= 0 ? SCR_NAME[ed.clip_kind] : "nothing");
}

static void kit_key(int k) {
    int kit = ed.item[SCR_KIT], slot = ed.row[SCR_KIT];
    GbtKit *K = &song.kits[kit];
    switch (k) {
    case K_ENTER: {
        char label[64];
        snprintf(label, sizeof label, "load .wav into kit %X slot %X: ", kit, slot);
        start_prompt(P_KITWAV, label, "");
        break;
    }
    case K_DEL: case K_BKSP:
        gbt_kit_remove(&song, kit, slot);
        message(0, "removed slot %X (%d samples free)", slot, GBT_KIT_SAMPLES - K->used);
        break;
    case 'w': {
        char label[80];
        snprintf(label, sizeof label, "say (English or ARPAbet, @pitch): ");
        start_prompt(P_SAY, label, K->say[slot]);          /* the slot's words, to edit */
        break;
    }
    case 'n': {
        char label[48];
        snprintf(label, sizeof label, "name for kit %X slot %X (3 chars): ", kit, slot);
        start_prompt(P_KITNAME, label, K->name[slot]);
        break;
    }
    case 'b':
        gbt_kit_clear(&song, kit);
        gbt_kit_builtin(&song, kit);
        message(0, "kit %X: built-in drums (slots 0-7)", kit);
        break;
    case 'x':
        gbt_kit_clear(&song, kit);
        message(0, "kit %X cleared", kit);
        break;
    case 'p': {
        int in = -1;
        for (int i = 0; i < GBT_NUM_INSTR && in < 0; i++) if (song.instr[i].kit == kit) in = i;
        if (in < 0) { message(1, "no instrument uses kit %X (set an instrument's kit field)", kit); break; }
        s8a_preview(GBT_WAV, GBT_KIT_NOTE(slot), in);
        break;
    }
    }
}

static void wave_key(int k) {
    int w = ed.item[SCR_WAVE];
    uint8_t smp[32];
    int shape = k == 's' ? GBT_WAVE_SINE : k == 't' ? GBT_WAVE_TRIANGLE :
                k == 'w' ? GBT_WAVE_SAW : k == 'q' ? GBT_WAVE_SQUARE : -1;
    if (shape >= 0) {
        gbt_wave_shape(smp, shape, 16);
        gbt_wave_set(&song, w, smp);
        message(0, "wave %02X: %s", w, k == 's' ? "sine" : k == 't' ? "triangle" : k == 'w' ? "saw" : "square");
    }
}

static void handle_key(int k) {
    if (ed.help) { ed.help = 0; return; }
    if (ed.prompt) { prompt_key(k); return; }
    if (k != CTRL('Q')) ed.quit_armed = 0;
    if (ed.sel && !sel_live()) ed.sel = 0;             /* left the screen/item */
    if (ed.sel && sel_key(k)) return;
    if (st.live && ed.screen == SCR_SONG && (k == K_DEL || k == K_BKSP)) {   /* live: stop a channel */
        int ch = ed.col[SCR_SONG];
        s8a_live_queue(ch, GBT_LIVE_STOP);
        message(0, "%s stops at the end of its chain", CH_NAME[ch]);
        return;
    }
    if (k == CTRL('B')) { sel_start(); return; }
    if (k == CTRL('A')) { sel_all(); return; }
    if (k == CTRL('X')) { message(1, "select a block first (Ctrl-B)"); return; }

    int s = ed.screen;
    Cell c = get_cell(s, ed.row[s], ed.col[s]);

    /* the wave screen uses Up/Down to change the sample */
    if (s == SCR_WAVE && (k == K_UP || k == K_DOWN)) {
        int v = cell_get(&c) + (k == K_UP ? 1 : -1);
        cell_set(&c, v < 0 ? 0 : v > 15 ? 15 : v);
        return;
    }
    if (s == SCR_KIT && (k == K_ENTER || k == K_DEL || k == K_BKSP || k == 'b' || k == 'x' || k == 'p' || k == 'n' || k == 'w')) {
        kit_key(k);
        return;
    }
    if (s == SCR_WAVE && (k == 's' || k == 't' || k == 'w' || k == 'q')) { wave_key(k); return; }

    if (edit_cell(&c, k)) {
        if (s == SCR_PHRASE && ed.col[s] == 1 && cell_get(&c) != GBT_NONE) ed.last_instr = cell_get(&c);
        if (s == SCR_PROJECT && ed.row[s] == 1) s8a_model(ed.model);
        if (s == SCR_PROJECT && ed.row[s] == 0) s8a_tempo(song.tempo);
        return;
    }

    switch (k) {
    case K_UP:    move_cursor(-1, 0); break;
    case K_DOWN:  move_cursor(1, 0); break;
    case K_LEFT:  move_cursor(0, -1); break;
    case K_RIGHT: move_cursor(0, 1); break;
    case K_PGUP:  move_cursor(-16, 0); break;
    case K_PGDN:  move_cursor(16, 0); break;
    case K_HOME:  move_cursor(-9999, 0); break;
    case K_END:   move_cursor(9999, 0); break;
    case K_TAB:   go((s + 1) % SCR_COUNT, 0); ed.nback = 0; break;
    case K_BTAB:  go((s + SCR_COUNT - 1) % SCR_COUNT, 0); ed.nback = 0; break;
    case K_ESC:   go_back(); break;
    case K_ENTER: if (c.link >= 0) open_link(&c); break;
    case K_C_LEFT: case K_C_RIGHT: case '<': case '>':
        if (SCR_ITEMS[s]) {
            int d = (k == K_C_LEFT || k == '<') ? -1 : 1;
            ed.item[s] = (ed.item[s] + d + SCR_ITEMS[s]) % SCR_ITEMS[s];
        }
        break;
    case K_C_UP: case K_F8:   if (ed.octave < 8) ed.octave++; message(0, "octave %d", ed.octave); break;
    case K_C_DOWN: case K_F7: if (ed.octave > 0) ed.octave--; message(0, "octave %d", ed.octave); break;
    case CTRL('N'): new_item(&c, 0); break;
    case CTRL('K'): new_item(&c, 1); break;
    case CTRL('C'): copy_paste(0); break;
    case CTRL('V'): copy_paste(1); break;

    /* playback */
    case ' ':
        if (st.live) {
            int ch = s == SCR_SONG ? ed.col[SCR_SONG] : ed.channel;
            int row = ed.row[SCR_SONG];
            s8a_live_queue(ch, song.song[row][ch] != GBT_NONE ? row : GBT_LIVE_STOP);
            message(0, "queued row %02X on %s", row, CH_NAME[ch]);
        } else if (st.playing) s8a_stop();
        else if (s == SCR_CHAIN) {
            s8a_play_chain(ed.channel, ed.item[SCR_CHAIN]);
            message(0, "looping chain %02X on %s", ed.item[SCR_CHAIN], CH_NAME[ed.channel]);
        } else if (s == SCR_PHRASE) {
            s8a_play_phrase(ed.channel, ed.item[SCR_PHRASE]);
            message(0, "looping phrase %02X on %s", ed.item[SCR_PHRASE], CH_NAME[ed.channel]);
        } else s8a_play(ed.row[SCR_SONG]);
        break;
    case 0:                                   /* ctrl+space: queue whole row (live) */
        if (st.live) {
            int row = ed.row[SCR_SONG];
            for (int ch = 0; ch < GBT_CHANNELS; ch++)
                s8a_live_queue(ch, song.song[row][ch] != GBT_NONE ? row : GBT_LIVE_STOP);
            message(0, "queued row %02X on all channels", row);
        }
        break;
    case K_F1: case K_F2: case K_F3: case K_F4: {
        int ch = k - K_F1;
        s8a_mute(ch, !st.ch[ch].muted);
        break;
    }
    case K_F5: s8a_live(!st.live); message(0, st.live ? "live mode off" : "live mode: Space queues a row"); break;
    case K_F6: s8a_stop(); break;
    case K_F9: case CTRL('F'):
        ed.follow = !ed.follow;
        message(0, ed.follow ? "follow on: the cursor tracks %s" : "follow off", CH_NAME[ed.channel]);
        break;

    /* files */
    case CTRL('S'):
        if (ed.path[0]) save_to(ed.path); else start_prompt(P_SAVE, "save as: ", "song.s8");
        break;
    case CTRL('W'): start_prompt(P_SAVE, "save as: ", ed.path[0] ? ed.path : "song.s8"); break;
    case CTRL('O'): start_prompt(P_OPEN, "open: ", ed.path); break;
    case CTRL('E'): start_prompt(P_EXPORT, "export (.wav .vgm .gbs .gb): ", "song.wav"); break;
    case CTRL('T'): start_prompt(P_STEMS, "export stems, base name: ", "song.wav"); break;
    case CTRL('Z'): undo(0); break;
    case CTRL('Y'): undo(1); break;
    case CTRL('Q'):
        if (ed.dirty && !ed.quit_armed) { ed.quit_armed = 1; message(1, "unsaved changes: Ctrl-Q again to quit"); }
        else ed.quit = 1;
        break;
    case '?': ed.help = 1; break;
    }
}

/* ======================================================================
 * drawing
 * ==================================================================== */
static int is_cursor(int row, int col) { return ed.row[ed.screen] == row && ed.col[ed.screen] == col; }

static void draw_cell(int x, int y, int row, int col, int dim_empty) {
    Cell c = get_cell(ed.screen, row, col);
    char buf[16];
    cell_text(&c, buf);
    if (dim_empty == 2) strcpy(buf, "--");          /* parameter of an empty command */
    int empty = (c.type == C_HEX && c.none_ok && cell_get(&c) == GBT_NONE) ||
                (c.type == C_NOTE && !cell_get(&c)) || (c.type == C_CMD && !cell_get(&c));
    put(x, y, is_cursor(row, col) ? A_CUR : in_sel(row, col) ? A_SEL : (empty && dim_empty) ? A_DIM : A_NORM, buf);
}

/* play marker for a row of the current chain/phrase/song */
static int playing_here(int scr, int row) {
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        if (!st.ch[ch].pos_valid) continue;
        if (scr == SCR_CHAIN && st.ch[ch].chain == ed.item[SCR_CHAIN] && st.ch[ch].chain_row == row) return 1;
        if (scr == SCR_PHRASE && st.ch[ch].phrase == ed.item[SCR_PHRASE] && st.ch[ch].phrase_row == row) return 1;
    }
    return 0;
}

static void draw_song(int top, int bottom) {
    int vis = bottom - top - 1;
    int *t = &ed.song_top, r0 = ed.row[SCR_SONG];
    if (r0 < *t) *t = r0;
    if (r0 >= *t + vis) *t = r0 - vis + 1;
    put(1, top, A_HEAD, "    PU1 PU2 WAV NOI");
    for (int i = 0; i < vis; i++) {
        int r = *t + i, y = top + 1 + i;
        if (r >= GBT_SONG_ROWS) break;
        int empty = 1;
        for (int ch = 0; ch < GBT_CHANNELS; ch++) if (song.song[r][ch] != GBT_NONE) empty = 0;
        putf(1, y, empty ? A_DIM : A_BAR, "%02X", r);
        for (int ch = 0; ch < GBT_CHANNELS; ch++) {
            int x = 5 + ch * 4;
            if (st.ch[ch].pos_valid && st.ch[ch].song_row == r) put(x, y, A_PLAY, ">");
            if (st.ch[ch].queued == r) put(x + 3, y, A_MSG, "*");
            draw_cell(x + 1, y, r, ch, 1);
        }
    }
}

static void draw_rows_header(int y, const char *h) { put(1, y, A_HEAD, h); }

static void draw_chain(int top) {
    draw_rows_header(top, "   PH TR");
    for (int r = 0; r < GBT_ROWS; r++) {
        int y = top + 1 + r;
        putf(1, y, A_BAR, "%X", r);
        if (playing_here(SCR_CHAIN, r)) put(2, y, A_PLAY, ">");
        draw_cell(4, y, r, 0, 1);
        draw_cell(7, y, r, 1, 0);
    }
}

/* the kit sample name a phrase row plays, or NULL if not a kit note */
static const char *kit_note_name(int phrase, int row) {
    const GbtPhrase *ph = &song.phrases[phrase];
    int note = ph->row[row].note, in = -1;
    if (!note) return NULL;
    for (int r = row; r >= 0 && in < 0; r--) if (ph->row[r].instr != GBT_NONE) in = ph->row[r].instr;
    if (in < 0 || in >= GBT_NUM_INSTR || song.instr[in].kit >= GBT_NUM_KITS) return NULL;
    const GbtKit *k = &song.kits[song.instr[in].kit];
    int slot = note - GBT_KIT_NOTE(0);
    if (slot < 0 || slot >= GBT_KIT_SLOTS || !k->length[slot]) return NULL;
    return k->name[slot][0] ? k->name[slot] : NULL;
}

static void draw_phrase(int top) {
    draw_rows_header(top, "   NOTE IN CMD");
    for (int r = 0; r < GBT_ROWS; r++) {
        int y = top + 1 + r;
        putf(1, y, A_BAR, "%X", r);
        if (playing_here(SCR_PHRASE, r)) put(2, y, A_PLAY, ">");
        draw_cell(4, y, r, 0, 1);
        const char *kn = kit_note_name(ed.item[SCR_PHRASE], r);
        if (kn) {                                   /* show the sample name */
            char b[4];
            snprintf(b, sizeof b, "%-3s", kn);
            put(4, y, is_cursor(r, 0) ? A_CUR : in_sel(r, 0) ? A_SEL : A_BAR, b);
        }
        draw_cell(9, y, r, 1, 1);
        draw_cell(12, y, r, 2, 1);
        draw_cell(13, y, r, 3, song.phrases[ed.item[SCR_PHRASE]].row[r].cmd ? 0 : 2);
    }
}

static void draw_instr(int top) {
    for (int r = 0; r < N_IFIELD; r++) {
        int y = top + r;
        put(1, y, A_HEAD, IFIELD[r].label);
        draw_cell(14, y, r, 0, 1);
    }
}

static void draw_table(int top) {
    draw_rows_header(top, "   V TR CMD CMD");
    const GbtTable *t = &song.tables[ed.item[SCR_TABLE]];
    for (int r = 0; r < GBT_ROWS; r++) {
        int y = top + 1 + r;
        putf(1, y, A_BAR, "%X", r);
        draw_cell(4, y, r, 0, 1);
        draw_cell(6, y, r, 1, 0);
        draw_cell(9, y, r, 2, 1);
        draw_cell(10, y, r, 3, t->cmd[0][r] ? 0 : 2);
        draw_cell(13, y, r, 4, 1);
        draw_cell(14, y, r, 5, t->cmd[1][r] ? 0 : 2);
    }
}

static void draw_groove(int top) {
    draw_rows_header(top, "   TICKS");
    const GbtGroove *g = &song.grooves[ed.item[SCR_GROOVE]];
    int end = 0;
    for (int r = 0; r < GBT_ROWS; r++) {
        int y = top + 1 + r;
        putf(1, y, A_BAR, "%X", r);
        if (!g->ticks[r]) end = 1;
        Cell c = get_cell(SCR_GROOVE, r, 0);
        char b[8];
        cell_text(&c, b);
        put(4, y, is_cursor(r, 0) ? A_CUR : end ? A_DIM : A_NORM, b);
    }
}

static void draw_wave(int top) {
    int w = ed.item[SCR_WAVE];
    for (int lvl = 15; lvl >= 0; lvl--) {
        int y = top + 15 - lvl;
        putf(1, y, A_DIM, "%X", lvl);
        for (int i = 0; i < 32; i++) {
            int v = (song.waves[w][i >> 1] >> ((i & 1) ? 0 : 4)) & 15;
            int cur = ed.col[SCR_WAVE] == i;
            if (v >= lvl) put_ch(3 + i, y, 0x2588, cur ? A_PLAY : in_sel(0, i) ? A_MSG : A_BAR);
            else if (cur) put_ch(3 + i, y, 0x00B7, A_DIM);
        }
    }
    for (int i = 0; i < 32; i++) draw_cell(3 + i, top + 17, 0, i, 0);
}

static void draw_kit(int top) {
    const GbtKit *K = &song.kits[ed.item[SCR_KIT]];
    putf(1, top, A_HEAD, "SL NOTE NAME SAMPLES  SECONDS");
    for (int r = 0; r < GBT_KIT_SLOTS; r++) {
        int y = top + 1 + r, cur = ed.row[SCR_KIT] == r;
        char nn[8];
        note_name(GBT_KIT_NOTE(r), nn);
        if (K->length[r]) putf(1, y, cur ? A_CUR : A_NORM, "%X  %s  %-3s  %5d   %5.2f ", r, nn,
                               K->name[r][0] ? K->name[r] : "---", K->length[r], K->length[r] / (double)GBT_KIT_RATE);
        else putf(1, y, cur ? A_CUR : A_DIM, "%X  %s  ---  -----   ----- ", r, nn);
    }
    putf(1, top + 1 + GBT_KIT_SLOTS, A_DIM, "used %d / %d samples (%.1f s)", K->used, GBT_KIT_SAMPLES,
         K->used / (double)GBT_KIT_RATE);
}

static void draw_project(int top) {
    for (int r = 0; r < 2; r++) {
        Cell c = get_cell(SCR_PROJECT, r, 0);
        put(1, top + r, A_HEAD, c.label);
        draw_cell(14, top + r, r, 0, 0);
    }
    putf(1, top + 3, A_DIM, "file     %s%s", ed.path[0] ? ed.path : "(not saved)", ed.dirty ? " *" : "");
    put(1, top + 5, A_DIM, "Ctrl-S save   Ctrl-W save as");
    put(1, top + 6, A_DIM, "Ctrl-O open   Ctrl-E export .wav");
    put(1, top + 7, A_DIM, "Ctrl-T export stems (one .wav per channel)");
}

static void draw_panel(int x, int top) {
    int solo = 0;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) if (st.ch[ch].solo && st.ch[ch].pos_valid) solo = 1;
    const char *state = !st.playing ? "STOP" : st.live ? "LIVE" : solo ? "LOOP" : "PLAY";
    if (ed.follow) put(x + 22, top, A_MSG, "FOLLOW");
    putf(x, top, st.playing ? A_PLAY : A_HEAD, "%s", state);
    if (st.clock_sync) putf(x + 5, top, A_NORM, "EXT CLK  %s", MODEL_NAMES[ed.model]);
    else putf(x + 5, top, A_NORM, "%3d BPM  %s", st.playing ? st.tempo : song.tempo, MODEL_NAMES[ed.model]);
    static int last_midi, midi_glow;
    if (st.midi_events != last_midi) { last_midi = st.midi_events; midi_glow = 10; }
    if (midi_glow > 0) { midi_glow--; put(x + 17, top, A_PLAY, "MIDI"); }
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        int y = top + 2 + ch;
        int sel = ch == ed.channel;
        putf(x, y, sel ? A_TITLE : A_HEAD, "%s", CH_NAME[ch]);
        if (st.ch[ch].muted) { put(x + 4, y, A_WARN, "muted"); continue; }
        if (st.ch[ch].pos_valid) {
            char sr[4] = "--", chn[4] = "--";
            if (!st.ch[ch].solo) snprintf(sr, sizeof sr, "%02X", st.ch[ch].song_row & 0xFF);
            if (st.ch[ch].chain < GBT_NUM_CHAINS) snprintf(chn, sizeof chn, "%02X", st.ch[ch].chain);
            putf(x + 4, y, A_NORM, "%s %s %02X.%X", sr, chn,
                 st.ch[ch].phrase == GBT_NONE ? 0 : st.ch[ch].phrase, st.ch[ch].phrase_row);
        }
        else put(x + 4, y, A_DIM, "-- -- --.-");
        if (st.ch[ch].sounding) {
            char nn[8];
            note_name(st.ch[ch].note, nn);
            putf(x + 16, y, A_PLAY, "%s", nn);
        }
        if (st.ch[ch].queued >= 0) putf(x + 20, y, A_MSG, "q%02X", st.ch[ch].queued);
    }
    putf(x, top + 7, A_DIM, "octave %d  instr %02X", ed.octave, ed.last_instr);

    /* context help for the cell under the cursor */
    Cell c = get_cell(ed.screen, ed.row[ed.screen], ed.col[ed.screen]);
    const char *help = c.help;
    if (c.type == C_CMD || (ed.screen == SCR_PHRASE && ed.col[SCR_PHRASE] == 3) ||
        (ed.screen == SCR_TABLE && (ed.col[SCR_TABLE] == 3 || ed.col[SCR_TABLE] == 5))) {
        char cmd = 0;
        if (ed.screen == SCR_PHRASE) cmd = song.phrases[ed.item[SCR_PHRASE]].row[ed.row[SCR_PHRASE]].cmd;
        else cmd = song.tables[ed.item[SCR_TABLE]].cmd[ed.col[SCR_TABLE] >= 4][ed.row[SCR_TABLE]];
        help = cmd >= 'A' && cmd <= 'Z' ? (CMD_HELP[cmd - 'A'] ? CMD_HELP[cmd - 'A'] : "no such command")
                                        : "command letter: A C D E F G H K L M O P R S T V W Z";
    }
    if (help) {                                    /* word-wrap into the panel */
        int width = W - x - 1, y = top + 9;
        const char *p = help;
        while (*p && y < H - 3) {
            int n = (int)strlen(p);
            if (n > width) { n = width; while (n > 0 && p[n] != ' ') n--; if (!n) n = width; }
            char line[128];
            snprintf(line, sizeof line, "%.*s", n, p);
            put(x, y++, A_MSG, line);
            p += n;
            while (*p == ' ') p++;
        }
    }
}

static void draw_help(void) {
    static const char *const L[] = {
        "editor keys (any key closes)",
        "",
        "Tab / Shift-Tab   next / previous screen     Enter  open item under cursor",
        "Esc               back                       < > or Ctrl-Left/Right  item -/+",
        "arrows            move   PgUp/PgDn Home/End  jump",
        "0-9 A-F           type hex value             Del / Backspace  clear",
        "+ - or Shift-Left/Right  value -1/+1         Shift-Up/Down  +16/-16 (octave)",
        "z s x d c v g b h n j m ,  /  q 2 w 3 e r 5 t 6 y 7 u i   notes (phrase)",
        "F7 F8 or Ctrl-Up/Down  octave                letters in CMD column: command",
        "Ctrl-N new item in cell   Ctrl-K clone it    Ctrl-C / Ctrl-V  copy / paste item",
        "Ctrl-B select block (move to extend), Ctrl-A select all: then Ctrl-C copy,",
        "  Ctrl-X cut, Del clear, +/- Shift-Up/Down transpose, Esc cancel; Ctrl-V pastes",
        "Ctrl-Z undo   Ctrl-Y redo",
        "Space    play from song row; in CHAIN/PHRASE loop it / stop   F1-F4 mute",
        "F5       live mode: Space queues the row on a channel, Ctrl-Space on all, Del stops",
        "F6       stop          F9 or Ctrl-F  follow playback with the cursor",
        "Ctrl-S save  Ctrl-W save as  Ctrl-O open  Ctrl-Q quit  Ctrl-T export stems",
        "Ctrl-E export: the name picks the format (.wav, .vgm, .gbs or a .gb ROM)",
        "WAVE: Up/Down change sample, s t w q = sine triangle saw square",
        "KIT: Enter .wav, w speak (ARPAbet), n name, p preview, Del remove, b drums, x clear",
    };
    int n = (int)(sizeof L / sizeof L[0]);
    for (int i = 0; i < n && 2 + i < H; i++) put(2, 2 + i, i == 0 ? A_TITLE : A_NORM, L[i]);
}

static void draw(void) {
    screen_size();
    if (W < 80 || H < 24) {
        putf(0, 0, A_WARN, "editor needs an 80x24 terminal (now %dx%d)", W, H);
        flush_screen();
        return;
    }
    /* title bar */
    put(0, 0, A_TITLE, " s8 ");
    int x = 5;
    for (int s = 0; s < SCR_COUNT; s++) {
        put(x, 0, s == ed.screen ? A_TAB : A_DIM, SCR_NAME[s]);
        x += (int)strlen(SCR_NAME[s]) + 1;
    }
    char file[64];
    const char *base = strrchr(ed.path, '/');
    base = base ? base + 1 : ed.path;
    snprintf(file, sizeof file, "%.30s%s", base[0] ? base : "untitled", ed.dirty ? "*" : "");
    int fl = (int)strlen(file);
    if (x + 1 + fl < W) put(W - fl - 1, 0, A_NORM, file);

    if (ed.help) { draw_help(); }
    else {
        int s = ed.screen;
        if (SCR_ITEMS[s]) putf(1, 1, A_TITLE, "%s %02X", SCR_NAME[s], ed.item[s]);
        else put(1, 1, A_TITLE, SCR_NAME[s]);
        if (s == SCR_PHRASE || s == SCR_CHAIN) putf(12, 1, A_DIM, "on %s", CH_NAME[ed.channel]);
        int top = 3;
        switch (s) {
        case SCR_SONG:    draw_song(top - 1, H - 2); break;
        case SCR_CHAIN:   draw_chain(top - 1); break;
        case SCR_PHRASE:  draw_phrase(top - 1); break;
        case SCR_INSTR:   draw_instr(top); break;
        case SCR_TABLE:   draw_table(top - 1); break;
        case SCR_GROOVE:  draw_groove(top - 1); break;
        case SCR_WAVE:    draw_wave(top); break;
        case SCR_KIT:     draw_kit(top - 1); break;
        case SCR_PROJECT: draw_project(top); break;
        }
        draw_panel(42, 2);
    }

    /* bottom lines */
    put(0, H - 2, A_DIM, " Tab screens  Enter open  Esc back  Space play  F5 live  ? help  ^S save  ^Q quit");
    if (ed.prompt) {
        putf(0, H - 1, A_HEAD, " %s", ed.prompt_label);
        int px = 1 + (int)strlen(ed.prompt_label);
        put(px, H - 1, A_NORM, ed.prompt_buf);
        put_ch(px + (int)strlen(ed.prompt_buf), H - 1, ' ', A_CUR);
    } else if (ed.msg[0]) putf(0, H - 1, ed.msg_warn ? A_WARN : A_MSG, " %s", ed.msg);
    flush_screen();
}

static void follow_playback(void) {
    if (!ed.follow || !st.playing) return;
    int ch = ed.channel;
    if (!st.ch[ch].pos_valid) return;
    switch (ed.screen) {
    case SCR_SONG:
        if (!st.ch[ch].solo) { ed.row[SCR_SONG] = st.ch[ch].song_row; ed.col[SCR_SONG] = ch; }
        break;
    case SCR_CHAIN:
        if (st.ch[ch].chain < GBT_NUM_CHAINS) {
            ed.item[SCR_CHAIN] = st.ch[ch].chain;
            ed.row[SCR_CHAIN] = st.ch[ch].chain_row;
        }
        break;
    case SCR_PHRASE:
        if (st.ch[ch].phrase < GBT_NUM_PHRASES) {
            ed.item[SCR_PHRASE] = st.ch[ch].phrase;
            ed.row[SCR_PHRASE] = st.ch[ch].phrase_row;
        }
        break;
    }
}

/* ======================================================================
 * main
 * ==================================================================== */
int main(int argc, char **argv) {
    const char *file = NULL;
    const char *midi = NULL;
    int cgb = 0, sync = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--cgb")) cgb = 1;
        else if (!strcmp(argv[i], "--midi") && i + 1 < argc) midi = argv[++i];
        else if (!strcmp(argv[i], "--midi-sync")) sync = 1;
        else if (argv[i][0] != '-' && !file) file = argv[i];
        else { fprintf(stderr, "usage: editor [song.s8] [--cgb] [--midi DEVICE [--midi-sync]]\n"); return 2; }
    }
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) { fprintf(stderr, "editor needs a terminal\n"); return 1; }

    gbt_song_init(&defsong);
    if (file) {
        char err[128];
        FILE *f = fopen(file, "r");
        if (f) {
            fclose(f);
            if (gbt_song_load(&song, file, err, sizeof err)) { fprintf(stderr, "%s: %s\n", file, err); return 1; }
        } else {
            gbt_song_init(&song);                 /* new file */
            song.tempo = 128;
        }
        snprintf(ed.path, sizeof ed.path, "%s", file);
    } else demo_song(&song);

    ed.octave = 4;
    ed.last_instr = 0;
    ed.clip_kind = -1;
    ed.model = (uint8_t)(cgb ? GB_MODEL_CGB : GB_MODEL_DMG);
    if (!file) message(0, "built-in demo loaded. Press ? for keys, Space to play.");
    else message(0, "%s. Press ? for keys, Space to play.", file);

    const char *dev = NULL;
    if (s8a_start(&song, RATE, &dev)) { fprintf(stderr, "could not open an audio device\n"); return 1; }
    if (cgb) s8a_model(GB_MODEL_CGB);
    if (midi) {
        if (s8a_midi_open(midi)) { s8a_close(); fprintf(stderr, "cannot open MIDI input %s\n", midi); return 1; }
        if (sync) s8a_clock_sync(1);
        message(0, "MIDI in: %s%s. Press ? for keys.", midi, sync ? " (clock sync)" : "");
    }

    term_setup();
    while (!ed.quit) {
        int k = read_key(16);
        while (k != K_NONE) {
            edit_begin();
            handle_key(k);
            edit_end();
            if (ed.quit) break;
            k = read_key(0);
        }
        s8a_sync();
        s8a_status(&st);
        follow_playback();
        draw();
    }
    s8a_close();
    term_restore();
    while (undo_n) free(undo_st[--undo_n]);
    while (redo_n) free(redo_st[--redo_n]);
    free(scr); free(prev); free(out_buf);
    return 0;
}
