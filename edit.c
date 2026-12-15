/* edit.c - the song being edited: cells, undo, items, files, prompts and
 * block selection. */
#define _DEFAULT_SOURCE
#include "editor.h"
#include "demo.h"
#include "speech.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


const char *const SCR_NAME[SCR_COUNT] = {
    "SONG", "CHAIN", "PHRASE", "INSTR", "TABLE", "GROOVE", "WAVE", "SYNTH", "KIT", "PROJECT" };
const int SCR_ITEMS[SCR_COUNT] = {           /* item count per screen */
    0, GBT_NUM_CHAINS, GBT_NUM_PHRASES, GBT_NUM_INSTR, GBT_NUM_TABLES,
    GBT_NUM_GROOVES, GBT_NUM_WAVES, GBT_NUM_SYNTHS, GBT_NUM_KITS, 0 };
const char *const CH_NAME[GBT_CHANNELS] = { "PU1", "PU2", "WAV", "NOI" };

GbtSong song;                      /* the song being edited (UI thread) */
GbtSong defsong;                   /* defaults, to find unused items   */
static GbtSong before;                    /* snapshot for undo                */
S8Status st;
EdState ed;

void message(int warn, const char *fmt, ...) {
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
void edit_begin(void) { before = song; }
void edit_end(void) {
    if (ed.no_record) { ed.no_record = 0; return; }
    int syn = ed.item[SCR_SYNTH];                 /* a synth edit: its waves follow */
    if (memcmp(&before.synths[syn], &song.synths[syn], sizeof song.synths[syn])) gbt_synth_render(&song, syn);
    if (!memcmp(&before, &song, sizeof song)) return;
    GbtSong *c = song_dup(&before);
    if (c) stack_push(undo_st, &undo_n, c);
    while (redo_n) free(redo_st[--redo_n]);
    if (ed.just_loaded) ed.just_loaded = 0; else ed.dirty = 1;
}
void undo(int redo) {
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

const char *const PAN_NAMES[]  = { "OFF", "L", "R", "LR" };
const char *const VIB_NAMES[]  = { "hf", "saw", "sine", "square" };
const char *const LOOP_NAMES[] = { "once", "forward", "pingpong" };
const char *const MODEL_NAMES[] = { "DMG", "CGB" };

#define IF(lbl, fld, ty, mx, no, wr, nm, nn, lk, hp) \
    { lbl, offsetof(GbtInstrument, fld), ty, mx, no, wr, nm, nn, lk, hp }
const InstrField IFIELD[] = {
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
const int N_IFIELD = (int)(sizeof IFIELD / sizeof IFIELD[0]);

/* the wave synth's parameters; editing any re-renders its 16 waves */
#define SF(lbl, fld, ty, mx, nm, nn, hp) \
    { lbl, offsetof(GbtSynth, fld), ty, mx, 0, 0, nm, nn, -1, hp }
const InstrField SFIELD[] = {
    SF("shape",      shape,      C_ENUM, 3,   GBT_SYNTH_SHAPES, 4,  "base wave: sine, triangle, saw, square  (+/-)"),
    SF("filter",     filter,     C_ENUM, 3,   GBT_SYNTH_FILTERS, 4, "filter: lowpass, highpass, bandpass, off  (+/-)"),
    SF("resonance",  resonance,  C_HEX,  15,  NULL, 0, "filter resonance 0-F: a peak at the cutoff"),
    SF("distortion", distortion, C_ENUM, 1,   GBT_SYNTH_DISTS, 2,   "clip at full scale, or fold back (brighter)"),
    SF("volume",     volume,     C_HEX,  255, NULL, 0, "volume, frame 0  (over 80 drives the distortion)"),
    SF("volume end", volume_end, C_HEX,  255, NULL, 0, "volume, frame F"),
    SF("cutoff",     cutoff,     C_HEX,  255, NULL, 0, "filter cutoff, frame 0  (00 dark .. FF open)"),
    SF("cutoff end", cutoff_end, C_HEX,  255, NULL, 0, "filter cutoff, frame F"),
    SF("phase",      phase,      C_HEX,  255, NULL, 0, "squeeze the wave into the start of the period, frame 0"),
    SF("phase end",  phase_end,  C_HEX,  255, NULL, 0, "phase squeeze, frame F"),
    SF("vshift",     vshift,     C_HEX,  255, NULL, 0, "shift the wave up, wrapping round, frame 0"),
    SF("vshift end", vshift_end, C_HEX,  255, NULL, 0, "vertical shift, frame F"),
};
const int N_SFIELD = (int)(sizeof SFIELD / sizeof SFIELD[0]);

const char *const CMD_HELP[26] = {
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
    case SCR_SYNTH: return N_SFIELD;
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

Cell get_cell(int s, int row, int col) {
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
    case SCR_SYNTH: {
        const InstrField *f = &SFIELD[row];
        c.type = f->type; c.p = (uint8_t *)&song.synths[it] + f->off; c.max = f->max;
        c.names = f->names; c.nnames = f->nnames; c.label = f->label; c.help = f->help;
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

int cell_get(const Cell *c) {
    if (c->ip) return *c->ip;
    if (!c->p) return 0;
    uint8_t b = *c->p;
    return c->nib == 1 ? b >> 4 : c->nib == 2 ? (b & 15) : b;
}
void cell_set(const Cell *c, int v) {
    if (c->ip) { *c->ip = v; return; }
    if (!c->p) return;
    if (c->nib == 1) *c->p = (uint8_t)((*c->p & 0x0F) | (v & 15) << 4);
    else if (c->nib == 2) *c->p = (uint8_t)((*c->p & 0xF0) | (v & 15));
    else *c->p = (uint8_t)v;
}

void note_name(int n, char *buf) {
    static const char *const N[12] = {"C-","C#","D-","D#","E-","F-","F#","G-","G#","A-","A#","B-"};
    if (n < 12 || n > 127) strcpy(buf, "---"); else snprintf(buf, 8, "%s%d", N[n % 12], (n / 12 - 1) % 10);
}

/* text of a cell value */
void cell_text(const Cell *c, char *buf) {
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
    case SCR_SYNTH:  *size = sizeof(GbtSynth);      return &song.synths[it];
    }
    *size = 0;
    return NULL;
}

/* ^N (clone = 0) or ^K (clone = 1) on a cell that links to an item */
void new_item(const Cell *c, int clone) {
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
void go(int scr, int push) {
    if (scr < 0 || scr >= SCR_COUNT || scr == ed.screen) return;
    if (push && ed.nback < 16) ed.back[ed.nback++] = ed.screen;
    ed.screen = scr;
    if (ed.row[scr] >= screen_rows(scr)) ed.row[scr] = 0;
    if (ed.col[scr] >= screen_cols(scr)) ed.col[scr] = 0;
}
void go_back(void) {
    if (ed.nback) { ed.screen = ed.back[--ed.nback]; return; }
    static const int parent[SCR_COUNT] = { SCR_SONG, SCR_SONG, SCR_CHAIN, SCR_PHRASE, SCR_INSTR,
                                           SCR_PROJECT, SCR_INSTR, SCR_WAVE, SCR_INSTR, SCR_SONG };
    ed.screen = parent[ed.screen];
}

/* Enter on a link cell: open the item (creating one if the cell is empty) */
void open_link(const Cell *c) {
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
        int lost = vgm && gbt_song_uses_kits(&song);
        message(lost, lost
                ? "exported %s (drum kits sound wrong in .vgm: try .gbs or .gb)" : "exported %s", path);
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

void save_to(const char *path) {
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

void start_prompt(int kind, const char *label, const char *initial) {
    ed.prompt = kind;
    snprintf(ed.prompt_label, sizeof ed.prompt_label, "%s", label);
    snprintf(ed.prompt_buf, sizeof ed.prompt_buf, "%s", initial ? initial : "");
}

void prompt_key(int k) {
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

void preview(int note, int instr) {
    if (note > 0) s8a_preview(ed.channel, note, instr == GBT_NONE ? ed.last_instr : instr);
}

/* edit the cell under the cursor; returns 1 if the key was used */
int edit_cell(const Cell *c, int k) {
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

void move_cursor(int dr, int dc) {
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
struct { int rows, cols; BlockCell cell[BLOCK_MAX]; } block;

static int sel_ok(int s) {
    return s == SCR_SONG || s == SCR_CHAIN || s == SCR_PHRASE || s == SCR_TABLE ||
           s == SCR_GROOVE || s == SCR_WAVE;
}
int sel_live(void) {
    return ed.sel && ed.sel_screen == ed.screen && ed.sel_item == ed.item[ed.screen];
}
static void sel_rect(int *r0, int *r1, int *c0, int *c1) {
    int s = ed.screen;
    *r0 = ed.sel_row < ed.row[s] ? ed.sel_row : ed.row[s];
    *r1 = ed.sel_row < ed.row[s] ? ed.row[s] : ed.sel_row;
    *c0 = ed.sel_col < ed.col[s] ? ed.sel_col : ed.col[s];
    *c1 = ed.sel_col < ed.col[s] ? ed.col[s] : ed.sel_col;
}
int in_sel(int row, int col) {
    if (!sel_live()) return 0;
    int r0, r1, c0, c1;
    sel_rect(&r0, &r1, &c0, &c1);
    return row >= r0 && row <= r1 && col >= c0 && col <= c1;
}
void sel_start(void) {
    int s = ed.screen;
    if (!sel_ok(s)) { message(1, "no block selection on the %s screen", SCR_NAME[s]); return; }
    ed.sel = 1; ed.sel_screen = s; ed.sel_item = ed.item[s];
    ed.sel_row = ed.row[s]; ed.sel_col = ed.col[s];
    message(0, "selecting: move to extend, ^C copy, ^X cut, Del clear, +/- transpose, Esc cancel");
}
void sel_all(void) {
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
int sel_key(int k) {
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

void copy_paste(int paste) {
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


void undo_free(void) {
    while (undo_n) free(undo_st[--undo_n]);
    while (redo_n) free(redo_st[--redo_n]);
}
