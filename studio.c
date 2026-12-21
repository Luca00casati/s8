/* studio.c - s8's song studio: a window for writing songs.
 *
 *   ./studio [song.s8]
 *
 * The song is a list of sections (a verse, a chorus...), each a few bars of
 * notes on the four Game Boy channels, and the order they play in. Notes go
 * on a piano roll (drums on a grid); instruments are set with sliders. It
 * saves song files of format 2 (docs/FORMAT.md).
 *
 * Mouse: left click puts a note (drag right: how long it lasts; a click: as
 * long as the last one), right click
 * takes it away. Click a note to choose it, drag it to move it (its last
 * step, sideways: to make it longer or shorter); shift+drag chooses the notes in a
 * box, ctrl+click adds one. Wheel scrolls (with shift: along the bars).
 * Keys:  space play the song (from the chosen place) / stop
 *        enter loop the section        1-4 channel     tab next page
 *        z s x d c v g b h n j m ,  try the instrument; - = octave
 *        arrows move the chosen notes (shift: an octave, a bar)
 *        delete remove them (none chosen: clear the channel here)
 *        ctrl+a choose all, ctrl+c / ctrl+v copy and paste (at the mouse),
 *        ctrl+d copy them after themselves
 *        ctrl+z undo, ctrl+y redo, ctrl+o open, ctrl+s save,
 *        ctrl+shift+s save as, ctrl+e export, ctrl+n new song, ctrl and + - 0 (or the wheel) the text size
 * Pages: notes, tables (run by instruments or the A effect), grooves (the
 * timing of steps), synths (waves that change as a note plays), kits (drum
 * samples played on the wave channel).
 * The title bar and the dialogs are the studio's own, drawn like the rest.
 * Drop a .s8 file on the window to open it.
 */
#define _DEFAULT_SOURCE
#include "studio.h"
#include "s8audio.h"
#include "gbtsong.h"
#include "speech.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RATE      44100
#define STEPS     GBT_ROWS
#define UNDO_MAX  100
#define ROW_H     12                             /* a piano roll row */

static const char *const CH_NAME[GBT_CHANNELS] = { "Pulse 1", "Pulse 2", "Wave", "Noise" };
static const char *const NOTE_NAME[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
static const uint32_t INSTR_COLOR[8] = { 0x6cc4ff, 0xff8f6c, 0x9be07a, 0xe0c45c, 0xc792ea, 0x5ce0c8, 0xff6c9e, 0xb0b8c8 };

/* a new song */
static const char *const STARTER =
    "s8song 2\n"
    "tempo 120\n"
    "instrument lead pulse1 volume 11\n"
    "instrument harmony pulse2 volume 7 duty 25%\n"
    "instrument bass wave\n"
    "instrument kick noise volume 15 fade 2 note C2\n"
    "instrument snare noise volume 13 fade 2 note A5\n"
    "instrument hat noise volume 5 fade 1 metallic note C8\n"
    "section A bars 4\n"
    "song A\n";

/* ---------------- state ---------------- */
static GbtSong song;                             /* instruments etc.; chains built from arr */
static GbtSong heard;                            /* what the audio thread follows */
static GbtArrangement arr;
static char path[1024];                          /* "" = not saved yet */
static int dirty;                                /* it isn't as in the file: state != saved */
static unsigned state, saved, states;            /* every edit makes a new state; undo goes back to an old one */
static int cur_sec, cur_ch, slot;                /* slot: the chosen place in the order */
static int cur_instr[GBT_CHANNELS];
static int top_note[GBT_CHANNELS] = { 84, 84, 72, 0 }, first_step;
static int looping, octave = 5, muted[GBT_CHANNELS];
static int audio_ok;
static int maximized(void);
static char msg[256];
static Uint32 msg_until;
static S8Status st;

typedef struct { GbtArrangement arr; GbtSong *song; int cur_sec, slot; unsigned state; } Snap;
static Snap undo[UNDO_MAX], redo_[UNDO_MAX];
static int nundo, nredo;
static int editing, edit_changed;                /* inside a drag that edits */

/* text entry (names, words to say) */
enum { ENTRY_NONE, ENTRY_SECTION, ENTRY_INSTR, ENTRY_SAY, ENTRY_SLOT };
static int entry;
static char entry_buf[256];

/* clipboard: one part */
static GbtStep clip[GBT_SECTION_STEPS];
static int clip_len;

/* the chosen notes (where they start) in the current section and channel */
static uint8_t selected[GBT_SECTION_STEPS];
static int sel_sec = -1, sel_ch = -1;
typedef struct { int at, off, end, eff; GbtStep st; } Unit;   /* a note, the off that ends it (or -1), where it ends (-1: with the part), its instrument */
static Unit nclip[GBT_SECTION_STEPS];             /* copied notes, from step 0 */
static int nnclip;

enum { PAGE_NOTES, PAGE_TABLES, PAGE_GROOVES, PAGE_SYNTHS, PAGE_KITS, PAGE_SONG, N_PAGES };
static int page, cur_table, cur_groove, cur_synth = 1, cur_kit, cur_slot, say_pitch = 110;
static int table_row = -1, table_col;
static const char *hint;                          /* what the page says in the status line */
static int hover_step = -1;                       /* the step under the mouse, or -1 */
static SDL_Window *window;
static void find_notes(void);
static Ui ui;
static int W, H;                                 /* the window, in layout pixels */
enum { ROOMY_W = 1100, ROOMY_H = 640 };          /* below: the sections on a page of their own; effects folded up */
static int narrow, low;
static int text_size = 100;                      /* percent; `biggest`: what this window has room for */
static int biggest = 100;
static const int TEXT_SIZE[] = { 75, 90, 100, 110, 125, 140, 150, 175, 200, 250, 300 };

static void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    msg_until = SDL_GetTicks() + 6000;
}

static void note_text(int n, char *buf, size_t size) {
    if (n < 12 || n > 127) { snprintf(buf, size, "--"); return; }
    snprintf(buf, size, "%s%d", NOTE_NAME[n % 12], n / 12 - 1);
}

static GbtSection *sec(void) { return &arr.sec[cur_sec]; }

/* ---------------- the song the player hears ---------------- */
static int has_master(const GbtSong *s) {
    for (int i = 0; i < GBT_NUM_PHRASES; i++)
        for (int k = 0; k < GBT_ROWS; k++) if (s->phrases[i].row[k].cmd == 'M') return 1;
    for (int i = 0; i < GBT_NUM_TABLES; i++)
        for (int k = 0; k < GBT_ROWS; k++) if (s->tables[i].cmd[0][k] == 'M' || s->tables[i].cmd[1][k] == 'M') return 1;
    return 0;
}

static int loop_sec = -1;                         /* the section heard when looping */
static int rebuild(void) {
    static int master;                           /* what plays sets the master volume */
    char err[160];
    if (gbt_arr_to_song(&arr, &song, err, sizeof err)) { say("%s", err); return -1; }
    heard = song;
    loop_sec = cur_sec;
    if (looping) {                               /* only this section, round and round */
        GbtArrangement one = arr;
        one.order[0] = (int16_t)cur_sec;
        one.norder = 1;
        gbt_arr_to_song(&one, &heard, err, sizeof err);
    }
    int had = master;
    master = has_master(&heard);
    if (audio_ok) s8a_sync();
    if (audio_ok && had && !master) s8a_master(0x77);   /* the last one is gone: full volume again */
    return 0;
}

/* ---------------- undo ---------------- */
static void snap_free(Snap *s) { gbt_arr_free(&s->arr); free(s->song); s->song = NULL; }

static int snap_take(Snap *s) {
    gbt_arr_init(&s->arr);
    s->song = malloc(sizeof *s->song);
    if (!s->song || gbt_arr_copy(&s->arr, &arr)) { snap_free(s); return -1; }
    *s->song = song;
    s->cur_sec = cur_sec; s->slot = slot; s->state = state;
    return 0;
}

static void snap_put(Snap *s) {
    gbt_arr_copy(&arr, &s->arr);
    song = *s->song;
    cur_sec = s->cur_sec < arr.nsec ? s->cur_sec : 0;
    slot = s->slot;
    state = s->state;
    dirty = state != saved;
}

static void push(Snap *stack, int *n, Snap *s) {
    if (*n == UNDO_MAX) { snap_free(&stack[0]); memmove(stack, stack + 1, (UNDO_MAX - 1) * sizeof *stack); (*n)--; }
    stack[(*n)++] = *s;
}

/* call before changing anything; edit_done() after */
static void edit_begin(void) {
    if (editing) return;
    Snap s;
    if (snap_take(&s)) { say("out of memory"); return; }
    push(undo, &nundo, &s);
    editing = 1;
    edit_changed = 0;
}

static void edit_change(void) {
    if (!editing) edit_begin();
    if (rebuild()) {                              /* too much music: back to before */
        snap_put(&undo[nundo - 1]);
        rebuild();
        return;
    }
    edit_changed = 1;
    state = ++states;
    dirty = 1;
}

static void edit_done(void) {
    if (!editing) return;
    editing = 0;
    if (!edit_changed) { snap_free(&undo[--nundo]); return; }
    while (nredo) snap_free(&redo_[--nredo]);
}

static void undo_redo(int redo) {
    Snap *from = redo ? redo_ : undo, *to = redo ? undo : redo_;
    int *nf = redo ? &nredo : &nundo, *nt = redo ? &nundo : &nredo;
    if (editing) edit_done();
    if (!*nf) { say(redo ? "nothing to redo" : "nothing to undo"); return; }
    Snap now;
    int tempo = song.tempo;
    if (snap_take(&now)) return;
    push(to, nt, &now);
    Snap *s = &from[--*nf];
    snap_put(s);
    snap_free(s);
    rebuild();
    if (audio_ok && song.tempo != tempo) s8a_tempo(song.tempo);
}

/* an edit that failed halfway: as it was, and nothing to undo */
static void edit_cancel(void) {
    if (!editing) return;
    snap_put(&undo[nundo - 1]);
    edit_changed = 0;
    edit_done();
}

static void undo_clear(void) {
    while (nundo) snap_free(&undo[--nundo]);
    while (nredo) snap_free(&redo_[--nredo]);
}

/* ---------------- names ---------------- */
static int good_name(const char *n) {
    static const char *const CH[] = { "pulse1", "pulse2", "wave", "noise" };
    size_t len = strlen(n);
    int other = 0;
    if (!len || len >= GBT_NAME_LEN) return 0;
    for (int i = 0; i < 4; i++) if (!SDL_strcasecmp(n, CH[i])) return 0;
    for (; *n; n++) {
        char c = *n;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
        if (c != '-') other = 1;
    }
    return other;
}

static int section_named(const char *n) {
    for (int i = 0; i < arr.nsec; i++) if (!strcmp(arr.sec[i].name, n)) return i;
    return -1;
}

static int instr_named(const char *n) {
    for (int i = 0; i < GBT_NUM_INSTR; i++) if (!strcmp(song.instr_name[i], n)) return i;
    return -1;
}

static void unique(char *out, const char *base, int (*taken)(const char *)) {
    char name[GBT_NAME_LEN];                      /* not in out: that may be one of the names taken() looks at */
    snprintf(name, sizeof name, "%.15s", base);
    for (int i = 2; taken(name) >= 0; i++) snprintf(name, sizeof name, "%.12s%d", base, i % 1000);
    memcpy(out, name, sizeof name);
}

/* ---------------- instruments ---------------- */
static int instr_used(int i) {
    for (int s = 0; s < arr.nsec; s++)
        for (int ch = 0; ch < GBT_CHANNELS; ch++)
            for (int k = 0; k < GBT_SECTION_STEPS; k++) if (arr.sec[s].step[ch][k].instr == i) return 1;
    return 0;
}

static int instr_for(int i, int ch) {          /* listed with this channel? */
    return song.instr_name[i][0] && (song.instr_home[i] == ch + 1 || song.instr_home[i] == 0);
}

static int instr_list(int ch, int *out) {
    int n = 0;
    for (int i = 0; i < GBT_NUM_INSTR; i++) if (instr_for(i, ch)) out[n++] = i;
    return n;
}

static int row_of(const int *list, int nlist, int instr) {
    for (int k = 0; k < nlist; k++) if (list[k] == instr) return k;
    return -1;
}

/* the chosen instruments still exist (an undo may have taken them away) */
static void check_instruments(void) {
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        int i = cur_instr[ch], list[GBT_NUM_INSTR];
        if (i != GBT_NONE && i < GBT_NUM_INSTR && song.instr_name[i][0]) continue;
        cur_instr[ch] = instr_list(ch, list) ? list[0] : GBT_NONE;
    }
}

static int instr_note(int i) {                  /* the note a drum hit plays */
    return song.instr_note[i] >= 12 && song.instr_note[i] < 128 ? song.instr_note[i] : 60;
}

static void instr_new(void) {
    static const char *const BASE[GBT_CHANNELS] = { "lead", "harmony", "bass", "drum" };
    int i = 0;
    while (i < GBT_NUM_INSTR && (song.instr_name[i][0] || instr_used(i))) i++;
    if (i == GBT_NUM_INSTR) { say("there are %d instruments already", GBT_NUM_INSTR); return; }
    edit_begin();
    static GbtSong blank;
    gbt_song_init(&blank);
    song.instr[i] = blank.instr[0];
    unique(song.instr_name[i], BASE[cur_ch], instr_named);
    song.instr_home[i] = (uint8_t)(cur_ch + 1);
    song.instr_note[i] = 0;
    if (cur_ch == GBT_WAV) song.instr[i].wave = (uint8_t)(192 + i);   /* its own wave */
    if (cur_ch == GBT_NOI) song.instr[i].envelope = 0xC2;
    if (cur_ch == GBT_PU1 || cur_ch == GBT_PU2) song.instr[i].envelope = 0xB0;   /* holds: no fade */
    cur_instr[cur_ch] = i;
    edit_change();
    edit_done();
}

/* ---------------- sections ---------------- */
static GbtSection *section_new(const char *base, int copy_of) {
    char name[GBT_NAME_LEN];
    unique(name, base, section_named);
    GbtSection *s = gbt_arr_add(&arr, name);
    if (!s) { say("out of memory"); return NULL; }
    if (copy_of >= 0) { *s = arr.sec[copy_of]; memcpy(s->name, name, sizeof name); }
    else { s->bars = 4; for (int ch = 0; ch < GBT_CHANNELS; ch++) s->length[ch] = 4; }
    return s;
}

static void order_insert(int at, int what) {
    if (arr.norder >= GBT_SONG_ROWS) { say("the song is as long as it can be"); return; }
    if (at < 0) at = 0;
    if (at > arr.norder) at = arr.norder;
    memmove(arr.order + at + 1, arr.order + at, (size_t)(arr.norder - at) * sizeof arr.order[0]);
    arr.order[at] = (int16_t)what;
    arr.norder++;
    slot = at;
}

static void section_bars(int bars) {
    GbtSection *s = sec();
    if (bars < 1 || bars > GBT_ROWS || bars == s->bars) return;
    edit_begin();
    if (!editing) return;
    *s = undo[nundo - 1].arr.sec[cur_sec];        /* from what it was before the drag: shorter and back loses nothing */
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        if (s->part[ch] != GBT_PART_PLAY) { s->length[ch] = (uint8_t)bars; continue; }
        int len = s->length[ch];
        if (len == s->bars && bars > len)           /* longer: the part plays again */
            for (int i = len * STEPS; i < bars * STEPS; i++) s->step[ch][i] = s->step[ch][i % (len * STEPS)];
        if (len == s->bars || len > bars) s->length[ch] = (uint8_t)bars;
    }
    s->bars = bars;
    edit_change();                                /* one undo: done when the mouse is up */
}

/* ---------------- notes ---------------- */
static int part_steps(void) { return sec()->part[cur_ch] == GBT_PART_PLAY ? sec()->length[cur_ch] * STEPS : sec()->bars * STEPS; }

static int is_off(const GbtStep *s) { return !s->note && s->cmd == 'K' && !s->param; }
static int is_rest(const GbtStep *s) { return !s->note && s->instr == GBT_NONE && !s->cmd; }

static void make_playing(void) {
    GbtSection *s = sec();
    if (s->part[cur_ch] == GBT_PART_PLAY) return;
    s->part[cur_ch] = GBT_PART_PLAY;
    s->length[cur_ch] = (uint8_t)s->bars;
    for (int i = 0; i < GBT_SECTION_STEPS; i++) { GbtStep r = { 0, GBT_NONE, 0, 0 }; s->step[cur_ch][i] = r; }
}

/* the instrument a step plays with (an empty instrument keeps the last one) */
static int instr_at(const GbtStep *part, int i) {
    for (; i >= 0; i--) if (part[i].instr != GBT_NONE) return part[i].instr;
    return GBT_NONE;
}

static void clear_step(GbtStep *part, int n, int i) {
    if (part[i].instr != GBT_NONE)                   /* the next note mustn't change instrument */
        for (int j = i + 1; j < n; j++) {
            if (!part[j].note) continue;
            if (part[j].instr == GBT_NONE) part[j].instr = part[i].instr;
            break;
        }
    GbtStep r = { 0, GBT_NONE, 0, 0 };
    part[i] = r;
}

/* the end of the note starting at i: the next note or off, or the part's end */
static int note_end(const GbtStep *part, int n, int i) {
    for (int j = i + 1; j < n; j++) if (part[j].note || is_off(&part[j])) return j;
    return n;
}

/* after an edit: the notes that stayed (not chosen) last as long as they did
   in `was`, though what ended them is gone; and no off follows an off */
static void keep_ends(GbtStep *part, const GbtStep *was, int n) {
    if (cur_ch == GBT_NOI) return;                   /* drum hits have no length */
    for (int j = 0; j < n; j++) {
        if (!part[j].note || selected[j] || part[j].note != was[j].note) continue;
        int e = note_end(was, n, j);
        if (e < note_end(part, n, j) && is_rest(&part[e])) { part[e].cmd = 'K'; part[e].param = 0; }
    }
    for (int j = 0, off = 0; j < n; j++) {
        if (part[j].note) off = 0;
        else if (is_off(&part[j])) { if (off) part[j].cmd = 0; off = 1; }
    }
}

/* trying a note: it sounds while the key or the mouse is held, a beat at least
   (while the song plays: a beat) */
enum { HOLD_NOTHING = 0, HOLD_MOUSE = -1 };      /* or the key */
static int held_by, held_ch, trying_key;
static Uint32 held_since;

static void hold_end(int now) {
    if (!held_by) return;
    int ticks = 24 - (int)((SDL_GetTicks() - held_since) * (Uint32)song.tempo / 2500);   /* what is left of the beat */
    s8a_cut(held_ch, now || ticks < 0 ? 0 : ticks);
    held_by = HOLD_NOTHING;
}

static void preview_on(int ch, int note, int instr) {
    if (!audio_ok || instr == GBT_NONE || instr >= GBT_NUM_INSTR) return;
    int by = trying_key ? trying_key : ui.down ? HOLD_MOUSE : HOLD_NOTHING;
    hold_end(1);
    if (st.playing || !by) { s8a_preview(ch, note, instr); return; }
    s8a_note(ch, note, instr);
    held_by = by;
    held_ch = ch;
    held_since = SDL_GetTicks();
}
static void preview(int note, int instr) { preview_on(cur_ch, note, instr); }

/* ---------------- chosen notes ---------------- */
static void sel_check(void) {
    if (sel_sec == cur_sec && sel_ch == cur_ch) return;
    memset(selected, 0, sizeof selected);
    sel_sec = cur_sec;
    sel_ch = cur_ch;
}

static int sel_count(void) {
    int c = 0, n = part_steps();
    sel_check();
    if (sec()->part[cur_ch] != GBT_PART_PLAY) return 0;
    for (int i = 0; i < n; i++) c += selected[i] && sec()->step[cur_ch][i].note;
    return c;
}

/* the noise channel's rows: its instruments, and any other that plays there */
static int drum_rows(int *list) {
    const GbtSection *s = sec();
    const GbtStep *part = s->step[GBT_NOI];
    int n = s->part[GBT_NOI] == GBT_PART_PLAY ? s->length[GBT_NOI] * STEPS : 0, nlist = instr_list(GBT_NOI, list);
    for (int i = 0; i < n; i++) {
        int in = part[i].note ? instr_at(part, i) : GBT_NONE, k = 0;
        while (k < nlist && list[k] != in) k++;
        if (in != GBT_NONE && k == nlist && nlist < GBT_NUM_INSTR) list[nlist++] = in;
    }
    return nlist;
}

/* the chosen notes of a part, each with its instrument written out */
static int units_of(const GbtStep *part, int n, Unit *u) {
    int nu = 0;
    for (int i = 0; i < n; i++) {
        if (!selected[i] || !part[i].note) continue;
        int e = note_end(part, n, i);
        u[nu].at = i;
        u[nu].off = e < n && is_off(&part[e]) ? e : -1;
        u[nu].end = e < n && cur_ch != GBT_NOI ? e : -1;
        u[nu].st = part[i];
        u[nu].eff = instr_at(part, i);
        nu++;
    }
    return nu;
}

/* put a note at t; its instrument is written only if the one before differs
   (an instrument written on a note starts it again, which can be heard) */
static void place(GbtStep *part, int t, GbtStep s, int eff) {
    if (s.instr == GBT_NONE && eff != GBT_NONE && instr_at(part, t - 1) != eff) s.instr = (uint8_t)eff;
    part[t] = s;
}

/* notes that kept no instrument of their own, and now would get another one */
static void keep_instruments(GbtStep *part, int n, const int *was) {
    for (int j = 0; j < n; j++)
        if (part[j].note && !selected[j] && part[j].instr == GBT_NONE && was[j] != GBT_NONE && instr_at(part, j) != was[j])
            part[j].instr = (uint8_t)was[j];
}

static void instruments_of(const GbtStep *part, int n, int *was) {
    for (int j = 0; j < n; j++) was[j] = part[j].note ? instr_at(part, j) : GBT_NONE;
}

/* the notes put dstep further than u says end as they did there */
static void put_ends(GbtStep *part, int n, const Unit *u, int nu, int dstep) {
    for (int k = 0; k < nu; k++) {
        int t = u[k].at + dstep, o = (u[k].off >= 0 ? u[k].off : u[k].end) + dstep;
        if ((u[k].off < 0 && u[k].end < 0) || t < 0 || t >= n || o >= n) continue;
        if (is_rest(&part[o]) && (u[k].off >= 0 || note_end(part, n, t) > o)) { part[o].cmd = 'K'; part[o].param = 0; }
    }
}

static void silent_if_empty(void) {
    GbtSection *s = sec();
    int empty = 1;
    for (int i = 0; i < GBT_SECTION_STEPS && empty; i++) empty = is_rest(&s->step[cur_ch][i]);
    if (empty && s->part[cur_ch] == GBT_PART_PLAY) { s->part[cur_ch] = GBT_PART_SILENT; s->length[cur_ch] = (uint8_t)s->bars; }
}

/* the chosen notes of `from` moved by dstep steps and dnote semitones (on
   the noise channel: rows), into part; they stay chosen. moved_by: the steps
   they really went (they stop at the section's ends) */
static int moved_by;
static void move_notes(GbtStep *part, const GbtStep *from, int n, int dstep, int dnote) {
    static Unit u[GBT_SECTION_STEPS];
    int list[GBT_NUM_INSTR], drums = cur_ch == GBT_NOI;
    moved_by = 0;
    memcpy(part, from, (size_t)n * sizeof *part);
    int nlist = drums ? drum_rows(list) : 0, nu = units_of(from, n, u);
    if (!nu) return;
    int lo = n, hi = -1, plo = 127, phi = 0, rlo = GBT_NUM_INSTR, rhi = -1;
    static int was[GBT_SECTION_STEPS];
    instruments_of(from, n, was);
    for (int k = 0; k < nu; k++) {
        int r = drums ? row_of(list, nlist, u[k].eff) : -1;
        if (u[k].at < lo) lo = u[k].at;
        if (u[k].at > hi) hi = u[k].at;
        if (u[k].off > hi) hi = u[k].off;                 /* an off at the end stays in */
        if (u[k].st.note < plo) plo = u[k].st.note;
        if (u[k].st.note > phi) phi = u[k].st.note;
        if (r >= 0 && r < rlo) rlo = r;
        if (r > rhi) rhi = r;
    }
    if (lo + dstep < 0) dstep = -lo;
    if (hi + dstep >= n) dstep = n - 1 - hi;
    if (drums) {
        if (rhi < 0) dnote = 0;
        if (rlo + dnote < 0) dnote = -rlo;
        if (rhi + dnote >= nlist) dnote = nlist - 1 - rhi;
    } else {
        if (plo + dnote < 12) dnote = 12 - plo;
        if (phi + dnote > 127) dnote = 127 - phi;
    }
    moved_by = dstep;
    for (int k = 0; k < nu; k++) {
        clear_step(part, n, u[k].at);
        if (u[k].off >= 0) clear_step(part, n, u[k].off);
    }
    memset(selected, 0, sizeof selected);
    for (int k = 0; k < nu; k++) {
        GbtStep s = u[k].st;
        int t = u[k].at + dstep;
        int eff = u[k].eff;
        if (drums && dnote) {
            int r = row_of(list, nlist, eff);
            if (r >= 0) { s.instr = (uint8_t)list[r + dnote]; s.note = (uint8_t)instr_note(s.instr); eff = s.instr; }
        } else if (!drums) s.note = (uint8_t)(s.note + dnote);
        place(part, t, s, eff);
        selected[t] = 1;
    }
    put_ends(part, n, u, nu, dstep);
    keep_ends(part, from, n);
    keep_instruments(part, n, was);
}

static void nudge(int dstep, int dnote) {
    static GbtStep from[GBT_SECTION_STEPS];
    if (!sel_count()) return;
    edit_begin();
    memcpy(from, sec()->step[cur_ch], sizeof from);
    move_notes(sec()->step[cur_ch], from, part_steps(), dstep, dnote);
    edit_change();
    edit_done();
}

static void delete_selected(void) {
    static Unit u[GBT_SECTION_STEPS];
    GbtStep *part = sec()->step[cur_ch];
    int n = part_steps(), nu = sel_count() ? units_of(part, n, u) : 0;
    if (!nu) return;
    static GbtStep from[GBT_SECTION_STEPS];
    memcpy(from, part, sizeof from);
    edit_begin();
    for (int k = 0; k < nu; k++) {
        clear_step(part, n, u[k].at);
        if (u[k].off >= 0 && is_off(&part[u[k].off])) clear_step(part, n, u[k].off);
    }
    memset(selected, 0, sizeof selected);
    keep_ends(part, from, n);
    silent_if_empty();
    edit_change();
    edit_done();
}

/* copy the chosen notes; returns the first one's step, or -1 */
static int copy_selected(void) {
    if (!sel_count()) return -1;
    nnclip = units_of(sec()->step[cur_ch], part_steps(), nclip);
    int lo = nclip[0].at;
    for (int k = 0; k < nnclip; k++) {
        nclip[k].at -= lo;
        if (nclip[k].off >= 0) nclip[k].off -= lo;
        if (nclip[k].end >= 0) nclip[k].end -= lo;
    }
    return lo;
}

static void paste_at(int t0) {
    if (!nnclip) { say("copy some notes first (choose them, then ctrl+c)"); return; }
    edit_begin();
    make_playing();
    GbtStep *part = sec()->step[cur_ch];
    int n = part_steps();
    static int was[GBT_SECTION_STEPS];
    instruments_of(part, n, was);
    memset(selected, 0, sizeof selected);
    for (int k = 0; k < nnclip; k++) {
        int t = t0 + nclip[k].at;
        if (t < 0 || t >= n) continue;
        place(part, t, nclip[k].st, nclip[k].eff);
        selected[t] = 1;
    }
    put_ends(part, n, nclip, nnclip, t0);
    keep_instruments(part, n, was);
    edit_change();
    edit_done();
}

static void duplicate(void) {
    int lo = copy_selected();
    if (lo < 0) return;
    int span = nclip[nnclip - 1].at + 1;                /* rounded up to whole beats */
    paste_at(lo + (span + 3) / 4 * 4);
}

static void select_all(void) {
    const GbtStep *part = sec()->step[cur_ch];
    int n = part_steps();
    sel_check();
    for (int i = 0; i < n; i++) selected[i] = part[i].note != 0;
}

/* ---------------- effects ---------------- */
enum { FX_NIB, FX_BYTE, FX_SIGNED, FX_PAN, FX_DUTY };
typedef struct { char cmd; const char *name, *a, *b; int lo, hi, kind; const char *help; } Fx;
static const Fx FX[] = {
    { 'C', "chord",   "2nd +", "3rd +", 0, 15, FX_NIB,    "an arpeggio: the note, then x and y semitones up, in turn" },
    { 'V', "vibrato", "speed", "depth", 0, 15, FX_NIB,    "vibrato, shaped by the instrument" },
    { 'L', "slide",   "ticks", NULL,    0, 255, FX_BYTE,  "slide from the last note to this one" },
    { 'P', "bend",    "speed", NULL, -128, 127, FX_SIGNED, "bend the pitch, 1/64 semitone a tick (down: negative)" },
    { 'R', "retrig",  "fade",  "every", 0, 15, FX_NIB,    "play the note again every y ticks, x softer each time" },
    { 'K', "cut",     "after ticks", NULL, 0, 255, FX_BYTE, "stop the note after some ticks" },
    { 'D', "delay",   "ticks", NULL,    0, 255, FX_BYTE,  "start the step a few ticks late" },
    { 'E', "envelope","volume", "fade", 0, 15, FX_NIB,    "change the volume and fade (fade 8+: swell; wave: 0-3)" },
    { 'W', "duty",    "wave",  NULL,    0, 255, FX_DUTY,  "pulse: duty; wave channel: which wave plays" },
    { 'O', "pan",     NULL,    NULL,    0, 3, FX_PAN,     "left, right or both speakers" },
    { 'F', "finetune","amount", NULL, -128, 127, FX_SIGNED, "tune by 1/256 semitone" },
    { 'A', "table",   "table", NULL,    0, GBT_NUM_TABLES - 1, FX_BYTE, "run a table from now" },
    { 'G', "groove",  "groove", NULL,   0, GBT_NUM_GROOVES - 1, FX_BYTE, "play the steps with another groove" },
    { 'H', "hop",     "to step", NULL,  0, 15, FX_BYTE,   "go on with the next bar from step x (in a table: to row x)" },
    { 'T', "tempo",   "bpm",   NULL,    20, 255, FX_BYTE, "change the tempo" },
    { 'M', "master",  "left",  "right", 0, 7, FX_NIB,     "the Game Boy's master volume, left and right" },
    { 'S', "sweep",   "value", NULL,    0, 255, FX_BYTE,  "pulse 1: frequency sweep (NR10); noise: 1 metallic" },
    { 'Z', "random",  "+hi",   "+lo",   0, 15, FX_NIB,    "the last effect again, its value plus a random amount" },
};
#define N_FX ((int)(sizeof FX / sizeof FX[0]))

static const Fx *fx_of(char cmd) {
    for (int k = 0; k < N_FX; k++) if (FX[k].cmd == cmd) return &FX[k];
    return NULL;
}

static void fx_text(char cmd, uint8_t param, char *buf, size_t size) {
    const Fx *f = fx_of(cmd);
    if (!cmd) snprintf(buf, size, "-");
    else snprintf(buf, size, "%c%02X %s", cmd, param, f ? f->name : "");
}

static int fx_open;                               /* low window: the list of effects is shown */
static int fx_values;                             /* fx_editor: only the value */

/* how high fx_editor is, w wide */
static int fx_height(int w) {
    int h = ui.ch + 6, x = 60, rows = 1;
    for (int k = 0; k < N_FX; k++) {
        int bw = ui_text_w(&ui, FX[k].name) + 12;
        if (x + bw > w) { x = 0; rows++; }
        x += bw + 4;
    }
    return rows * (h + 4) + 4 + h;
}

/* choose an effect and its value; 1 if they changed. ch: the channel it plays on */
static int fx_editor(Rect r, int id, char *cmd, uint8_t *param, int ch) {
    int h = ui.ch + 6, x = r.x, y = r.y;
    char c0 = *cmd;
    uint8_t p0 = *param;
    if (!fx_values && ui_button(&ui, rect(x, y, 56, h), "none", !*cmd)) { *cmd = 0; *param = 0; fx_open = 0; }
    x += 60;
    for (int k = 0; k < N_FX && !fx_values; k++) {
        int w = ui_text_w(&ui, FX[k].name) + 12;
        if (x + w > r.x + r.w) { x = r.x; y += h + 4; }
        if (ui_button(&ui, rect(x, y, w, h), FX[k].name, *cmd == FX[k].cmd)) {
            fx_open = 0;
            *cmd = FX[k].cmd;
            *param = (uint8_t)(FX[k].kind == FX_NIB ? 0x00 : FX[k].lo < 0 ? 0 : FX[k].lo);
            if (FX[k].cmd == 'C') *param = 0x47;                    /* a major chord */
            if (FX[k].cmd == 'V') *param = 0x42;
            if (FX[k].cmd == 'O') *param = 3;
            if (FX[k].cmd == 'M') *param = 0x77;                    /* full: as it was */
            if (FX[k].cmd == 'T') *param = (uint8_t)song.tempo;
            if (FX[k].cmd == 'K') *param = 12;                      /* half a beat, not silence */
            int i = cur_instr[ch];                                  /* these two: as the instrument is */
            const GbtInstrument *in = i < GBT_NUM_INSTR ? &song.instr[i] : NULL;
            if (FX[k].cmd == 'E') *param = ch == GBT_WAV ? (in ? in->volume & 3 : 1) : in ? in->envelope : 0xB0;
            if (FX[k].cmd == 'W' && in) *param = ch == GBT_WAV ? in->wave : in->duty & 3;
        }
        x += w + 4;
    }
    if (!fx_values) y += h + 8;
    x = r.x;
    const Fx *f = fx_of(*cmd);
    if (f) {
        int a = *param >> 4, b = *param & 15, v = *param;
        char shown[24];
        switch (f->kind) {
        case FX_NIB:
            if (*cmd == 'E' && ch == GBT_WAV) {
                v &= 3;
                if (ui_slider(&ui, id, rect(x, y, 220, h), "volume", &v, 0, 3, NULL)) *param = (uint8_t)v;
                break;
            }
            if (ui_slider(&ui, id, rect(x, y, 200, h), f->a, &a, f->lo, f->hi, NULL)) *param = (uint8_t)(a << 4 | b);
            if (ui_slider(&ui, id + 1, rect(x + 210, y, 200, h), f->b, &b, f->lo, f->hi, NULL)) *param = (uint8_t)(a << 4 | b);
            break;
        case FX_BYTE:
            if (v < f->lo) v = f->lo;
            if (v > f->hi) v = f->hi;
            if (ui_slider(&ui, id, rect(x, y, 300, h), f->a, &v, f->lo, f->hi, NULL)) *param = (uint8_t)v;
            break;
        case FX_SIGNED:
            v = (int8_t)*param;
            snprintf(shown, sizeof shown, "%+d", v);
            if (ui_slider(&ui, id, rect(x, y, 300, h), f->a, &v, f->lo, f->hi, shown)) *param = (uint8_t)(int8_t)v;
            break;
        case FX_PAN: {
            static const char *const PAN[4] = { "off", "left", "right", "both" };
            for (int k = 0; k < 4; k++)
                if (ui_button(&ui, rect(x + k * 80, y, 76, h), PAN[k], (*param & 3) == k)) *param = (uint8_t)k;
            break;
        }
        case FX_DUTY:
            if (ch == GBT_WAV || ch == GBT_NOI) {
                if (ui_slider(&ui, id, rect(x, y, 300, h), "wave", &v, 0, 255, NULL)) *param = (uint8_t)v;
            } else {
                static const char *const DUTY[4] = { "12%", "25%", "50%", "75%" };
                for (int k = 0; k < 4; k++)
                    if (ui_button(&ui, rect(x + k * 64, y, 60, h), DUTY[k], (*param & 3) == k)) *param = (uint8_t)k;
            }
            break;
        }
        hint = f->help;
    } else if (*cmd) ui_textf(&ui, x, y + 3, C_DIM, "effect %c%02X", *cmd, *param);
    return *cmd != c0 || *param != p0;
}

/* the effect of the chosen notes */
static void fx_strip(Rect r) {
    GbtStep *part = sec()->step[cur_ch];
    int n = part_steps(), count = sel_count(), first = -1;
    ui_fill(&ui, r, C_PANEL);
    if (!count) {
        ui_text(&ui, r.x + 8, r.y + 8, "Choose notes to give them an effect", C_DIM);
        return;
    }
    for (int i = 0; i < n && first < 0; i++) if (selected[i] && part[i].note) first = i;
    char c = part[first].cmd, nm[8];
    uint8_t prm = part[first].param;
    note_text(part[first].note, nm, sizeof nm);
    if (count == 1) ui_textf(&ui, r.x + 8, r.y + 6, C_TEXT, "%s, bar %d step %d:", nm, first / STEPS + 1, first % STEPS + 1);
    else ui_textf(&ui, r.x + 8, r.y + 6, C_TEXT, "%d notes:", count);
    if (low) {                                    /* the effects' names only when asked for */
        const Fx *f = fx_of(c);
        char label[40];
        snprintf(label, sizeof label, "effect: %s", f ? f->name : "none");
        if (ui_button(&ui, rect(r.x + r.w - 220, r.y + 3, 212, ui.ch + 4), label, fx_open)) fx_open = !fx_open;
    }
    fx_values = low && !fx_open;
    int changed = fx_editor(rect(r.x + 8, r.y + ui.ch + 12, r.w - 16, r.h - ui.ch - 12), 30, &c, &prm, cur_ch);
    fx_values = 0;
    if (changed) {
        edit_begin();
        for (int i = 0; i < n; i++) if (selected[i] && part[i].note) { part[i].cmd = c; part[i].param = prm; }
        edit_change();
    }
}

/* ---------------- loading and saving ---------------- */
static void folder_of(const char *p, char *dir, size_t size) {
    snprintf(dir, size, "%s", p);
    char *a = strrchr(dir, '/'), *b = strrchr(dir, '\\');
    if (b > a) a = b;
    if (a) a[1] = 0; else dir[0] = 0;
}

static void title_text(char *t, size_t size) {
    const char *name = path[0] ? path : "new song";
    const char *a = strrchr(name, '/'), *b = strrchr(name, '\\');
    if (b > a) a = b;
    snprintf(t, size, "%s%s - s8 studio", a ? a + 1 : name, dirty ? " *" : "");
}

static void title(SDL_Window *w) {               /* the taskbar shows it */
    static char was[1100];
    char t[1100] = "";
    title_text(t, sizeof t);
    if (strcmp(t, was)) SDL_SetWindowTitle(w, t);
    memcpy(was, t, sizeof was);
}

static void after_open(void) {
    for (int k = 0; k < arr.nsec; k++)            /* parts of nothing but rests are silent */
        for (int ch = 0; ch < GBT_CHANNELS; ch++) {
            GbtSection *s = &arr.sec[k];
            int empty = s->part[ch] == GBT_PART_PLAY && s->length[ch] == s->bars;
            for (int i = 0; i < s->bars * STEPS && empty; i++) empty = is_rest(&s->step[ch][i]);
            if (empty) s->part[ch] = GBT_PART_SILENT;
        }
    cur_sec = arr.norder && arr.order[0] >= 0 ? arr.order[0] : 0;
    slot = 0;
    first_step = 0;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        int list[GBT_NUM_INSTR], n = instr_list(ch, list);
        cur_instr[ch] = n ? list[0] : GBT_NONE;
    }
    undo_clear();
    state = saved = ++states;
    dirty = 0;
    if (audio_ok) s8a_stop();
    looping = 0;
    rebuild();
}

static int open_text(const char *text) {
    char err[200];
    GbtSong *s = malloc(sizeof *s);
    GbtArrangement a;
    gbt_arr_init(&a);
    if (!s || s8_song_parse2(s, text, "", err, sizeof err) || gbt_arr_from_song(&a, s)) { free(s); gbt_arr_free(&a); return -1; }
    song = *s;
    free(s);
    gbt_arr_free(&arr);
    arr = a;
    path[0] = 0;
    after_open();
    return 0;
}

static int open_file(const char *p) {
    char err[200], dir[1024];
    GbtSong *s = malloc(sizeof *s);
    GbtArrangement a;
    gbt_arr_init(&a);
    if (!s) return -1;
    if (gbt_song_load(s, p, err, sizeof err)) { say("%s", err); free(s); return -1; }
    folder_of(p, dir, sizeof dir);
    if (s->format != 2) {                        /* an old song: names for its instruments */
        char *text = s8_song_text2(s, dir);
        GbtSong *s2 = text ? malloc(sizeof *s2) : NULL;
        if (s2 && !s8_song_parse2(s2, text, dir, err, sizeof err)) { free(s); s = s2; }
        else free(s2);
        free(text);
    }
    if (gbt_arr_from_song(&a, s)) {
        say("this song can't be shown as sections (its chains are in unusual places); its file can still be edited by hand");
        free(s);
        gbt_arr_free(&a);
        return -1;
    }
    for (int i = 0; i < GBT_NUM_INSTR; i++)      /* every instrument gets a name */
        if (!s->instr_name[i][0]) {
            int used = 0;
            for (int k = 0; k < a.nsec && !used; k++)
                for (int ch = 0; ch < GBT_CHANNELS && !used; ch++)
                    for (int j = 0; j < GBT_SECTION_STEPS; j++) if (a.sec[k].step[ch][j].instr == i) { used = 1; break; }
            if (used) snprintf(s->instr_name[i], GBT_NAME_LEN, "instr%d", i);
        }
    song = *s;
    free(s);
    gbt_arr_free(&arr);
    arr = a;
    snprintf(path, sizeof path, "%s", p);
    after_open();
    say("opened %s", p);
    return 0;
}

static int save_to(const char *p) {
    if (rebuild()) return -1;
    song.format = 2;
    if (gbt_song_save(&song, p)) { say("could not write %s", p); return -1; }
    snprintf(path, sizeof path, "%s", p);
    saved = state;
    dirty = 0;
    say("saved %s", p);
    return 0;
}

/* the dialogs: one at a time, and nothing else takes the mouse or the keys */
enum { DLG_NONE, DLG_UNSAVED, DLG_FILE };
enum { FOR_SAVE, FOR_OPEN, FOR_WAV, FOR_EXPORT };
enum { THEN_NOTHING, THEN_NEW, THEN_OPEN, THEN_DROP, THEN_QUIT };
static int dlg, file_for, then, quit;            /* then: what to do once the song is saved, or needn't be */
static char dropped[1024];

static void finish_entry(int ok);

static void dialog_close(void) {
    if (dlg == DLG_FILE) SDL_StopTextInput();
    dlg = DLG_NONE;
}

static void file_dialog(int what, const char *ext, const char *start) {
    dlg = DLG_FILE;
    file_for = what;
    fd_open(what == FOR_SAVE || what == FOR_EXPORT, ext, start);
    SDL_StartTextInput();
}

static void save_dialog(void) { file_dialog(FOR_SAVE, "s8", path[0] ? path : "song.s8"); }

static void go_on(void) {
    int what = then;
    then = THEN_NOTHING;
    dialog_close();
    if (what == THEN_NEW) { open_text(STARTER); say("a new song"); }
    else if (what == THEN_OPEN) file_dialog(FOR_OPEN, "s8", path[0] ? path : NULL);
    else if (what == THEN_DROP) { if (!open_file(dropped)) find_notes(); }
    else if (what == THEN_QUIT) quit = 1;
}

/* do this, which loses the song: asks first if it has changes */
static void ask_then(int what) {
    if (entry) finish_entry(0);
    dialog_close();
    then = what;
    if (dirty) dlg = DLG_UNSAVED; else go_on();
}

enum { UNSAVED_CANCEL, UNSAVED_SAVE, UNSAVED_LOSE };
static void unsaved_answer(int a) {
    if (a == UNSAVED_SAVE && !path[0]) { save_dialog(); return; }   /* and then go on */
    if (a == UNSAVED_LOSE || (a == UNSAVED_SAVE && !save_to(path))) { go_on(); return; }
    dialog_close();
    then = THEN_NOTHING;
}

static void load_wav(const char *p) {
    edit_begin();
    if (gbt_kit_load_wav(&song, cur_kit, cur_slot, p)) say("can't load %s (not a .wav, or the kit is full)", p);
    else {
        if (strlen(p) < GBT_LINK_LEN) snprintf(song.kits[cur_kit].link[cur_slot], GBT_LINK_LEN, "%s", p);
        say("loaded %s", p);
        edit_change();
        edit_done();
        return;
    }
    edit_cancel();                                /* the sample that was there stays */
}

/* the song as a .wav, or as a ROM (.gb), .gbs or .vgm for players of Game Boy music */
static void export_to(const char *p) {
    char title[64];
    const char *base = p;
    for (const char *q = p; *q; q++) if (*q == '/' || *q == '\\') base = q + 1;
    snprintf(title, sizeof title, "%s", base);
    char *dot = strrchr(title, '.'), *ext = dot ? dot + 1 : title + strlen(title);
    int r;
    if (rebuild()) return;
    if (!SDL_strcasecmp(ext, "gb")) r = gbt_export_rom(&song, p, title[0] ? title : "s8 song");
    else if (!SDL_strcasecmp(ext, "gbs")) r = gbt_export_gbs(&song, p, title);
    else if (!SDL_strcasecmp(ext, "vgm")) r = gbt_export_vgm(&song, p, title);
    else {
        int16_t *pcm;
        int n = gbt_render_song(&song, RATE, GB_MODEL_DMG, 1, 0xF, &pcm);
        r = n < 0 ? -1 : gbt_write_wav(p, pcm, n, RATE);
        free(pcm);
    }
    if (dot) *dot = 0;
    if (r) say("could not write %s", p);
    else if (!SDL_strcasecmp(ext, "vgm") && gbt_song_uses_kits(&song)) say("exported %s (its drum kits sound wrong in a .vgm: .gbs and .gb play them)", p);
    else say("exported %s", p);
}

static void export_dialog(void) {
    char start[1100];
    snprintf(start, sizeof start, "%s", path[0] ? path : "song.s8");
    char *dot = strrchr(start, '.');
    if (dot && dot > start && !strchr(dot, '/') && !strchr(dot, '\\')) *dot = 0;
    strcat(start, ".wav");
    file_dialog(FOR_EXPORT, "wav gb gbs vgm", start);
}

/* the file dialog's: 1 a file, -1 cancelled, 0 not yet */
static void file_answer(int r) {
    if (!r) return;
    dialog_close();
    if (r > 0 && file_for == FOR_SAVE) {
        if (!save_to(fd_path())) { go_on(); return; }
    } else if (r > 0 && file_for == FOR_OPEN) {
        if (!open_file(fd_path())) find_notes();
    } else if (r > 0 && file_for == FOR_EXPORT) export_to(fd_path());
    else if (r > 0) load_wav(fd_path());
    then = THEN_NOTHING;
}

static void start_entry(int what, const char *text) {
    entry = what;
    snprintf(entry_buf, sizeof entry_buf, "%.255s", text);
    SDL_StartTextInput();
}

/* the words to say again, as they were typed: their pitch ("@160") to the slider */
static void start_say(const char *words) {
    char t[GBT_SAY_LEN];
    snprintf(t, sizeof t, "%s", words);
    char *at = strrchr(t, '@');
    int hz = at && at > t && at[-1] == ' ' ? atoi(at + 1) : 0;
    if (hz > 0) { at[-1] = 0; say_pitch = hz; }
    else if (t[0]) say_pitch = 110;
    start_entry(ENTRY_SAY, t);
}

static void finish_entry(int ok) {
    int what = entry;
    entry = ENTRY_NONE;
    SDL_StopTextInput();
    if (!ok) return;
    if (what == ENTRY_SAY || what == ENTRY_SLOT) {
        char err[120] = "";
        if (!entry_buf[0]) return;
        edit_begin();
        if (what == ENTRY_SLOT) gbt_kit_name(&song, cur_kit, cur_slot, entry_buf);
        else if (gbt_kit_speak(&song, cur_kit, cur_slot, entry_buf, say_pitch, err, sizeof err)) {
            say("%s", err[0] ? err : "can't say that");
            edit_cancel();
            return;
        }
        edit_change();
        edit_done();
        return;
    }
    if (!good_name(entry_buf)) { say("a name is letters, digits, - and _, up to 15 (not a channel's name)"); return; }
    if (what == ENTRY_SECTION) {
        int other = section_named(entry_buf);
        if (other >= 0 && other != cur_sec) { say("there is a section called %s already", entry_buf); return; }
        edit_begin();
        snprintf(sec()->name, GBT_NAME_LEN, "%s", entry_buf);
    } else {
        int i = cur_instr[cur_ch], other = instr_named(entry_buf);
        if (i == GBT_NONE) return;
        if (other >= 0 && other != i) { say("there is an instrument called %s already", entry_buf); return; }
        edit_begin();
        snprintf(song.instr_name[i], GBT_NAME_LEN, "%s", entry_buf);
    }
    edit_change();
    edit_done();
}

static void unsaved_box(Rect area) {
    int h = ui.ch + 8, closed;
    Rect r = ui_dialog(&ui, area, 620, 150, "Unsaved changes", &closed);
    int y = r.y + r.h - h;
    ui_text(&ui, r.x, r.y + 6, "The song has changes that aren't saved.", C_TEXT);
    if (ui_button(&ui, rect(r.x, y, 140, h), "Save", 1)) unsaved_answer(UNSAVED_SAVE);
    else if (ui_button(&ui, rect(r.x + 146, y, 170, h), "Don't save", 0)) unsaved_answer(UNSAVED_LOSE);
    else if (ui_button(&ui, rect(r.x + r.w - 140, y, 140, h), "Cancel", 0) || closed) unsaved_answer(UNSAVED_CANCEL);
}

/* ---------------- playing ---------------- */
static void play_song(void) {
    hold_end(1);
    looping = 0;
    rebuild();
    int r = slot;
    while (r < arr.norder && arr.order[r] < 0) r++;
    if (r >= arr.norder) r = 0;
    if (audio_ok) s8a_play(r);
}

static void play_loop(void) {
    hold_end(1);
    looping = 1;
    rebuild();
    if (audio_ok) s8a_play(0);
}

static void stop(void) { if (audio_ok) s8a_stop(); }

/* where the player is: the order slot and the step in it, or -1 */
static int playing_at(int *step) {
    if (!st.playing) return -1;
    int best = -1;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        if (!st.ch[ch].active || !st.ch[ch].pos_valid) continue;
        if (best < 0 || ch == cur_ch) best = ch;
    }
    if (best < 0) return -1;
    *step = st.ch[best].chain_row * STEPS + st.ch[best].phrase_row;
    return looping ? -2 : st.ch[best].song_row;
}

/* ---------------- drawing and the mouse ---------------- */

/* grid drag */
enum { DRAG_NONE, DRAG_LENGTH, DRAG_ERASE, DRAG_PAINT, DRAG_UNPAINT, DRAG_MOVE, DRAG_BOX };
static int drag, drag_step, drag_instr, drag_step_was;

static int bw(const char *label) { return ui_text_w(&ui, label) + 20; }

static char size_file[1024];                      /* where the text size is kept, or "" */

static void set_text_size(int by) {               /* +1 bigger, -1 smaller, 0: 100% */
    int n = (int)(sizeof TEXT_SIZE / sizeof TEXT_SIZE[0]), now = text_size < biggest ? text_size : biggest, want = 100;
    if (by > 0) { want = 0; for (int i = 0; i < n && !want; i++) if (TEXT_SIZE[i] > now) want = TEXT_SIZE[i]; }
    if (by < 0) { want = TEXT_SIZE[0]; for (int i = 0; i < n; i++) if (TEXT_SIZE[i] < now) want = TEXT_SIZE[i]; }
    if (by > 0 && (!want || want > biggest)) {
        say(want && !maximized() ? "that is the biggest text this window has room for: make it bigger" : "that is the biggest text there is room for");
        return;
    }
    text_size = want;
    say("text size %d%%", text_size);
    FILE *f = size_file[0] ? fopen(size_file, "w") : NULL;
    if (f) { fprintf(f, "%d\n", text_size); fclose(f); }
}

static void load_text_size(void) {
    char *dir = SDL_GetPrefPath("s8", "studio");
    if (!dir) return;
    char full[1024], *p = full;
    snprintf(full, sizeof full, "%stext-size", dir);
    SDL_free(dir);
    os_typed(p, size_file, sizeof size_file);
    FILE *f = fopen(size_file, "r");
    int v;
    if (f && fscanf(f, "%d", &v) == 1 && v >= 75 && v <= 300) text_size = v;
    if (f) fclose(f);
}

static void top_bar(int y0) {
    int y = y0 + 6, h = ui.ch + 8, x = 8;
    ui_fill(&ui, rect(0, y0, W, h + 12), C_PANEL);
    if (ui_button(&ui, rect(x, y, bw("New"), h), "New", 0)) ask_then(THEN_NEW);
    x += bw("New") + 4;
    if (ui_button(&ui, rect(x, y, bw("Open"), h), "Open", 0)) ask_then(THEN_OPEN);
    x += bw("Open") + 4;
    if (ui_button(&ui, rect(x, y, bw("Save"), h), "Save", 0)) { if (path[0]) save_to(path); else save_dialog(); }
    x += bw("Save") + 4;
    if (ui_button(&ui, rect(x, y, bw("Save as"), h), "Save as", 0)) save_dialog();
    x += bw("Save as") + 4;
    if (ui_button(&ui, rect(x, y, bw("Export"), h), "Export", 0)) export_dialog();
    if (ui_in(&ui, rect(x, y, bw("Export"), h))) hint = "the song as a .wav, or a Game Boy ROM (.gb), .gbs or .vgm";
    x += bw("Export") + (narrow ? 10 : 20);
    int playing_song = st.playing && !looping, playing_loop = st.playing && looping;
    if (ui_button(&ui, rect(x, y, bw("Stop"), h), playing_song ? "Stop" : "Play", playing_song)) { if (playing_song) stop(); else play_song(); }
    x += bw("Stop") + 4;
    const char *loop = narrow ? "Loop" : "Loop section";
    if (ui_button(&ui, rect(x, y, bw(loop), h), playing_loop && !narrow ? "Stop loop" : loop, playing_loop)) { if (playing_loop) stop(); else play_loop(); }
    x += bw(loop) + (narrow ? 10 : 20);
    int tempo = song.tempo, tw = narrow ? 72 : 170;
    if (ui_slider(&ui, 1, rect(x, y, tw, h), "Tempo", &tempo, 40, 255, NULL)) {
        edit_begin();
        song.tempo = tempo;
        edit_change();
        if (audio_ok) s8a_tempo(tempo);
    }
    x += tw + (narrow ? 4 : 14);
    if (ui_button(&ui, rect(x, y, bw("Undo"), h), "Undo", 0)) undo_redo(0);
    x += bw("Undo") + 4;
    if (ui_button(&ui, rect(x, y, bw("Redo"), h), "Redo", 0)) undo_redo(1);
    x += bw("Redo") + 16;
    int smaller = ui_button(&ui, rect(W - 96, y, bw("A-"), h), "A-", 0), bigger = ui_button(&ui, rect(W - 50, y, bw("A+"), h), "A+", 0);
    if (ui_in(&ui, rect(W - 96, y, 92, h))) hint = "the size of the text (ctrl and + or -, ctrl+0: normal, or ctrl and the wheel)";
    if (smaller || bigger) set_text_size(bigger ? 1 : -1);
    if (!audio_ok && x + 15 * ui.cw < W - 100) ui_text(&ui, x, y + 4, "no sound device", C_WARN);
}

/* a list with more rows than fit: the wheel moves it, and a newly chosen row
   comes into view. Returns the first row shown. */
static int list_top(Rect r, int n, int fit, int sel, int *top, int *sel_was) {
    if (ui_in(&ui, r)) *top -= ui.wheel;
    if (sel != *sel_was && sel >= 0) {
        if (sel < *top) *top = sel;
        if (sel >= *top + fit) *top = sel - fit + 1;
    }
    *sel_was = sel;
    if (*top > n - fit) *top = n - fit;
    if (*top < 0) *top = 0;
    if (n > fit && fit > 0) {                        /* where it is */
        int kh = r.h * fit / n;
        ui_fill(&ui, rect(r.x + r.w + 2, r.y, 3, r.h), C_BG);
        ui_fill(&ui, rect(r.x + r.w + 2, r.y + (r.h - kh) * *top / (n - fit), 3, kh), C_DIM);
    }
    return *top;
}

/* What is higher than its place (big text, a low window): drawn whole, moved
   up by *top, with a bar beside it. Returns where to draw it. */
static int scroll_mx, scroll_my, scroll_masked;
static Rect scroll_begin(Rect view, int need, int id, int *top) {
    Rect r = view;
    int max = need - view.h;
    if (max <= 0) *top = 0;
    else {
        Rect bar = rect(view.x + view.w - 8, view.y, 8, view.h);
        int kh = view.h * view.h / need;
        if (ui_in(&ui, bar) && ui.pressed && !ui.clicked_on) { ui.active = id; ui.clicked_on = 1; }
        if (ui.active == id) *top = (ui.my - bar.y - kh / 2) * max / (bar.h - kh);
        if (ui_in(&ui, view) && ui.wheel) { *top -= ui.wheel * 40; ui.wheel = 0; }   /* the page, not the slider under the mouse */
        if (*top > max) *top = max;
        if (*top < 0) *top = 0;
        ui_fill(&ui, bar, C_PANEL2);
        ui_fill(&ui, rect(bar.x + 1, bar.y + (bar.h - kh) * *top / max, 6, kh), ui.active == id ? C_ACCENT : C_DIM);
        r = rect(view.x, view.y - *top, view.w - 10, need);
        view.w -= 10;
    }
    scroll_mx = ui.mx;
    scroll_my = ui.my;
    scroll_masked = !ui_in(&ui, view) && !ui.active;
    if (scroll_masked) ui.mx = ui.my = -10000;    /* what is scrolled out of view can't be clicked */
    ui_clip(&ui, &view);
    return r;
}

static void scroll_end(void) {
    if (scroll_masked) { ui.mx = scroll_mx; ui.my = scroll_my; }
    ui_clip(&ui, NULL);
}

static void order_strip(int y0) {
    int h = ui.ch + 10, x = 8, at, step, playing = playing_at(&step);
    ui_fill(&ui, rect(0, y0, W, h + 16), C_BG);
    ui_text(&ui, x, y0 + 8 + 5, "Song", C_DIM);
    x += 60;
    static int first, slot_was = -1, playing_was = -1;
    int right = W - 338 - 3 * ui.cw - 4, see = slot != slot_was ? slot : playing >= 0 && playing != playing_was ? playing : -1;
    slot_was = slot;
    playing_was = playing;
#define ORDER_W(i) ((arr.order[i] < 0 ? 18 : ui_text_w(&ui, arr.sec[arr.order[i]].name) + 16) + 4)
    if (ui_in(&ui, rect(0, y0, W - 338, h + 16)) && ui.wheel) first -= ui.wheel;
    if (see >= 0 && see < arr.norder) {              /* the chosen place, or where it plays, in view */
        if (see < first) first = see;
        for (int w = 0, i = see; i >= first; i--) {
            w += ORDER_W(i);
            if (w > right - x - 3 * ui.cw - 4 && i < see) { first = i + 1; break; }
        }
    }
    if (first >= arr.norder) first = arr.norder - 1;
    if (first < 0) first = 0;
    if (first) { ui_text(&ui, x, y0 + 13, "...", C_DIM); x += 3 * ui.cw + 4; }
    for (int i = first; i < arr.norder; i++) {
        int o = arr.order[i], bw = ORDER_W(i) - 4;
        const char *label = o < 0 ? "|" : arr.sec[o].name;
        Rect r = rect(x, y0 + 8, bw, h);
        if (x + bw > right) { ui_text(&ui, x, y0 + 13, "...", C_DIM); break; }
        if (ui_button(&ui, r, label, i == slot)) { slot = slot_was = i; if (o >= 0) cur_sec = o; }
        if (o == cur_sec && i != slot) ui_box(&ui, r, C_ACCENT);
        if (i == playing) ui_fill(&ui, rect(r.x, r.y + r.h - 3, r.w, 3), C_WARN);
        x += bw + 4;
    }
#undef ORDER_W
    at = W - 330;
    if (ui_button(&ui, rect(at, y0 + 8, 74, h), "+ add", 0)) {
        edit_begin(); order_insert(arr.norder ? slot + 1 : 0, cur_sec); edit_change(); edit_done();
    }
    if (ui_button(&ui, rect(at + 78, y0 + 8, 86, h), "remove", 0) && arr.norder) {
        edit_begin();
        memmove(arr.order + slot, arr.order + slot + 1, (size_t)(arr.norder - slot - 1) * sizeof arr.order[0]);
        arr.norder--;
        if (slot >= arr.norder && slot) slot--;
        edit_change(); edit_done();
    }
    if (ui_button(&ui, rect(at + 168, y0 + 8, 30, h), "<", 0) && slot > 0) {
        edit_begin(); int16_t t = arr.order[slot]; arr.order[slot] = arr.order[slot - 1]; arr.order[slot - 1] = t; slot--; edit_change(); edit_done();
    }
    if (ui_button(&ui, rect(at + 202, y0 + 8, 30, h), ">", 0) && slot + 1 < arr.norder) {
        edit_begin(); int16_t t = arr.order[slot]; arr.order[slot] = arr.order[slot + 1]; arr.order[slot + 1] = t; slot++; edit_change(); edit_done();
    }
    if (ui_button(&ui, rect(at + 236, y0 + 8, 88, h), "+ end |", 0)) {
        edit_begin(); order_insert(slot + 1, -1); edit_change(); edit_done();
    }
}

static void section_list(Rect r) {
    int h = ui.ch + 8, y = r.y + 8;
    ui_fill(&ui, r, C_PANEL);
    ui_text(&ui, r.x + 8, y, "Sections", C_DIM);
    y += ui.ch + 6;
    static int top, sel_was = -1;
    int fit = (r.y + r.h - 4 * (h + 4) - y) / (h + 2);
    for (int i = list_top(rect(r.x + 8, y, r.w - 16, fit * (h + 2) - 2), arr.nsec, fit, cur_sec, &top, &sel_was), k = 0; i < arr.nsec && k < fit; i++, k++, y += h + 2)
        if (ui_button(&ui, rect(r.x + 8, y, r.w - 16, h), arr.sec[i].name, i == cur_sec)) { cur_sec = i; first_step = 0; }
    y = r.y + r.h - 4 * (h + 4);
    int bw = (r.w - 20) / 2;
    if (ui_button(&ui, rect(r.x + 8, y, bw, h), "new", 0)) {
        edit_begin();
        if (section_new("A", -1)) { cur_sec = arr.nsec - 1; order_insert(arr.norder, cur_sec); }
        edit_change(); edit_done();
    }
    if (ui_button(&ui, rect(r.x + 12 + bw, y, bw, h), "copy", 0)) {
        edit_begin();
        if (section_new(sec()->name, cur_sec)) { cur_sec = arr.nsec - 1; order_insert(slot + 1, cur_sec); }
        edit_change(); edit_done();
    }
    y += h + 4;
    if (ui_button(&ui, rect(r.x + 8, y, bw, h), "rename", 0)) start_entry(ENTRY_SECTION, sec()->name);
    if (ui_button(&ui, rect(r.x + 12 + bw, y, bw, h), "delete", 0)) {
        edit_begin();
        gbt_arr_remove(&arr, cur_sec);
        if (!arr.nsec) { section_new("A", -1); order_insert(0, 0); }
        if (cur_sec >= arr.nsec) cur_sec = arr.nsec - 1;
        if (slot >= arr.norder) slot = arr.norder ? arr.norder - 1 : 0;
        edit_change(); edit_done();
    }
    y += h + 4;
    int bars = sec()->bars;
    if (ui_slider(&ui, 2, rect(r.x + 8, y, r.w - 16, h), "Bars", &bars, 1, GBT_ROWS, NULL)) section_bars(bars);
}

static void instrument_panel(Rect r) {
    int h = ui.ch + 8, y = r.y + 8, x = r.x + 10, w = r.w - 20;
    int list[GBT_NUM_INSTR], n = instr_list(cur_ch, list);
    ui_fill(&ui, r, C_PANEL);
    ui_textf(&ui, x, y, C_DIM, "Instruments: %s", CH_NAME[cur_ch]);
    y += ui.ch + 6;
    static int top, sel_was = -1;
    int fit = (r.h - (y - r.y) - (cur_ch == GBT_WAV ? 380 : 300)) / (h + 2);   /* its settings need the rest */
    if (fit < 3) fit = 3;
    if (fit > n) fit = n;
    for (int k = list_top(rect(x, y, w, fit * (h + 2) - 2), n, fit, row_of(list, n, cur_instr[cur_ch]), &top, &sel_was), last = k + fit; k < last; k++, y += h + 2) {
        int i = list[k];
        if (ui_button(&ui, rect(x + 14, y, w - 14, h), song.instr_name[i], i == cur_instr[cur_ch])) {
            cur_instr[cur_ch] = i;
            preview(cur_ch == GBT_NOI ? instr_note(i) : 12 * octave + 12, i);
        }
        ui_fill(&ui, rect(x, y + 2, 10, h - 4), INSTR_COLOR[i % 8]);
    }
    y += 4;
    int bw = (w - 8) / 3;
    if (ui_button(&ui, rect(x, y, bw, h), "new", 0)) instr_new();
    int i = cur_instr[cur_ch];
    if (ui_button(&ui, rect(x + bw + 4, y, bw, h), "rename", 0) && i != GBT_NONE) start_entry(ENTRY_INSTR, song.instr_name[i]);
    if (ui_button(&ui, rect(x + 2 * (bw + 4), y, bw, h), "delete", 0) && i != GBT_NONE) {
        if (instr_used(i)) say("%s still plays in the song", song.instr_name[i]);
        else {
            edit_begin();
            song.instr_name[i][0] = 0;
            song.instr_home[i] = 0;
            int m = instr_list(cur_ch, list);
            cur_instr[cur_ch] = m ? list[0] : GBT_NONE;
            edit_change(); edit_done();
        }
    }
    y += h + 14;
    if (i == GBT_NONE || i >= GBT_NUM_INSTR) return;

    GbtInstrument *in = &song.instr[i], was = *in;
    int note_was = song.instr_note[i];
    int home = song.instr_home[i] ? song.instr_home[i] - 1 : cur_ch;
    char shown[32];
    ui_textf(&ui, x, y, INSTR_COLOR[i % 8], "%s", song.instr_name[i]);
    y += ui.ch + 8;
    if (home == GBT_WAV) {
        static const char *const VOL[3] = { "100%", "50%", "25%" };
        ui_text(&ui, x, y + 5, "Volume", C_TEXT);
        for (int v = 1; v <= 3; v++)
            if (ui_button(&ui, rect(x + 90 + (v - 1) * 64, y, 60, h), VOL[v - 1], in->volume == v)) { edit_begin(); in->volume = (uint8_t)v; }
        y += h + 8;
        ui_text(&ui, x, y + 5, "Kit", C_TEXT);
        static const char *const KIT[5] = { "no", "0", "1", "2", "3" };
        for (int k = 0; k < 5; k++) {
            int kit = k ? k - 1 : GBT_NONE;
            if (ui_button(&ui, rect(x + 60 + k * 46, y, 42, h), KIT[k], in->kit == kit)) { edit_begin(); in->kit = (uint8_t)kit; in->kit2 = GBT_NONE; }
        }
        y += h + 8;
        if (in->kit < GBT_NUM_KITS) {
            if (ui_button(&ui, rect(x, y, 90, h), "loop", in->kit_loop)) { edit_begin(); in->kit_loop = !in->kit_loop; }
            if (ui_button(&ui, rect(x + 96, y, 90, h), "grit", in->kit_grit)) { edit_begin(); in->kit_grit = !in->kit_grit; }
            if (ui_button(&ui, rect(x + 192, y, w - 192, h), "edit kit", 0)) { page = PAGE_KITS; cur_kit = in->kit; }
            y += h + 6;
            ui_text(&ui, x, y, "notes from C3 play its samples", C_DIM);
            y += ui.ch + 8;
        } else {
            int synth = in->wave_frames > 1;
            ui_text(&ui, x, y + 5, "Plays", C_TEXT);
            if (ui_button(&ui, rect(x + 70, y, 100, h), "a wave", !synth) && synth) { edit_begin(); in->wave_frames = 0; in->wave = (uint8_t)(192 + i); synth = 0; }
            if (ui_button(&ui, rect(x + 174, y, 100, h), "a synth", synth) && !synth) {
                edit_begin();
                in->wave = (uint8_t)(cur_synth * GBT_SYNTH_FRAMES);
                in->wave_frames = GBT_SYNTH_FRAMES;
                if (in->wave_speed < 1) in->wave_speed = 1;
                synth = 1;
            }
            y += h + 8;
            if (synth) {
                static const char *const LOOP[3] = { "once", "loop", "pingpong" };
                int n = in->wave / GBT_SYNTH_FRAMES, speed = in->wave_speed;
                if (ui_slider(&ui, 15, rect(x, y, w - 120, h), "Synth", &n, 0, GBT_NUM_SYNTHS - 1, NULL)) {
                    edit_begin();
                    in->wave = (uint8_t)(n * GBT_SYNTH_FRAMES);
                    in->wave_frames = GBT_SYNTH_FRAMES;
                }
                if (ui_button(&ui, rect(x + w - 114, y, 114, h), "edit", 0)) { page = PAGE_SYNTHS; cur_synth = n; }
                y += h + 6;
                if (ui_slider(&ui, 16, rect(x, y, w, h), "Speed: ticks a wave", &speed, 1, 32, NULL)) { edit_begin(); in->wave_speed = (uint8_t)speed; }
                y += h + 6;
                for (int k = 0; k < 3; k++)
                    if (ui_button(&ui, rect(x + k * (w * 3 / 10), y, k < 2 ? w * 3 / 10 - 4 : w * 4 / 10, h), LOOP[k], in->wave_loop == k)) { edit_begin(); in->wave_loop = (uint8_t)k; }
                y += h + 8;
            }
        }
        if (in->kit >= GBT_NUM_KITS && in->wave_frames <= 1) {
            static const char *const SHAPE[4] = { "sine", "tri", "saw", "square" };
            static const int ID[4] = { GBT_WAVE_SINE, GBT_WAVE_TRIANGLE, GBT_WAVE_SAW, GBT_WAVE_SQUARE };
            int sw = (w - 12) / 4;
            for (int k = 0; k < 4; k++)
                if (ui_button(&ui, rect(x + k * (sw + 4), y, sw, h), SHAPE[k], 0)) {
                    uint8_t smp[32];
                    edit_begin();
                    gbt_wave_shape(smp, ID[k], 16);
                    gbt_wave_set(&song, in->wave, smp);
                    edit_change(); edit_done();
                    preview(12 * octave + 12, i);
                }
            y += h + 6;
            Rect box = rect(x, y, w, 64);           /* the wave it plays */
            ui_fill(&ui, box, C_BG);
            for (int k = 0; k < 32; k++) {
                int v = song.waves[in->wave][k / 2] >> (k & 1 ? 0 : 4) & 15;
                ui_fill(&ui, rect(x + k * w / 32, y + 60 - v * 4, w / 32, v * 4 + 2), C_ACCENT);
            }
            y += 72;
        }
    } else {
        int vol = in->envelope >> 4, fade = in->envelope & 7, up = in->envelope >> 3 & 1;
        if (ui_slider(&ui, 10, rect(x, y, w, h), "Volume", &vol, 0, 15, NULL)) edit_begin();
        y += h + 6;
        snprintf(shown, sizeof shown, "%s", fade ? "" : "none");
        if (ui_slider(&ui, 11, rect(x, y, w - 90, h), up ? "Swell" : "Fade", &fade, 0, 7, fade ? NULL : shown)) edit_begin();
        if (ui_button(&ui, rect(x + w - 84, y, 84, h), up ? "swell" : "fade", up)) { edit_begin(); up = !up; }
        in->envelope = (uint8_t)(vol << 4 | up << 3 | fade);
        y += h + 8;
        if (home != GBT_NOI) {
            static const char *const DUTY[4] = { "12%", "25%", "50%", "75%" };
            ui_text(&ui, x, y + 5, "Duty", C_TEXT);
            for (int d = 0; d < 4; d++)
                if (ui_button(&ui, rect(x + 60 + d * 50, y, 46, h), DUTY[d], in->duty == d)) { edit_begin(); in->duty = (uint8_t)d; }
            y += h + 8;
        } else {
            if (ui_button(&ui, rect(x, y, 110, h), "metallic", in->noise_7bit)) { edit_begin(); in->noise_7bit = !in->noise_7bit; }
            y += h + 8;
            int note = instr_note(i);
            note_text(note, shown, sizeof shown);
            if (ui_slider(&ui, 12, rect(x, y, w, h), "Pitch", &note, 12, 127, shown)) { edit_begin(); song.instr_note[i] = (uint8_t)note; }
            y += h + 8;
        }
    }
    int tbl = in->table < GBT_NUM_TABLES ? in->table : -1;
    if (ui_slider(&ui, 14, rect(x, y, w - 150, h), "Table", &tbl, -1, GBT_NUM_TABLES - 1, tbl < 0 ? "none" : NULL)) { edit_begin(); in->table = (uint8_t)(tbl < 0 ? GBT_NONE : tbl); }
    if (ui_button(&ui, rect(x + w - 144, y, 70, h), "edit", 0)) { page = PAGE_TABLES; if (tbl >= 0) cur_table = tbl; }
    if (ui_button(&ui, rect(x + w - 70, y, 70, h), in->table_step ? "/step" : "/tick", 0)) { edit_begin(); in->table_step = !in->table_step; }
    y += h + 8;
    int len = in->length, lim = home == GBT_WAV ? 255 : 64;
    snprintf(shown, sizeof shown, "%s", len ? "" : "off");
    if (ui_slider(&ui, 13, rect(x, y, w, h), "Cut", &len, 0, lim, len ? NULL : shown)) { edit_begin(); in->length = (uint8_t)len; }
    y += h + 8;
    static const char *const PAN[3] = { "left", "both", "right" };
    static const int PANV[3] = { GBT_PAN_L, GBT_PAN_LR, GBT_PAN_R };
    ui_text(&ui, x, y + 5, "Pan", C_TEXT);
    for (int p = 0; p < 3; p++)
        if (ui_button(&ui, rect(x + 60 + p * 70, y, 66, h), PAN[p], in->pan == PANV[p])) { edit_begin(); in->pan = (uint8_t)PANV[p]; }
    y += h + 8;

    if (memcmp(&was, in, sizeof was) || song.instr_note[i] != note_was) edit_change();
    if (ui.released && ui.active >= 10 && ui.active <= 16)   /* a slider let go: hear it */
        preview(home == GBT_NOI ? instr_note(i) : 12 * octave + 12, i);
}

static void channel_tabs(int x, int y, int w) {
    int h = ui.ch + 10, tw = (w - 3 * 6) / 4;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        Rect r = rect(x + ch * (tw + 6), y, tw - 34, h);
        const char *what = sec()->part[ch] == GBT_PART_RESTART ? " (restarts)" : sec()->part[ch] == GBT_PART_SILENT ? " -" : "";
        char label[40];
        if (narrow) snprintf(label, sizeof label, "%s%s", CH_NAME[ch], what);
        else snprintf(label, sizeof label, "%d %s%s", ch + 1, CH_NAME[ch], what);
        if (ui_button(&ui, r, label, ch == cur_ch)) cur_ch = ch;
        if (st.ch[ch].sounding && !muted[ch]) ui_fill(&ui, rect(r.x, r.y + r.h - 3, r.w, 3), C_ACCENT);
        if (ui_button(&ui, rect(r.x + r.w + 2, y, 30, h), "M", muted[ch])) {
            muted[ch] = !muted[ch];
            if (audio_ok) s8a_mute(ch, muted[ch]);
        }
    }
}

/* the notes of the current channel in the current section */
static GbtStep move_from[GBT_SECTION_STEPS];
static uint8_t move_sel[GBT_SECTION_STEPS];
static int note_len = 4;                          /* steps a click makes a note last: as the last one dragged */
static int drag_row, drag_ds, drag_dr, box_step, box_row;
static int paint_last = -1;                         /* the step painted last: a fast drag fills the ones between */
static int drag_hit, drag_press;                  /* the note grabbed; DRAG_LENGTH: the step pressed, -1 once it went to another */
static int heard_note, heard_instr;               /* what the drag last played */
static int key_down;                              /* the piano key the mouse is on, while it's down */

/* a drag's note, when it is another one than before */
static void hear(int note, int instr) {
    if (note == heard_note && instr == heard_instr) return;
    heard_note = note;
    heard_instr = instr;
    preview(note, instr);
}

/* move the chosen notes along with the mouse, from here on */
static void grab(const GbtStep *part, int hit, int step, int row) {
    drag = DRAG_MOVE;
    drag_hit = hit;
    drag_step = step;
    drag_row = row;
    drag_ds = drag_dr = 0;
    memcpy(move_from, part, sizeof move_from);
    memcpy(move_sel, selected, sizeof move_sel);
}

/* text at half the size, to fit a row of the piano roll */
static void small_text(int x, int y, const char *s, uint32_t rgb) {
    int scale = ui.scale, cw = ui.cw;
    ui.scale = 1;
    ui.cw = 6;
    ui_text(&ui, x, y, s, rgb);
    ui.scale = scale;
    ui.cw = cw;
}

static void grid(Rect area) {
    GbtSection *s = sec();
    GbtStep *part = s->step[cur_ch];
    int n = part_steps(), drums = cur_ch == GBT_NOI, playing_part = s->part[cur_ch] == GBT_PART_PLAY;
    int keys_w = drums ? 110 : 44, head = ui.ch + 6;
    Rect g = rect(area.x + keys_w, area.y + head, area.w - keys_w, area.h - head - 6);   /* 6: the scroll bar */
    int cell = g.w / (n ? n : 1);                    /* the whole section, if it fits */
    if (cell > 28) cell = 28;
    if (cell < 8) cell = 8;
    int vis_steps = g.w / cell, rows_vis = g.h / ROW_H;
    int list[GBT_NUM_INSTR], nlist = drums ? drum_rows(list) : 0;
    if (drums) rows_vis = nlist;
    int row_h = drums ? (nlist ? (g.h / nlist < 40 ? g.h / nlist : 40) : 40) : ROW_H;
    sel_check();
    if (ui_in(&ui, area)) first_step += ui.wheel_x * 4;
    Rect sb = rect(g.x, area.y + area.h - 5, g.w, 5);   /* the scroll bar */
    if (n > vis_steps) {
        if (ui_in(&ui, rect(sb.x, sb.y - 3, sb.w, 10)) && ui.pressed && !ui.clicked_on) { ui.active = 96; ui.clicked_on = 1; }
        if (ui.active == 96) {
            int w = g.w * vis_steps / n;
            first_step = ((ui.mx - g.x - w / 2) * (n - vis_steps) + (g.w - w) / 2) / (g.w - w);
        }
    }
    {   /* the music leaves the view (or begins outside it): turn the page */
        static int in_view, was_here;
        int at_step, at = playing_at(&at_step);
        int here = (at == -2 || (at >= 0 && at < arr.norder && arr.order[at] == cur_sec)) && at_step < n;
        int in = here && at_step >= first_step && at_step < first_step + vis_steps;
        if (here && !in && (in_view || !was_here) && !drag && ui.active != 96) { first_step = at_step / 4 * 4; in = 1; }
        in_view = in;                             /* scrolled away by hand: it stays there */
        was_here = here;
    }
    if (first_step > n - vis_steps) first_step = n - vis_steps;
    if (first_step < 0) first_step = 0;

    /* scrolling */
    if (ui_in(&ui, area) && ui.wheel) {
        if (ui.shift || drums) first_step -= ui.wheel * 4;
        else top_note[cur_ch] += ui.wheel * 2;
    }
    if (top_note[cur_ch] > 127) top_note[cur_ch] = 127;
    if (top_note[cur_ch] < rows_vis + 11) top_note[cur_ch] = rows_vis + 11;
    int top = top_note[cur_ch];
    int kin = cur_instr[cur_ch], kit = !drums && kin < GBT_NUM_INSTR ? song.instr[kin].kit : GBT_NONE;

    if (!ui.down) key_down = 0;
    ui_fill(&ui, area, C_BG);
    /* bar numbers */
    for (int i = first_step; i < n && i < first_step + vis_steps; i++)
        if (i % STEPS == 0) ui_textf(&ui, g.x + (i - first_step) * cell + 3, area.y + 2, C_DIM, "%d", i / STEPS + 1);
    /* rows */
    for (int r = 0; r < rows_vis; r++) {
        int y = g.y + r * row_h;
        if (y + row_h > g.y + g.h) break;
        if (drums) {
            int in = list[r];
            ui_fill(&ui, rect(area.x, y, keys_w - 2, row_h - 1), in == cur_instr[cur_ch] ? C_ON : C_PANEL2);
            ui_fill(&ui, rect(area.x, y, 4, row_h - 1), INSTR_COLOR[in % 8]);
            ui_text_in(&ui, rect(area.x + 4, y, keys_w - 6, row_h), song.instr_name[in][0] ? song.instr_name[in] : "?", C_TEXT);
            if (ui_in(&ui, rect(area.x, y, keys_w, row_h)) && ui.pressed) { cur_instr[cur_ch] = in; preview(instr_note(in), in); }
            ui_fill(&ui, rect(g.x, y, g.w, row_h - 1), r & 1 ? C_PANEL : C_PANEL2);
        } else {
            int note = top - r, black = (0x54A >> (note % 12)) & 1;
            ui_fill(&ui, rect(area.x, y, keys_w - 2, row_h - 1), black ? 0x30343c : 0xa8aebb);
            ui_fill(&ui, rect(g.x, y, g.w, row_h - 1), black ? C_BG : C_PANEL);
            if (ui_in(&ui, rect(area.x, y, keys_w, row_h)) && (ui.pressed || (key_down && key_down != note))) {   /* or slid onto it */
                key_down = note;
                preview(note, cur_instr[cur_ch]);
            }
        }
    }
    for (int r = 0; r < rows_vis && !drums; r++) {  /* names over the keys: Cs, or a kit's samples */
        int note = top - r, y = g.y + r * row_h, sl = note - GBT_KIT_NOTE(0);
        if (y + row_h > g.y + g.h) break;
        if (kit < GBT_NUM_KITS && sl >= 0 && sl < GBT_KIT_SLOTS) {
            if (song.kits[kit].length[sl]) {
                ui_fill(&ui, rect(area.x, y, keys_w - 2, row_h - 1), 0xe0c45c);
                small_text(area.x + 6, y + 1, song.kits[kit].name[sl][0] ? song.kits[kit].name[sl] : "smp", 0x16181d);
            }
        } else if (note % 12 == 0) {
            char nm[8];
            note_text(note, nm, sizeof nm);
            small_text(area.x + keys_w - 18, y + 1, nm, 0x16181d);
        }
    }
    /* step lines */
    for (int i = first_step; i <= n && i <= first_step + vis_steps; i++) {
        int x = g.x + (i - first_step) * cell;
        uint32_t c = i % STEPS == 0 ? 0x5a6275 : i % 4 == 0 ? C_LINE : 0x22252c;
        ui_fill(&ui, rect(x, g.y, 1, rows_vis * row_h), c);
    }
    int play_step, at = playing_at(&play_step);
    int here = at == -2 || (at >= 0 && at < arr.norder && arr.order[at] == cur_sec);

    /* notes */
    Rect clipr = rect(g.x, g.y, g.w, rows_vis * row_h);
    ui_clip(&ui, &clipr);
    if (playing_part)
        for (int i = 0; i < n; i++) {
            const GbtStep *p = &part[i];
            int x = g.x + (i - first_step) * cell;
            if (drums) {
                if (!p->note) continue;
                int in = instr_at(part, i), r = row_of(list, nlist, in);
                if (r < 0) continue;
                Rect nr = rect(x + 2, g.y + r * row_h + 3, cell - 4, row_h - 7);
                ui_fill(&ui, nr, selected[i] ? 0xffffff : INSTR_COLOR[in % 8]);
                if (selected[i]) ui_fill(&ui, rect(nr.x + 3, nr.y + 3, nr.w - 6, nr.h - 6), INSTR_COLOR[in % 8]);
                if (p->cmd) ui_fill(&ui, rect(x + cell / 2 - 1, g.y + r * row_h + row_h - 4, 3, 3), 0xffffff);
            } else if (p->note) {
                int e = note_end(part, n, i), r = top - p->note, in = instr_at(part, i);
                if (r < 0 || r >= rows_vis) continue;
                int y = g.y + r * row_h;
                Rect nr = rect(x + 1, y + 1, (e - i) * cell - 2, row_h - 3);
                ui_fill(&ui, nr, selected[i] ? 0xffffff : in == GBT_NONE ? C_DIM : INSTR_COLOR[in % 8]);
                if (selected[i]) ui_fill(&ui, rect(nr.x + 2, nr.y + 2, nr.w - 4, nr.h - 4), in == GBT_NONE ? C_DIM : INSTR_COLOR[in % 8]);
                ui_fill(&ui, rect(x + 1, y + 1, 3, row_h - 3), 0xffffff);
                if (p->cmd) ui_fill(&ui, rect(x + 5, y + row_h / 2 - 1, 3, 3), 0x16181d);
            } else if (is_off(p)) {
                int k = i - 1;
                while (k >= 0 && !part[k].note) k--;
                int r = k >= 0 ? top - part[k].note : rows_vis / 2;
                if (r >= 0 && r < rows_vis) small_text(x + 3, g.y + r * row_h + 1, "x", C_DIM);
            }
        }
    if (here && play_step < n)
        ui_fill(&ui, rect(g.x + (play_step - first_step) * cell, g.y, 2, rows_vis * row_h), C_WARN);

    /* the mouse */
    int over = ui_in(&ui, clipr) && !ui.clicked_on;
    int step = (ui.mx - g.x) / cell + first_step, row = (ui.my - g.y) / row_h;
    if (ui.mx < g.x) step = first_step;
    if (step >= n) step = n - 1;
    if (step < 0) step = 0;
    if (row < 0) row = 0;
    if (row >= rows_vis) row = rows_vis - 1;
    hover_step = ui_in(&ui, clipr) ? step : -1;
    if (drag == DRAG_BOX) {
        int s0 = step < box_step ? step : box_step, r0 = row < box_row ? row : box_row;
        int sw = step - box_step, rh = row - box_row;
        if (sw < 0) sw = -sw;
        if (rh < 0) rh = -rh;
        ui_box(&ui, rect(g.x + (s0 - first_step) * cell, g.y + r0 * row_h, (sw + 1) * cell, (rh + 1) * row_h), C_WARN);
    }
    ui_clip(&ui, NULL);
    int end = (n - first_step) * cell + 1;           /* past the section's end */
    if (end < g.w) ui_fill(&ui, rect(g.x + end, g.y, g.w - end, rows_vis * row_h), 0x101215);
    if (s->part[cur_ch] == GBT_PART_RESTART)
        ui_text(&ui, g.x + 12, g.y + 12, "This channel starts again from the block's first section here. Click to write notes instead.", C_DIM);
    if (drums && !nlist) ui_text(&ui, g.x + 12, g.y + 12, "No instruments for the noise channel: make one on the right.", C_DIM);

    if (over && ui.pressed) {
        int hit = -1;
        if (playing_part && rows_vis > 0) {
            if (drums) { if (part[step].note && instr_at(part, step) == list[row]) hit = step; }
            else
                for (int i = step; i >= 0; i--) {     /* the note sounding at this step, if on this row */
                    if (!part[i].note) { if (is_off(&part[i])) break; continue; }
                    if (part[i].note == top - row && note_end(part, n, i) > step) hit = i;
                    break;
                }
        }
        if (ui.shift) {
            drag = DRAG_BOX;
            box_step = step;
            box_row = row;
            if (!ui.ctrl) memset(selected, 0, sizeof selected);
        } else if (hit >= 0) {
            int e = note_end(part, n, hit), in = instr_at(part, hit);
            if (!drums && step == e - 1 && e - hit > 1) {   /* its last step: how long */
                edit_begin();
                drag = DRAG_LENGTH;
                drag_step = drag_step_was = hit;
                drag_press = step;
                drag_row = row;
                if (!selected[hit]) { memset(selected, 0, sizeof selected); selected[hit] = 1; }
                heard_note = part[hit].note;
                heard_instr = in;
            } else {
                if (ui.ctrl) selected[hit] = !selected[hit];
                else if (!selected[hit]) { memset(selected, 0, sizeof selected); selected[hit] = 1; }
                edit_begin();
                grab(part, hit, step, row);
                if (drums) cur_instr[cur_ch] = in;
                heard_note = 0;
                hear(part[hit].note, in);
            }
        } else if (drums) {
            if (!nlist) say("make an instrument for the noise channel first");
            else {
                edit_begin();
                make_playing();
                memset(selected, 0, sizeof selected);
                drag = DRAG_PAINT;
                paint_last = -1;
                drag_instr = cur_instr[cur_ch] = list[row];
                preview(instr_note(drag_instr), drag_instr);
            }
        } else {
            int note = top - row, in = cur_instr[cur_ch];
            if (in == GBT_NONE) say("make an instrument for this channel first");
            else {
                edit_begin();
                make_playing();
                memset(selected, 0, sizeof selected);
                GbtStep put = { (uint8_t)note, (uint8_t)in, 0, 0 };
                static int with[GBT_SECTION_STEPS];
                instruments_of(part, part_steps(), with);
                part[step] = put;
                selected[step] = 1;
                keep_instruments(part, part_steps(), with);
                int o = step + note_len;
                if (o < n && note_end(part, n, step) > o && is_rest(&part[o])) { part[o].cmd = 'K'; part[o].param = 0; }
                keep_ends(part, part, n);
                drag = DRAG_LENGTH;
                drag_step = drag_step_was = drag_press = step;
                drag_row = row;
                heard_note = 0;
                hear(note, in);
                edit_change();
            }
        }
        ui.clicked_on = 1;
    } else if (over && ui.rpressed) {
        edit_begin();
        drag = drums ? DRAG_UNPAINT : DRAG_ERASE;
        paint_last = -1;
        drag_instr = drums && nlist ? list[row] : GBT_NONE;
        ui.clicked_on = 1;
    }
    n = part_steps();                                 /* a click may have made the part play */
    if (drag && (ui.down || ui.rdown || ui.released || ui.rreleased)) {   /* released: a tap within one frame still counts */
        if (drag == DRAG_LENGTH) {                    /* straight up or down: its pitch, not its length */
            if (step != drag_press) drag_press = -1;
            else if (row != drag_row) grab(part, drag_step, step, drag_row);
        }
        if (drag == DRAG_LENGTH && drag_press < 0 && step != drag_step_was && nundo) {   /* as at the press, then longer */
            const GbtSection *was = &undo[nundo - 1].arr.sec[cur_sec];
            if (was->part[cur_ch] == GBT_PART_PLAY) memcpy(part + drag_step + 1, was->step[cur_ch] + drag_step + 1, (size_t)(n - drag_step - 1) * sizeof *part);
            else for (int i = drag_step + 1; i < n; i++) { GbtStep r = { 0, GBT_NONE, 0, 0 }; part[i] = r; }
            for (int i = drag_step + 1; i <= step; i++) clear_step(part, n, i);
            int o = (step > drag_step ? step : drag_step) + 1;
            if (o < n && is_rest(&part[o])) { part[o].cmd = 'K'; part[o].param = 0; }
            keep_ends(part, part, n);                 /* the off it had, further on */
            if (was->part[cur_ch] == GBT_PART_PLAY) {
                static int with[GBT_SECTION_STEPS];
                instruments_of(was->step[cur_ch], n, with);
                keep_instruments(part, n, with);
            }
            drag_step_was = step;
            note_len = o - drag_step;
            edit_change();
        } else if (drag == DRAG_MOVE) {
            int ds = step - drag_step, dr = drums ? row - drag_row : drag_row - row;
            if (ds != drag_ds || dr != drag_dr) {
                memcpy(selected, move_sel, sizeof selected);
                move_notes(part, move_from, n, ds, dr);
                drag_ds = ds;
                drag_dr = dr;
                edit_change();
                int at = drag_hit + moved_by;
                if (at >= 0 && at < n && selected[at] && part[at].note) hear(part[at].note, instr_at(part, at));
            }
        } else if (drag == DRAG_ERASE && playing_part) {
            int note = top - row;
            if (ui.rpressed && is_off(&part[step])) { clear_step(part, n, step); edit_change(); }   /* a click on an off: the note rings on */
            else for (int i = step; i >= 0; i--) {   /* the note that sounds here, on this row */
                if (!part[i].note) { if (is_off(&part[i]) && i < step) break; continue; }
                if (part[i].note == note && note_end(part, n, i) > step) {
                    int e = note_end(part, n, i);
                    static GbtStep from[GBT_SECTION_STEPS];
                    memcpy(from, part, sizeof from);
                    clear_step(part, n, i);
                    selected[i] = 0;
                    if (e < n && is_off(&part[e])) clear_step(part, n, e);
                    keep_ends(part, from, n);
                    edit_change();
                }
                break;
            }
        } else if ((drag == DRAG_PAINT || drag == DRAG_UNPAINT) && drag_instr != GBT_NONE) {
            int from = paint_last < 0 ? step : paint_last, way = step >= from ? 1 : -1;
            for (int at = from; ; at += way) {
                int has = part[at].note && instr_at(part, at) == drag_instr;
                if (drag == DRAG_PAINT && !has) {
                    GbtStep put = { (uint8_t)instr_note(drag_instr), (uint8_t)drag_instr, 0, 0 };
                    static int with[GBT_SECTION_STEPS];
                    instruments_of(part, n, with);
                    part[at] = put;
                    with[at] = drag_instr;
                    keep_instruments(part, n, with);
                    edit_change();
                } else if (drag == DRAG_UNPAINT && has) { clear_step(part, n, at); selected[at] = 0; edit_change(); }
                if (at == step) break;
            }
            paint_last = step;
        }
    }
    if (drag && !ui.down && !ui.rdown) {
        if (drag == DRAG_BOX && playing_part) {
            int s0 = step < box_step ? step : box_step, s1 = step < box_step ? box_step : step;
            int r0 = row < box_row ? row : box_row, r1 = row < box_row ? box_row : row;
            for (int i = s0; i <= s1; i++) {
                if (!part[i].note) continue;
                int r = drums ? row_of(list, nlist, instr_at(part, i)) : top - part[i].note;
                if (r >= r0 && r <= r1) selected[i] = 1;
            }
        } else if (drag != DRAG_BOX && editing) {
            int was_playing = s->part[cur_ch] == GBT_PART_PLAY;
            silent_if_empty();
            if (was_playing && s->part[cur_ch] != GBT_PART_PLAY) edit_change();
        }
        drag = DRAG_NONE;
        edit_done();
    }
    /* scroll bar along the section */
    if (n > vis_steps) {
        int bw = g.w * vis_steps / n, bx = g.x + (g.w - bw) * first_step / (n - vis_steps);
        ui_fill(&ui, sb, C_PANEL2);
        ui_fill(&ui, rect(bx, sb.y, bw, sb.h), ui.active == 96 ? C_ACCENT : C_DIM);
    }
}

/* ---------------- tables, grooves, kits ---------------- */
static void tables_page(Rect r) {
    int h = ui.ch + 6, x = r.x + 8, y = r.y + 6, t = cur_table;
    ui_fill(&ui, r, C_BG);
    if (ui_slider(&ui, 20, rect(x, y, 200, h), "Table", &t, 0, GBT_NUM_TABLES - 1, NULL)) { cur_table = t; table_row = -1; }
    char used[160] = "";
    for (int i = 0; i < GBT_NUM_INSTR; i++)
        if (song.instr_name[i][0] && song.instr[i].table == cur_table && strlen(used) + GBT_NAME_LEN + 2 < sizeof used) {
            if (used[0]) strcat(used, ", ");
            strcat(used, song.instr_name[i]);
        }
    ui_textf(&ui, x + 214, y + 3, C_DIM, used[0] ? "played by %s" : "%s", used[0] ? used : "no instrument plays it");
    y += h + 10;
    hint = "a table goes a row on every tick (or step): volume, transpose, two effects";
    int row = (r.y + r.h - y - 8 - (ui.ch + 6) - fx_height(r.w - 16) - 4) / GBT_ROWS;   /* room for the effect below */
    if (row > h + 2) row = h + 2;
    if (row < 16) row = 16;
    int rh = row > 20 ? row - 2 : row - 1, cw = r.w - 40 < 684 ? r.w - 40 : 684;
    int vw = cw * 24 / 100, tw = cw * 30 / 100, ew = (cw - vw - tw) / 2;
    GbtTable *tb = &song.tables[cur_table], was = *tb;
    for (int i = 0; i < GBT_ROWS; i++) {
        int yy = y + i * row, v = tb->vol[i] == GBT_NONE ? -1 : tb->vol[i], tr = tb->transpose[i];
        char shown[16];
        ui_textf(&ui, x, yy + (rh - 16) / 2, C_DIM, "%X", i);
        if (ui_slider(&ui, 100 + i * 2, rect(x + 24, yy, vw - 6, rh), "volume", &v, -1, 15, v < 0 ? "-" : NULL)) { edit_begin(); tb->vol[i] = (uint8_t)(v < 0 ? GBT_NONE : v); }
        snprintf(shown, sizeof shown, "%+d", tr);
        if (ui_slider(&ui, 101 + i * 2, rect(x + 24 + vw, yy, tw - 6, rh), "transpose", &tr, -24, 24, shown)) { edit_begin(); tb->transpose[i] = (int8_t)tr; }
        for (int c = 0; c < 2; c++) {
            char label[24];
            fx_text(tb->cmd[c][i], tb->param[c][i], label, sizeof label);
            if (ui_button(&ui, rect(x + 24 + vw + tw + c * ew, yy, ew - 6, rh), label, table_row == i && table_col == c)) { table_row = i; table_col = c; }
        }
    }
    y += GBT_ROWS * row + 8;
    if (table_row >= 0) {
        char c = tb->cmd[table_col][table_row];
        uint8_t prm = tb->param[table_col][table_row];
        ui_textf(&ui, x, y, C_TEXT, "Row %X, effect %d:", table_row, table_col + 1);
        if (fx_editor(rect(x, y + ui.ch + 6, r.w - 16, r.y + r.h - y), 300, &c, &prm, cur_ch)) {
            edit_begin();
            tb->cmd[table_col][table_row] = c;
            tb->param[table_col][table_row] = prm;
        }
    } else ui_text(&ui, x, y, "Click an effect above to change it.", C_DIM);
    if (memcmp(&was, tb, sizeof was)) edit_change();
}

static void grooves_page(Rect r) {
    int h = ui.ch + 6, x = r.x + 8, y = r.y + 6, gsel = cur_groove;
    ui_fill(&ui, r, C_BG);
    if (ui_slider(&ui, 21, rect(x, y, 200, h), "Groove", &gsel, 0, GBT_NUM_GROOVES - 1, NULL)) cur_groove = gsel;
    ui_text(&ui, x + 214, y + 3, cur_groove ? "plays after a groove effect picks it" : "plays from the start", C_DIM);
    y += h + 10;
    ui_text(&ui, x, y, "Ticks each step lasts, in turn", C_DIM);
    hint = "drag the bars: 6 is even, unequal pairs swing, 0 ends the groove";
    y += ui.ch + 12;
    GbtGroove *gr = &song.grooves[cur_groove], was = *gr;
    int len = 0, colw = (r.w - 16) / GBT_ROWS < 44 ? (r.w - 16) / GBT_ROWS : 44, unit = 14;
    while (len < GBT_ROWS && gr->ticks[len]) len++;
    Rect box = rect(x, y, GBT_ROWS * colw, 15 * unit + 4);
    ui_fill(&ui, box, C_PANEL);
    for (int k = 0; k < GBT_ROWS; k++) {
        int v = gr->ticks[k], bx = x + k * colw;
        if (k < len) {
            ui_fill(&ui, rect(bx + 4, box.y + box.h - v * unit, colw - 8, v * unit), C_ACCENT);
            ui_textf(&ui, bx + 6, box.y + box.h + 4, C_TEXT, "%d", v);
        } else if (k == len) ui_text(&ui, bx + 6, box.y + box.h + 4, "+", C_DIM);
    }
    if (ui_in(&ui, box) && ui.pressed && !ui.clicked_on) { ui.active = 22; ui.clicked_on = 1; }
    if (ui.active == 22 && ui.down) {
        int k = (ui.mx - x) / colw, v = (box.y + box.h - ui.my) / unit + 1;
        if (v < 0) v = 0;
        if (v > 15) v = 15;
        if (k >= 0 && k <= len && k < GBT_ROWS && !(k == 0 && v == 0)) {
            if (gr->ticks[k] != v) edit_begin();
            gr->ticks[k] = (uint8_t)v;
            if (!v) for (int j = k; j < GBT_ROWS; j++) gr->ticks[j] = 0;   /* a 0 ends the cycle */
        }
    }
    y += box.h + ui.ch + 16;
    static const struct { const char *name; uint8_t t[3]; } PRESET[] = {
        { "even", { 6 } }, { "swing", { 8, 4 } }, { "light swing", { 7, 5 } }, { "half", { 12 } }, { "double", { 3 } },
    };
    for (int k = 0; k < 5; k++) {
        int w = bw(PRESET[k].name);
        if (ui_button(&ui, rect(x, y, w, h), PRESET[k].name, 0)) {
            edit_begin();
            memset(gr->ticks, 0, sizeof gr->ticks);
            for (int j = 0; j < 3 && PRESET[k].t[j]; j++) gr->ticks[j] = PRESET[k].t[j];
        }
        x += w + 6;
    }
    if (memcmp(&was, gr, sizeof was)) edit_change();
}

static int kit_nib(const GbtKit *k, int i) { return k->data[i >> 1] >> ((i & 1) ? 0 : 4) & 15; }

static int same_sample(const GbtKit *a, int sa, const GbtKit *b, int sb) {
    if (a->length[sa] != b->length[sb] || !a->length[sa]) return 0;
    for (int i = 0; i < a->length[sa]; i++) if (kit_nib(a, a->start[sa] + i) != kit_nib(b, b->start[sb] + i)) return 0;
    return 1;
}

/* a wave's 32 samples in a box */
static void draw_wave(Rect b, const uint8_t wave[16], uint32_t color) {
    ui_fill(&ui, b, C_PANEL);
    for (int k = 0; k < 32; k++) {
        int v = wave[k / 2] >> (k & 1 ? 0 : 4) & 15, x0 = b.x + k * b.w / 32, x1 = b.x + (k + 1) * b.w / 32;
        int hgt = (v + 1) * (b.h - 2) / 16;
        ui_fill(&ui, rect(x0, b.y + b.h - 1 - hgt, x1 - x0 > 1 ? x1 - x0 - (b.w >= 96) : 1, hgt), color);
    }
}

/* new settings for synth n, and its 16 waves made again (one undo step
 * while a slider is held) */
static void synth_set(int n, const GbtSynth *now) {
    edit_begin();
    song.synths[n] = *now;
    gbt_synth_render(&song, n);
    edit_change();
}

static void synths_page(Rect r) {
    int h = ui.ch + 6, x = r.x + 8, y = r.y + 6, n = cur_synth, w = r.w - 16;
    ui_fill(&ui, r, C_BG);
    if (ui_slider(&ui, 40, rect(x, y, 200, h), "Synth", &n, 0, GBT_NUM_SYNTHS - 1, NULL)) cur_synth = n;
    GbtSynth *y0 = &song.synths[cur_synth], was = *y0;
    char who[160] = "", clash[160] = "";
    int player = GBT_NONE;
    for (int i = 0; i < GBT_NUM_INSTR; i++) {
        const GbtInstrument *in = &song.instr[i];
        if (!song.instr_name[i][0] || in->kit < GBT_NUM_KITS) continue;
        int first = cur_synth * GBT_SYNTH_FRAMES, plays = in->wave_frames > 1 && in->wave == first;
        int inside = in->wave_frames <= 1 && in->wave >= first && in->wave < first + GBT_SYNTH_FRAMES;
        char *to = plays ? who : inside ? clash : NULL;
        if (!to || strlen(to) + GBT_NAME_LEN + 2 >= sizeof who) continue;
        if (to[0]) strcat(to, ", ");
        strcat(to, song.instr_name[i]);
        if (plays && player == GBT_NONE) player = i;
    }
    ui_textf(&ui, x + 214, y + 3, C_DIM, who[0] ? "played by %s" : "%s", who[0] ? who : "no instrument plays it: choose it on a wave instrument");
    y += h + 8;
    if (clash[0]) { ui_textf(&ui, x, y, C_WARN, "Its waves (%d-%d) are also played by %s", cur_synth * 16, cur_synth * 16 + 15, clash); }
    else ui_text(&ui, x, y, "16 waves, from start to end, played in turn", C_DIM);
    y += ui.ch + 10;

    /* the 16 waves, and the first and last bigger */
    int tw = (w - 15 * 4) / 16;
    for (int k = 0; k < GBT_SYNTH_FRAMES; k++)
        draw_wave(rect(x + k * (tw + 4), y, tw, 40), song.waves[cur_synth * GBT_SYNTH_FRAMES + k], k == 0 || k == 15 ? C_ACCENT : 0x5a8fb5);
    y += 48;

    static const char *const SHAPE[4] = { "sine", "triangle", "saw", "square" };
    static const char *const FILTER[4] = { "lowpass", "highpass", "bandpass", "off" };
    static const char *const DIST[2] = { "clip", "fold" };
    int bx = x;
    ui_text(&ui, x, y + 3, "Shape", C_TEXT);
    bx = x + 110;
    for (int k = 0; k < 4; k++) { int bw_ = bw(SHAPE[k]); if (ui_button(&ui, rect(bx, y, bw_, h), SHAPE[k], y0->shape == k)) y0->shape = (uint8_t)k; bx += bw_ + 4; }
    y += h + 6;
    ui_text(&ui, x, y + 3, "Filter", C_TEXT);
    bx = x + 110;
    for (int k = 0; k < 4; k++) { int bw_ = bw(FILTER[k]); if (ui_button(&ui, rect(bx, y, bw_, h), FILTER[k], y0->filter == k)) y0->filter = (uint8_t)k; bx += bw_ + 4; }
    y += h + 6;
    int res = y0->resonance;
    ui_text(&ui, x, y + 3, "Resonance", C_TEXT);
    if (ui_slider(&ui, 41, rect(x + 110, y, 220, h), "", &res, 0, 15, NULL)) y0->resonance = (uint8_t)res;
    ui_text(&ui, x + 340, y + 3, "a peak at cutoff", C_DIM);
    y += h + 6;
    ui_text(&ui, x, y + 3, "Drive", C_TEXT);
    bx = x + 110;
    for (int k = 0; k < 2; k++) { int bw_ = bw(DIST[k]); if (ui_button(&ui, rect(bx, y, bw_, h), DIST[k], y0->distortion == k)) y0->distortion = (uint8_t)k; bx += bw_ + 4; }
    ui_text(&ui, bx + 10, y + 3, "over volume 128", C_DIM);
    y += h + 12;

    static const char *const NAME[4] = { "Volume", "Cutoff", "Phase", "Shift" };
    static const char *const HELP[4] = { "loudness; over 128 drives the wave", "the filter: 0 dark, 255 open",
                                         "squeezes the wave to the left", "moves it up, wrapping round" };
    uint8_t *start[4] = { &y0->volume, &y0->cutoff, &y0->phase, &y0->vshift };
    uint8_t *end[4] = { &y0->volume_end, &y0->cutoff_end, &y0->phase_end, &y0->vshift_end };
    int sw = (w - 110 - 8) / 2;
    ui_text(&ui, x + 110, y, "start", C_DIM);
    ui_text(&ui, x + 110 + sw + 8, y, "end", C_DIM);
    y += ui.ch + 4;
    for (int k = 0; k < 4; k++) {
        int a = *start[k], b = *end[k];
        ui_text(&ui, x, y + 3, NAME[k], C_TEXT);
        if (ui_slider(&ui, 42 + 2 * k, rect(x + 110, y, sw, h), "", &a, 0, 255, NULL)) *start[k] = (uint8_t)a;
        if (ui_slider(&ui, 43 + 2 * k, rect(x + 110 + sw + 8, y, sw, h), "", &b, 0, 255, NULL)) *end[k] = (uint8_t)b;
        y += h + 2;
        if (r.h >= 480) { ui_text(&ui, x + 110, y, HELP[k], C_DIM); y += ui.ch; }
        else if (ui_in(&ui, rect(x, y - h - 2, w, h))) hint = HELP[k];
        y += 6;
    }
    y += 4;
    if (ui_button(&ui, rect(x, y, bw("start = end"), h), "start = end", 0)) {
        for (int k = 0; k < 4; k++) *end[k] = *start[k];
    }
    if (ui_button(&ui, rect(x + bw("start = end") + 6, y, bw("as new"), h), "as new", 0)) gbt_synth_default(y0);
    int tx = x + bw("start = end") + bw("as new") + 20;
    if (ui_button(&ui, rect(tx, y, bw("try it"), h), "try it", 0)) {
        if (player == GBT_NONE) say("no instrument plays synth %d: choose it on a wave instrument", cur_synth);
        else preview_on(GBT_WAV, 12 * octave + 12, player);
    }

    if (memcmp(&was, y0, sizeof was)) {
        GbtSynth now = *y0;
        *y0 = was;                                    /* the snapshot is from before */
        synth_set(cur_synth, &now);
    }
    if (ui.released && ui.active >= 41 && ui.active <= 49 && player != GBT_NONE) preview_on(GBT_WAV, 12 * octave + 12, player);
}

static void kits_page(Rect r) {
    static GbtSong *drums;                           /* the built-in drums, to copy from */
    static const char *const DRUM[GBT_KIT_BUILTIN_COUNT] = { "kick", "snare", "hat", "open hat", "clap", "low tom", "high tom", "rim" };
    int h = ui.ch + 6, x = r.x + 8, y = r.y + 6;
    if (!drums && (drums = malloc(sizeof *drums))) { gbt_song_init(drums); gbt_kit_builtin(drums, 0); }
    ui_fill(&ui, r, C_BG);
    for (int k = 0; k < GBT_NUM_KITS; k++) {
        char label[8];
        snprintf(label, sizeof label, "kit %d", k);
        if (ui_button(&ui, rect(x + k * 84, y, 80, h), label, k == cur_kit)) cur_kit = k;
    }
    GbtKit *K = &song.kits[cur_kit];
    int bar = r.w - 16 - 370 - 13 * ui.cw < 160 ? r.w - 16 - 370 - 13 * ui.cw : 160, used = K->used * bar / GBT_KIT_SAMPLES;
    ui_fill(&ui, rect(x + 350, y + 4, bar, h - 8), C_PANEL2);
    ui_fill(&ui, rect(x + 350, y + 4, used, h - 8), C_ACCENT);
    ui_textf(&ui, x + 360 + bar, y + 3, C_DIM, "%d.%d of %d.%d s", K->used * 10 / GBT_KIT_RATE / 10, K->used * 10 / GBT_KIT_RATE % 10,
             GBT_KIT_SAMPLES * 10 / GBT_KIT_RATE / 10, GBT_KIT_SAMPLES * 10 / GBT_KIT_RATE % 10);
    y += h + 10;
    int player = GBT_NONE;
    for (int i = 0; i < GBT_NUM_INSTR && player == GBT_NONE; i++) if (song.instr_name[i][0] && song.instr[i].kit == cur_kit) player = i;
    if (player == GBT_NONE) {
        ui_text(&ui, x, y + 3, "No instrument plays this kit.", C_DIM);
        if (ui_button(&ui, rect(x + 360, y, bw("make one"), h), "make one", 0)) {
            int i = 0;
            while (i < GBT_NUM_INSTR && (song.instr_name[i][0] || instr_used(i))) i++;
            if (i == GBT_NUM_INSTR) say("there are %d instruments already", GBT_NUM_INSTR);
            else {
                static GbtSong blank;
                edit_begin();
                gbt_song_init(&blank);
                song.instr[i] = blank.instr[0];
                song.instr[i].kit = (uint8_t)cur_kit;
                unique(song.instr_name[i], "drums", instr_named);
                song.instr_home[i] = GBT_WAV + 1;
                song.instr_note[i] = 0;
                cur_instr[GBT_WAV] = i;
                edit_change();
                edit_done();
            }
        }
    } else ui_textf(&ui, x, y + 3, C_DIM, "%s plays it on the wave channel, from C3 up", song.instr_name[player]);
    y += h + 10;
    int lines = 1;                                   /* of drum buttons, below: they need room */
    for (int d = 0, bx = 50; d < GBT_KIT_BUILTIN_COUNT; d++) {
        if (bx + bw(DRUM[d]) > r.w - 8) { bx = 50; lines++; }
        bx += bw(DRUM[d]) + 4;
    }
    int row = (r.y + r.h - y - 10 - lines * (h + 4) - 2 - h - 4) / GBT_KIT_SLOTS;
    if (row > h + 2) row = h + 2;
    if (row < 17) row = 17;
    int rh = row - 2;
    for (int sl = 0; sl < GBT_KIT_SLOTS; sl++) {
        int yy = y + sl * row;
        char note[8], what[200], label[220];
        note_text(GBT_KIT_NOTE(sl), note, sizeof note);
        if (!K->length[sl]) snprintf(what, sizeof what, "-");
        else {
            int d = 0;
            while (drums && d < GBT_KIT_BUILTIN_COUNT && !same_sample(K, sl, &drums->kits[0], d)) d++;
            int ms = K->length[sl] * 1000 / GBT_KIT_RATE;
            if (drums && d < GBT_KIT_BUILTIN_COUNT) snprintf(what, sizeof what, "%d ms, the built-in %s", ms, DRUM[d]);
            else if (K->say[sl][0]) snprintf(what, sizeof what, "%d ms, says \"%s\"", ms, K->say[sl]);
            else if (K->link[sl][0]) {
                const char *a = strrchr(K->link[sl], '/'), *b = strrchr(K->link[sl], '\\');
                if (b > a) a = b;
                snprintf(what, sizeof what, "%d ms, from %s", ms, a ? a + 1 : K->link[sl]);
            } else snprintf(what, sizeof what, "%d ms", ms);
        }
        snprintf(label, sizeof label, "%-4s %-3s  %s", note, K->name[sl], what);
        Rect line = rect(x, yy, r.w - 90, rh);
        int on = sl == cur_slot;
        ui_fill(&ui, line, on ? C_ON : ui_in(&ui, line) ? C_HOVER : C_BUTTON);
        ui_text(&ui, x + 6, yy + (rh - 16) / 2, label, on ? 0xffffff : K->length[sl] ? C_TEXT : C_DIM);
        if (ui_in(&ui, line) && ui.pressed && !ui.clicked_on) { cur_slot = sl; ui.clicked_on = 1; }
        if (K->length[sl] && ui_button(&ui, rect(x + r.w - 84, yy, 66, rh), "play", 0)) {
            if (player == GBT_NONE) say("make an instrument for this kit first");
            else preview_on(GBT_WAV, GBT_KIT_NOTE(sl), player);
        }
    }
    y += GBT_KIT_SLOTS * row + 10;
    char note[8];
    note_text(GBT_KIT_NOTE(cur_slot), note, sizeof note);
    ui_textf(&ui, x, y + 3, C_TEXT, "%s:", note);
    int bx = x + 50;
    for (int d = 0; d < GBT_KIT_BUILTIN_COUNT; d++) {
        int w = bw(DRUM[d]);
        if (bx + w > r.x + r.w) { bx = x + 50; y += h + 4; }
        if (ui_button(&ui, rect(bx, y, w, h), DRUM[d], 0) && drums) {
            edit_begin();
            if (gbt_kit_copy(&song, cur_kit, cur_slot, &drums->kits[0], d)) { say("kit %d is full", cur_kit); edit_cancel(); }
            else edit_change();
            edit_done();
            if (player != GBT_NONE) preview_on(GBT_WAV, GBT_KIT_NOTE(cur_slot), player);
        }
        bx += w + 4;
    }
    y += h + 6;
    bx = x + 50;
    int pw = r.w - 16 - 50 - bw("load .wav") - bw("say") - bw("name") - bw("remove") - 5 * 4;
    if (pw > 170) pw = 170;
    if (ui_button(&ui, rect(bx, y, bw("load .wav"), h), "load .wav", 0)) file_dialog(FOR_WAV, "wav", NULL);
    bx += bw("load .wav") + 4;
    if (ui_button(&ui, rect(bx, y, bw("say"), h), "say", 0)) start_say(K->say[cur_slot]);
    bx += bw("say") + 4;
    ui_slider(&ui, 23, rect(bx, y, pw, h), "pitch", &say_pitch, 60, 300, NULL);
    bx += pw + 4;
    if (ui_button(&ui, rect(bx, y, bw("name"), h), "name", 0)) start_entry(ENTRY_SLOT, K->name[cur_slot]);
    bx += bw("name") + 4;
    if (ui_button(&ui, rect(bx, y, bw("remove"), h), "remove", 0) && K->length[cur_slot]) {
        edit_begin();
        gbt_kit_remove(&song, cur_kit, cur_slot);
        edit_change();
        edit_done();
    }
}

static void page_tabs(int x, int y) {
    static const char *const PAGE[N_PAGES] = { "Notes", "Tables", "Grooves", "Synths", "Kits", "Song" };
    int h = ui.ch + 8, more = narrow ? 0 : 10;
    for (int k = 0; k < (narrow ? N_PAGES : PAGE_SONG); k++) {   /* Song: the sections, when there is no room beside */
        if (ui_button(&ui, rect(x, y, bw(PAGE[k]) + more, h), PAGE[k], page == k)) page = k;
        x += bw(PAGE[k]) + more + 4;
    }
}

static void section_tools(int x, int y) {
    const char *copy = narrow ? "copy" : "copy part", *paste = narrow ? "paste" : "paste part";
    int h = ui.ch + 8;
    x += ui_text_fit(&ui, x, y + 4, narrow ? 100 : 130, sec()->name, C_TEXT) + 20;
    if (ui_button(&ui, rect(x, y, bw(copy), h), copy, 0)) {
        clip_len = part_steps();
        memcpy(clip, sec()->step[cur_ch], sizeof clip);
        if (sec()->part[cur_ch] != GBT_PART_PLAY) clip_len = 0;
        say(clip_len ? "copied %s's %s" : "%s has nothing on %s", sec()->name, CH_NAME[cur_ch]);
    }
    x += bw(copy) + 4;
    if (ui_button(&ui, rect(x, y, bw(paste), h), paste, 0)) {
        if (!clip_len) { say("copy a part first"); return; }
        GbtSection *s = sec();
        edit_begin();
        make_playing();
        for (int i = 0; i < s->bars * STEPS; i++) s->step[cur_ch][i] = clip[i % clip_len];
        s->length[cur_ch] = (uint8_t)s->bars;
        edit_change(); edit_done();
    }
    x += bw(paste) + 4;
    if (ui_button(&ui, rect(x, y, bw("clear"), h), "clear", 0)) {
        GbtSection *s = sec();
        edit_begin();
        s->part[cur_ch] = GBT_PART_SILENT;
        s->length[cur_ch] = (uint8_t)s->bars;
        for (int i = 0; i < GBT_SECTION_STEPS; i++) { GbtStep r = { 0, GBT_NONE, 0, 0 }; s->step[cur_ch][i] = r; }
        edit_change(); edit_done();
    }
    x += bw("clear") + 4;
    int restart = sec()->part[cur_ch] == GBT_PART_RESTART;
    if (sec()->part[cur_ch] != GBT_PART_PLAY && ui_button(&ui, rect(x, y, bw("restart"), h), "restart", restart)) {
        edit_begin();
        sec()->part[cur_ch] = restart ? GBT_PART_SILENT : GBT_PART_RESTART;
        edit_change(); edit_done();
    }
}

static void entry_box(Rect area) {
    static const char *const ASK[] = { "", "Section name", "Instrument name", "Words to say (English, or phonemes)",
                                       "Sample name (3 letters)" };
    int h = ui.ch + 8, closed;
    Rect r = ui_dialog(&ui, area, 640, 140, ASK[entry], &closed);
    int y = r.y + r.h - h;
    ui_field(&ui, rect(r.x, r.y, r.w, h), entry_buf);
    ui_text(&ui, r.x, y + 4, "enter: ok  esc: cancel", C_DIM);
    if (ui_button(&ui, rect(r.x + r.w - 204, y, 100, h), "OK", 1)) finish_entry(1);
    else if (ui_button(&ui, rect(r.x + r.w - 100, y, 100, h), "Cancel", 0) || closed) finish_entry(0);
}

/* ---------------- the window's own title bar ---------------- */
static int own_bar;                               /* 0: the system draws it */
enum { BAR_BUTTON = 46 };
enum { BAR_NOTHING, BAR_MIN, BAR_MAX };
static int bar_did;                               /* done after the frame: the window's size changes */

static int bar_h(void) { return own_bar ? ui.ch + 10 : 0; }

static int maximized(void) { return (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) != 0; }

static void title_bar(void) {
    int h = bar_h(), x = W - 3 * BAR_BUTTON;
    char t[1100];
    if (!h) return;
    title_text(t, sizeof t);
    ui_fill(&ui, rect(0, 0, W, h), C_BG);
    ui_text_fit(&ui, 10, 6, x - 20, t, SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS ? C_TEXT : C_DIM);
    if (ui_icon(&ui, 91, rect(x, 0, BAR_BUTTON, h), ICON_MIN, C_HOVER)) bar_did = BAR_MIN;
    if (ui_icon(&ui, 92, rect(x + BAR_BUTTON, 0, BAR_BUTTON, h), maximized() ? ICON_RESTORE : ICON_MAX, C_HOVER)) bar_did = BAR_MAX;
    if (ui_icon(&ui, 93, rect(x + 2 * BAR_BUTTON, 0, BAR_BUTTON, h), ICON_CLOSE, C_CLOSE)) ask_then(THEN_QUIT);
}

/* what the system may do with the window at p: move it by the bar, resize it by its edges */
static SDL_HitTestResult hit_test(SDL_Window *w, const SDL_Point *p, void *data) {
    enum { EDGE = 5, CORNER = 12 };
    int ww, wh;
    (void)data;
    SDL_GetWindowSize(w, &ww, &wh);
    if (!(SDL_GetWindowFlags(w) & SDL_WINDOW_MAXIMIZED)) {
        int l = p->x < EDGE, r = p->x >= ww - EDGE, t = p->y < EDGE, b = p->y >= wh - EDGE;
        if (l || r || t || b) {
            int nl = p->x < CORNER, nr = p->x >= ww - CORNER, nt = p->y < CORNER, nb = p->y >= wh - CORNER;
            if (nt && nl) return SDL_HITTEST_RESIZE_TOPLEFT;
            if (nt && nr) return SDL_HITTEST_RESIZE_TOPRIGHT;
            if (nb && nl) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
            if (nb && nr) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
            return l ? SDL_HITTEST_RESIZE_LEFT : r ? SDL_HITTEST_RESIZE_RIGHT : t ? SDL_HITTEST_RESIZE_TOP : SDL_HITTEST_RESIZE_BOTTOM;
        }
    }
    if (p->y * ui.ratio < bar_h() * ui.zoom && p->x * ui.ratio < ww * ui.ratio - 3 * BAR_BUTTON * ui.zoom) return SDL_HITTEST_DRAGGABLE;
    return SDL_HITTEST_NORMAL;
}

/* the layout needs MIN_W x MIN_H; the text is never bigger than leaves it that */
enum { MIN_W = 890, MIN_H = 470 };              /* and the title bar */

/* how much bigger than a plain 96-dpi screen this one is: its pixels per
   point (a Mac's Retina), or Windows' scale setting (125%, 150%...) */
static float screen_scale(SDL_Window *w, float *ratio) {
    int ww, wh, ow, oh;
    float s = 1, dpi;
    SDL_GetWindowSize(w, &ww, &wh);
    SDL_GetRendererOutputSize(ui.r, &ow, &oh);
    *ratio = ww > 0 ? (float)ow / ww : 1;
#ifdef _WIN32
    if (!SDL_GetDisplayDPI(SDL_GetWindowDisplayIndex(w), &dpi, NULL, NULL) && dpi > 100) s = dpi / 96;
#else
    (void)dpi;
#endif
    return s * *ratio;
}

static void draw(void) {
    int ow, oh, bar = bar_h(), min_h = MIN_H + bar;
    SDL_GetRendererOutputSize(ui.r, &ow, &oh);
    float base = screen_scale(window, &ui.ratio), s = text_size / 100.0f * base, fit = (float)ow / MIN_W;
    if ((float)oh / min_h < fit) fit = (float)oh / min_h;
    biggest = (int)(fit / base * 100);
    if (s > fit) s = fit;
    ui.zoom = s;                                  /* the mouse is scaled back with it */
    W = (int)(ow / s + 0.5f);
    H = (int)(oh / s + 0.5f);
    ui.w = ui.right = W;
    narrow = W < ROOMY_W;
    low = H < ROOMY_H + bar;
    if (!narrow && page == PAGE_SONG) page = PAGE_NOTES;
    ui_fill(&ui, rect(0, 0, W, H), C_BG);
    title_bar();
    int modal = entry || dlg;                     /* a dialog has the mouse: the rest sees it nowhere */
    Ui mouse = ui;
    if (modal) {
        ui.mx = ui.my = -10000;
        ui.down = ui.rdown = ui.pressed = ui.rpressed = ui.released = ui.rreleased = 0;
        ui.wheel = ui.active = 0;
    }
    hint = NULL;
    int top = bar + ui.ch + 20;
    top_bar(bar);
    order_strip(top);
    int y = top + ui.ch + 26, side = narrow ? 0 : 200, right = narrow ? 310 : 330;
    if (!narrow) section_list(rect(0, y, side, H - y - ui.ch - 8));
    {
        static int down;                          /* how far it is scrolled */
        int list[GBT_NUM_INSTR], rows = instr_list(cur_ch, list);
        Rect view = rect(W - right, y, right, H - y - ui.ch - 8);
        int need = 32 + (cur_ch == GBT_WAV ? 380 : 300);
        if (view.h < need + 3 * (ui.ch + 10)) need += (rows > 3 ? rows : 3) * (ui.ch + 10); else need = 0;
        ui_fill(&ui, view, C_PANEL);
        Rect in = scroll_begin(view, need, 98, &down);
        instrument_panel(in);
        scroll_end();
    }
    int cx = side + 10, cw = W - side - right - 20, bottom = H - ui.ch - 14;
    page_tabs(cx, y + 6);
    y += ui.ch + 20;
    if (page == PAGE_NOTES) {
        int fxh = ui.ch + 12 + (low && !fx_open ? ui.ch + 6 : fx_height(cw - 16)) + 6;
        channel_tabs(cx, y + 2, cw);
        section_tools(cx, y + ui.ch + 18);
        y += 2 * ui.ch + 36;
        grid(rect(cx, y, cw, bottom - y - fxh - 6));
        Rect fr = rect(cx, bottom - fxh, cw, fxh);
        ui_clip(&ui, &fr);
        fx_strip(fr);
    } else {
        static int down[N_PAGES];
        Rect pr = scroll_begin(rect(cx, y, cw, bottom - y), page == PAGE_SONG ? 0 : 464, 97, &down[page]);
        if (page == PAGE_SONG) section_list(pr);
        else if (page == PAGE_TABLES) tables_page(pr);
        else if (page == PAGE_GROOVES) grooves_page(pr);
        else if (page == PAGE_SYNTHS) synths_page(pr);
        else kits_page(pr);
        scroll_end();
    }
    ui_clip(&ui, NULL);
    /* status line */
    ui_fill(&ui, rect(0, H - ui.ch - 8, W, ui.ch + 8), C_PANEL2);
    if (msg[0] && SDL_GetTicks() < msg_until) ui_text(&ui, 8, H - ui.ch - 3, msg, C_WARN);
    else if (hint) ui_text(&ui, 8, H - ui.ch - 3, hint, C_DIM);
    else ui_textf(&ui, 8, H - ui.ch - 3, C_DIM, "space play/stop   enter loop   1-4 channel   z..m try notes (octave %d, - +)   shift+drag choose   arrows move", octave);
    if (modal) {
        Rect area = rect(0, bar, W, H - bar);
        ui = mouse;
        if (entry) entry_box(area);
        else if (dlg == DLG_UNSAVED) unsaved_box(area);
        else if (dlg == DLG_FILE) file_answer(fd_draw(&ui, area));
    }
    if (own_bar && !maximized()) ui_box(&ui, rect(0, 0, W, H), C_LINE);   /* the window's edge */
}

/* ---------------- keys ---------------- */
static void key(const SDL_KeyboardEvent *k) {
    SDL_Keycode c = k->keysym.sym;
    int ctrl = (k->keysym.mod & (KMOD_CTRL | KMOD_GUI)) != 0, shift = (k->keysym.mod & KMOD_SHIFT) != 0;
    if (ctrl && (c == SDLK_PLUS || c == SDLK_EQUALS || c == SDLK_KP_PLUS)) { set_text_size(1); return; }
    if (ctrl && (c == SDLK_MINUS || c == SDLK_KP_MINUS)) { set_text_size(-1); return; }
    if (ctrl && (c == SDLK_0 || c == SDLK_KP_0 || k->keysym.scancode == SDL_SCANCODE_0)) { set_text_size(0); return; }
    if (entry) {
        if (c == SDLK_RETURN || c == SDLK_KP_ENTER) finish_entry(1);
        else if (c == SDLK_ESCAPE) finish_entry(0);
        else if (c == SDLK_BACKSPACE && entry_buf[0]) {
            size_t n = strlen(entry_buf);
            while (n > 0 && ((unsigned char)entry_buf[n - 1] & 0xC0) == 0x80) n--;   /* a whole UTF-8 character */
            entry_buf[n ? n - 1 : 0] = 0;
        }
        return;
    }
    if (dlg == DLG_FILE) { file_answer(fd_key(k)); return; }
    if (dlg == DLG_UNSAVED) {
        if (k->repeat) return;
        if (c == SDLK_RETURN || c == SDLK_KP_ENTER || c == SDLK_s) unsaved_answer(UNSAVED_SAVE);
        else if (c == SDLK_d) unsaved_answer(UNSAVED_LOSE);
        else if (c == SDLK_ESCAPE) unsaved_answer(UNSAVED_CANCEL);
        return;
    }
    if (drag) return;                              /* a note in the hand: first let it go */
    if (ctrl) {
        if (c == SDLK_z) undo_redo(shift);
        else if (c == SDLK_y) undo_redo(1);
        else if (c == SDLK_e) export_dialog();
        else if (c == SDLK_s && (shift || !path[0])) save_dialog();
        else if (c == SDLK_s) save_to(path);
        else if (c == SDLK_o) ask_then(THEN_OPEN);
        else if (c == SDLK_n) ask_then(THEN_NEW);
        else if (c == SDLK_q) ask_then(THEN_QUIT);
        else if (page != PAGE_NOTES) return;
        else if (c == SDLK_a) select_all();
        else if (c == SDLK_c) { int lo = copy_selected(); if (lo >= 0) say("copied %d notes", nnclip); }
        else if (c == SDLK_v) {
            int t0 = hover_step;
            if (t0 < 0) { t0 = first_step; for (int i = part_steps() - 1; i >= 0; i--) if (selected[i]) { t0 = i + 1; break; } }
            paste_at(t0);
        } else if (c == SDLK_d) duplicate();
        return;
    }
    if (c == SDLK_TAB) { page = (page + 1) % (narrow ? N_PAGES : PAGE_SONG); return; }
    int notes = page == PAGE_NOTES, chosen = notes && sel_count();
    if (chosen && (c == SDLK_LEFT || c == SDLK_RIGHT || c == SDLK_UP || c == SDLK_DOWN)) {
        int by = c == SDLK_LEFT || c == SDLK_DOWN ? -1 : 1;
        if (c == SDLK_LEFT || c == SDLK_RIGHT) nudge(by * (shift ? STEPS : 1), 0);
        else {
            nudge(0, cur_ch == GBT_NOI ? -by : by * (shift ? 12 : 1));
            const GbtStep *part = sec()->step[cur_ch];
            int i = 0, n = part_steps();
            while (i < n && !(selected[i] && part[i].note)) i++;
            trying_key = (int)c;
            if (i < n) preview(part[i].note, instr_at(part, i));    /* the first of them, as it is now */
            trying_key = 0;
        }
        return;
    }
    if (k->repeat) return;
    /* where the keys are, not what is on them: a piano on every keyboard */
    static const SDL_Scancode PIANO[] = { SDL_SCANCODE_Z, SDL_SCANCODE_S, SDL_SCANCODE_X, SDL_SCANCODE_D, SDL_SCANCODE_C, SDL_SCANCODE_V,
        SDL_SCANCODE_G, SDL_SCANCODE_B, SDL_SCANCODE_H, SDL_SCANCODE_N, SDL_SCANCODE_J, SDL_SCANCODE_M, SDL_SCANCODE_COMMA };
    int p = 0;
    while (p < 13 && PIANO[p] != k->keysym.scancode) p++;
    if (p < 13) {
        int in = cur_instr[cur_ch];
        trying_key = (int)c;
        preview(cur_ch == GBT_NOI && in != GBT_NONE ? instr_note(in) : 12 * (octave + 1) + p, in);
        trying_key = 0;
        return;
    }
    if (k->keysym.scancode >= SDL_SCANCODE_1 && k->keysym.scancode <= SDL_SCANCODE_4) {
        cur_ch = (int)(k->keysym.scancode - SDL_SCANCODE_1);
        page = PAGE_NOTES;
        return;
    }
    switch (c) {
    case SDLK_SPACE: if (st.playing) stop(); else play_song(); break;
    case SDLK_RETURN: case SDLK_KP_ENTER: if (st.playing && looping) stop(); else play_loop(); break;
    case SDLK_ESCAPE: if (chosen) memset(selected, 0, sizeof selected); else stop(); break;
    case SDLK_MINUS: case SDLK_KP_MINUS: if (octave > 1) octave--; break;
    case SDLK_EQUALS: case SDLK_PLUS: case SDLK_KP_PLUS: if (octave < 8) octave++; break;
    case SDLK_LEFT: first_step -= STEPS; break;
    case SDLK_RIGHT: first_step += STEPS; break;
    case SDLK_UP: top_note[cur_ch] += 12; break;
    case SDLK_DOWN: top_note[cur_ch] -= 12; break;
    case SDLK_PAGEUP: if (cur_sec > 0) cur_sec--; break;
    case SDLK_PAGEDOWN: if (cur_sec + 1 < arr.nsec) cur_sec++; break;
    case SDLK_DELETE: case SDLK_BACKSPACE:
        if (chosen) delete_selected();
        else if (notes) say("choose the notes to delete first (\"clear\" empties the whole part)");
        break;
    }
}

/* ---------------- --selftest SONG: editing without a window ---------------- */
static int16_t *render_now(int *frames) {
    int16_t *pcm = NULL;
    rebuild();
    *frames = gbt_render_song(&song, 22050, GB_MODEL_DMG, 1, 0xF, &pcm);
    return pcm;
}

static int sounds_as(const int16_t *a, int na) {
    int nb;
    int16_t *b = render_now(&nb);
    int same = na > 0 && na == nb && !memcmp(a, b, (size_t)na * 4);
    free(b);
    return same;
}

static int selftest(const char *file, const char *tmp) {
    int fails = 0, n0;
#define EXPECT(c, what) do { if (!(c)) { fprintf(stderr, "studio selftest: %s\n", what); fails++; } } while (0)
    gbt_arr_init(&arr);
    if (open_file(file)) { fprintf(stderr, "%s\n", msg); return 1; }
    int16_t *orig = render_now(&n0);
    static GbtStep before[GBT_SECTION_STEPS];

    cur_ch = GBT_PU1;
    memcpy(before, sec()->step[cur_ch], sizeof before);
    select_all();
    int count = sel_count();
    EXPECT(count > 4, "choosing all the notes");
    nudge(0, 12);
    int up = 1;
    for (int i = 0; i < part_steps(); i++) if (before[i].note && sec()->step[cur_ch][i].note != before[i].note + 12) up = 0;
    EXPECT(up && sel_count() == count, "an octave up, still chosen");
    undo_redo(0);
    EXPECT(!memcmp(before, sec()->step[cur_ch], sizeof before) && sounds_as(orig, n0), "undo");
    select_all();
    nudge(1, 0);
    nudge(-1, 0);
    EXPECT(sounds_as(orig, n0), "a step on and back");
    select_all();
    EXPECT(copy_selected() >= 0 && nnclip == count, "copy");
    delete_selected();
    EXPECT(sel_count() == 0 && sec()->part[cur_ch] == GBT_PART_SILENT, "deleting them all leaves the channel silent");
    paste_at(0);
    EXPECT(sel_count() == count && sounds_as(orig, n0), "paste puts them back");
    undo_redo(0);
    undo_redo(0);
    EXPECT(sounds_as(orig, n0), "undo twice");
    undo_redo(1);
    EXPECT(sec()->part[cur_ch] == GBT_PART_SILENT, "redo");
    undo_redo(0);

    {                                                  /* the note before keeps its length */
        GbtStep *part = sec()->step[cur_ch];
        int n = part_steps(), a = -1, b = -1;
        for (int i = 0; i < n && b < 0; i++) if (part[i].note) { if (a < 0) a = i; else b = i; }
        int end = note_end(part, n, a), len = note_end(part, n, b) - b;
        memset(selected, 0, sizeof selected);
        selected[b] = 1;
        delete_selected();
        EXPECT(!part[b].note && note_end(part, n, a) == end, "deleting a note leaves the one before as long");
        undo_redo(0);
        memset(selected, 0, sizeof selected);
        selected[b] = 1;
        nudge(1, 0);
        EXPECT(part[b + 1].note && note_end(part, n, a) == end, "moving it, too");
        nudge(-1, 0);
        EXPECT(part[b].note && note_end(part, n, a) == end && note_end(part, n, b) - b <= len, "and back");
        undo_redo(0);
        undo_redo(0);
        EXPECT(sounds_as(orig, n0), "undo those");
    }

    cur_ch = GBT_NOI;                                  /* drums: the first hit a row down, and back */
    select_all();
    for (int i = 0, first = 1; i < part_steps(); i++) if (selected[i] && sec()->step[cur_ch][i].note) { selected[i] = (uint8_t)first; first = 0; }
    EXPECT(sel_count() == 1, "one drum hit");
    nudge(0, 1);
    EXPECT(!sounds_as(orig, n0), "a drum hit on another row sounds different");
    nudge(0, -1);
    EXPECT(sounds_as(orig, n0), "and back");
    undo_redo(0);
    undo_redo(0);
    EXPECT(sounds_as(orig, n0), "undo, drums");

    {                                                  /* bars: shorter and back, in one drag */
        int bars = sec()->bars, undos = nundo;
        section_bars(1);
        EXPECT(sec()->bars == 1 && !sounds_as(orig, n0), "one bar");
        section_bars(bars);
        edit_done();
        EXPECT(sounds_as(orig, n0) && nundo == undos + 1, "and back loses nothing, as one undo");
        undo_redo(0);
    }
    {                                                  /* undone back to the saved song: nothing to save */
        saved = state;
        dirty = 0;
        cur_ch = GBT_PU1;
        select_all();
        nudge(0, 1);
        nudge(0, 1);
        EXPECT(dirty, "an edit has to be saved");
        undo_redo(0);
        EXPECT(dirty, "half undone, too");
        undo_redo(0);
        EXPECT(!dirty, "all undone: as saved");
        undo_redo(1);
        EXPECT(dirty, "redone: not");
        saved = state;
        undo_redo(0);
        EXPECT(dirty, "undone past the saved one");
    }
    {                                                  /* an instrument made, then undone */
        cur_ch = GBT_PU1;
        instr_new();
        int made = cur_instr[cur_ch];
        undo_redo(0);
        check_instruments();
        EXPECT(cur_instr[cur_ch] != made && song.instr_name[cur_instr[cur_ch]][0], "an undone instrument isn't chosen any more");
    }
    {                                                  /* a sound that can't be loaded */
        cur_kit = 3;
        cur_slot = 0;
        start_say("hello @160");
        EXPECT(!strcmp(entry_buf, "hello") && say_pitch == 160, "the pitch of said words");
        finish_entry(1);
        int len = song.kits[3].length[0], undos = nundo;
        EXPECT(len > 0 && !strcmp(song.kits[3].say[0], "hello @160"), "words said");
        load_wav("no such file.wav");
        EXPECT(song.kits[3].length[0] == len && nundo == undos && !editing, "a missing .wav changes nothing");
        undo_redo(0);
        say_pitch = 110;
        cur_kit = 0;
    }
    {                                                  /* the text size from the keys */
        SDL_KeyboardEvent k;
        SDL_zero(k);
        biggest = 300;
        k.keysym.mod = KMOD_LCTRL;
        k.keysym.sym = SDLK_PLUS;
        key(&k);
        EXPECT(text_size == 110, "ctrl and +: bigger text");
        k.keysym.sym = SDLK_KP_MINUS;
        key(&k);
        key(&k);
        EXPECT(text_size == 90, "ctrl and -: smaller");
        k.keysym.sym = SDLK_0;
        key(&k);
        EXPECT(text_size == 100, "ctrl+0: as it was");
        biggest = 105;
        k.keysym.sym = SDLK_EQUALS;
        key(&k);
        EXPECT(text_size == 100, "no bigger than the window has room for");
    }
    {                                                  /* an export of each kind */
        static const char *const EXT[] = { "wav", "gb", "gbs", "vgm" };
        for (int i = 0; i < 4; i++) {
            char p[1100];
            snprintf(p, sizeof p, "%s.%s", tmp, EXT[i]);
            export_to(p);
            FILE *e = fopen(p, "rb");
            long size = 0;
            if (e) { fseek(e, 0, SEEK_END); size = ftell(e); fclose(e); }
            EXPECT(size > 100, EXT[i]);
            remove(p);
        }
    }
    {                                                  /* saved through a file beside it, which doesn't stay */
        char t[1100];
        snprintf(t, sizeof t, "%s.tmp", tmp);
        int ok = !save_to(tmp) && !save_to(tmp);
        FILE *e = fopen(t, "rb");
        EXPECT(ok && !e, "saving twice leaves no .tmp");
        if (e) fclose(e);
    }
    {                                                  /* delete with nothing chosen */
        SDL_KeyboardEvent k;
        SDL_zero(k);
        k.keysym.sym = SDLK_DELETE;
        memset(selected, 0, sizeof selected);
        key(&k);
        EXPECT(sounds_as(orig, n0), "delete, nothing chosen: nothing deleted");
    }

    cur_ch = GBT_PU2;                                  /* an effect on the chosen notes */
    select_all();
    {
        GbtStep *part = sec()->step[cur_ch];
        edit_begin();
        for (int i = 0; i < part_steps(); i++) if (selected[i] && part[i].note) { part[i].cmd = 'V'; part[i].param = 0x42; }
        edit_change();
        edit_done();
        EXPECT(!sounds_as(orig, n0), "vibrato changes the sound");
        undo_redo(0);
    }

    /* a synth: the bass's filter opens instead, saved and read back */
    {
        GbtSynth y = song.synths[1];
        uint8_t wave15[16];
        memcpy(wave15, song.waves[31], 16);
        y.cutoff_end = 0xF0;
        y.resonance = 12;
        synth_set(1, &y);
        edit_done();
        EXPECT(memcmp(wave15, song.waves[31], 16) != 0 && !sounds_as(orig, n0), "a synth's waves change, and the sound");
    }

    /* kits: a built-in drum in a slot, saved and read back */
    GbtSong *drums = malloc(sizeof *drums);
    gbt_song_init(drums);
    gbt_kit_builtin(drums, 0);
    edit_begin();
    EXPECT(gbt_kit_copy(&song, 2, 4, &drums->kits[0], GBT_KIT_CLAP) == 0, "a clap into kit 2");
    edit_change();
    edit_done();
    free(drums);
    EXPECT(save_to(tmp) == 0, "saving");
    GbtSong *back = malloc(sizeof *back);
    char err[200];
    EXPECT(back && !gbt_song_load(back, tmp, err, sizeof err) && back->kits[2].length[4] == song.kits[2].length[4]
           && !memcmp(back->kits[2].name[4], "CLP", 3), "the clap read back");
    EXPECT(back && back->synths[1].cutoff_end == 0xF0 && back->synths[1].resonance == 12
           && !memcmp(back->waves[16], song.waves[16], 16 * 16), "the synth read back");
    FILE *f = fopen(tmp, "rb");
    char text[1 << 16] = "";
    if (f) { size_t got = fread(text, 1, sizeof text - 1, f); text[got] = 0; fclose(f); }
    EXPECT(strstr(text, "builtin clap") != NULL, "written as builtin clap");
    EXPECT(strstr(text, "cutoff 208 to 240") && strstr(text, "resonance 12") && !strstr(text, "\nwave 1"),
           "written as a synth line, not as waves");
    undo_redo(0);
    undo_redo(0);
    EXPECT(sounds_as(orig, n0), "undo the kit and the synth");
    free(back);
    free(orig);

    /* the dialogs, by their keys */
    {
        SDL_KeyboardEvent k;
        memset(&k, 0, sizeof k);
#define KEY(c) (k.keysym.sym = (c), key(&k))
        dirty = 1;
        ask_then(THEN_NEW);
        EXPECT(dlg == DLG_UNSAVED, "asks about unsaved changes");
        KEY(SDLK_ESCAPE);
        EXPECT(!dlg && dirty && path[0], "cancel keeps the song");
        save_dialog();                                 /* the same name: it is there already */
        KEY(SDLK_RETURN);
        EXPECT(dlg == DLG_FILE && dirty, "asks before replacing a file");
        KEY(SDLK_ESCAPE);
        EXPECT(dlg == DLG_FILE && dirty, "and can go back");
        KEY(SDLK_BACKSPACE);
        fd_text("8");
        KEY(SDLK_RETURN);
        KEY(SDLK_r);
        EXPECT(!dlg && !dirty, "replaced");
        dirty = 1;
        ask_then(THEN_NEW);
        KEY(SDLK_d);
        EXPECT(!dlg && !dirty && !path[0], "a new song, without saving");
        ask_then(THEN_OPEN);
        EXPECT(dlg == DLG_FILE, "nothing to save: right to the file dialog");
        fd_text("no such song");
        KEY(SDLK_RETURN);
        EXPECT(dlg == DLG_FILE, "a file that isn't there");
        for (const char *p = "no such song"; *p; p++) KEY(SDLK_BACKSPACE);
        fd_text(tmp);
        KEY(SDLK_RETURN);
        EXPECT(!dlg && path[0], "opens a typed name");
#undef KEY
    }
    remove(tmp);
    printf("studio selftest: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
#undef EXPECT
}

/* the window no bigger than the screen's free area (less the taskbar), with
 * its title bar on the screen; roomy: with some of the screen left around it,
 * if the layout still fits */
static void fit_screen(SDL_Window *win, int roomy, float big) {
    int d = SDL_GetWindowDisplayIndex(win);
    SDL_Rect u;
    if (d < 0 || SDL_GetDisplayUsableBounds(d, &u)) return;
    int top = 0, left = 0, bottom = 0, right = 0;
    if (!own_bar && (SDL_GetWindowBordersSize(win, &top, &left, &bottom, &right) || top <= 0)) { top = 31; left = right = bottom = 8; }
    int w, h;
    SDL_GetWindowSize(win, &w, &h);
    int fw = u.w - left - right, fh = u.h - top - bottom;
    if (roomy) {
        int rw = u.w * 85 / 100, rh = u.h * 85 / 100, min_w = (int)(ROOMY_W * big), min_h = (int)((ROOMY_H + bar_h()) * big);
        if (w > rw) w = rw > min_w ? rw : min_w;
        if (h > rh) h = rh > min_h ? rh : min_h;
        SDL_SetWindowSize(win, w, h);
        SDL_SetWindowPosition(win, u.x + left + (fw - w) / 2, u.y + top + (fh - h) / 2);
    }
    if (w <= fw && h <= fh) return;
    if (w > fw) w = fw;
    if (h > fh) h = fh;
    SDL_SetWindowSize(win, w, h);
    SDL_SetWindowPosition(win, u.x + left + (fw - w) / 2, u.y + top + (fh - h) / 2);
}

/* the notes in view: scroll the piano roll to them */
static void find_notes(void) {
    for (int ch = 0; ch < GBT_NOI; ch++) {
        int hi = 0;
        for (int k = 0; k < arr.nsec; k++)
            for (int i = 0; i < GBT_SECTION_STEPS; i++)
                if (arr.sec[k].part[ch] == GBT_PART_PLAY && arr.sec[k].step[ch][i].note > hi) hi = arr.sec[k].step[ch][i].note;
        top_note[ch] = hi ? hi + 4 : ch == GBT_WAV ? 72 : 84;
    }
}

/* draw everything, and take this frame's clicks */
static int drawing;
static void frame(void) {
    if (drawing) return;
    drawing = 1;
    if (audio_ok) s8a_status(&st);
    if (cur_sec >= arr.nsec) cur_sec = 0;
    if (slot >= arr.norder) slot = arr.norder ? arr.norder - 1 : 0;
    check_instruments();
    if (looping && loop_sec != cur_sec) rebuild();   /* another section chosen: loop that one */
    draw();
    title(window);
    SDL_RenderPresent(ui.r);
    ui_end_frame(&ui);
    drawing = 0;
}

/* Windows keeps the program waiting while a window is resized: draw it at each new size */
static int SDLCALL on_resize(void *data, SDL_Event *e) {
    (void)data;
    if (e->type == SDL_WINDOWEVENT && e->window.event == SDL_WINDOWEVENT_SIZE_CHANGED) frame();
    return 0;
}

int main(int argc, char **argv) {
    const char *file = NULL, *shot = NULL, *resave = NULL;   /* for tests: --shot FILE.bmp draws once,
                                                         saves the picture and quits; --resave
                                                         FILE.s8 opens the song, saves it there, quits */
    int shot_ch = 0, shot_text = 0;
    const char *shot_dlg = NULL;                         /* --dialog open, save, unsaved or name: show it */
    int win_w = 1360, win_h = 820, sized = 0;                       /* --size WxH: the window's size (then fitted to the screen) */
    const char *shot_sel = NULL, *self = NULL;           /* --selftest TMP.s8 SONG: edit SONG, check, quit */                         /* --select all: choose every note */
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            printf("usage: studio [song.s8]\n");
            return 0;
        }
        if (!strcmp(argv[i], "--shot") && i + 1 < argc) { shot = argv[++i]; continue; }
        if (!strcmp(argv[i], "--resave") && i + 1 < argc) { resave = argv[++i]; continue; }
        if (!strcmp(argv[i], "--selftest") && i + 1 < argc) { self = argv[++i]; continue; }
        if (!strcmp(argv[i], "--channel") && i + 1 < argc) { shot_ch = atoi(argv[++i]) - 1; continue; }
        if (!strcmp(argv[i], "--page") && i + 1 < argc) { page = atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "--text") && i + 1 < argc) { shot_text = atoi(argv[++i]); continue; }   /* percent */
        if (!strcmp(argv[i], "--size") && i + 1 < argc && sscanf(argv[++i], "%dx%d", &win_w, &win_h) == 2) { sized = 1; continue; }
        if (!strcmp(argv[i], "--dialog") && i + 1 < argc) { shot_dlg = argv[++i]; continue; }
        if (!strcmp(argv[i], "--select") && i + 1 < argc) { shot_sel = argv[++i]; continue; }
        file = argv[i];
    }
    SDL_SetMainReady();
    if (self && file) return selftest(file, self);
    if (resave) {                                 /* no window, no sound */
        gbt_arr_init(&arr);
        if (!file || open_file(file)) { fprintf(stderr, "%s\n", msg); return 1; }
        int r = save_to(resave);
        fprintf(stderr, "%s\n", msg);
        return r ? 1 : 0;
    }
    if (SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    SDL_SetHint("SDL_WINDOWS_DPI_AWARENESS", "permonitorv2");   /* sharp on a scaled screen: the studio scales itself */
    SDL_SetHint("SDL_BORDERLESS_RESIZABLE_STYLE", "1");   /* Windows: snapping and resizing without its title bar */
    SDL_Window *win = SDL_CreateWindow("s8 studio", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, win_w, win_h,
                                       SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_HIDDEN);
    /* our own title bar, if the system lets us say where it is; else the system's */
    own_bar = win && !SDL_SetWindowHitTest(win, hit_test, NULL);
    if (own_bar) { SDL_SetWindowBordered(win, SDL_FALSE); os_own_frame(win); }
    window = win;

    SDL_Renderer *ren = win ? SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC) : NULL;
    if (!ren && win) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren || ui_init(&ui, ren, 2)) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    if (shot_text >= 75 && shot_text <= 300) text_size = shot_text;   /* and leave the kept one alone */
    else if (!shot) load_text_size();
    {
        float ratio, big = screen_scale(win, &ratio) / ratio;   /* Windows' scale: sizes in pixels */
        if (big > 1) SDL_SetWindowSize(win, (int)(win_w * big), (int)(win_h * big));
        fit_screen(win, !sized, big);
        SDL_SetWindowMinimumSize(win, (int)(640 * big), (int)(400 * big));
    }
    SDL_ShowWindow(win);
    SDL_StopTextInput();
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);

    gbt_arr_init(&arr);
    gbt_song_init(&song);
    heard = song;
    const char *device = NULL;
    audio_ok = s8a_start(&heard, RATE, &device) == 0;
    if (!audio_ok) say("no sound: could not open an audio device");
    if (!file || open_file(file)) {
        char keep[256];
        snprintf(keep, sizeof keep, "%s", msg);
        open_text(STARTER);
        if (file) say("%s", keep);
    }
    find_notes();
    if (shot_ch >= 0 && shot_ch < GBT_CHANNELS) cur_ch = shot_ch;
    if (page < 0 || page >= N_PAGES) page = 0;
    if (shot_sel) select_all();
    if (shot_dlg && !strcmp(shot_dlg, "unsaved")) { dirty = 1; ask_then(THEN_QUIT); }
    else if (shot_dlg && !strcmp(shot_dlg, "save")) save_dialog();
    else if (shot_dlg && !strcmp(shot_dlg, "name")) start_entry(ENTRY_SECTION, sec()->name);
    else if (shot_dlg) ask_then(THEN_OPEN);

    SDL_AddEventWatch(on_resize, NULL);
    int frames = 0;
    while (!quit) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_MOUSEWHEEL && (SDL_GetModState() & (KMOD_CTRL | KMOD_GUI))) {
                if (e.wheel.y) set_text_size(e.wheel.y > 0 ? 1 : -1);
                continue;
            }
            ui_event(&ui, &e);
            if (e.type == SDL_QUIT) ask_then(THEN_QUIT);
            else if (e.type == SDL_KEYDOWN) key(&e.key);
            else if (e.type == SDL_KEYUP && held_by == (int)e.key.keysym.sym) hold_end(0);
            else if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) hold_end(0);
            else if (e.type == SDL_TEXTINPUT && entry) {
                size_t n = strlen(entry_buf);
                strncat(entry_buf, e.text.text, sizeof entry_buf - n - 1);
            } else if (e.type == SDL_TEXTINPUT && dlg == DLG_FILE) fd_text(e.text.text);
            else if (e.type == SDL_DROPFILE) {
                os_typed(e.drop.file, dropped, sizeof dropped);   /* as fopen() wants it */
                ask_then(THEN_DROP);
                SDL_free(e.drop.file);
            }
        }
        if (held_by == HOLD_MOUSE && !ui.down) hold_end(0);
        if (editing && !ui.down && !ui.rdown && !drag) edit_done();   /* a click or a drag is one undo */
        if (shot && ++frames == 3) {
            draw();
            int ow, oh;
            SDL_GetRendererOutputSize(ren, &ow, &oh);
            SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_ARGB8888);
            if (s && !SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ARGB8888, s->pixels, s->pitch)) SDL_SaveBMP(s, shot);
            SDL_FreeSurface(s);
            quit = 1;
        }
        frame();
        int did = bar_did;
        bar_did = BAR_NOTHING;
        if (did == BAR_MIN) SDL_MinimizeWindow(win);
        else if (did == BAR_MAX && maximized()) SDL_RestoreWindow(win);
        else if (did == BAR_MAX) SDL_MaximizeWindow(win);
        if (!audio_ok) SDL_Delay(1);
    }
    SDL_DelEventWatch(on_resize, NULL);
    if (audio_ok) s8a_close();
    undo_clear();
    gbt_arr_free(&arr);
    ui_free(&ui);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
