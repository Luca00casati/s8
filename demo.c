/* demo.c - the example song, shared by song (WAV export) and play (live). */
#include "demo.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { int e_ = (x); if (e_) { fprintf(stderr, "%s: error at row %d\n", #x, e_); exit(1); } } while (0)

void demo_song(GbtSong *s) {
    gbt_song_init(s);
    s->tempo = 140;

    /* ---- instruments ---- */
    GbtInstrument *lead = &s->instr[0x00];
    lead->envelope = 0xC3; lead->duty = 2; lead->vib_shape = GBT_VIB_SINE;

    GbtInstrument *harm = &s->instr[0x01];
    harm->envelope = 0x84; harm->duty = 1; harm->pan = GBT_PAN_L;

    /* bass: wave synth, 8 frames morphing saw -> sine and back */
    uint8_t saw[32], sine[32];
    gbt_wave_shape(saw, GBT_WAVE_SAW, 0);
    gbt_wave_shape(sine, GBT_WAVE_SINE, 0);
    gbt_wave_morph(s, 0x10, 8, saw, sine);
    GbtInstrument *bass = &s->instr[0x02];
    bass->volume = 1; bass->wave = 0x10; bass->wave_frames = 8;
    bass->wave_speed = 2; bass->wave_loop = GBT_LOOP_PINGPONG;

    /* kick: noise with a fast pitch drop driven by table 00 */
    GbtInstrument *kick = &s->instr[0x03];
    kick->envelope = 0xF2; kick->table = 0x00;
    static const int drop[8] = {24, 14, 8, 4, 0, -4, -8, -12};
    for (int i = 0; i < 8; i++) gbt_table_row(s, 0, i, GBT_NONE, drop[i], 0, 0, 0, 0);
    gbt_table_row(s, 0, 8, GBT_NONE, -12, 'H', 8, 0, 0);       /* hold last row */

    GbtInstrument *snare = &s->instr[0x04];
    snare->envelope = 0xD2;

    GbtInstrument *hat = &s->instr[0x05];
    hat->envelope = 0x61; hat->noise_7bit = 1;

    /* drum kit on the wave channel: synthesised samples in kit 0.
       Notes pick samples: C-3 kick, C#3 snare, D-3 cl.hat, D#3 op.hat,
       E-3 clap, F-3 tom lo, F#3 tom hi, G-3 rim. (gbt_kit_load_wav loads
       your own .wav files into slots instead.) */
    gbt_kit_builtin(s, 0);
    s->instr[0x06].kit = 0;
    s->instr[0x06].volume = 1;
    /* same kit, but table 01 lowers the playback rate: falling toms */
    s->instr[0x07] = s->instr[0x06];
    s->instr[0x07].table = 0x01;
    for (int i = 0; i < 8; i++) gbt_table_row(s, 1, i, GBT_NONE, -i, 0, 0, 0, 0);
    gbt_table_row(s, 1, 8, GBT_NONE, -8, 'H', 8, 0, 0);

    /* ---- phrases: NOTE INSTR CMD, one row per 1/16 ---- */
    CHECK(gbt_phrase(s, 0x00,               /* lead A */
        "E-5 00 ---  --- -- ---  G-5 00 ---  --- -- --- "
        "C-6 00 ---  --- -- ---  B-5 00 ---  --- -- --- "
        "G-5 00 ---  --- -- ---  E-5 00 ---  --- -- --- "
        "D-5 00 V43  --- -- ---  --- -- K00  --- -- ---"));
    CHECK(gbt_phrase(s, 0x01,               /* lead B: slide into D-6 */
        "E-5 00 ---  --- -- ---  G-5 00 ---  --- -- --- "
        "C-6 00 ---  --- -- ---  D-6 00 L03  --- -- --- "
        "E-6 00 ---  --- -- ---  D-6 00 ---  --- -- --- "
        "C-6 00 V53  --- -- ---  --- -- K00  --- -- ---"));
    CHECK(gbt_phrase(s, 0x02,               /* harmony A */
        "E-4 01 ---  --- -- ---  G-4 01 ---  --- -- --- "
        "C-5 01 ---  --- -- ---  B-4 01 ---  --- -- --- "
        "G-4 01 ---  --- -- ---  E-4 01 ---  --- -- --- "
        "D-4 01 ---  --- -- ---  --- -- K00  --- -- ---"));
    CHECK(gbt_phrase(s, 0x03,               /* harmony B: arpeggio at the end */
        "E-4 01 ---  --- -- ---  G-4 01 ---  --- -- --- "
        "C-5 01 ---  --- -- ---  D-5 01 ---  --- -- --- "
        "E-5 01 ---  --- -- ---  D-5 01 ---  --- -- --- "
        "C-5 01 C47  --- -- ---  --- -- ---  --- -- K00"));
    CHECK(gbt_phrase(s, 0x04,               /* bass A */
        "C-3 02 ---  --- -- ---  C-3 02 ---  --- -- --- "
        "G-3 02 ---  --- -- ---  G-3 02 ---  --- -- --- "
        "F-3 02 ---  --- -- ---  F-3 02 ---  --- -- --- "
        "G-3 02 ---  --- -- ---  G-3 02 ---  --- -- ---"));
    CHECK(gbt_phrase(s, 0x05,               /* bass B */
        "C-3 02 ---  --- -- ---  C-3 02 ---  --- -- --- "
        "G-3 02 ---  --- -- ---  G-3 02 ---  --- -- --- "
        "A-3 02 ---  --- -- ---  G-3 02 ---  --- -- --- "
        "F-3 02 ---  --- -- ---  G-3 02 ---  --- -- ---"));
    CHECK(gbt_phrase(s, 0x06,               /* drums A: kick C-2, snare A-5, hat C-8 */
        "C-2 03 ---  --- -- ---  C-8 05 ---  --- -- --- "
        "A-5 04 ---  --- -- ---  C-8 05 ---  --- -- --- "
        "C-2 03 ---  --- -- ---  C-2 03 ---  --- -- --- "
        "A-5 04 ---  --- -- ---  C-8 05 ---  C-8 05 ---"));
    CHECK(gbt_phrase(s, 0x07,               /* drums B: snare roll via retrigger */
        "C-2 03 ---  --- -- ---  C-8 05 ---  --- -- --- "
        "A-5 04 ---  --- -- ---  C-8 05 ---  --- -- --- "
        "C-2 03 ---  --- -- ---  C-2 03 ---  --- -- --- "
        "A-5 04 ---  --- -- ---  A-5 04 R12  --- -- ---"));

    /* ---- chains: PHRASE TRANSPOSE ---- */
    CHECK(gbt_chain(s, 0x00, "00 00  01 00"));
    CHECK(gbt_chain(s, 0x01, "02 00  03 00"));
    CHECK(gbt_chain(s, 0x02, "04 00  05 00"));
    CHECK(gbt_chain(s, 0x03, "06 00  07 00"));

    /* ---- section 2: the wave channel swaps bass for the drum kit ---- */
    CHECK(gbt_phrase(s, 0x08,               /* kit beat */
        "C-3 06 ---  --- -- ---  G-3 06 ---  --- -- --- "
        "E-3 06 ---  --- -- ---  --- -- ---  C-3 06 --- "
        "C-3 06 ---  --- -- ---  G-3 06 ---  C-3 06 --- "
        "E-3 06 ---  --- -- ---  C#3 06 ---  --- -- ---"));
    CHECK(gbt_phrase(s, 0x09,               /* kit beat + tom fill */
        "C-3 06 ---  --- -- ---  G-3 06 ---  --- -- --- "
        "E-3 06 ---  --- -- ---  --- -- ---  C-3 06 --- "
        "C-3 06 ---  --- -- ---  G-3 06 ---  C-3 06 --- "
        "F#3 07 ---  F#3 07 ---  F-3 07 ---  F-3 07 ---"));
    CHECK(gbt_phrase(s, 0x0A,               /* noise channel: just hats */
        "C-8 05 ---  --- -- ---  C-8 05 ---  --- -- --- "
        "C-8 05 ---  --- -- ---  C-8 05 ---  C-8 05 --- "
        "C-8 05 ---  --- -- ---  C-8 05 ---  --- -- --- "
        "C-8 05 ---  --- -- ---  C-8 05 ---  C-8 05 ---"));
    CHECK(gbt_chain(s, 0x04, "08 00  09 00"));
    CHECK(gbt_chain(s, 0x05, "0A 00  0A 00"));

    /* ---- song: PU1 PU2 WAV NOI ---- */
    CHECK(gbt_song_rows(s, 0, "00 01 02 03 "
                              "00 01 04 05"));
}
