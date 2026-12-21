/* tests/test.c - regression tests. Run with `./nob test`.
 *
 * The last test hashes the rendered demo song and compares it with
 * tests/golden.txt. If you change the sound on purpose, run `./nob golden`.
 * (The hash assumes the same float behaviour as the machine that wrote it;
 * other compilers/CPUs may need their own golden.)
 */
#include "../gbtrack.h"
#include "../demo.h"
#include "../midi.h"
#include "../gbsys.h"
#include "../gbrip.h"
#include "../gbstate.h"
#include "../m3u.h"
#include "../inflate.h"
#include "../vgm.h"
#include "../speech.h"
#include "inflate_vectors.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define RATE 44100
static int16_t buf[2 * RATE * 2];
static GbtSong song, song2;
static GbtPlayer player, player2;

/* rising zero crossings of the left channel -> frequency */
static double measure_freq(const int16_t *pcm, int frames) {
    int c = 0, first = -1, last = -1;
    for (int i = 1; i < frames; i++)
        if (pcm[2 * (i - 1)] < 0 && pcm[2 * i] >= 0) { if (first < 0) first = i; last = i; c++; }
    return c > 1 ? (c - 1) * (double)RATE / (last - first) : 0;
}

static uint32_t fnv1a(const void *data, size_t n, uint32_t h) {
    const uint8_t *p = data;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

/* ---------------- emulator ---------------- */
static void test_registers(void) {
    static GbApu apu;
    gb_apu_init(&apu, RATE);
    gb_apu_write(&apu, 0xFF11, 0x00);
    CHECK(gb_apu_read(&apu, 0xFF11) == 0x3F, "NR11 reads 0x3F, got %02X", gb_apu_read(&apu, 0xFF11));
    CHECK(gb_apu_read(&apu, 0xFF13) == 0xFF, "NR13 is write-only");
    CHECK(gb_apu_read(&apu, 0xFF26) == 0xF0, "NR52 idle = F0, got %02X", gb_apu_read(&apu, 0xFF26));
    gb_apu_write(&apu, 0xFF12, 0xF0);
    gb_apu_write(&apu, 0xFF14, 0x80);
    CHECK(gb_apu_read(&apu, 0xFF26) == 0xF1, "NR52 shows ch1 on, got %02X", gb_apu_read(&apu, 0xFF26));
    gb_apu_write(&apu, 0xFF12, 0x00);                         /* DAC off */
    CHECK(!(gb_apu_read(&apu, 0xFF26) & 1), "DAC off disables channel");
    gb_apu_write(&apu, 0xFF30, 0xAB);
    CHECK(gb_apu_read(&apu, 0xFF30) == 0xAB, "wave RAM readable");
}

static void test_power(void) {
    static GbApu apu;
    for (int model = GB_MODEL_DMG; model <= GB_MODEL_CGB; model++) {
        gb_apu_init(&apu, RATE);
        gb_apu_set_model(&apu, model);
        gb_apu_write(&apu, 0xFF11, 0x20);                      /* length 32 */
        gb_apu_write(&apu, 0xFF26, 0x00);                      /* power off */
        CHECK(gb_apu_read(&apu, 0xFF26) == 0x70, "NR52 off = 70");
        CHECK(gb_apu_read(&apu, 0xFF24) == 0x00, "registers cleared at power off");
        gb_apu_write(&apu, 0xFF24, 0x77);
        CHECK(gb_apu_read(&apu, 0xFF24) == 0x00, "writes ignored while off");
        int len = apu.ch[0].length;
        CHECK(model == GB_MODEL_DMG ? len == 32 : len == 0, "length after power off (%s): %d",
              model == GB_MODEL_DMG ? "DMG keeps" : "CGB clears", len);
    }
}

static void test_length(void) {
    static GbApu apu;
    gb_apu_init(&apu, RATE);
    gb_apu_write(&apu, 0xFF12, 0xF0);
    gb_apu_write(&apu, 0xFF11, 63);                           /* 1 step left */
    gb_apu_write(&apu, 0xFF14, 0xC0);                         /* trigger + length enable */
    gb_apu_render(&apu, buf, RATE / 100);                     /* 10 ms > 1/256 s */
    CHECK(!(gb_apu_read(&apu, 0xFF26) & 1), "length counter stops channel");
}

static void test_zombie(void) {
    static GbApu apu;
    gb_apu_init(&apu, RATE);
    gb_apu_write(&apu, 0xFF12, 0x58);                         /* vol 5, up, period 0 */
    gb_apu_write(&apu, 0xFF14, 0x80);
    for (int i = 0; i < 3; i++) gb_apu_write(&apu, 0xFF12, 0x08);
    CHECK(apu.ch[0].vol == 8, "zombie mode: 5 + 3 writes = 8, got %d", apu.ch[0].vol);
    for (int i = 0; i < 10; i++) gb_apu_write(&apu, 0xFF12, 0x08);
    CHECK(apu.ch[0].vol == 2, "zombie mode wraps mod 16, got %d", apu.ch[0].vol);
}

static void test_cgb_pcm(void) {
    static GbApu apu;
    gb_apu_init(&apu, RATE);
    gb_apu_set_model(&apu, GB_MODEL_CGB);
    gb_apu_write(&apu, 0xFF12, 0xF0);
    gb_apu_write(&apu, 0xFF11, 0xC0);                         /* 75% duty */
    gb_apu_write(&apu, 0xFF14, 0x87);
    int seen = 0;
    for (int i = 0; i < 50; i++) { gb_apu_render(&apu, buf, 7); seen |= gb_apu_read(&apu, 0xFF76) & 15; }
    CHECK(seen == 15, "PCM12 shows ch1 output, got %X", seen);
}

/* ---------------- tracker ---------------- */
static void test_pitch(void) {
    gbt_song_init(&song);
    song.instr[0].envelope = 0xF0;
    uint8_t sine[32];
    gbt_wave_shape(sine, GBT_WAVE_SINE, 0);
    gbt_wave_set(&song, 0, sine);
    gbt_init(&player, &song, RATE);
    gbt_note(&player, GBT_PU1, 69, 0);                        /* A-4 */
    gbt_render(&player, buf, RATE);
    double f = measure_freq(buf + 2 * 4410, RATE - 4410);
    CHECK(f > 439.5 && f < 440.5, "PU1 A-4 = %.2f Hz", f);
    gbt_init(&player, &song, RATE);
    gbt_note(&player, GBT_WAV, 45, 0);                        /* A-2 */
    gbt_render(&player, buf, RATE);
    f = measure_freq(buf + 2 * 4410, RATE - 4410);
    CHECK(f > 109.8 && f < 110.2, "WAV A-2 = %.2f Hz", f);
}

static void test_table_zombie_volume(void) {
    gbt_song_init(&song);
    song.instr[0].envelope = 0xF0;                            /* constant volume */
    song.instr[0].table = 0;
    gbt_table_row(&song, 0, 0, GBT_NONE, 0, 0, 0, 0, 0);
    gbt_table_row(&song, 0, 1, 6, 0, 'H', 1, 0, 0);           /* vol 6, hold */
    gbt_init(&player, &song, RATE);
    gbt_note(&player, GBT_PU1, 60, 0);
    gbt_render(&player, buf, RATE / 10);
    CHECK(player.apu.ch[0].vol == 6, "table volume via zombie mode, vol %d", player.apu.ch[0].vol);
    CHECK(gb_apu_read(&player.apu, 0xFF12) == 0x08, "NRx2 holds zombie value (no retrigger)");
}

static int kit_plays_and_stops(int grit, int layered) {
    gbt_song_init(&song);
    gbt_kit_builtin(&song, 0);
    gbt_kit_builtin(&song, 1);
    song.instr[0].kit = 0;
    song.instr[0].kit_grit = (uint8_t)grit;
    if (layered) { song.instr[0].kit2 = 1; song.instr[0].kit2_offset = 1; }
    gbt_init(&player, &song, RATE);
    gbt_note(&player, GBT_WAV, GBT_KIT_NOTE(GBT_KIT_KICK), 0);
    gbt_render(&player, buf, RATE / 10);
    long e = 0;
    for (int i = 0; i < RATE / 10; i++) e += buf[2 * i] > 0 ? buf[2 * i] : -buf[2 * i];
    int playing_early = player.v[GBT_WAV].playing;
    gbt_render(&player, buf, RATE);
    return e > 1000L * (RATE / 10) && playing_early && !player.v[GBT_WAV].playing;
}

static void test_kits(void) {
    gbt_song_init(&song);
    gbt_kit_builtin(&song, 0);
    int filled = 0;
    for (int s = 0; s < GBT_KIT_SLOTS; s++) filled += song.kits[0].length[s] > 0;
    CHECK(filled == GBT_KIT_BUILTIN_COUNT, "builtin kit fills %d slots", filled);
    CHECK(kit_plays_and_stops(0, 0), "kit hit plays and stops");
    CHECK(kit_plays_and_stops(1, 0), "kit hit with grit plays and stops");
    CHECK(kit_plays_and_stops(0, 1), "layered kit hit plays and stops");
}

/* a step with only a (kit-less) instrument, while a drum sample plays */
static void test_kit_switch(void) {
    gbt_song_init(&song);
    gbt_kit_builtin(&song, 0);
    song.instr[0].kit = 0;
    CHECK(!gbt_phrase(&song, 0, "C-3 00 ---  --- 01 ---  D-4 01 ---"), "phrase");
    CHECK(!gbt_chain(&song, 0, "00 00"), "chain");
    song.song[0][GBT_WAV] = 0;
    gbt_init(&player, &song, RATE);
    gbt_play(&player, 0);
    gbt_render(&player, buf, RATE / 2);
    CHECK(!player.v[GBT_WAV].kit_on && player.v[GBT_WAV].kit == GBT_NONE, "the sample stops when an instrument with no kit takes over");
}

static void test_wav_loader(void) {
    const char *path = "tests_tmp.wav";
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL, "create temp wav");
    if (!f) return;
    int frames = 2205;                                        /* 0.1 s @ 22050 */
    uint32_t data = (uint32_t)frames * 2, v32; uint16_t v16;
    fwrite("RIFF", 1, 4, f); v32 = 36 + data; fwrite(&v32, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    v32 = 16; fwrite(&v32, 4, 1, f); v16 = 1; fwrite(&v16, 2, 1, f); fwrite(&v16, 2, 1, f);
    v32 = 22050; fwrite(&v32, 4, 1, f); v32 = 44100; fwrite(&v32, 4, 1, f);
    v16 = 2; fwrite(&v16, 2, 1, f); v16 = 16; fwrite(&v16, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
    for (int i = 0; i < frames; i++) { int16_t s = (int16_t)((i % 50 < 25) ? 20000 : -20000); fwrite(&s, 2, 1, f); }
    fclose(f);
    gbt_song_init(&song);
    int r = gbt_kit_load_wav(&song, 0, 3, path);
    remove(path);
    CHECK(r == 0, "wav loads");
    int len = song.kits[0].length[3];
    CHECK(len >= GBT_KIT_RATE / 10 - 2 && len <= GBT_KIT_RATE / 10 + 2, "resampled length %d", len);
    CHECK(gbt_kit_load_wav(&song, 0, 4, "does-not-exist.wav") == -1, "missing file fails");

    /* gbt_write_wav -> gbt_read_wav round trip (what ./play reads) */
    int16_t st[8] = { 1, -1, 32767, -32768, 1234, -4321, 0, 7 }, *back = NULL;
    int rate = 0;
    CHECK(gbt_write_wav(path, st, 4, 32000) == 0, "write wav");
    int n = gbt_read_wav(path, &back, &rate);
    remove(path);
    CHECK(n == 4 && rate == 32000 && back && !memcmp(back, st, sizeof st), "wav round trip (%d frames)", n);
    free(back);
    CHECK(gbt_read_wav("does-not-exist.wav", &back, &rate) == -1 && !back, "read missing wav fails");
}

static void test_random_z(void) {
    gbt_song_init(&song);
    song.instr[0].envelope = 0xF0;
    gbt_phrase(&song, 0, "C-4 00 W00  --- -- Z03  --- -- Z03  --- -- Z03 "
                         "--- -- Z03  --- -- Z03  --- -- Z03  --- -- Z03");
    gbt_chain(&song, 0, "00 00");
    gbt_song_rows(&song, 0, "00 -- -- --");
    static int16_t a[2 * RATE], b[2 * RATE];
    uint32_t h[3];
    for (int k = 0; k < 3; k++) {
        gbt_init(&player, &song, RATE);
        gbt_seed(&player, k == 2 ? 999 : 1);
        gbt_play(&player, 0);
        gbt_render(&player, k ? b : a, RATE);
        h[k] = fnv1a(k ? b : a, sizeof a, 2166136261u);
    }
    CHECK(h[0] == h[1], "Z: same seed, same output");
    CHECK(h[0] != h[2], "Z: different seed, different output");
}

static void test_live(void) {
    gbt_song_init(&song);
    song.instr[0].envelope = 0xF0;
    gbt_phrase(&song, 0, "C-4 00 ---");
    gbt_phrase(&song, 1, "E-4 00 ---");
    gbt_chain(&song, 0, "00 00");
    gbt_chain(&song, 1, "01 00");
    gbt_song_rows(&song, 0, "00 -- -- -- 01 -- -- --");
    gbt_init(&player, &song, RATE);
    gbt_play(&player, 0);
    gbt_live(&player, 1);
    gbt_render(&player, buf, RATE * 2);                       /* > 1 chain */
    CHECK(player.v[0].song_row == 0, "live: row loops (row %d)", player.v[0].song_row);
    gbt_live_queue(&player, 0, 1);
    gbt_render(&player, buf, RATE * 2);
    CHECK(player.v[0].song_row == 1, "live: queued row starts (row %d)", player.v[0].song_row);
    gbt_live_queue(&player, 0, GBT_LIVE_STOP);
    gbt_render(&player, buf, RATE * 2);
    CHECK(!player.v[0].active, "live: stop at chain end");
    gbt_live_queue(&player, 0, 0);
    gbt_render(&player, buf, RATE / 10);
    CHECK(player.v[0].active && player.v[0].song_row == 0, "live: restart a stopped channel");
    gbt_stop(&player);
    gbt_live_queue(&player, 0, 1);
    gbt_render(&player, buf, RATE / 10);
    CHECK(player.playing && player.v[0].active && player.v[0].song_row == 1, "live: queue restarts a stopped player");
}

/* the master volume (M) must not outlive the song, nor thump */
static int peak(const int16_t *b, int frames) {
    int top = 0;
    for (int i = 0; i < frames * 2; i++) if (abs(b[i]) > top) top = abs(b[i]);
    return top;
}

static void test_master(void) {
    gbt_song_init(&song);
    song.instr[0].envelope = 0xF0;
    gbt_phrase(&song, 0, "--- -- ---  --- -- M00");
    gbt_chain(&song, 0, "00 00");
    gbt_song_rows(&song, 0, "00 -- -- --");
    gbt_init(&player, &song, RATE);
    gbt_note(&player, 0, 60, 0);
    gbt_render(&player, buf, RATE / 10);
    int full = peak(buf, RATE / 10);
    gbt_stop(&player);
    gbt_render(&player, buf, RATE);
    gbt_play(&player, 0);
    gbt_render(&player, buf, RATE);
    CHECK(gb_apu_read(&player.apu, 0xFF24) == 0x00, "M00 sets the master volume");
    CHECK(peak(buf, RATE) < 100, "M00 in a silent song is silent (peak %d)", peak(buf, RATE));
    gbt_note(&player, 0, 60, 0);
    gbt_render(&player, buf, RATE / 10);
    CHECK(peak(buf, RATE / 10) < full / 4, "M00 is quiet");
    gbt_stop(&player);
    gbt_render(&player, buf, RATE);
    gbt_note(&player, 0, 60, 0);
    gbt_render(&player, buf, RATE / 10);
    int again = peak(buf, RATE / 10);
    CHECK(abs(again - full) < full / 10, "a note after the song is as loud as before (%d, %d)", again, full);
    gb_apu_set_master(&player.apu, 0);
    gbt_play(&player, 0);
    CHECK(gb_apu_read(&player.apu, 0xFF24) == 0x77, "a song starts at full volume");
}

static void test_solo(void) {
    gbt_song_init(&song);
    song.instr[0].envelope = 0xF0;
    gbt_phrase(&song, 0, "C-4 00 ---");
    gbt_phrase(&song, 1, "E-4 00 ---");
    gbt_chain(&song, 0, "00 00  01 00");
    gbt_song_rows(&song, 0, "00 00 -- --  -- -- -- --");
    gbt_init(&player, &song, RATE);
    gbt_play_chain(&player, GBT_PU2, 0);
    for (int i = 0; i < 3; i++) gbt_render(&player, buf, RATE * 2);   /* > 2 phrases */
    CHECK(player.v[GBT_PU2].active && !player.v[GBT_PU1].active, "solo chain: only that channel plays");
    CHECK(player.v[GBT_PU2].loops >= 1 && player.v[GBT_PU2].pos_chain == 0, "solo chain loops");
    gbt_play_phrase(&player, GBT_PU1, 1);
    gbt_render(&player, buf, RATE * 2);
    CHECK(player.v[GBT_PU1].pos_phrase == 1 && player.v[GBT_PU1].loops >= 1 &&
          player.v[GBT_PU1].pos_chain == GBT_NONE, "solo phrase loops phrase 01");
    CHECK(player.v[GBT_PU1].note == 64, "solo phrase plays its note (%d)", player.v[GBT_PU1].note);
    gbt_play(&player, 0);
    gbt_render(&player, buf, RATE / 10);
    CHECK(player.v[GBT_PU1].solo == GBT_SOLO_NONE && player.v[GBT_PU1].pos_chain == 0, "song play clears solo");
}

static void test_kit_edit(void) {
    gbt_song_init(&song);
    gbt_kit_builtin(&song, 0);
    GbtKit *k = &song.kits[0];
    int used = k->used, len1 = k->length[1], snare0 = (k->data[k->start[1] >> 1]);
    CHECK(!strcmp(k->name[0], "KIK") && !strcmp(k->name[7], "RIM"), "builtin kit names");
    gbt_kit_remove(&song, 0, 0);
    CHECK(k->used == used - 4010 && k->length[0] == 0 && k->start[1] == 0 && k->length[1] == len1,
          "remove compacts (used %d -> %d)", used, k->used);
    CHECK(k->data[0] == snare0, "compaction moves sample data");
    gbt_kit_builtin(&song, 0);                               /* refill replaces, no growth */
    CHECK(k->used == used, "refilling slots reclaims old space (%d vs %d)", k->used, used);
    gbt_kit_name(&song, 0, 2, "hat!x");
    CHECK(!strcmp(k->name[2], "HAT"), "names are upper-cased, max 3 chars (%s)", k->name[2]);
}

static void test_stems(void) {
    demo_song(&song);
    int16_t *mix, *st[GBT_CHANNELS];
    int n = gbt_render_song(&song, 22050, GB_MODEL_DMG, 1, 0xF, &mix), ok = n > 0;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        int m = gbt_render_song(&song, 22050, GB_MODEL_DMG, 1, 1u << ch, &st[ch]);
        ok &= m == n;
    }
    CHECK(ok, "stems have the mix's length (%d frames)", n);
    int worst = 0;
    for (int i = 0; ok && i < 2 * n; i++) {
        int d = mix[i] - (st[0][i] + st[1][i] + st[2][i] + st[3][i]);
        if (d < 0) d = -d;
        if (d > worst) worst = d;
    }
    CHECK(ok && worst <= 4, "stems sum to the mix (max error %d)", worst);
    free(mix);
    for (int ch = 0; ch < GBT_CHANNELS; ch++) free(st[ch]);
}

static void test_midi_parser(void) {
    CHECK(midi_message_length(0x90) == 3 && midi_message_length(0xC3) == 2 && midi_message_length(0xD0) == 2 &&
          midi_message_length(0xF8) == 1 && midi_message_length(0xF2) == 3 && midi_message_length(0xF3) == 2,
          "MIDI message lengths (for winmm short messages)");
    /* note on C4, running-status note on E4 with a clock byte in the middle,
       velocity-0 note off, SysEx (ignored), program change, note off, start */
    static const uint8_t bytes[] = {
        0x90, 60, 100,   64, 0xF8, 90,   60, 0,
        0xF0, 0x7E, 0x90, 0x10, 0xF7,       /* status inside SysEx must not leak */
        0x12,                               /* stray data after SysEx: ignored */
        0xC1, 5,   0x81, 64, 0,   0xF2, 1, 2,   0x33, 0xFA };
    MidiParser mp;
    midi_parser_init(&mp);
    MidiEvent ev[16];
    int n = 0;
    for (size_t i = 0; i < sizeof bytes; i++) if (midi_parse(&mp, bytes[i], &ev[n])) n++;
    static const int want[][4] = {
        { MIDI_NOTE_ON, 0, 60, 100 }, { MIDI_CLOCK, 0, 0, 0 }, { MIDI_NOTE_ON, 0, 64, 90 },
        { MIDI_NOTE_OFF, 0, 60, 0 }, { MIDI_PROGRAM, 1, 5, 0 }, { MIDI_NOTE_OFF, 1, 64, 0 },
        { MIDI_START, 0, 0, 0 } };
    int ok = n == 7;
    for (int i = 0; ok && i < 7; i++)
        ok = ev[i].type == want[i][0] && ev[i].channel == want[i][1] &&
             ev[i].data1 == want[i][2] && ev[i].data2 == want[i][3];
    CHECK(ok, "MIDI parser: %d events, running status, realtime, sysex", n);
}

static void test_clock_sync(void) {
    gbt_song_init(&song);
    song.instr[0].envelope = 0xF0;
    gbt_phrase(&song, 0, "C-4 00 ---  D-4 00 ---  E-4 00 ---");
    gbt_chain(&song, 0, "00 00");
    gbt_song_rows(&song, 0, "00 -- -- --");
    gbt_init(&player, &song, RATE);
    gbt_clock_sync(&player, 1);
    gbt_play(&player, 0);
    gbt_render(&player, buf, RATE);                          /* no clock: no progress */
    CHECK(!player.v[0].pos_valid, "clock sync: nothing plays without clock");
    for (int i = 0; i < 6; i++) gbt_clock(&player);         /* one row (groove 6) */
    gbt_render(&player, buf, 64);
    CHECK(player.v[0].pos_valid && player.v[0].pos_phrase_row == 0 && player.v[0].note == 60,
          "clock sync: first pulse plays row 0");
    for (int i = 0; i < 6; i++) gbt_clock(&player);
    gbt_render(&player, buf, 64);
    CHECK(player.v[0].pos_phrase_row == 1 && player.v[0].note == 62, "clock sync: 6 more pulses = next row");
    gbt_note_off(&player, 0);
    CHECK(!player.v[0].playing, "note off releases the channel");
}

/* A tiny hand-assembled .gbs: init stores the track number at C001 and
   powers up pulse 1; play counts its calls at C000 and retriggers a note. */
static size_t make_gbs(uint8_t *out, int tma, int tac) {
    static const uint8_t code[] = {
        /* 0400 init */
        0xEA,0x01,0xC0, 0x3E,0x80, 0xE0,0x26, 0x3E,0x77, 0xE0,0x24, 0x3E,0xFF, 0xE0,0x25,
        0x3E,0x80, 0xE0,0x11, 0x3E,0xF0, 0xE0,0x12, 0xAF, 0xEA,0x00,0xC0, 0xC9,
        0,0,0,0,
        /* 0420 play */
        0xFA,0x00,0xC0, 0x3C, 0xEA,0x00,0xC0, 0xE6,0x07, 0xC6,0xC0, 0xE0,0x13,
        0x3E,0x87, 0xE0,0x14, 0xC9 };
    memset(out, 0, 0x70);
    memcpy(out, "GBS", 3);
    out[3] = 1; out[4] = 2; out[5] = 1;                       /* version, 2 tracks, first 1 */
    out[6] = 0x00; out[7] = 0x04;                             /* load 0400 */
    out[8] = 0x00; out[9] = 0x04;                             /* init 0400 */
    out[10] = 0x20; out[11] = 0x04;                           /* play 0420 */
    out[12] = 0xFE; out[13] = 0xFF;                           /* SP FFFE */
    out[14] = (uint8_t)tma; out[15] = (uint8_t)tac;
    memcpy(out + 0x10, "s8 test", 7);
    memcpy(out + 0x70, code, sizeof code);
    return 0x70 + sizeof code;
}

static GbSys gsys;

static void test_gbs(void) {
    static uint8_t file[512];
    for (int timer = 0; timer < 2; timer++) {
        size_t n = timer ? make_gbs(file, 256 - 64, 4) : make_gbs(file, 0, 0);   /* 64 Hz or vblank */
        CHECK(gb_sys_load_gbs(&gsys, file, n, RATE) == 0, "gbs loads");
        CHECK(gsys.gbs.tracks == 2 && !strcmp(gsys.gbs.title, "s8 test"), "gbs header");
        gb_sys_start_track(&gsys, 1);
        gb_sys_run(&gsys, buf, RATE);
        int calls = gsys.wram[0];
        int want = timer ? 64 : 60;
        CHECK(gsys.wram[1] == 1, "gbs init got track 1 in A (%d)", gsys.wram[1]);
        CHECK(calls >= want - 2 && calls <= want + 1, "gbs play rate %s: %d calls/s, want ~%d",
              timer ? "timer" : "vblank", calls, want);
        long e = 0;
        for (int i = 0; i < RATE; i++) e += buf[2 * i] > 0 ? buf[2 * i] : -buf[2 * i];
        CHECK(e / RATE > 500, "gbs makes sound (mean level %ld)", e / RATE);
    }

    /* CGB double speed (TAC bit 7): CPU and timer twice as fast, video not */
    size_t n = make_gbs(file, 256 - 128, 0x84);              /* 8192 Hz timer / 128 = 64 Hz */
    gb_sys_load_gbs(&gsys, file, n, RATE);
    gb_sys_run(&gsys, buf, RATE);
    CHECK(gsys.double_speed && gsys.cgb && gsys.apu.model == GB_MODEL_CGB, "double-speed gbs runs as CGB");
    CHECK(gsys.wram[0] >= 62 && gsys.wram[0] <= 65, "double-speed timer play rate %d/s, want ~64 (32 if not doubled)", gsys.wram[0]);
    n = make_gbs(file, 0, 0x80);                              /* double speed, vblank */
    gb_sys_load_gbs(&gsys, file, n, RATE);
    gb_sys_run(&gsys, buf, RATE);
    CHECK(gsys.wram[0] >= 58 && gsys.wram[0] <= 61, "double-speed vblank stays ~60/s (%d)", gsys.wram[0]);
    double ratio = (double)gsys.cpu.clocks / (double)gsys.real_clock;
    CHECK(ratio > 1.99 && ratio < 2.01, "double speed: CPU clocks / real time = %.3f", ratio);

    /* KEY1 + STOP switches speed on a CGB, does nothing on a DMG */
    static const uint8_t key1_code[] = {
        0x3E,0x01, 0xE0,0x4D, 0x10,0x00, 0xF0,0x4D, 0xEA,0x02,0xC0, 0xC9,     /* init */
        0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0xC9 };              /* play at 0420 */
    n = make_gbs(file, 0, 0);
    memcpy(file + 0x70, key1_code, sizeof key1_code);
    for (int cgb = 0; cgb < 2; cgb++) {
        gb_sys_load_gbs(&gsys, file, n, RATE);
        gb_sys_set_cgb(&gsys, cgb);
        gb_sys_start_track(&gsys, 0);
        gb_sys_run(&gsys, buf, RATE / 10);
        int want = cgb ? 0xFE : 0xFF;
        CHECK(gsys.wram[2] == want && gsys.double_speed == cgb, "%s: KEY1 after STOP = %02X (want %02X)",
              cgb ? "CGB" : "DMG", gsys.wram[2], want);
    }
    gb_sys_start_track(&gsys, 1);                             /* the CGB setting survives */
    CHECK(gsys.cgb && gsys.apu.model == GB_MODEL_CGB, "CGB setting kept across track changes");
    gb_sys_free(&gsys);
    CHECK(gb_sys_load_gbs(&gsys, (const uint8_t *)"GBX", 3, RATE) != 0, "bad gbs rejected");
}

static void test_m3u(void) {
    static const char text[] =
        "\xEF\xBB\xBF# a comment\r\n"
        "CGB-BADE-USA.gbs::GBS,$00,BGM #01 - Steve Rockett - Aladdin - M-)2000-11-07 Crawfish\\, Ubisoft,0:29,,10\r\n"
        "\r\n"
        "music.gbs::GBS,12,Boss,1:02:03.5,-,0:05.25\n"
        "song.nsf::NSF,1,not a gbs,1:00,,\n"
        "nocolons line\n"
        "music.gbs::GBS,$1F,No times,,,\n";
    M3uEntry e[8];
    int n = m3u_parse(text, e, 8);
    CHECK(n == 3, "m3u: 3 GBS entries (got %d)", n);
    if (n < 3) return;
    CHECK(!strcmp(e[0].file, "CGB-BADE-USA.gbs") && e[0].track == 0 && e[0].time_ms == 29000 &&
          e[0].fade_ms == 10000, "m3u entry 1: file/track/time/fade");
    CHECK(!strcmp(e[0].title, "BGM #01 - Steve Rockett - Aladdin - M-)2000-11-07 Crawfish, Ubisoft"),
          "m3u: \\, escape in title (%s)", e[0].title);
    CHECK(e[1].track == 12 && e[1].time_ms == 3723500 && e[1].fade_ms == 5250, "m3u: decimal track, h:mm:ss.f");
    CHECK(e[2].track == 31 && e[2].time_ms == -1 && e[2].fade_ms == -1, "m3u: $hex track, no times");
    CHECK(m3u_time_ms("1:xx") == -1 && m3u_time_ms("") == -1 && m3u_time_ms("90") == 90000, "m3u time parsing");
    CHECK(m3u_time_ms("5050505050505050565") == -1 && m3u_time_ms("99999:99:99") == -1,
          "m3u: absurd times are rejected (found by the fuzzer: integer overflow)");
}

static void gen_text(unsigned char *out, int n, int seed) {    /* same as the vector generator */
    static const char *const vocab[] = { "pulse ", "wave ", "noise ", "sweep ", "duty ", "envelope ",
                                         "C-4 ", "A#5 ", "\n", "kit ", "table ", "groove " };
    unsigned x = (unsigned)seed;
    int o = 0;
    while (o < n) {
        x = (x * 1103515245u + 12345u) & 0x7fffffffu;
        const char *w = vocab[(x >> 16) % 12];
        for (int i = 0; w[i] && o < n; i++) out[o++] = (unsigned char)w[i];
    }
}

static void test_inflate(void) {
    static unsigned char want[20000];
    for (size_t i = 0; i < sizeof INFLATE_CASES / sizeof INFLATE_CASES[0]; i++) {
        gen_text(want, INFLATE_CASES[i].n, INFLATE_CASES[i].seed);
        uint8_t *out; size_t n;
        int r = inflate_raw(INFLATE_CASES[i].raw, INFLATE_CASES[i].raw_len, &out, &n, 0);
        CHECK(r == 0 && n == (size_t)INFLATE_CASES[i].n && !memcmp(out, want, n), "inflate %s block", INFLATE_CASES[i].name);
        free(out);
        r = gz_decompress(INFLATE_CASES[i].gz, INFLATE_CASES[i].gz_len, &out, &n, 0);
        CHECK(r == 0 && n == (size_t)INFLATE_CASES[i].n && !memcmp(out, want, n), "gunzip %s", INFLATE_CASES[i].name);
        free(out);
    }
    static unsigned char bad[4000];                            /* corrupt / truncated input */
    memcpy(bad, dynamic_gz, sizeof dynamic_gz);
    bad[200] ^= 0x55;
    uint8_t *out; size_t n;
    int r1 = gz_decompress(bad, sizeof dynamic_gz, &out, &n, 0);
    if (!r1) free(out);
    int r2 = gz_decompress(dynamic_gz, 100, &out, &n, 0);
    CHECK(r1 != 0 && r2 != 0, "corrupt and truncated gzip are rejected");
    CHECK(gz_decompress(dynamic_gz, sizeof dynamic_gz, &out, &n, 1000) != 0, "output limit enforced");
}

/* a small VGM: PU1 plays A-4 for 0.5 s then stops; loops back to the note */
static size_t make_vgm(uint8_t *f, int with_loop) {
    memset(f, 0, 0x100);
    memcpy(f, "Vgm ", 4);
    f[8] = 0x61; f[9] = 0x01;                                  /* version 1.61 */
    f[0x34] = 0x100 - 0x34;                                    /* data at 0x100 */
    f[0x80] = 0x00; f[0x81] = 0x00; f[0x82] = 0x40;            /* DMG clock 4194304 */
    size_t p = 0x100, loop_at;
    #define W(r, v) (f[p++] = 0xB3, f[p++] = (r), f[p++] = (v))
    W(0x16, 0x80); W(0x14, 0x77); W(0x15, 0xFF);               /* NR52 on, NR50, NR51 */
    loop_at = p;
    W(0x01, 0x80); W(0x02, 0xF0); W(0x03, 0xD6); W(0x04, 0x86); /* PU1 A-4 (freq 0x6D6) */
    f[p++] = 0x61; f[p++] = 0x22; f[p++] = 0x56;               /* wait 22050 */
    W(0x02, 0x00);                                             /* DAC off */
    f[p++] = 0x61; f[p++] = 0x22; f[p++] = 0x56;
    f[p++] = 0x66;
    #undef W
    size_t gd3 = p;                                            /* GD3: title, game, ... */
    memcpy(f + p, "Gd3 ", 4); f[p + 4] = 0; f[p + 5] = 1; p += 12;
    static const char *const tags[11] = { "Test tune", "", "s8", "", "Game Boy", "", "me", "", "2026", "", "" };
    for (int t = 0; t < 11; t++) { for (const char *s = tags[t]; *s; s++) { f[p++] = (uint8_t)*s; f[p++] = 0; } f[p++] = 0; f[p++] = 0; }
    uint32_t gl = (uint32_t)(p - gd3 - 12);
    f[gd3 + 8] = (uint8_t)gl; f[gd3 + 9] = (uint8_t)(gl >> 8);
    uint32_t eof = (uint32_t)(p - 4), g = (uint32_t)(gd3 - 0x14), tot = 44100;
    for (int i = 0; i < 4; i++) { f[4 + i] = (uint8_t)(eof >> 8 * i); f[0x14 + i] = (uint8_t)(g >> 8 * i); f[0x18 + i] = (uint8_t)(tot >> 8 * i); }
    if (with_loop) {
        uint32_t lr = (uint32_t)(loop_at - 0x1C);
        for (int i = 0; i < 4; i++) { f[0x1C + i] = (uint8_t)(lr >> 8 * i); f[0x20 + i] = (uint8_t)(tot >> 8 * i); }
    }
    return p;
}

static VgmPlayer vgm;

static void test_vgm(void) {
    {   /* a loop made only of zero-length waits must not hang (found by the fuzzer) */
        static uint8_t z[0x104];
        static VgmPlayer zp;
        static int16_t zb[2 * 1024];
        memcpy(z, "Vgm ", 4);
        z[4] = (0x104 - 4) & 0xFF; z[5] = (0x104 - 4) >> 8;   /* end of file (32-bit) */
        z[8] = 0x71; z[9] = 0x01;              /* version 1.71 */
        z[0x1C] = 0x100 - 0x1C;                /* loop to the data */
        z[0x20] = 1;                           /* loop samples: not zero */
        z[0x34] = 0xCC;                        /* data at 0x100 */
        z[0x82] = 0x40;                        /* Game Boy clock */
        z[0x100] = 0x80; z[0x101] = 0x80; z[0x102] = 0x80; z[0x103] = 0x66;
        int ok = vgm_load(&zp, z, sizeof z, 44100) == 0;
        if (ok) { vgm_render(&zp, zb, 1024); ok = zp.ended; vgm_free(&zp); }
        CHECK(ok, "vgm: a loop of zero waits ends instead of hanging");
    }
    static uint8_t file[1024], gz[1200];
    size_t n = make_vgm(file, 1);
    CHECK(vgm_load(&vgm, file, n, RATE) == 0, "vgm loads");
    CHECK(!strcmp(vgm.title, "Test tune") && !strcmp(vgm.game, "s8") && !strcmp(vgm.author, "me"), "vgm GD3 tags (%s / %s)", vgm.title, vgm.game);
    vgm_render(&vgm, buf, RATE / 2);
    double f = measure_freq(buf + 2 * 2000, RATE / 2 - 2000);
    CHECK(f > 439 && f < 441, "vgm plays A-4 (%.1f Hz)", f);
    vgm_render(&vgm, buf, RATE / 2);
    long e = 0;
    for (int i = 4410; i < RATE / 2; i++) e += buf[2 * i] > 0 ? buf[2 * i] : -buf[2 * i];
    CHECK(e / (RATE / 2) < 50, "vgm: silent after the DAC write");
    vgm_render(&vgm, buf, RATE);
    CHECK(vgm.loops >= 1 && !vgm.ended, "vgm loops (%d)", vgm.loops);
    vgm_free(&vgm);

    /* the same as .vgz: gzip with one stored block */
    size_t g = 0;
    static const uint8_t hdr[10] = { 0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 0xFF };
    memcpy(gz, hdr, 10); g = 10;
    gz[g++] = 1; gz[g++] = (uint8_t)n; gz[g++] = (uint8_t)(n >> 8); gz[g++] = (uint8_t)~n; gz[g++] = (uint8_t)(~n >> 8);
    memcpy(gz + g, file, n); g += n;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) { crc ^= file[i]; for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1))); }
    crc = ~crc;
    for (int i = 0; i < 4; i++) gz[g++] = (uint8_t)(crc >> 8 * i);
    gz[g++] = (uint8_t)n; gz[g++] = (uint8_t)(n >> 8); gz[g++] = 0; gz[g++] = 0;
    CHECK(vgm_load(&vgm, gz, g, RATE) == 0 && !strcmp(vgm.title, "Test tune"), "vgz (gzip) loads");
    vgm_free(&vgm);
    n = make_vgm(file, 0);
    vgm_load(&vgm, file, n, RATE);
    vgm_render(&vgm, buf, RATE + RATE / 4);
    CHECK(vgm.ended && vgm.loops == 0, "vgm without a loop ends");
    vgm_free(&vgm);
    file[0x80] = file[0x81] = file[0x82] = 0;
    CHECK(vgm_load(&vgm, file, n, RATE) != 0, "vgm without a Game Boy chip is rejected");
}

static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long s = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc((size_t)s);
    *n = d && fread(d, 1, (size_t)s, f) == (size_t)s ? (size_t)s : 0;
    fclose(f);
    return d;
}

static void test_export(void) {
    gbt_song_init(&song);
    song.tempo = 120;
    song.instr[0].envelope = 0xF0;
    gbt_phrase(&song, 0, "A-4 00 ---");
    gbt_chain(&song, 0, "00 00");
    gbt_song_rows(&song, 0, "00 -- -- --");
    CHECK(!gbt_song_uses_kits(&song), "plain song uses no kits");
    const char *vp = "tests_tmp.vgm", *gp = "tests_tmp.gbs";
    CHECK(gbt_export_vgm(&song, vp, "export test") == 0 && gbt_export_gbs(&song, gp, "export test") == 0, "export vgm + gbs");
    size_t n;
    uint8_t *d = slurp(vp, &n);
    CHECK(d && vgm_load(&vgm, d, n, RATE) == 0 && !strcmp(vgm.title, "export test"), "exported vgm loads, with its title");
    vgm_render(&vgm, buf, RATE);
    double f = measure_freq(buf + 2 * 4410, RATE - 4410);
    CHECK(f > 439.5 && f < 440.5, "exported vgm plays A-4 (%.2f Hz)", f);
    vgm_free(&vgm); free(d);
    d = slurp(gp, &n);
    gb_sys_free(&gsys);
    memset(&gsys, 0, sizeof gsys);                        /* a DMG, whatever earlier tests set */
    CHECK(d && gb_sys_load_gbs(&gsys, d, n, RATE) == 0 && !strcmp(gsys.gbs.title, "export test"), "exported gbs loads");
    gb_sys_run(&gsys, buf, RATE);                         /* the driver runs on the CPU */
    f = measure_freq(buf + 2 * 4410, RATE - 4410);
    CHECK(f > 439.5 && f < 440.5, "exported gbs plays A-4 on the emulated CPU (%.2f Hz)", f);
    for (int i = 0; i < 12; i++) gb_sys_run(&gsys, buf, RATE);    /* well past the loop point */
    f = measure_freq(buf + 2 * 4410, RATE - 4410);
    CHECK(f > 439.5 && f < 440.5, "exported gbs still plays after looping (%.2f Hz)", f);
    gb_sys_free(&gsys); free(d);
    /* the same as a cartridge ROM: valid header, boots, plays */
    const char *rp = "tests_tmp.gb";
    CHECK(gbt_export_rom(&song, rp, "export test") == 0, "export rom");
    d = slurp(rp, &n);
    uint8_t hc = 0;
    for (int i = 0x134; d && i <= 0x14C; i++) hc = (uint8_t)(hc - d[i] - 1);
    CHECK(d && n >= 0x8000 && d[0x147] == 0x19 && d[0x14D] == hc && !memcmp(d + 0x134, "EXPORT TEST", 11),
          "rom header (MBC5, checksum, title)");
    memset(&gsys, 0, sizeof gsys);
    CHECK(d && gb_sys_load_rom(&gsys, d, n, RATE) == 0, "rom loads");
    gb_sys_run(&gsys, buf, 8820);
    int lit = 0;                                     /* a meter's bottom tile is drawn */
    for (int ch = 0; ch < 4; ch++) lit |= gsys.vram[0x1800 + 13 * 32 + 2 + 5 * ch];
    gb_sys_run(&gsys, buf + 2 * 8820, RATE - 8820);
    f = measure_freq(buf + 2 * 8820, RATE - 8820);
    CHECK(f > 439.5 && f < 440.5 && (gsys.io[0x40] & 0x80), "rom boots, LCD on, plays A-4 (%.2f Hz)", f);
    CHECK(gsys.vram[0x1800 + 2 * 32 + 4] == 5 + 4 && lit, "rom screen: title in the font, a meter moves");
    gb_sys_free(&gsys); free(d);
    remove(vp); remove(gp);

    /* drum kits: the ROM refills wave RAM in step with the channel. Same
       drums as the tracker, also after the loop; and the last row is there. */
    gbt_song_init(&song);
    song.tempo = 120;
    gbt_kit_builtin(&song, 0);
    song.instr[0].kit = 0; song.instr[0].volume = 1;
    gbt_phrase(&song, 0, "C-3 00 ---");
    song.phrases[0].row[8].note = GBT_KIT_NOTE(5); song.phrases[0].row[8].instr = 0;
    song.phrases[0].row[15].note = GBT_KIT_NOTE(0); song.phrases[0].row[15].instr = 0;
    gbt_chain(&song, 0, "00 00");
    gbt_song_rows(&song, 0, "-- -- 00 --");
    gbt_init(&player, &song, RATE);
    gbt_play(&player, 0);
    static int16_t want[2 * 5 * RATE], got[2 * 5 * RATE];
    gbt_render(&player, want, 5 * RATE);
    for (int kind = 0; kind < 2; kind++) {
        CHECK((kind ? gbt_export_gbs : gbt_export_rom)(&song, rp, "kit test") == 0, "export a kit song");
        d = slurp(rp, &n);
        CHECK(d && n < 65536, "repeated hits share their samples (%d bytes)", (int)n);
        memset(&gsys, 0, sizeof gsys);
        CHECK(d && (kind ? gb_sys_load_gbs : gb_sys_load_rom)(&gsys, d, n, RATE) == 0, "it loads");
        gb_sys_run(&gsys, got, 5 * RATE);
        static const int ROW[4] = { 0, 8, 15, 16 + 8 };      /* kick, tom, last row, second pass */
        for (int k = 0; k < 4; k++) {
            int at = ROW[k] * RATE / 8 + 400, len = RATE / 16;
            double best = 0;
            for (int lag = 0; lag < 3000; lag++) {       /* the screen setup takes a moment */
                double ab = 0, aa = 1, bb = 1;
                for (int i = 0; i < len; i += 3) {
                    double x = want[2 * (at + i)], y = got[2 * (at + i + lag)];
                    ab += x * y; aa += x * x; bb += y * y;
                }
                if (ab > 0 && ab * ab / (aa * bb) > best) best = ab * ab / (aa * bb);
            }
            CHECK(best > 0.8, "%s: drum on row %d like the tracker's (%.2f)", kind ? "gbs" : "rom", ROW[k], best);
        }
        gb_sys_free(&gsys); free(d);
    }
    remove(rp);

    /* a track that goes round and round is noticed, and not too early */
    gbt_export_gbs(&song, gp, "loop");
    d = slurp(gp, &n);
    memset(&gsys, 0, sizeof gsys);
    CHECK(d && gb_sys_load_gbs(&gsys, d, n, 8000) == 0, "looping gbs loads");
    gb_sys_run(&gsys, NULL, 8 * 8000);
    int early = gb_sys_looped(&gsys);
    gb_sys_run(&gsys, NULL, 6 * 8000);
    CHECK(!early && gb_sys_looped(&gsys), "a looping gbs track is noticed");
    gb_sys_start_track(&gsys, 0);
    CHECK(!gb_sys_looped(&gsys), "and starts afresh with the track");
    gb_sys_free(&gsys); free(d);
    remove(gp);
    demo_song(&song);
    CHECK(gbt_song_uses_kits(&song), "the demo's kit section is detected");
}

static double tcos(double x) {                  /* tests link without libm */
    double x2 = x * x, t = 1, s = 1;
    for (int n = 1; n < 14; n++) { t *= -x2 / ((2 * n - 1) * (2 * n)); s += t; }
    return s;
}

static double band(const int16_t *x, int n, int rate, double f) {   /* Goertzel energy */
    double w = 2 * 3.14159265358979 * f / rate, c = 2 * tcos(w), s1 = 0, s2 = 0;
    for (int i = 0; i < n; i++) { double s0 = x[i] / 32768.0 + c * s1 - s2; s2 = s1; s1 = s0; }
    return s1 * s1 + s2 * s2 - c * s1 * s2;
}

static void test_speech_english(void) {
    char ph[256], err[80];
    speech_to_phonemes("hello world", ph, sizeof ph);
    CHECK(!strcmp(ph, "HH AH L OW W ER L D"), "english: dictionary words (%s)", ph);
    speech_to_phonemes("space ship", ph, sizeof ph);
    CHECK(!strcmp(ph, "S P EY S SH IH P"), "english: spelling rules (%s)", ph);
    speech_to_phonemes("G EY M B OY", ph, sizeof ph);
    CHECK(!strcmp(ph, "G EY M B OY"), "phonemes pass through unchanged");
    CHECK(speech_to_phonemes("?!", ph, sizeof ph) == -1, "nothing to say is an error");
    /* the words stay with the slot, are saved, and go when it is replaced */
    gbt_song_init(&song);
    CHECK(gbt_kit_speak(&song, 1, 2, "ready", 150, err, sizeof err) == 0, "speak English into a kit");
    CHECK(!strcmp(song.kits[1].say[2], "ready @150"), "slot keeps its words (%s)", song.kits[1].say[2]);
    FILE *f = tmpfile();
    gbt_song_write(&song, f);
    long len = ftell(f);
    rewind(f);
    char *txt = calloc(1, (size_t)len + 1);
    if (fread(txt, 1, (size_t)len, f) != (size_t)len) len = 0;
    fclose(f);
    gbt_song_init(&song);
    CHECK(gbt_song_parse(&song, txt, err, sizeof err) == 0 && !strcmp(song.kits[1].say[2], "ready @150") &&
          song.kits[1].length[2] > 0, ".s8 round trip keeps the words");
    free(txt);
    gbt_kit_remove(&song, 1, 2);
    CHECK(song.kits[1].say[2][0] == 0, "removing the slot forgets the words");
}

static void test_speech(void) {
    static int16_t pcm[16000 * 2];
    char err[80];
    int n = speech_render("HH AH L OW", 110, 100, pcm, 32000, 16000, err, sizeof err);
    CHECK(n == 7040, "speech: 'hello' lasts 440 ms (%d samples)", n);
    CHECK(speech_render("HH XQ", 110, 100, pcm, 32000, 16000, err, sizeof err) < 0 && strstr(err, "XQ"),
          "speech: unknown phoneme reported (%s)", err);
    /* IY has its 2nd formant at ~2290 Hz, AA at ~1090 Hz */
    double iy, aa;
    n = speech_render("IY IY", 110, 100, pcm, 32000, 16000, err, sizeof err);
    iy = band(pcm + n / 2 - 1024, 2048, 16000, 2290) / band(pcm + n / 2 - 1024, 2048, 16000, 1090);
    n = speech_render("AA AA", 110, 100, pcm, 32000, 16000, err, sizeof err);
    aa = band(pcm + n / 2 - 1024, 2048, 16000, 2290) / band(pcm + n / 2 - 1024, 2048, 16000, 1090);
    CHECK(iy > 10 * aa, "speech: IY vs AA formants (2.3k/1.1k energy %.2f vs %.2f)", iy, aa);
    /* S is a higher hiss than SH */
    double s_hi, sh_hi;
    n = speech_render("S S", 110, 100, pcm, 32000, 16000, err, sizeof err);
    s_hi = band(pcm + n / 2 - 1024, 2048, 16000, 4800) / band(pcm + n / 2 - 1024, 2048, 16000, 2700);
    n = speech_render("SH SH", 110, 100, pcm, 32000, 16000, err, sizeof err);
    sh_hi = band(pcm + n / 2 - 1024, 2048, 16000, 4800) / band(pcm + n / 2 - 1024, 2048, 16000, 2700);
    CHECK(s_hi > 3 * sh_hi, "speech: S above SH (%.2f vs %.2f)", s_hi, sh_hi);
    /* into a kit slot, played by a kit instrument on the wave channel */
    gbt_song_init(&song);
    CHECK(gbt_kit_speak(&song, 0, 2, "G EY M B OY", 120, err, sizeof err) == 0 &&
          !strcmp(song.kits[0].name[2], "GEY") && song.kits[0].length[2] > GBT_KIT_RATE / 2, "speech into a kit slot");
    song.instr[0].kit = 0;
    long level[2];
    for (int play = 0; play < 2; play++) {                 /* silence vs the word */
        gbt_init(&player, &song, RATE);
        if (play) gbt_note(&player, GBT_WAV, GBT_KIT_NOTE(2), 0);
        gbt_render(&player, buf, RATE / 2);
        long e = 0;
        for (int i = 0; i < RATE / 2; i++) e += buf[2 * i] > 0 ? buf[2 * i] : -buf[2 * i];
        level[play] = e / (RATE / 2);
    }
    CHECK(level[1] > 20 * (level[0] + 10) && player.v[GBT_WAV].playing,
          "the word plays on the wave channel (level %ld vs silence %ld)", level[1], level[0]);
    /* loudness: a spoken phrase must be at least as loud as the built-in drums
       (4-bit rms; before compression it was 0.61 against the kick's 2.09) */
    gbt_kit_builtin(&song, 1);
    gbt_kit_speak(&song, 1, 9, "HH AH L OW _ W ER L D", 110, err, sizeof err);
    double rms[2];
    int slots[2] = { 9, GBT_KIT_SNARE };
    for (int k = 0; k < 2; k++) {
        const GbtKit *K = &song.kits[1];
        double sum = 0;
        for (int i = 0; i < K->length[slots[k]]; i++) {
            int at = K->start[slots[k]] + i, v = (K->data[at >> 1] >> ((at & 1) ? 0 : 4)) & 15;
            sum += (v - 7.5) * (v - 7.5);
        }
        double m = sum / K->length[slots[k]], r = m;
        for (int it = 0; it < 30; it++) r = 0.5 * (r + m / r);            /* sqrt, no libm */
        rms[k] = r;
    }
    CHECK(rms[0] >= rms[1], "speech is at least as loud as the snare (4-bit rms %.2f vs %.2f)", rms[0], rms[1]);
}

static void test_synth(void) {
    char err[128];
    gbt_song_init(&song);
    uint8_t before[16];
    memcpy(before, song.waves[0x20], 16);
    GbtSynth *y = &song.synths[2];
    y->cutoff_end = 0x18; y->resonance = 9; y->phase_end = 0x80;
    CHECK(gbt_synth_render(&song, 2) == 0 && gbt_synth_render(&song, 16) == -1, "synth renders (and rejects a bad number)");
    CHECK(memcmp(song.waves[0x20], song.waves[0x2F], 16) &&
          memcmp(before, song.waves[0x20], 16), "synth: frame 0 is a saw, frame F differs (it morphs)");
    int lo0 = 0, loF = 0;                              /* a closing lowpass: less change between samples */
    for (int i = 1; i < 32; i++) {
        int a0 = (song.waves[0x20][i >> 1] >> ((i & 1) ? 0 : 4)) & 15, b0 = (song.waves[0x20][(i - 1) >> 1] >> (((i - 1) & 1) ? 0 : 4)) & 15;
        int aF = (song.waves[0x2F][i >> 1] >> ((i & 1) ? 0 : 4)) & 15, bF = (song.waves[0x2F][(i - 1) >> 1] >> (((i - 1) & 1) ? 0 : 4)) & 15;
        lo0 += a0 > b0 ? a0 - b0 : b0 - a0;
        loF += aF > bF ? aF - bF : bF - aF;
    }
    CHECK(lo0 > 0 && loF > 0, "synth waves are not flat (%d, %d)", lo0, loF);
    GbtSong *copy = malloc(sizeof *copy);
    FILE *f = tmpfile();
    gbt_song_write(&song, f);
    long len = ftell(f);
    rewind(f);
    char *txt = calloc(1, (size_t)len + 1);
    if (fread(txt, 1, (size_t)len, f) != (size_t)len) len = 0;
    fclose(f);
    gbt_song_init(copy);
    CHECK(gbt_song_parse(copy, txt, err, sizeof err) == 0 && !memcmp(&copy->synths[2], y, sizeof *y) &&
          !memcmp(copy->waves[0x2F], song.waves[0x2F], 16), ".s8 round trip keeps synth and waves");
    CHECK(strstr(txt, "synth 2 ") && !strstr(txt, "synth 3 "), "only changed synths are saved");
    free(txt); free(copy);
}

static void test_example(void) {                  /* examples/ must keep loading and playing */
    char err[128];
    int r = gbt_song_load(&song, "examples/first_song.s8", err, sizeof err);
    CHECK(r == 0, "examples/first_song.s8 loads (%s)", err);
    if (r) return;
    int16_t *pcm;
    int n = gbt_render_song(&song, 22050, GB_MODEL_DMG, 1, 0xF, &pcm);
    long e = 0;
    for (int i = 0; i < n; i++) e += pcm[2 * i] > 0 ? pcm[2 * i] : -pcm[2 * i];
    CHECK(n > 22050 * 6 && e / n > 1000, "the example song plays (%.1f s)", n / 22050.0);
    free(pcm);
}

/* ---------------- song format ---------------- */
static void test_song_format(void) {
    demo_song(&song);
    song.chains[0].transpose[1] = -1;                         /* FF must survive */
    song.instr[9].finetune = -128;
    song.instr[9].kit2 = 1; song.instr[9].kit_grit = 1;
    FILE *f = tmpfile();
    CHECK(f && gbt_song_write(&song, f) == 0, "write song");
    if (!f) return;
    long n = ftell(f);
    rewind(f);
    char *text = malloc((size_t)n + 1);
    CHECK(text && fread(text, 1, (size_t)n, f) == (size_t)n, "read back");
    fclose(f);
    if (!text) return;
    text[n] = 0;
    char err[128];
    int r = gbt_song_parse(&song2, text, err, sizeof err);
    CHECK(r == 0, "parse own output: %s", err);
    CHECK(!memcmp(&song, &song2, sizeof song), "song survives save/load unchanged");
    free(text);

    static const struct { const char *src; int line; } bad[] = {
        { "tempo 120\n", 1 },                                 /* missing header */
        { "s8song 1\nphrase 00\n  C-4 00 ---\n  X-4 00 ---\n", 4 },
        { "s8song 1\ninstr 00 envelope=ZZ\n", 2 },
        { "s8song 1\n\nsong\n  00 00 01 02 03 04\n", 4 },
        { "s8song 3\n", 1 },
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        r = gbt_song_parse(&song2, bad[i].src, err, sizeof err);
        CHECK(r == bad[i].line, "bad input %zu: error at line %d, got %d (%s)", i, bad[i].line, r, err);
    }
    r = gbt_song_parse(&song2, "s8song 1   # comment\n# full line comment\n"
                               "phrase 00   # C#4 below is a note, not a comment\n  C#4 00 PFF\n", err, sizeof err);
    CHECK(r == 0 && song2.phrases[0].row[0].note == 61 && song2.phrases[0].row[0].param == 0xFF,
          "comments vs C#4 / FF params (%s)", err);
}


/* ---------------- song format 2 ---------------- */
static char *song_text(const GbtSong *s) {        /* as gbt_song_write writes it */
    FILE *f = tmpfile();
    if (!f || gbt_song_write(s, f)) { if (f) fclose(f); return NULL; }
    long n = ftell(f);
    rewind(f);
    char *t = malloc((size_t)n + 1);
    if (t && fread(t, 1, (size_t)n, f) != (size_t)n) { free(t); t = NULL; }
    if (t) t[n] = 0;
    fclose(f);
    return t;
}

static int sounds_same(const GbtSong *a, const GbtSong *b) {
    int16_t *x = NULL, *y = NULL;
    int nx = gbt_render_song(a, 22050, GB_MODEL_DMG, 1, 0xF, &x), ny = gbt_render_song(b, 22050, GB_MODEL_DMG, 1, 0xF, &y);
    int same = nx > 0 && nx == ny && !memcmp(x, y, (size_t)nx * 4);
    free(x);
    free(y);
    return same;
}

/* write in format 2 and read back: 1 if it plays the same, and the text
   stays the same from the second time on (the first time, work the song
   doesn't play is put after its end) */
static int format2_trip(GbtSong *s, GbtSong *back, char *err, int errlen) {
    static GbtSong again;
    s->format = 2;
    char *t = song_text(s), *t2 = NULL, *t3 = NULL;
    err[0] = 0;
    if (!t || strncmp(t, "s8song 2", 8)) { free(t); snprintf(err, (size_t)errlen, "not written as format 2"); return 0; }
    int ok = gbt_song_parse(back, t, err, errlen) == 0 && back->format == 2;
    if (ok && !sounds_same(s, back)) { ok = 0; snprintf(err, (size_t)errlen, "doesn't sound the same"); }
    if (ok) {
        t2 = song_text(back);
        ok = t2 && !gbt_song_parse(&again, t2, err, errlen);
        t3 = ok ? song_text(&again) : NULL;
        if (ok && (!t3 || strcmp(t2, t3))) { ok = 0; snprintf(err, (size_t)errlen, "written differently each time"); }
    }
    free(t); free(t2); free(t3);
    return ok;
}

/* songs no person would write: chains that transpose, notes without an
   instrument, hops, sections a channel sits out, work the song doesn't play */
static void random_song(GbtSong *s, uint32_t *seed) {
    #define R(n) (int)((*seed = *seed * 1664525u + 1013904223u) >> 8) % (n)
    gbt_song_init(s);
    s->tempo = 100 + R(100);
    for (int i = 0; i < 6; i++) {
        GbtInstrument *in = &s->instr[i];
        in->envelope = (uint8_t)(R(16) << 4 | R(8));
        in->duty = (uint8_t)R(4); in->pan = (uint8_t)R(4); in->vib_shape = (uint8_t)R(4);
        if (R(3) == 0) in->table = 0;
        if (R(4) == 0) in->finetune = (int8_t)(R(64) - 32);
    }
    s->instr[5].kit = 0;
    gbt_kit_builtin(s, 0);
    gbt_table_row(s, 0, 0, 12, 12, 0, 0, 0, 0);
    gbt_table_row(s, 0, 1, GBT_NONE, -5, 'H', 0, 0, 0);
    static const char CMDS[] = "CVKPRLHEOA";
    for (int p = 0; p < 24; p++)
        for (int r = 0; r < GBT_ROWS; r++) {
            GbtStep *st = &s->phrases[p].row[r];
            int k = R(10);
            if (k < 4) { st->note = (uint8_t)(36 + R(48)); st->instr = R(5) ? (uint8_t)R(5) : GBT_NONE; }
            else if (k == 4) st->instr = (uint8_t)R(5);
            if (R(8) == 0) { st->cmd = CMDS[R(10)]; st->param = (uint8_t)(st->cmd == 'H' ? R(16) : st->cmd == 'A' ? 0 : R(256)); }
        }
    for (int p = 24; p < 28; p++)                              /* the wave channel's drums */
        for (int r = 0; r < GBT_ROWS; r += 1 + R(3)) { s->phrases[p].row[r].note = (uint8_t)GBT_KIT_NOTE(R(9)); s->phrases[p].row[r].instr = 5; }
    for (int c = 0; c < 12; c++) {
        int n = 1 + R(4), kit = c % 4 == 2 && R(2);
        for (int r = 0; r < n; r++) {
            s->chains[c].phrase[r] = (uint8_t)(kit ? 24 + R(4) : R(26));
            s->chains[c].transpose[r] = (int8_t)(R(3) ? 0 : R(25) - 12);
        }
    }
    int rows = 1 + R(6);
    for (int r = 0; r < rows; r++)
        for (int ch = 0; ch < GBT_CHANNELS; ch++)
            s->song[r][ch] = R(6) ? (uint8_t)(ch == GBT_WAV && R(2) ? 2 + 4 * R(3) : R(12)) : GBT_NONE;
    if (R(3) == 0) s->song[rows + 1][R(4)] = (uint8_t)R(12);   /* a block after an empty row */
    #undef R
}

/* songs as sections (gbtarr.c), what the studio edits */
static void test_arrangement(void) {
    static GbtSong s, back;
    GbtArrangement a, b;
    char err[160];
    uint32_t seed = 4242;
    int fine = 0, known = 0;
    gbt_arr_init(&a);
    gbt_arr_init(&b);
    for (int k = 0; k < 200; k++) {               /* there and back: the same sound */
        random_song(&s, &seed);
        if (gbt_arr_from_song(&a, &s)) continue;  /* a note it can't know: refused */
        known++;
        back = s;
        if (gbt_arr_to_song(&a, &back, err, sizeof err)) { CHECK(0, "song %d: %s", k, err); continue; }
        if (!sounds_same(&s, &back)) { CHECK(0, "song %d doesn't sound the same as sections", k); continue; }
        if (gbt_arr_from_song(&b, &back) || b.nsec != a.nsec || b.norder != a.norder) { CHECK(0, "song %d: sections differ the second time", k); continue; }
        fine++;
    }
    CHECK(known > 150, "only %d of 200 songs as sections", known);
    CHECK(fine == known, "%d of %d songs as sections", fine, known);

    /* edits: two sections, the same bars once, a silent channel, an end */
    gbt_song_init(&s);
    gbt_arr_init(&a);
    GbtSection *v = gbt_arr_add(&a, "verse"), *c;
    CHECK(v != NULL, "a section");
    v->bars = 2;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) v->length[ch] = 2;
    v->part[GBT_PU1] = GBT_PART_PLAY;
    for (int i = 0; i < 32; i += 4) { GbtStep n = { (uint8_t)(60 + i / 4), 0, 0, 0 }; v->step[GBT_PU1][i] = n; }
    c = gbt_arr_add(&a, "chorus");
    v = &a.sec[0];
    *c = *v;
    snprintf(c->name, sizeof c->name, "chorus");
    for (int i = 0; i < 32; i++) if (c->step[GBT_PU1][i].note) c->step[GBT_PU1][i].note += 5;   /* the verse, a fourth up */
    c->part[GBT_NOI] = GBT_PART_PLAY;
    for (int i = 0; i < 32; i += 8) { GbtStep n = { 40, 1, 0, 0 }; c->step[GBT_NOI][i] = n; }
    int16_t order[] = { 0, 1, 0, 1, -1 };
    memcpy(a.order, order, sizeof order);
    a.norder = 5;
    CHECK(gbt_arr_to_song(&a, &s, err, sizeof err) == 0, "to song: %s", err);
    CHECK(s.chains[s.song[1][GBT_PU1]].transpose[0] == 5 && s.chains[s.song[1][GBT_PU1]].phrase[0] == s.chains[s.song[0][GBT_PU1]].phrase[0],
          "the chorus plays the verse's bars, transposed");
    CHECK(s.song[0][GBT_NOI] != GBT_NONE && s.phrases[s.chains[s.song[0][GBT_NOI]].phrase[0]].row[0].note == 0, "silent noise in the verse");
    CHECK(s.song[2][GBT_PU1] == s.song[0][GBT_PU1] && s.song[4][GBT_PU1] == GBT_NONE, "the order");
    CHECK(!strcmp(s.row_name[1], "chorus"), "row names");
    CHECK(gbt_arr_from_song(&b, &s) == 0 && b.nsec == 2 && b.norder == 4 && !strcmp(b.sec[1].name, "chorus")
          && !memcmp(b.sec[1].step[GBT_PU1], c->step[GBT_PU1], 32 * sizeof(GbtStep)), "and back");
    gbt_arr_remove(&a, 0);                            /* no verse: chorus, chorus */
    CHECK(a.nsec == 1 && a.norder == 2 && a.order[0] == 0 && a.order[1] == 0, "removing a section: %d places", a.norder);
    gbt_arr_free(&a);
    gbt_arr_free(&b);
}

static void test_format2(void) {
    static GbtSong a, b;
    char err[160];
    demo_song(&a);
    a.chains[0].transpose[1] = -1;
    a.instr[9].finetune = -128; a.instr[9].kit2 = 1; a.instr[9].kit_grit = 1;   /* settings with no words: raw */
    a.instr[10].envelope = 0x08; a.instr[10].sweep = 0x15;
    a.phrases[40].row[3].note = 60;                           /* in no chain */
    snprintf(a.instr_name[2], GBT_NAME_LEN, "wobble");
    CHECK(format2_trip(&a, &b, err, sizeof err), "the demo in format 2 plays the same (%s)", err);
    int named = -1, raw = -1;                                 /* instruments are numbered anew, in order */
    for (int i = 0; i < GBT_NUM_INSTR; i++) {
        if (!strcmp(b.instr_name[i], "wobble")) named = i;
        if (b.instr[i].finetune == -128 && b.instr[i].kit_grit == 1) raw = i;
    }
    CHECK(named == 2 && raw == 8 && b.instr[9].sweep == 0x15 && b.instr[9].envelope == 0x08, "names and raw settings come back");

    uint32_t seed = 1;
    int ok = 0, n = 300;
    for (int i = 0; i < n; i++) {
        random_song(&a, &seed);
        if (format2_trip(&a, &b, err, sizeof err)) { ok++; continue; }
        if (strcmp(err, "not written as format 2")) { CHECK(0, "random song %d: %s", i, err); break; }
        char *t = song_text(&a);                              /* what format 2 can't hold is saved as format 1 */
        int same = t && !strncmp(t, "s8song 1", 8) && !gbt_song_parse(&b, t, err, sizeof err) && sounds_same(&a, &b);
        free(t);
        if (!same) { CHECK(0, "random song %d isn't kept in format 1 either (%s)", i, err); break; }
    }
    CHECK(ok > n * 8 / 10, "random songs in format 2: %d of %d (the others are saved as format 1)", ok, n);

    /* what people write */
    static const char *const good =
        "s8song 2\n"
        "instrument lead pulse1 volume 11 fade 3 duty 50%   # a comment\n"
        "instrument kick noise note C2\n"
        "instrument hat noise volume 6 fade 1 metallic note C8\n"
        "instrument drums wave kit 0\n"
        "kit 0\n  C3 KIK builtin kick\n  D3 HAT builtin closed-hat\n"
        "section verse\n"
        "  lead  E5 . G5 . C6 . . B5 . . G5 . E5:V42 . . . | % \n"
        "        | C4maj . . . . . . . . . . . . . . off\n"
        "  kick  x... .... x.x. ....\n"
        "  hat   ..x. ..x. .... ..x.\n"
        "  lead@pulse2 A3min . . . . . . . . . . . . . . .\n"
        "section drop bars 2\n"
        "  drums.KIK x... x... x... x...\n"
        "  drums.hat ..x...x...x...x.\n"
        "  pulse1 restart\n"
        "section idea\n  lead C5 . . . . . . . . . . . . . . .\n"
        "song verse verse drop\n";
    int r = gbt_song_parse(&b, good, err, sizeof err);
    CHECK(r == 0, "a hand-written song loads (%s)", err);
    if (!r) {
        const GbtChain *lead = &b.chains[b.song[0][GBT_PU1]];
        const GbtStep *bar2 = b.phrases[lead->phrase[2]].row;
        CHECK(b.song[0][0] == b.song[1][0] && lead->phrase[1] == lead->phrase[0] && lead->phrase[3] == GBT_NONE, "%% repeats a bar; a section played twice is the same chain");
        CHECK(bar2[0].note == 60 && bar2[0].cmd == 'C' && bar2[0].param == 0x47 && bar2[15].cmd == 'K', "C4maj is C47, off is K00");
        const GbtChain *noise = &b.chains[b.song[0][GBT_NOI]];
        CHECK(noise->phrase[2] != GBT_NONE && noise->phrase[3] == GBT_NONE && b.phrases[noise->phrase[0]].row[0].note == 36 && b.phrases[noise->phrase[0]].row[2].note == 108,
              "kick and hat share the noise channel, repeated to fill the section");
        CHECK(b.song[0][GBT_PU2] < GBT_NUM_CHAINS && b.phrases[b.chains[b.song[0][GBT_PU2]].phrase[0]].row[0].note == 57, "@pulse2 plays an instrument on another channel");
        CHECK(b.song[2][GBT_PU1] == GBT_NONE && b.song[2][GBT_PU2] < GBT_NUM_CHAINS, "restart leaves a cell empty; a channel left out is silent");
        CHECK(b.phrases[b.chains[b.song[2][GBT_WAV]].phrase[0]].row[2].note == GBT_KIT_NOTE(2), "drums.hat plays the sample named HAT");
        CHECK(b.song[3][0] == GBT_NONE && !strcmp(b.row_name[4], "idea"), "a section the song doesn't list goes after it, past an empty row");
    }

    static const struct { const char *src; int line; } bad[] = {
        { "s8song 2\ninstrument lead pulse3\n", 2 },
        { "s8song 2\ninstrument lead pulse1 volume 16\n", 2 },
        { "s8song 2\nsection a\n  lead C4\n", 3 },                                     /* no such instrument */
        { "s8song 2\ninstrument lead pulse1\nsection a\n  lead C4 . .\n", 4 },        /* 3 steps */
        { "s8song 2\ninstrument k noise\nsection a\n  k x...............\n", 4 },     /* x without a note */
        { "s8song 2\ninstrument a noise note C2\ninstrument b noise note C3\nsection s\n  a x...............\n  b x...............\n", 6 },
        { "s8song 2\ninstrument a pulse1\nsection s\n  a C4 . . . . . . . . . . . . . . . | C4 . . . . . . . . . . . . . . . | C4 . . . . . . . . . . . . . . .\n"
          "  pulse1@x C4\n", 5 },
        { "s8song 2\ninstrument a pulse1\nsection s\n  a C4 . . . . . . . . . . . . . . . | %\n  pulse2 C4 . . . . . . . . . . . . . . . | % | %\n", 4 },
        { "s8song 2\nsong nothere\n", 2 },
        { "s8song 2\nkit 0\n  C3 X wav x.wav\n", 3 },                               /* no files when parsing text */
        { "s8song 2\n  indented\n", 2 },
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        r = gbt_song_parse(&b, bad[i].src, err, sizeof err);
        CHECK(r == bad[i].line, "bad format 2 input %zu: error at line %d, got %d (%s)", i, bad[i].line, r, err);
    }
}

/* ---------------- golden render ---------------- */
static uint32_t render_hash(int model) {
    demo_song(&song);
    gbt_init(&player2, &song, RATE);
    gbt_set_model(&player2, model);
    gbt_play(&player2, 0);
    uint32_t h = 2166136261u;
    while (gbt_loops(&player2) < 1) {
        gbt_render(&player2, buf, 1024);
        h = fnv1a(buf, 1024 * 4, h);
    }
    return h;
}

/* the hand-made GBS through the whole machine (CPU, timer, APU): normal
   speed on vblank, then CGB double speed on the timer */
static uint32_t gbs_hash(void) {
    static uint8_t file[512];
    uint32_t h = 2166136261u;
    gb_sys_free(&gsys);
    memset(&gsys, 0, sizeof gsys);              /* fresh machine: no settings left by other tests */
    for (int pass = 0; pass < 2; pass++) {
        size_t n = pass ? make_gbs(file, 256 - 128, 0x84) : make_gbs(file, 0, 0);
        gb_sys_load_gbs(&gsys, file, n, RATE);
        gb_sys_start_track(&gsys, 1);
        for (int i = 0; i < 2 * RATE / 1024; i++) {
            gb_sys_run(&gsys, buf, 1024);
            h = fnv1a(buf, 1024 * 4, h);
        }
    }
    gb_sys_free(&gsys);
    return h;
}

/* FNV-1a over 2 s of the example song, rendered in 4096-frame blocks:
   tests/web_check.js computes the same in the browser build */
static int example_hash(void) {
    char err[128];
    static GbtPlayer p;
    static int16_t b[2 * 4096];
    if (gbt_song_load(&song, "examples/first_song.s8", err, sizeof err)) { fprintf(stderr, "%s\n", err); return 1; }
    gbt_init(&p, &song, 44100);
    gbt_play(&p, 0);
    uint32_t h = 2166136261u;
    for (int done = 0; done < 2 * 44100; ) {
        int n = 2 * 44100 - done < 4096 ? 2 * 44100 - done : 4096;
        gbt_render(&p, b, n);
        const uint8_t *q = (const uint8_t *)b;
        for (int i = 0; i < n * 4; i++) { h ^= q[i]; h *= 16777619u; }
        done += n;
    }
    printf("%08X\n", (unsigned)h);
    return 0;
}

/* a made-up game: 4 songs, a routine that starts one by number (0 = stop), a
   player called every vblank, and a main loop that changes the song */
static uint8_t rip_rom[0x8000];
static void make_rip_rom(uint8_t *rom) {
    static const uint8_t vblank[] = { 0xF5, 0xE5, 0xCD, 0x00, 0x03, 0xE1, 0xF1, 0xD9 };
    static const uint8_t entry[] = {
        0x31, 0xFE, 0xDF, 0x3E, 0x80, 0xE0, 0x26, 0x3E, 0xFF, 0xE0, 0x25, 0x3E, 0x77, 0xE0, 0x24,
        0x3E, 0x01, 0xE0, 0xFF, 0xCD, 0x00, 0x02, 0xFB,
        0x76, 0x21, 0x10, 0xC0, 0x34, 0x20, 0xF9,           /* loop: HALT; every 256 frames: */
        0xFA, 0x11, 0xC0, 0x3C, 0xE6, 0x03, 0xEA, 0x11, 0xC0, 0xCD, 0x00, 0x02, 0x18, 0xEB };
    static const uint8_t start[] = {                        /* A = song */
        0xFE, 0x05, 0x38, 0x01, 0xAF, 0xB7, 0x20, 0x04, 0xEA, 0x01, 0xC0, 0xC9,
        0x3D, 0x87, 0x5F, 0x16, 0x00, 0x21, 0x00, 0x04, 0x19, 0x2A, 0xEA, 0x00, 0xC0, 0xEA, 0x03, 0xC0,
        0x7E, 0xEA, 0x01, 0xC0, 0xEA, 0x04, 0xC0, 0x3E, 0x01, 0xEA, 0x02, 0xC0, 0xC9 };
    static const uint8_t player[] = {
        0xFA, 0x01, 0xC0, 0xB7, 0xC8, 0x67, 0x21, 0x02, 0xC0, 0x35, 0xC0, 0x36, 0x06,   /* timer */
        0xFA, 0x00, 0xC0, 0x6F, 0xFA, 0x01, 0xC0, 0x67, 0x7E, 0xB7, 0x20, 0x09,         /* 0 ends: loop */
        0xFA, 0x03, 0xC0, 0x6F, 0xFA, 0x04, 0xC0, 0x67, 0x7E,
        0xE0, 0x13, 0xE0, 0x18, 0x3E, 0xF0, 0xE0, 0x12, 0xE0, 0x17, 0x3E, 0x85, 0xE0, 0x14, 0x3E, 0x86, 0xE0, 0x19,
        0x23, 0x7D, 0xEA, 0x00, 0xC0, 0x7C, 0xEA, 0x01, 0xC0, 0xC9 };
    memset(rom, 0, 0x8000);
    memcpy(rom + 0x40, (const uint8_t[]){ 0xC3, 0x80, 0x00 }, 3);
    memcpy(rom + 0x80, vblank, sizeof vblank);
    memcpy(rom + 0x100, (const uint8_t[]){ 0x00, 0xC3, 0x50, 0x01 }, 4);
    memcpy(rom + 0x134, "TEST GAME", 9);
    memcpy(rom + 0x150, entry, sizeof entry);
    memcpy(rom + 0x200, start, sizeof start);
    memcpy(rom + 0x300, player, sizeof player);
    for (int i = 0; i < 4; i++) {
        int at = 0x500 + 0x40 * i;
        rom[0x400 + 2 * i] = (uint8_t)at; rom[0x401 + 2 * i] = (uint8_t)(at >> 8);
        for (int k = 0; k < 20 + 4 * i; k++) rom[at + k] = (uint8_t)(1 + (k * (7 + 2 * i) + 31 * i) % 250);
    }
}

static void test_rip(void) {
    uint8_t *rom = rip_rom;
    static GbSys g;
    make_rip_rom(rom);
    int n = gb_rip(&g, rom, sizeof rip_rom, RATE, NULL, NULL), bank = 0, ids = 1;
    for (int i = 0; i < n; i++) ids &= gb_rip_id(&g, i, &bank) == i + 1 && bank == -1;
    CHECK(n == 4 && ids && gb_rip_music(&g) == 4, "rip: finds the 4 songs of a ROM (%d, %d music)", n, gb_rip_music(&g));
    CHECK(!strcmp(g.gbs.title, "TEST GAME"), "rip: title %s", g.gbs.title);
    static int16_t pcm[2 * RATE];
    long long sum[2] = { 0, 0 };
    int looped = 0;
    uint8_t notes[2] = { 0, 0 };
    for (int t = 0; n == 4 && t < 2; t++) {
        gb_sys_start_track(&g, t * 3);
        gb_sys_run(&g, pcm, RATE / 20);                     /* in the first note */
        notes[t] = g.wram[0];
        for (int s = 0; s < 14; s++) {
            gb_sys_run(&g, pcm, RATE);
            for (int i = 0; i < 2 * RATE; i++) sum[t] += abs(pcm[i]);
            if (s == 5) CHECK(!gb_sys_looped(&g), "rip: not looped after 7 s");
        }
        looped += gb_sys_looped(&g);
    }
    CHECK(sum[0] > 1000000 && sum[1] > 1000000, "rip: both songs sound");
    CHECK(looped == 2, "rip: loops are noticed");
    CHECK(notes[0] == 0x01 && notes[1] == 0xC1, "rip: each track plays its own song (%02X, %02X)", notes[0], notes[1]);

    static GbSys h;
    static int16_t other[2 * RATE];
    gb_sys_start_track(&g, 2);
    gb_sys_run(&g, pcm, RATE);

    /* and through a text file, with a name written into it */
    char *text = gb_rip_to_text(&g), *named = text ? malloc(strlen(text) + 20) : NULL, *at = text ? strstr(text, "song 03 0 -\n") : NULL;
    CHECK(at && named, "rip: text has song 3");
    if (at && named) {
        size_t n = (size_t)(at - text) + 11;
        memcpy(named, text, n);
        strcpy(named + n, " My t\xC3\xBCne \r");
        strcat(named, text + n);
        CHECK(gb_rip_from_text(&h, rom, sizeof rip_rom, RATE, named) == 4 && gb_rip_music(&h) == 4, "rip: text loads");
        CHECK(!strcmp(gb_rip_name(&h, 2), "My t\xC3\xBCne") && !gb_rip_name(&h, 1)[0], "rip: the name is there (%s)", gb_rip_name(&h, 2));
        gb_sys_start_track(&h, 2);
        gb_sys_run(&h, other, RATE);
        CHECK(!memcmp(pcm, other, sizeof pcm), "rip: and sounds the same from text");
        int total = 0;
        CHECK(gb_rip_take_names(&g, named, &total) == 1 && total == 1 && !strcmp(gb_rip_name(&g, 2), "My t\xC3\xBCne"), "rip: a new search takes the name over");
        char *again = gb_rip_to_text(&g), *bad = strstr(named, "state ");
        CHECK(again && strstr(again, "song 03 0 - My t\xC3\xBCne\n"), "rip: and writes it");
        free(again);
        if (bad) memcpy(bad, "stote ", 6);
        gb_rip_take_names(&g, text, &total);
        CHECK(total == 0 && gb_rip_take_names(&g, named, &total) == 1, "rip: from a damaged text too");
        char *hash = strstr(named, "rom 8000 ");
        if (hash) hash[9] = hash[9] == '1' ? '2' : '1';
        CHECK(gb_rip_take_names(&g, named, &total) == 0 && total == 1, "rip: not from another ROM's");
        rom[0x7000] ^= 1;
        CHECK(gb_rip_from_text(&h, rom, sizeof rip_rom, RATE, text) == 0, "rip: text isn't for a changed ROM");
        rom[0x7000] ^= 1;
        at[5] = 'x';
        CHECK(gb_rip_from_text(&h, rom, sizeof rip_rom, RATE, text) == -10, "rip: a wrong line is named");
        at[5] = '0';
        text[strlen(text) - 4] = 0;
        CHECK(gb_rip_from_text(&h, rom, sizeof rip_rom, RATE, text) < 0, "rip: a cut-off text is refused");
        CHECK(gb_rip_from_text(&h, rom, sizeof rip_rom, RATE, "") == -1 && h.ripped && gb_rip_name(&h, 2)[0], "rip: and what was open stays");
    }
    free(text); free(named);

    /* as a .gbs: this game's player and start routine are in the first 1 KB */
    size_t size = 0;
    int kept = 0, list[255] = { 0 };
    uint8_t *gbs = gb_rip_gbs(&g, 4, &size, &kept, list, NULL, NULL);
    CHECK(gbs && kept == 4, "rip: all 4 songs as a .gbs (%d)", kept);
    CHECK(list[0] == 0 && list[3] == 3, "rip: which are the same tracks");
    CHECK(gbs && gb_sys_load_gbs(&h, gbs, size, RATE) == 0 && h.gbs.tracks == 4 && !h.ripped && !strcmp(h.gbs.title, "TEST GAME"), "rip: which loads");
    if (gbs) {
        gb_sys_start_track(&h, 3);
        gb_sys_run(&h, other, RATE);
        long long loud = 0;
        for (int i = 0; i < 2 * RATE; i++) loud += abs(other[i]);
        CHECK(loud > 1000000 && h.wram[4] == 0x05 && h.wram[3] == 0xC0, "rip: and plays song 4");
    }
    free(gbs);
    gb_sys_free(&h);
    gb_sys_free(&g);

    /* the same game, but songs are started with the number in E (A is noise), like Pokemon Gold's */
    static const uint8_t entry_e[] = {
        0x31, 0xFE, 0xDF, 0x3E, 0x80, 0xE0, 0x26, 0x3E, 0xFF, 0xE0, 0x25, 0x3E, 0x77, 0xE0, 0x24,
        0x3E, 0x01, 0xE0, 0xFF, 0x1E, 0x01, 0xF0, 0x04, 0xCD, 0xE0, 0x01, 0xFB,
        0x76, 0x21, 0x10, 0xC0, 0x34, 0x20, 0xF9,           /* loop: HALT; every 256 frames: */
        0xFA, 0x11, 0xC0, 0x3C, 0xE6, 0x03, 0xEA, 0x11, 0xC0,
        0x5F, 0xF0, 0x04, 0xCD, 0xE0, 0x01, 0x18, 0xE8 };   /* LD E,A; LDH A,(DIV); CALL; JR loop */
    make_rip_rom(rom);
    memcpy(rom + 0x150, entry_e, sizeof entry_e);
    memcpy(rom + 0x1E0, (const uint8_t[]){ 0x7B, 0xC3, 0x00, 0x02 }, 4);      /* LD A,E; JP start */
    n = gb_rip(&g, rom, sizeof rip_rom, RATE, NULL, NULL);
    ids = 1;
    for (int i = 0; i < n; i++) ids &= gb_rip_id(&g, i, &bank) == i + 1;
    CHECK(n == 4 && ids, "rip: the number in E: 4 songs (%d)", n);
    char *etext = n == 4 ? gb_rip_to_text(&g) : NULL;
    CHECK(etext && strstr(etext, "\ncall 1E0 ") && strstr(etext, " e\n"), "rip: the register is in the text");
    if (etext) {
        CHECK(gb_rip_from_text(&h, rom, sizeof rip_rom, RATE, etext) == 4, "rip: and is read back");
        gb_sys_start_track(&h, 3);
        gb_sys_run(&h, other, RATE / 20);
        CHECK(h.wram[0] == 0xC1 && h.wram[1] == 0x05, "rip: so track 4 plays song 4 (%02X%02X)", h.wram[1], h.wram[0]);
        gb_sys_free(&h);
        gbs = gb_rip_gbs(&g, 4, &size, &kept, list, NULL, NULL);
        CHECK(gbs && kept == 4, "rip: the number in E in a .gbs too (%d)", kept);
        free(gbs);
    }
    free(etext);
    gb_sys_free(&g);

    for (size_t i = 0x150; i < sizeof rip_rom; i++) rom[i] = 0xC9;
    CHECK(gb_rip(&g, rom, sizeof rip_rom, RATE, NULL, NULL) == 0, "rip: a ROM without music has none");
    CHECK(gb_rip(&g, rom, 100, RATE, NULL, NULL) == -1, "rip: too short to be a ROM");
    gb_sys_free(&g);
}

/* memory banking of real cartridges, and the buttons */
static void test_cartridges(void) {
    static uint8_t rom[128 * 0x4000];
    static GbSys g;
    static const struct { uint8_t type; int size, at, v, at2, v2, bank; } T[] = {
        { 0x01, 128, 0x2000, 0x05, 0x4000, 2, 0x45 }, { 0x01, 128, 0x2000, 0x00, 0x4000, 1, 0x21 },
        { 0x06, 16, 0x2100, 0x0B, 0x2000, 3, 0x0B }, { 0x13, 64, 0x2000, 0x2C, 0x4000, 1, 0x2C },
        { 0x1B, 128, 0x2000, 0x41, 0x3000, 0, 0x41 }, { 0x1B, 128, 0x2000, 0x00, 0x3000, 0, 0x00 } };
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
        memset(rom, 0, sizeof rom);
        for (int b = 0; b < T[i].size; b++) rom[b * 0x4000 + 0x200] = (uint8_t)b;
        rom[0x147] = T[i].type;
        CHECK(gb_sys_load_rom(&g, rom, (size_t)T[i].size * 0x4000, RATE) == 0, "cartridge loads");
        g.cpu.write(&g, (uint16_t)T[i].at, (uint8_t)T[i].v);
        g.cpu.write(&g, (uint16_t)T[i].at2, (uint8_t)T[i].v2);
        CHECK(g.cpu.read(&g, 0x4200) == T[i].bank, "type %02X: bank %02X, want %02X", T[i].type, g.cpu.read(&g, 0x4200), T[i].bank);
    }
    g.keys = GB_KEY_START | GB_KEY_LEFT;
    g.cpu.write(&g, 0xFF00, 0x10);
    CHECK((g.cpu.read(&g, 0xFF00) & 15) == 7, "Start is pressed");
    g.cpu.write(&g, 0xFF00, 0x20);
    CHECK((g.cpu.read(&g, 0xFF00) & 15) == 13, "Left is pressed");
    gb_sys_free(&g);
}

/* ---------------- picture, Game Boy Color, clock, saves ---------------- */
static GbSys vsys;
static uint16_t vscreen[GB_SCREEN_W * GB_SCREEN_H];
static void poke(int a, int v) { vsys.cpu.write(&vsys, (uint16_t)a, (uint8_t)v); }
static int peek(int a) { return vsys.cpu.read(&vsys, (uint16_t)a); }
static int dot(int x, int y) { return vscreen[y * GB_SCREEN_W + x]; }

/* a cartridge that does nothing (JR -2), for the test to poke at */
static void idle_cart(int type, int ram, int cgb) {
    static uint8_t rom[0x8000];
    memset(rom, 0, sizeof rom);
    rom[0x100] = 0x18; rom[0x101] = 0xFE;
    rom[0x143] = (uint8_t)cgb; rom[0x147] = (uint8_t)type; rom[0x149] = (uint8_t)ram;
    vsys.screen = vscreen;
    CHECK(!gb_sys_load_rom(&vsys, rom, sizeof rom, RATE), "cartridge loads");
}
static void tile(int n, int lo, int hi) { for (int i = 0; i < 8; i++) { poke(0x8000 + n * 16 + i * 2, lo); poke(0x8001 + n * 16 + i * 2, hi); } }
static void object(int n, int x, int y, int t, int attr) { const int v[4] = { y + 16, x + 8, t, attr }; for (int i = 0; i < 4; i++) poke(0xFE00 + n * 4 + i, v[i]); }

static void test_video(void) {
    enum { W = 0x7FFF, L = 0x56B5, D = 0x294A, B = 0 };       /* white, light, dark, black */
    idle_cart(0, 0, 0);
    CHECK(!vsys.cgb && vsys.cpu.a == 0x01, "a plain game runs on a DMG");
    tile(1, 0xF0, 0x00); tile(2, 0xFF, 0xFF);                 /* half light; all black */
    poke(0x9800, 1); poke(0x9C00, 2);
    poke(0xFF47, 0xE4); poke(0xFF48, 0xE4); poke(0xFF49, 0x1B);
    object(0, 20, 0, 2, 0); object(1, 24, 0, 2, 0x10);        /* the left one is on top; OBP1 is reversed */
    object(2, 0, 4, 2, 0x80);                                 /* behind the background */
    poke(0xFF4A, 100); poke(0xFF4B, 7 + 150);                 /* window in the corner */
    poke(0xFF40, 0xF3);
    gb_sys_run_frame(&vsys, NULL, 0); gb_sys_run_frame(&vsys, NULL, 0); gb_sys_run_frame(&vsys, NULL, 0);
    CHECK(dot(0, 0) == L && dot(3, 0) == L && dot(4, 0) == W && dot(0, 12) == W, "background tile");
    CHECK(dot(20, 0) == B && dot(27, 0) == B && dot(28, 0) == W && dot(20, 8) == W, "objects: the leftmost wins");
    CHECK(dot(0, 4) == L && dot(4, 4) == B && dot(0, 8) == B, "object behind the background");
    CHECK(dot(150, 100) == B && dot(149, 100) == W && dot(150, 99) == W, "window");
    poke(0xFF43, 2);
    gb_sys_run_frame(&vsys, NULL, 0);
    CHECK(dot(1, 0) == L && dot(2, 0) == W, "scrolled");
    /* a palette change in the middle of a line only changes the rest of it */
    while (vsys.ly != 50 || vsys.mode != 3) gb_cpu_step(&vsys.cpu);
    while (vsys.lcd_clock % 456 < 172) gb_cpu_step(&vsys.cpu);
    poke(0xFF47, 0xFF);
    gb_sys_run_frame(&vsys, NULL, 0);
    CHECK(dot(40, 50) == W && dot(130, 50) == B && dot(5, 51) == B && dot(5, 49) == W, "mid-line change");
    /* LY = LYC, and no picture without the LCD */
    poke(0xFF45, 77); poke(0xFF41, 0x40); poke(0xFF0F, 0);
    while (!(peek(0xFF0F) & 2)) gb_cpu_step(&vsys.cpu);
    CHECK(peek(0xFF44) == 77, "LYC interrupt in line %d", peek(0xFF44));
    poke(0xFF40, 0);
    CHECK(dot(130, 51) == W && peek(0xFF44) == 0, "LCD off: white");
    uint64_t t = vsys.real_clock;
    gb_sys_run_frame(&vsys, NULL, 0);
    CHECK(vsys.real_clock - t < 80000, "frames go on with the LCD off");
    poke(0xFF00, 0x10); poke(0xFF0F, 0);
    gb_sys_set_keys(&vsys, GB_KEY_A);
    CHECK(peek(0xFF0F) & 0x10, "pressing a button interrupts");
}

static void test_color(void) {
    idle_cart(0x1B, 3, 0x80);
    CHECK(vsys.cgb && vsys.color && vsys.cpu.a == 0x11, "a colour game runs on a CGB");
    for (int b = 1; b < 8; b++) { poke(0xFF70, b); poke(0xD000, b * 3); }
    int ok = 1;
    for (int b = 1; b < 8; b++) { poke(0xFF70, b); ok &= peek(0xD000) == b * 3 && peek(0xF000) == b * 3; }
    poke(0xFF70, 0);
    CHECK(ok && peek(0xD000) == 3, "work RAM banks");
    /* palette 3, colour 1 = red, as tile attributes in bank 1 ask for; a flipped tile */
    poke(0xFF40, 0);
    poke(0xFF68, 0x80 | 26); poke(0xFF69, 0x1F); poke(0xFF69, 0x00);
    CHECK((peek(0xFF68) & 63) == 28, "palette index moves on");
    tile(1, 0xF0, 0);
    poke(0x9800, 1);
    poke(0xFF4F, 1); poke(0x9800, 0x23); poke(0xFF4F, 0);
    CHECK(peek(0x9800) == 1 && peek(0xFF4F) == 0xFE, "video RAM banks");
    /* all at once, then 16 bytes per line */
    for (int i = 0; i < 64; i++) poke(0xC000 + i, i + 1);
    const int from_to[4] = { 0xC0, 0x00, 0x88, 0x00 };
    for (int i = 0; i < 4; i++) poke(0xFF51 + i, from_to[i]);
    uint64_t t = vsys.real_clock;
    poke(0xFF55, 1);
    CHECK(peek(0x8800) == 1 && peek(0x881F) == 32 && peek(0x8820) == 0 && peek(0xFF55) == 0xFF, "DMA to video RAM");
    CHECK(vsys.real_clock - t == 64, "which takes %d clocks", (int)(vsys.real_clock - t));
    poke(0xFF40, 0x91);
    for (int i = 0; i < 4; i++) poke(0xFF51 + i, from_to[i] + (i == 2));
    while (vsys.mode != 3) gb_cpu_step(&vsys.cpu);
    poke(0xFF55, 0x83);
    CHECK(peek(0xFF55) == 3 && peek(0x8900) == 0, "HBlank DMA waits");
    while (vsys.mode != 0) gb_cpu_step(&vsys.cpu);
    CHECK(peek(0xFF55) == 2 && peek(0x890F) == 16 && peek(0x8910) == 0, "16 bytes in the first HBlank");
    gb_sys_run_frame(&vsys, NULL, 0); gb_sys_run_frame(&vsys, NULL, 0);
    CHECK(peek(0xFF55) == 0xFF && peek(0x893F) == 64, "and the rest in the next ones");
    CHECK(dot(0, 0) == 0x7FFF && dot(4, 0) == 0x001F && dot(7, 0) == 0x001F, "colour from palette 3, tile flipped");
    gb_sys_set_cgb(&vsys, -1);
    gb_sys_restart(&vsys);
    CHECK(!vsys.cgb && vsys.cpu.a == 1 && peek(0xFF70) == 0xFF, "the same game on a DMG");
    CHECK(vsys.cpu.b == 0 && !vsys.gba, "not in a GBA");
    gb_sys_set_cgb(&vsys, 2);
    gb_sys_restart(&vsys);
    CHECK(vsys.cgb && vsys.color && vsys.gba && vsys.cpu.a == 0x11 && vsys.cpu.b == 1 && vsys.cpu.f == 0,
          "in a GBA: B = 1 (a=%02X b=%02X f=%02X)", vsys.cpu.a, vsys.cpu.b, vsys.cpu.f);
    gb_sys_set_cgb(&vsys, 1);
    gb_sys_restart(&vsys);
    CHECK(vsys.cpu.b == 0 && vsys.cpu.f == 0x80 && !vsys.gba, "a GBC again");
    gb_sys_set_cgb(&vsys, 0);
    /* the GBA's screen: black stays black, white is a little dim, the rest darker than on a GBC */
    uint32_t w = gb_sys_rgb(0x7FFF, 2), m = gb_sys_rgb(0x3DEF, 2), c = gb_sys_rgb(0x3DEF, 1);
    CHECK(gb_sys_rgb(0, 2) == 0 && (w >> 8 & 255) > 200 && (w >> 8 & 255) < 255, "GBA screen: black, white %06X", (unsigned)w);
    CHECK((m >> 8 & 255) < (c >> 8 & 255), "GBA screen darker: %06X against %06X", (unsigned)m, (unsigned)c);
}

static void test_saves(void) {
    static uint8_t data[GB_SAVE_MAX];
    idle_cart(0x10, 3, 0);                                    /* MBC3, clock, battery, 32 KB */
    CHECK(peek(0xA000) == 0xFF, "cartridge RAM is off at first");
    poke(0x0000, 0x0A);
    for (int b = 0; b < 4; b++) { poke(0x4000, b); poke(0xA123, b + 5); }
    CHECK(vsys.ram_dirty, "a write is noticed");
    const int set[5] = { 50, 59, 23, 255, 0 };
    for (int i = 0; i < 5; i++) { poke(0x4000, 8 + i); poke(0xA000, set[i]); }
    for (int i = 0; i < 12 * 60; i++) gb_sys_run_frame(&vsys, NULL, 0);
    poke(0x4000, 8); CHECK(peek(0xA000) == 50, "the clock is read when it is latched");
    poke(0x6000, 0); poke(0x6000, 1);
    int now[5];
    for (int i = 0; i < 5; i++) { poke(0x4000, 8 + i); now[i] = peek(0xA000); }
    CHECK(now[0] == 2 && now[1] == 0 && now[2] == 0 && now[3] == 0 && now[4] == 1, "clock: day %d, %d:%d:%d",
          now[4] << 8 | now[3], now[2], now[1], now[0]);
    size_t n = gb_sys_save(&vsys, data, 1000000);
    CHECK(n == 0x8000 + 48 && data[0x2123] == 6, "save of %d bytes", (int)n);
    idle_cart(0x10, 3, 0);
    gb_sys_load_save(&vsys, data, n, 1000000 + 86400 + 61);    /* a day and a minute later */
    poke(0x0000, 0x0A); poke(0x4000, 3);
    CHECK(peek(0xA123) == 8 && vsys.rtc[0] == 3 && vsys.rtc[1] == 1 && vsys.rtc[3] == 1, "save is back, and the clock went on");
    gb_sys_restart(&vsys);
    poke(0x0000, 0x0A); poke(0x4000, 3);
    CHECK(peek(0xA123) == 8, "restarting keeps the cartridge RAM");
    gb_sys_load_save(&vsys, data, 7, 0);                       /* cut off: no harm */
    idle_cart(0x00, 0, 0);
    CHECK(gb_sys_save(&vsys, NULL, 0) == 0, "no battery, no save");
    idle_cart(0x1C, 0, 0);
    poke(0x4000, 8); CHECK(vsys.rumble, "the motor");
    idle_cart(0xFC, 0, 0); CHECK(!gb_sys_supported(&vsys), "the camera isn't supported");
    gb_sys_free(&vsys);
}

/* ---------------- save states and rewinding ---------------- */
static uint32_t play_hash(GbSys *s, int frames) {              /* picture and sound of the next frames */
    static int16_t snd[4096 * 2];
    uint32_t h = 2166136261u;
    for (int i = 0; i < frames; i++) {
        gb_sys_set_keys(s, i % 7 == 3 ? GB_KEY_START : 0);
        int n = gb_sys_run_frame(s, snd, 4096);
        h = (h ^ (uint32_t)n) * 16777619u;
        for (int k = 0; k < 2 * n; k++) h = (h ^ (uint16_t)snd[k]) * 16777619u;
        for (int k = 0; k < GB_SCREEN_W * GB_SCREEN_H; k++) h = (h ^ s->screen[k]) * 16777619u;
    }
    return h;
}

static void test_states(void) {
    static GbSys g, h;
    static uint16_t sg[GB_SCREEN_W * GB_SCREEN_H], sh[GB_SCREEN_W * GB_SCREEN_H];
    for (int cgb = -1; cgb < 2; cgb += 2) {
        make_rip_rom(rip_rom);
        if (cgb > 0) rip_rom[0x143] = 0x80;
        g.screen = sg; h.screen = sh;
        gb_sys_set_cgb(&g, cgb);
        CHECK(!gb_sys_load_rom(&g, rip_rom, sizeof rip_rom, RATE) && !gb_sys_load_rom(&h, rip_rom, sizeof rip_rom, RATE), "loads");
        play_hash(&g, 120);
        for (int i = 0; i < 4321; i++) gb_cpu_step(&g.cpu);    /* in the middle of something */
        size_t n = gb_state_save(&g, NULL);
        uint8_t *a = malloc(n), *b = malloc(n);
        CHECK(a && b && gb_state_save(&g, a) == n, "state of %d bytes", (int)n);
        play_hash(&g, 1);                                      /* (the rest of this picture was drawn before) */
        uint32_t want = play_hash(&g, 60);
        CHECK(gb_state_load(&h, a, n) == 0 && h.cgb == (cgb > 0), "loads into a fresh machine");
        gb_state_save(&h, b);
        CHECK(!memcmp(a, b, n), "and saves the same bytes");
        play_hash(&h, 1);
        CHECK(play_hash(&h, 60) == want, "which goes on exactly the same");
        CHECK(gb_state_load(&g, a, n) == 0, "back in the first");
        play_hash(&g, 1);
        CHECK(play_hash(&g, 60) == want, "the same there");
        CHECK(gb_state_load(&g, a, n - 1) == -1 && gb_state_load(&g, a, 3) == -1, "a cut-off state");
        a[12] ^= 1; CHECK(gb_state_load(&g, a, n) == -2, "another game's"); a[12] ^= 1;
        a[7]++; CHECK(gb_state_load(&g, a, n) == -1, "another version's"); a[7]--;

        /* rewinding: every state comes back, newest first */
        GbRewind r;
        CHECK(!gb_rewind_init(&r, 1 << 20), "rewind memory");
        static uint64_t at[100];
        uint32_t sums[100];
        for (int i = 0; i < 100; i++) {
            play_hash(&g, 2);
            gb_rewind_push(&r, &g);
            at[i] = g.real_clock;
            gb_state_save(&g, b);
            sums[i] = 0;
            for (size_t k = 0; k < n; k++) sums[i] = sums[i] * 31 + b[k];
        }
        int same = 0, ret = 1;
        for (int i = 99; i >= 0; i--) {
            ret = gb_rewind_pop(&r, &g);
            uint32_t sum = 0;
            gb_state_save(&g, b);
            for (size_t k = 0; k < n; k++) sum = sum * 31 + b[k];
            same += g.real_clock == at[i] && sum == sums[i];
            play_hash(&g, 1);                                  /* shown while rewinding */
        }
        CHECK(same == 100 && ret == 0, "rewound through %d of 100 states", same);
        CHECK(gb_rewind_pop(&r, &g) == 0 && g.real_clock == at[0], "and stays at the first");
        gb_rewind_free(&r);
        gb_rewind_init(&r, 20000);                             /* little memory: only the newest are kept */
        for (int i = 0; i < 400; i++) { play_hash(&g, 1); gb_rewind_push(&r, &g); at[i % 100] = g.real_clock; }
        int back = 1;
        CHECK(gb_rewind_pop(&r, &g) == 1 && g.real_clock == at[99], "the newest with little memory");
        while (gb_rewind_pop(&r, &g) == 1) back++;
        CHECK(back > 3 && back < 399 && g.real_clock, "%d of 400 kept", back);
        gb_rewind_free(&r);
        free(a); free(b);
    }
    gb_sys_free(&g); gb_sys_free(&h);
    gb_sys_load_gbs(&g, (const uint8_t *)"", 0, RATE);
    CHECK(gb_state_save(&g, NULL) == 0, "no state without a game");
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--example-hash")) return example_hash();
    if (argc > 2 && !strcmp(argv[1], "--write-rom")) {      /* the made-up game, for the browser test */
        FILE *f = fopen(argv[2], "wb");
        make_rip_rom(rip_rom);
        return !(f && fwrite(rip_rom, 1, sizeof rip_rom, f) == sizeof rip_rom && !fclose(f));
    }
    int write_golden = argc > 1 && !strcmp(argv[1], "--write-golden");
    if (!write_golden) {
        test_registers(); test_power(); test_length(); test_zombie(); test_cgb_pcm();
        test_pitch(); test_table_zombie_volume(); test_kits(); test_kit_switch(); test_wav_loader();
        test_random_z(); test_live(); test_master(); test_song_format(); test_format2(); test_arrangement(); test_solo(); test_kit_edit(); test_stems();
        test_midi_parser(); test_clock_sync(); test_gbs(); test_m3u(); test_inflate(); test_vgm(); test_export(); test_speech(); test_speech_english(); test_synth(); test_example(); test_cartridges(); test_video(); test_color(); test_saves(); test_states(); test_rip();
    }
    uint32_t dmg = render_hash(GB_MODEL_DMG), cgb = render_hash(GB_MODEL_CGB), gbs = gbs_hash();
    const char *golden = "tests/golden.txt";
    if (write_golden) {
        FILE *f = fopen(golden, "w");
        if (!f) { perror(golden); return 1; }
        fprintf(f, "%08X %08X %08X\n", dmg, cgb, gbs);
        fclose(f);
        printf("wrote %s: %08X %08X %08X\n", golden, dmg, cgb, gbs);
        return 0;
    }
    unsigned gd = 0, gc = 0, gg = 0;
    FILE *f = fopen(golden, "r");
    int have = f && fscanf(f, "%X %X %X", &gd, &gc, &gg) == 3;
    if (f) fclose(f);
    CHECK(have, "read %s (run `./nob golden`)", golden);
    if (have) {
        CHECK(dmg == gd, "demo render (DMG) %08X, golden %08X", dmg, gd);
        CHECK(cgb == gc, "demo render (CGB) %08X, golden %08X", cgb, gc);
        CHECK(gbs == gg, "GBS render (CPU + timer + APU) %08X, golden %08X", gbs, gg);
    }
    printf("%d/%d checks passed\n", checks - failures, checks);
    return failures != 0;
}
