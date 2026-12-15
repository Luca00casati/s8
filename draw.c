/* draw.c - the editor's screens. */
#define _DEFAULT_SOURCE
#include "editor.h"
#include "demo.h"
#include "speech.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* a wave, 16 columns (every other sample) by 4 rows of eighth blocks */
static void draw_mini_wave(int x, int y, const uint8_t *w) {
    for (int i = 0; i < 16; i++) {
        int v = ((w[i] >> 4) + (w[i] & 15) + 1) / 2;          /* average of the pair */
        int eighths = 2 + v * 2;                              /* 2..32 */
        for (int r = 0; r < 4; r++) {
            int e = eighths - (3 - r) * 8;
            if (e >= 8) put_ch(x + i, y + r, 0x2588, A_BAR);
            else if (e > 0) put_ch(x + i, y + r, 0x2580 + (uint32_t)e, A_BAR);
        }
    }
}

static void draw_synth(int top) {
    int n = ed.item[SCR_SYNTH];
    for (int r = 0; r < N_SFIELD; r++) {
        put(1, top + r, A_HEAD, SFIELD[r].label);
        draw_cell(12, top + r, r, 0, 1);
    }
    putf(22, top, A_DIM, "frame 0  wave %02X", n * GBT_SYNTH_FRAMES);
    draw_mini_wave(22, top + 1, song.waves[n * GBT_SYNTH_FRAMES]);
    putf(22, top + 6, A_DIM, "frame F  wave %02X", n * GBT_SYNTH_FRAMES + 15);
    draw_mini_wave(22, top + 7, song.waves[n * GBT_SYNTH_FRAMES + 15]);
    putf(1, top + N_SFIELD + 1, A_DIM, "renders waves %02X-%02X: play with an instrument's", n * 16, n * 16 + 15);
    putf(1, top + N_SFIELD + 2, A_DIM, "wave %02X, wave_frames 10, wave_speed 1-4", n * 16);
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
        "WAVE: Up/Down sample, s t w q shapes   SYNTH n: edits re-render waves n0-nF",
        "KIT: Enter .wav, w speak words, n name, p preview, Del remove, b drums, x clear",
    };
    int n = (int)(sizeof L / sizeof L[0]);
    for (int i = 0; i < n && 2 + i < H; i++) put(2, 2 + i, i == 0 ? A_TITLE : A_NORM, L[i]);
}

void draw(void) {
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
        case SCR_SYNTH:   draw_synth(top); break;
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

