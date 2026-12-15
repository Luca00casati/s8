/* editor.c - the s8 tracker editor: LSDJ-style, in the terminal.
 *
 *   ./editor [song.s8]          (no file: starts from the built-in demo)
 *
 * Screens: SONG CHAIN PHRASE INSTR TABLE GROOVE WAVE KIT PROJECT.
 * Press ? inside the editor for all keys. Plain ANSI terminal, 80x24 min.
 */
#define _DEFAULT_SOURCE
#include "editor.h"
#include "demo.h"
#include "speech.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
        else if (!strcmp(argv[i], "--midi-list")) { if (!s8a_midi_list()) puts("no MIDI inputs found"); return 0; }
        else if (!strcmp(argv[i], "--midi-sync")) sync = 1;
        else if (argv[i][0] != '-' && !file) file = argv[i];
        else { fprintf(stderr, "usage: editor [song.s8] [--cgb] [--midi DEVICE [--midi-sync]] [--midi-list]\n"); return 2; }
    }
    if (!term_is_tty()) { fprintf(stderr, "editor needs a terminal\n"); return 1; }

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
    undo_free();
    term_free();
    return 0;
}
