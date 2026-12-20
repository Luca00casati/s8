/* studio.c - s8's song studio: a window for writing songs.
 *
 *   ./studio [song.s8]
 *
 * The song is a list of sections (a verse, a chorus...), each a few bars of
 * notes on the four Game Boy channels, and the order they play in. Notes go
 * on a piano roll (drums on a grid); instruments are set with sliders. It
 * saves song files of format 2 (docs/FORMAT.md). Songs it can't show as
 * sections open in ./editor.
 *
 * Mouse: left click puts a note (drag right: how long it lasts), right click
 * takes it away; wheel scrolls (with shift: along the bars).
 * Keys:  space play the song (from the chosen place) / stop
 *        enter loop the section        1-4 channel
 *        z s x d c v g b h n j m ,  try the instrument; - = octave
 *        ctrl+z undo, ctrl+y redo, ctrl+s save, ctrl+shift+s save as,
 *        ctrl+n new song, delete clear the channel in this section
 * Drop a .s8 file on the window to open it.
 */
#define _DEFAULT_SOURCE
#include "studio.h"
#include "s8audio.h"
#include "gbtsong.h"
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
    "instrument lead pulse1 volume 11 fade 3\n"
    "instrument harmony pulse2 volume 7 fade 2 duty 25%\n"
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
static int dirty;
static int cur_sec, cur_ch, slot;                /* slot: the chosen place in the order */
static int cur_instr[GBT_CHANNELS];
static int top_note[GBT_CHANNELS] = { 84, 84, 72, 0 }, first_step;
static int looping, octave = 5, muted[GBT_CHANNELS];
static int audio_ok;
static char msg[256];
static Uint32 msg_until;
static S8Status st;

typedef struct { GbtArrangement arr; GbtSong *song; int cur_sec, slot; } Snap;
static Snap undo[UNDO_MAX], redo_[UNDO_MAX];
static int nundo, nredo;
static int editing, edit_changed;                /* inside a drag that edits */

/* text entry (rename, save as) */
enum { ENTRY_NONE, ENTRY_SECTION, ENTRY_INSTR, ENTRY_SAVE };
static int entry;
static char entry_buf[256];

/* clipboard: one part */
static GbtStep clip[GBT_SECTION_STEPS];
static int clip_len;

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
static int rebuild(void) {
    char err[160];
    if (gbt_arr_to_song(&arr, &song, err, sizeof err)) { say("%s", err); return -1; }
    heard = song;
    if (looping) {                               /* only this section, round and round */
        GbtArrangement one = arr;
        one.order[0] = (int16_t)cur_sec;
        one.norder = 1;
        gbt_arr_to_song(&one, &heard, err, sizeof err);
    }
    if (audio_ok) s8a_sync();
    return 0;
}

/* ---------------- undo ---------------- */
static void snap_free(Snap *s) { gbt_arr_free(&s->arr); free(s->song); s->song = NULL; }

static int snap_take(Snap *s) {
    gbt_arr_init(&s->arr);
    s->song = malloc(sizeof *s->song);
    if (!s->song || gbt_arr_copy(&s->arr, &arr)) { snap_free(s); return -1; }
    *s->song = song;
    s->cur_sec = cur_sec; s->slot = slot;
    return 0;
}

static void snap_put(Snap *s) {
    gbt_arr_copy(&arr, &s->arr);
    song = *s->song;
    cur_sec = s->cur_sec < arr.nsec ? s->cur_sec : 0;
    slot = s->slot;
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
    if (snap_take(&now)) return;
    push(to, nt, &now);
    Snap *s = &from[--*nf];
    snap_put(s);
    snap_free(s);
    dirty = 1;
    rebuild();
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
    snprintf(out, GBT_NAME_LEN, "%s", base);
    for (int i = 2; taken(out) >= 0; i++) snprintf(out, GBT_NAME_LEN, "%.12s%d", base, i);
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
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        if (s->part[ch] != GBT_PART_PLAY) { s->length[ch] = (uint8_t)bars; continue; }
        int len = s->length[ch];
        if (len == s->bars && bars > len)           /* longer: the part plays again */
            for (int i = len * STEPS; i < bars * STEPS; i++) s->step[ch][i] = s->step[ch][i % (len * STEPS)];
        if (len == s->bars || len > bars) s->length[ch] = (uint8_t)bars;
    }
    s->bars = bars;
    edit_change();
    edit_done();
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

static void preview(int note, int instr) {
    if (audio_ok && instr != GBT_NONE) s8a_preview(cur_ch, note, instr);
}

/* ---------------- loading and saving ---------------- */
static void folder_of(const char *p, char *dir, size_t size) {
    snprintf(dir, size, "%s", p);
    char *a = strrchr(dir, '/'), *b = strrchr(dir, '\\');
    if (b > a) a = b;
    if (a) a[1] = 0; else dir[0] = 0;
}

static void title(SDL_Window *w) {
    char t[1100];
    const char *name = path[0] ? path : "new song";
    const char *a = strrchr(name, '/'), *b = strrchr(name, '\\');
    if (b > a) a = b;
    snprintf(t, sizeof t, "%s%s - s8 studio", a ? a + 1 : name, dirty ? " *" : "");
    SDL_SetWindowTitle(w, t);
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
        say("this song can't be shown as sections: open it in ./editor");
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
    dirty = 0;
    say("saved %s", p);
    return 0;
}

static void start_entry(int what, const char *text) {
    entry = what;
    snprintf(entry_buf, sizeof entry_buf, "%s", text);
    SDL_StartTextInput();
}

static void finish_entry(int ok) {
    int what = entry;
    entry = ENTRY_NONE;
    SDL_StopTextInput();
    if (!ok) return;
    if (what == ENTRY_SAVE) {
        if (!entry_buf[0]) return;
        size_t n = strlen(entry_buf);
        if (n < 3 || SDL_strcasecmp(entry_buf + n - 3, ".s8")) strncat(entry_buf, ".s8", sizeof entry_buf - n - 1);
        save_to(entry_buf);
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

/* unsaved changes: 1 to go on, 0 to stay */
static int may_discard(SDL_Window *w) {
    if (!dirty) return 1;
    const SDL_MessageBoxButtonData buttons[] = {
        { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Save" },
        { 0, 2, "Don't save" },
        { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel" },
    };
    SDL_MessageBoxData box = { SDL_MESSAGEBOX_WARNING, w, "s8 studio", "The song has changes that aren't saved.", 3, buttons, NULL };
    int which = 0;
    if (SDL_ShowMessageBox(&box, &which) < 0) return 1;
    if (which == 1) {
        if (path[0]) return save_to(path) == 0;
        start_entry(ENTRY_SAVE, "song.s8");
        return 0;
    }
    return which == 2;
}

/* ---------------- playing ---------------- */
static void play_song(void) {
    looping = 0;
    rebuild();
    int r = slot;
    while (r < arr.norder && arr.order[r] < 0) r++;
    if (r >= arr.norder) r = 0;
    if (audio_ok) s8a_play(r);
}

static void play_loop(void) {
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
static Ui ui;
static int W, H;

/* grid drag */
enum { DRAG_NONE, DRAG_LENGTH, DRAG_ERASE, DRAG_PAINT, DRAG_UNPAINT };
static int drag, drag_step, drag_note, drag_instr, drag_step_was;

static int bw(const char *label) { return ui_text_w(&ui, label) + 20; }

static void top_bar(SDL_Window *w) {
    int y = 6, h = ui.ch + 8, x = 8;
    ui_fill(&ui, rect(0, 0, W, h + 12), C_PANEL);
    if (ui_button(&ui, rect(x, y, bw("New"), h), "New", 0) && may_discard(w)) { open_text(STARTER); say("a new song"); }
    x += bw("New") + 4;
    if (ui_button(&ui, rect(x, y, bw("Save"), h), "Save", 0)) { if (path[0]) save_to(path); else start_entry(ENTRY_SAVE, "song.s8"); }
    x += bw("Save") + 4;
    if (ui_button(&ui, rect(x, y, bw("Save as"), h), "Save as", 0)) start_entry(ENTRY_SAVE, path[0] ? path : "song.s8");
    x += bw("Save as") + 20;
    int playing_song = st.playing && !looping, playing_loop = st.playing && looping;
    if (ui_button(&ui, rect(x, y, bw("Stop"), h), playing_song ? "Stop" : "Play", playing_song)) { if (playing_song) stop(); else play_song(); }
    x += bw("Stop") + 4;
    if (ui_button(&ui, rect(x, y, bw("Loop section"), h), playing_loop ? "Stop loop" : "Loop section", playing_loop)) { if (playing_loop) stop(); else play_loop(); }
    x += bw("Loop section") + 20;
    int tempo = song.tempo;
    if (ui_slider(&ui, 1, rect(x, y, 180, h), "Tempo", &tempo, 40, 300, NULL)) {
        edit_begin();
        song.tempo = tempo;
        edit_change();
        if (audio_ok) s8a_tempo(tempo);
    }
    x += 196;
    if (ui_button(&ui, rect(x, y, bw("Undo"), h), "Undo", 0)) undo_redo(0);
    x += bw("Undo") + 4;
    if (ui_button(&ui, rect(x, y, bw("Redo"), h), "Redo", 0)) undo_redo(1);
    x += bw("Redo") + 16;
    ui_text(&ui, x, y + 4, audio_ok ? "" : "no sound device", C_WARN);
}

static void order_strip(int y0) {
    int h = ui.ch + 10, x = 8, at, step, playing = playing_at(&step);
    ui_fill(&ui, rect(0, y0, W, h + 16), C_BG);
    ui_text(&ui, x, y0 + 8 + 5, "Song", C_DIM);
    x += 60;
    for (int i = 0; i < arr.norder; i++) {
        int o = arr.order[i];
        const char *label = o < 0 ? "|" : arr.sec[o].name;
        int bw = o < 0 ? 18 : ui_text_w(&ui, label) + 16;
        Rect r = rect(x, y0 + 8, bw, h);
        if (x + bw > W - 330) { ui_text(&ui, x, y0 + 13, "...", C_DIM); break; }
        if (ui_button(&ui, r, label, i == slot)) { slot = i; if (o >= 0) cur_sec = o; }
        if (o == cur_sec && i != slot) ui_box(&ui, r, C_ACCENT);
        if (i == playing) ui_fill(&ui, rect(r.x, r.y + r.h - 3, r.w, 3), C_WARN);
        x += bw + 4;
    }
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
    for (int i = 0; i < arr.nsec && y + h < r.y + r.h - 4 * (h + 4); i++, y += h + 2)
        if (ui_button(&ui, rect(r.x + 8, y, r.w - 16, h), arr.sec[i].name, i == cur_sec)) { cur_sec = i; first_step = 0; if (looping) rebuild(); }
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
    for (int k = 0; k < n && y + h < r.y + r.h / 2; k++, y += h + 2) {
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
    if (home == GBT_WAV && in->kit != GBT_NONE) {
        ui_text(&ui, x, y, "a drum kit: notes from C3 play", C_DIM); y += ui.ch + 2;
        ui_text(&ui, x, y, "its samples", C_DIM);
        return;
    }
    if (home == GBT_WAV) {
        static const char *const VOL[3] = { "100%", "50%", "25%" };
        ui_text(&ui, x, y + 5, "Volume", C_TEXT);
        for (int v = 1; v <= 3; v++)
            if (ui_button(&ui, rect(x + 90 + (v - 1) * 64, y, 60, h), VOL[v - 1], in->volume == v)) { edit_begin(); in->volume = (uint8_t)v; }
        y += h + 8;
        if (in->wave_frames > 1) { ui_text(&ui, x, y, "wave synth: change it in the file", C_DIM); y += ui.ch + 8; }
        else {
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
    if (ui.released && ui.active >= 10 && ui.active <= 13)   /* a slider let go: hear it */
        preview(home == GBT_NOI ? instr_note(i) : 12 * octave + 12, i);
}

static void channel_tabs(int x, int y, int w) {
    int h = ui.ch + 10, tw = (w - 3 * 6) / 4;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        Rect r = rect(x + ch * (tw + 6), y, tw - 34, h);
        const char *what = sec()->part[ch] == GBT_PART_RESTART ? " (restarts)" : sec()->part[ch] == GBT_PART_SILENT ? " -" : "";
        char label[40];
        snprintf(label, sizeof label, "%d %s%s", ch + 1, CH_NAME[ch], what);
        if (ui_button(&ui, r, label, ch == cur_ch)) cur_ch = ch;
        if (st.ch[ch].sounding && !muted[ch]) ui_fill(&ui, rect(r.x, r.y + r.h - 3, r.w, 3), C_ACCENT);
        if (ui_button(&ui, rect(r.x + r.w + 2, y, 30, h), "M", muted[ch])) {
            muted[ch] = !muted[ch];
            if (audio_ok) s8a_mute(ch, muted[ch]);
        }
    }
}

/* the notes of the current channel in the current section */
static void grid(Rect area) {
    GbtSection *s = sec();
    GbtStep *part = s->step[cur_ch];
    int n = part_steps(), drums = cur_ch == GBT_NOI;
    int keys_w = drums ? 110 : 44, head = ui.ch + 6;
    Rect g = rect(area.x + keys_w, area.y + head, area.w - keys_w, area.h - head);
    int cell = g.w / (n ? n : 1);                    /* the whole section, if it fits */
    if (cell > 28) cell = 28;
    if (cell < 10) cell = 10;
    int vis_steps = g.w / cell, rows_vis = g.h / ROW_H;
    int list[GBT_NUM_INSTR], nlist = 0;
    if (drums) {
        nlist = instr_list(GBT_NOI, list);
        for (int i = 0; i < n; i++) {               /* and any other instrument playing here */
            int in = part[i].note ? instr_at(part, i) : GBT_NONE, k = 0;
            while (k < nlist && list[k] != in) k++;
            if (in != GBT_NONE && k == nlist && nlist < GBT_NUM_INSTR) list[nlist++] = in;
        }
        rows_vis = nlist;
    }
    int row_h = drums ? (nlist ? (g.h / nlist < 40 ? g.h / nlist : 40) : 40) : ROW_H;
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
            if (ui_in(&ui, rect(area.x, y, keys_w, row_h)) && ui.pressed) preview(note, cur_instr[cur_ch]);
        }
    }
    for (int r = 0; r < rows_vis && !drums; r++) {  /* the Cs' names, over the keys */
        int note = top - r, y = g.y + r * row_h;
        if (note % 12 == 0 && y + row_h <= g.y + g.h) ui_textf(&ui, area.x + 2, y + row_h - 8 * ui.scale + 1, 0x16181d, "C%d", note / 12 - 1);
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
    if (s->part[cur_ch] == GBT_PART_PLAY)
        for (int i = 0; i < n; i++) {
            const GbtStep *p = &part[i];
            int x = g.x + (i - first_step) * cell;
            if (drums) {
                if (!p->note) continue;
                int in = instr_at(part, i), r = 0;
                while (r < nlist && list[r] != in) r++;
                if (r == nlist) continue;
                ui_fill(&ui, rect(x + 2, g.y + r * row_h + 3, cell - 4, row_h - 7), INSTR_COLOR[in % 8]);
                if (p->cmd) ui_fill(&ui, rect(x + cell / 2 - 1, g.y + r * row_h + row_h - 4, 3, 3), 0xffffff);
            } else if (p->note) {
                int e = note_end(part, n, i), r = top - p->note, in = instr_at(part, i);
                if (r < 0 || r >= rows_vis) continue;
                int y = g.y + r * row_h;
                ui_fill(&ui, rect(x + 1, y + 1, (e - i) * cell - 2, row_h - 3), in == GBT_NONE ? C_DIM : INSTR_COLOR[in % 8]);
                ui_fill(&ui, rect(x + 1, y + 1, 3, row_h - 3), 0xffffff);
                if (p->cmd) ui_fill(&ui, rect(x + 5, y + row_h / 2 - 1, 3, 3), 0x16181d);
            } else if (is_off(p)) {
                int k = i - 1;
                while (k >= 0 && !part[k].note) k--;
                int r = k >= 0 ? top - part[k].note : rows_vis / 2;
                if (r >= 0 && r < rows_vis) ui_text(&ui, x + 3, g.y + r * row_h + (row_h - 8 * ui.scale) / 2, "x", C_DIM);
            }
        }
    if (here && play_step < n)
        ui_fill(&ui, rect(g.x + (play_step - first_step) * cell, g.y, 2, rows_vis * row_h), C_WARN);
    ui_clip(&ui, NULL);
    if (n < first_step + vis_steps)                  /* past the section's end */
        ui_fill(&ui, rect(g.x + (n - first_step) * cell + 1, g.y, (first_step + vis_steps - n) * cell, rows_vis * row_h), 0x101215);
    if (s->part[cur_ch] == GBT_PART_RESTART)
        ui_text(&ui, g.x + 12, g.y + 12, "This channel starts again from the block's first section here. Click to write notes instead.", C_DIM);

    /* the mouse */
    int over = ui_in(&ui, clipr) && !ui.clicked_on;
    int step = (ui.mx - g.x) / cell + first_step, row = (ui.my - g.y) / row_h;
    if (ui.mx < g.x) step = first_step;
    if (step >= n) step = n - 1;
    if (step < 0) step = 0;
    if (row < 0) row = 0;
    if (row >= rows_vis) row = rows_vis - 1;
    if (over && (ui.pressed || ui.rpressed)) {
        edit_begin();
        make_playing();
        if (drums) {
            if (nlist == 0) { say("make an instrument for the noise channel first"); edit_done(); return; }
            int in = list[row], has = part[step].note && instr_at(part, step) == in;
            drag = ui.rpressed || has ? DRAG_UNPAINT : DRAG_PAINT;
            drag_instr = in;
            cur_instr[cur_ch] = in;
            if (drag == DRAG_PAINT) preview(instr_note(in), in);
        } else if (ui.rpressed) drag = DRAG_ERASE;
        else {
            int note = top - row, in = cur_instr[cur_ch];
            if (in == GBT_NONE) { say("make an instrument for this channel first"); edit_done(); return; }
            if (!(part[step].note == note)) {
                GbtStep put = { (uint8_t)note, (uint8_t)in, 0, 0 };
                part[step] = put;
            }
            drag = DRAG_LENGTH;
            drag_step = drag_step_was = step;
            drag_note = note;
            preview(note, part[step].instr != GBT_NONE ? part[step].instr : in);
            edit_change();
        }
        ui.clicked_on = 1;
    }
    if (drag && (ui.down || ui.rdown)) {
        if (drag == DRAG_LENGTH && step != drag_step_was && nundo) {   /* as at the press, then longer */
            const GbtSection *was = &undo[nundo - 1].arr.sec[cur_sec];
            if (was->part[cur_ch] == GBT_PART_PLAY) memcpy(part + drag_step + 1, was->step[cur_ch] + drag_step + 1, (size_t)(n - drag_step - 1) * sizeof *part);
            else for (int i = drag_step + 1; i < n; i++) { GbtStep r = { 0, GBT_NONE, 0, 0 }; part[i] = r; }
            for (int i = drag_step + 1; i <= step; i++) clear_step(part, n, i);
            if (step > drag_step && step + 1 < n && is_rest(&part[step + 1])) part[step + 1].cmd = 'K', part[step + 1].param = 0;
            drag_step_was = step;
            edit_change();
        } else if (drag == DRAG_ERASE) {
            int note = top - row;
            for (int i = step; i >= 0; i--) {        /* the note that sounds here, on this row */
                if (!part[i].note) { if (is_off(&part[i]) && i < step) break; continue; }
                if (part[i].note == note && note_end(part, n, i) > step) {
                    int e = note_end(part, n, i);
                    clear_step(part, n, i);
                    if (e < n && is_off(&part[e])) clear_step(part, n, e);
                    edit_change();
                }
                break;
            }
            if (is_off(&part[step])) { clear_step(part, n, step); edit_change(); }
        } else if (drag == DRAG_PAINT || drag == DRAG_UNPAINT) {
            int has = part[step].note && instr_at(part, step) == drag_instr;
            if (drag == DRAG_PAINT && !has) {
                GbtStep put = { (uint8_t)instr_note(drag_instr), (uint8_t)drag_instr, 0, 0 };
                part[step] = put;
                edit_change();
            } else if (drag == DRAG_UNPAINT && has) { clear_step(part, n, step); edit_change(); }
        }
    }
    if (drag && !ui.down && !ui.rdown) {
        int empty = 1;                                /* nothing left: the channel is silent */
        for (int i = 0; i < GBT_SECTION_STEPS && empty; i++) empty = is_rest(&part[i]);
        if (empty && s->part[cur_ch] == GBT_PART_PLAY) { s->part[cur_ch] = GBT_PART_SILENT; s->length[cur_ch] = (uint8_t)s->bars; edit_change(); }
        drag = DRAG_NONE;
        edit_done();
    }
    /* scroll bar along the section */
    if (n > vis_steps) {
        int bw = g.w * vis_steps / n, bx = g.x + (g.w - bw) * first_step / (n - vis_steps);
        ui_fill(&ui, rect(g.x, area.y + area.h - 4, g.w, 4), C_PANEL2);
        ui_fill(&ui, rect(bx, area.y + area.h - 4, bw, 4), C_DIM);
    }
}

static void section_tools(int x, int y) {
    int h = ui.ch + 8;
    ui_textf(&ui, x, y + 4, C_TEXT, "%s", sec()->name);
    x += ui_text_w(&ui, sec()->name) + 20;
    if (ui_button(&ui, rect(x, y, bw("copy part"), h), "copy part", 0)) {
        clip_len = part_steps();
        memcpy(clip, sec()->step[cur_ch], sizeof clip);
        if (sec()->part[cur_ch] != GBT_PART_PLAY) clip_len = 0;
        say(clip_len ? "copied %s's %s" : "%s has nothing on %s", sec()->name, CH_NAME[cur_ch]);
    }
    x += bw("copy part") + 4;
    if (ui_button(&ui, rect(x, y, bw("paste part"), h), "paste part", 0) && clip_len) {
        GbtSection *s = sec();
        edit_begin();
        make_playing();
        for (int i = 0; i < s->bars * STEPS; i++) s->step[cur_ch][i] = clip[i % clip_len];
        s->length[cur_ch] = (uint8_t)s->bars;
        edit_change(); edit_done();
    }
    x += bw("paste part") + 4;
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

static void entry_box(void) {
    static const char *const ASK[] = { "", "Section name:", "Instrument name:", "Save as (file):" };
    int w = 640, h = 3 * ui.ch + 30;
    Rect r = rect((W - w) / 2, (H - h) / 2, w, h);
    ui_fill(&ui, rect(0, 0, W, H), 0x0c0d10);
    ui_fill(&ui, r, C_PANEL2);
    ui_box(&ui, r, C_ACCENT);
    ui_text(&ui, r.x + 12, r.y + 10, ASK[entry], C_TEXT);
    ui_fill(&ui, rect(r.x + 12, r.y + ui.ch + 16, w - 24, ui.ch + 8), C_BG);
    const char *shown = entry_buf;
    int fit = (w - 40) / ui.cw;
    if ((int)strlen(shown) > fit) shown += strlen(shown) - fit;
    int tx = r.x + 16 + ui_text(&ui, r.x + 16, r.y + ui.ch + 20, shown, C_TEXT);
    if (SDL_GetTicks() / 500 % 2) ui_fill(&ui, rect(tx + 1, r.y + ui.ch + 18, 2, ui.ch + 2), C_ACCENT);
    ui_text(&ui, r.x + 12, r.y + 2 * ui.ch + 26, "enter: ok    esc: cancel", C_DIM);
}

static void draw(SDL_Window *w) {
    SDL_GetRendererOutputSize(ui.r, &W, &H);
    ui_fill(&ui, rect(0, 0, W, H), C_BG);
    if (entry) {                                  /* nothing else takes the mouse meanwhile */
        ui.pressed = ui.rpressed = 0;
        ui.wheel = 0;
    }
    int top = ui.ch + 20;
    top_bar(w);
    order_strip(top);
    int y = top + ui.ch + 26, side = 200, right = 330;
    section_list(rect(0, y, side, H - y - ui.ch - 8));
    instrument_panel(rect(W - right, y, right, H - y - ui.ch - 8));
    int cx = side + 10, cw = W - side - right - 20;
    channel_tabs(cx, y + 6, cw);
    section_tools(cx, y + ui.ch + 22);
    grid(rect(cx, y + 2 * ui.ch + 40, cw, H - (y + 2 * ui.ch + 40) - ui.ch - 14));
    /* status line */
    ui_fill(&ui, rect(0, H - ui.ch - 8, W, ui.ch + 8), C_PANEL2);
    if (msg[0] && SDL_GetTicks() < msg_until) ui_text(&ui, 8, H - ui.ch - 3, msg, C_WARN);
    else ui_textf(&ui, 8, H - ui.ch - 3, C_DIM, "space play/stop   enter loop   1-4 channel   z..m try notes (octave %d, - =)   ctrl+z undo   ctrl+s save", octave);
    if (entry) entry_box();
}

/* ---------------- keys ---------------- */
static void key(SDL_Window *w, const SDL_KeyboardEvent *k, int *quit) {
    SDL_Keycode c = k->keysym.sym;
    int ctrl = (k->keysym.mod & (KMOD_CTRL | KMOD_GUI)) != 0, shift = (k->keysym.mod & KMOD_SHIFT) != 0;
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
    if (ctrl) {
        if (c == SDLK_z) undo_redo(shift);
        else if (c == SDLK_y) undo_redo(1);
        else if (c == SDLK_s && (shift || !path[0])) start_entry(ENTRY_SAVE, path[0] ? path : "song.s8");
        else if (c == SDLK_s) save_to(path);
        else if (c == SDLK_n && may_discard(w)) { open_text(STARTER); say("a new song"); }
        else if (c == SDLK_q && may_discard(w)) *quit = 1;
        return;
    }
    if (k->repeat) return;
    static const char PIANO[] = "zsxdcvgbhnjm,";
    const char *p = c < 128 && c > 0 ? strchr(PIANO, (int)c) : NULL;
    if (p) {
        int in = cur_instr[cur_ch];
        preview(cur_ch == GBT_NOI && in != GBT_NONE ? instr_note(in) : 12 * (octave + 1) + (int)(p - PIANO), in);
        return;
    }
    switch (c) {
    case SDLK_SPACE: if (st.playing) stop(); else play_song(); break;
    case SDLK_RETURN: case SDLK_KP_ENTER: if (st.playing && looping) stop(); else play_loop(); break;
    case SDLK_ESCAPE: stop(); break;
    case SDLK_1: case SDLK_2: case SDLK_3: case SDLK_4: cur_ch = (int)(c - SDLK_1); break;
    case SDLK_MINUS: if (octave > 1) octave--; break;
    case SDLK_EQUALS: if (octave < 8) octave++; break;
    case SDLK_LEFT: first_step -= STEPS; break;
    case SDLK_RIGHT: first_step += STEPS; break;
    case SDLK_UP: top_note[cur_ch] += 12; break;
    case SDLK_DOWN: top_note[cur_ch] -= 12; break;
    case SDLK_PAGEUP: if (cur_sec > 0) cur_sec--; break;
    case SDLK_PAGEDOWN: if (cur_sec + 1 < arr.nsec) cur_sec++; break;
    case SDLK_DELETE: {
        GbtSection *s = sec();
        edit_begin();
        s->part[cur_ch] = GBT_PART_SILENT;
        s->length[cur_ch] = (uint8_t)s->bars;
        for (int i = 0; i < GBT_SECTION_STEPS; i++) { GbtStep r = { 0, GBT_NONE, 0, 0 }; s->step[cur_ch][i] = r; }
        edit_change(); edit_done();
        break;
    }
    }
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

int main(int argc, char **argv) {
    const char *file = NULL, *shot = NULL, *resave = NULL;   /* for tests: --shot FILE.bmp draws once,
                                                         saves the picture and quits; --resave
                                                         FILE.s8 opens the song, saves it there, quits */
    int shot_ch = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            printf("usage: studio [song.s8]\n");
            return 0;
        }
        if (!strcmp(argv[i], "--shot") && i + 1 < argc) { shot = argv[++i]; continue; }
        if (!strcmp(argv[i], "--resave") && i + 1 < argc) { resave = argv[++i]; continue; }
        if (!strcmp(argv[i], "--channel") && i + 1 < argc) { shot_ch = atoi(argv[++i]) - 1; continue; }
        file = argv[i];
    }
    SDL_SetMainReady();
    if (resave) {                                 /* no window, no sound */
        gbt_arr_init(&arr);
        if (!file || open_file(file)) { fprintf(stderr, "%s\n", msg); return 1; }
        int r = save_to(resave);
        fprintf(stderr, "%s\n", msg);
        return r ? 1 : 0;
    }
    if (SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    SDL_Window *win = SDL_CreateWindow("s8 studio", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1360, 820,
                                       SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    SDL_Renderer *ren = win ? SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC) : NULL;
    if (!ren && win) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren || ui_init(&ui, ren, 2)) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    SDL_SetWindowMinimumSize(win, 1100, 640);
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

    int quit = 0, frames = 0;
    while (!quit) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            ui_event(&ui, &e);
            if (e.type == SDL_QUIT) { if (may_discard(win)) quit = 1; }
            else if (e.type == SDL_KEYDOWN) key(win, &e.key, &quit);
            else if (e.type == SDL_TEXTINPUT && entry) {
                size_t n = strlen(entry_buf);
                strncat(entry_buf, e.text.text, sizeof entry_buf - n - 1);
            } else if (e.type == SDL_DROPFILE) {
                if (may_discard(win) && !open_file(e.drop.file)) find_notes();
                SDL_free(e.drop.file);
            }
        }
        if (editing && !ui.down && !ui.rdown && !drag) edit_done();   /* a click or a drag is one undo */
        if (audio_ok) s8a_status(&st);
        if (cur_sec >= arr.nsec) cur_sec = 0;
        if (slot >= arr.norder) slot = arr.norder ? arr.norder - 1 : 0;
        draw(win);
        title(win);
        if (shot && ++frames == 3) {
            SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, W, H, 32, SDL_PIXELFORMAT_ARGB8888);
            if (s && !SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ARGB8888, s->pixels, s->pitch)) SDL_SaveBMP(s, shot);
            SDL_FreeSurface(s);
            quit = 1;
        }
        SDL_RenderPresent(ren);
        ui_end_frame(&ui);
        if (!audio_ok) SDL_Delay(1);
    }
    if (audio_ok) s8a_close();
    undo_clear();
    gbt_arr_free(&arr);
    ui_free(&ui);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
