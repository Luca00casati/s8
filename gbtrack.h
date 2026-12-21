/* gbtrack.h - LSDJ-style tracker / sound driver on top of gbapu.
 *
 * Pure C99, no libm. The data model mirrors how Game Boy trackers work:
 *
 *   SONG     256 rows x 4 channels, each cell = a chain number
 *   CHAIN    16 rows: phrase number + transpose
 *   PHRASE   16 rows: note, instrument, command
 *   INSTR    sound settings (envelope, duty, wave, pan, table, ...)
 *   TABLE    16 rows run once per tick: volume, transpose, 2 commands
 *   GROOVE   ticks per phrase row, cycling (default 6 = 1/16 notes)
 *   WAVE     256 x 32-sample 4-bit wavetables; wave instruments can
 *            step through several frames over time (a "synth")
 *   KIT      4-bit drum samples streamed through the wave channel at
 *            ~11.46 kHz. A kit instrument (instr.kit = kit number) plays
 *            on WAV; the note picks the sample: C-3 = slot 0, C#3 = 1 ...
 *            Kit notes ignore chain transpose; table transpose, finetune,
 *            P/V/L change the playback rate. A second kit can be layered
 *            (instr.kit2, mixed 50/50 like LSDJ).
 *
 * Volume changes from tables use the hardware's "zombie mode" (no retrigger,
 * no click) when the instrument's envelope period is 0 (constant volume).
 *
 * Live mode: each channel loops its current song row (chain) and switches
 * to a queued row at the end of the chain, like launching clips.
 *
 * Timing: one beat = 24 ticks, so tick rate = tempo * 24 / 60 Hz.
 * When a channel reaches an empty song row it loops back to the top of
 * its block (the first row after the previous empty row).
 *
 * Commands (phrase or table):
 *   A xx  run table xx            K xx  kill note after xx ticks
 *   C xy  chord/arpeggio 0,x,y    L xx  slide to note over xx ticks
 *   D xx  delay row by xx ticks   M xy  master volume (NR50 L=x R=y, 0-7)
 *   E xx  envelope (pulse/noise   O xx  pan: 1=L 2=R 3=LR 0=off
 *         NRx2) / volume 0-3 wave P xx  pitch bend, signed, 1/64 semi/tick
 *   F xx  finetune, signed 1/256  R xy  retrigger every y ticks, vol -x
 *   G xx  groove                  S xx  PU1 sweep (NR10) / noise shape
 *                                 Z xy  repeat this channel's last command
 *                                       with param + random(0..x)(0..y)
 *   H xx  hop: phrase -> next     T xx  tempo (BPM)
 *         phrase at row xx;       V xy  vibrato speed x depth y
 *         table -> row xx         W xx  pulse duty 0-3 / wave index
 */
#ifndef GBTRACK_H
#define GBTRACK_H
#include <stdint.h>
#include <stdio.h>
#include "gbapu.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Library version. The API may still change before 1.0. */
#define S8_VERSION_MAJOR 0
#define S8_VERSION_MINOR 2
#define S8_VERSION_PATCH 0
#define S8_VERSION "0.4.0"
/* Version of the linked library (compare with S8_VERSION from the header). */
const char *gbt_version(void);

enum { GBT_PU1, GBT_PU2, GBT_WAV, GBT_NOI, GBT_CHANNELS };

#define GBT_NONE        0xFF   /* empty chain/phrase/instr/table/volume slot */
#define GBT_SONG_ROWS   256
#define GBT_NUM_CHAINS  128
#define GBT_NUM_PHRASES 255
#define GBT_NUM_INSTR   64
#define GBT_NUM_TABLES  32
#define GBT_NUM_GROOVES 32
#define GBT_NUM_WAVES   256
#define GBT_ROWS        16
#define GBT_NUM_KITS    4
#define GBT_KIT_SLOTS   15
#define GBT_KIT_SAMPLES 32768   /* 4-bit samples per kit (~2.9 s)          */
#define GBT_KIT_RATE    11460   /* Hz: wave channel at frequency reg 1865  */
#define GBT_KIT_NOTE(slot) (48 + (slot))   /* C-3 = slot 0                 */
#define GBT_SAY_LEN     48      /* words kept with a spoken slot           */
#define GBT_LINK_LEN    160     /* path of a slot's .wav file              */
#define GBT_NAME_LEN    16      /* instrument and section names            */

/* Notes are MIDI numbers (C-4 = 60); 0 = no note. */
#define GBT_NOTE_NONE 0

enum { GBT_PAN_OFF, GBT_PAN_L, GBT_PAN_R, GBT_PAN_LR };
enum { GBT_VIB_HF, GBT_VIB_SAW, GBT_VIB_SINE, GBT_VIB_SQUARE };
enum { GBT_LOOP_ONCE, GBT_LOOP_FORWARD, GBT_LOOP_PINGPONG };
enum { GBT_WAVE_SINE, GBT_WAVE_TRIANGLE, GBT_WAVE_SAW, GBT_WAVE_SQUARE };
/* slots filled by gbt_kit_builtin() */
enum { GBT_KIT_KICK, GBT_KIT_SNARE, GBT_KIT_CLHAT, GBT_KIT_OPHAT,
       GBT_KIT_CLAP, GBT_KIT_TOMLO, GBT_KIT_TOMHI, GBT_KIT_RIM, GBT_KIT_BUILTIN_COUNT };

typedef struct { uint8_t note, instr; char cmd; uint8_t param; } GbtStep;
typedef struct { GbtStep row[GBT_ROWS]; } GbtPhrase;
typedef struct { uint8_t phrase[GBT_ROWS]; int8_t transpose[GBT_ROWS]; } GbtChain;
typedef struct {
    uint8_t vol[GBT_ROWS];          /* 0-15, or GBT_NONE to leave unchanged  */
    int8_t  transpose[GBT_ROWS];    /* semitones, relative to the note       */
    char    cmd[2][GBT_ROWS];
    uint8_t param[2][GBT_ROWS];
} GbtTable;
typedef struct { uint8_t ticks[GBT_ROWS]; } GbtGroove;   /* 0 ends the cycle */

/* Wave synth (gbtsynth.c): 16 waves morphing from the start values to the
 * end values; play them with an instrument's wave = n*16, wave_frames = 16. */
#define GBT_NUM_SYNTHS   16
#define GBT_SYNTH_FRAMES 16
enum { GBT_SYN_SINE, GBT_SYN_TRIANGLE, GBT_SYN_SAW, GBT_SYN_SQUARE };
enum { GBT_FLT_LOWPASS, GBT_FLT_HIGHPASS, GBT_FLT_BANDPASS, GBT_FLT_OFF };
enum { GBT_DIST_CLIP, GBT_DIST_FOLD };
typedef struct {
    uint8_t shape, filter, resonance, distortion;   /* resonance 0-F */
    uint8_t volume, volume_end;                     /* 00-FF, start and end */
    uint8_t cutoff, cutoff_end;                     /* 00 dark .. FF open */
    uint8_t phase, phase_end;                       /* squeeze the period */
    uint8_t vshift, vshift_end;                     /* shift up, wrapping */
} GbtSynth;
extern const char *const GBT_SYNTH_SHAPES[4], *const GBT_SYNTH_FILTERS[4], *const GBT_SYNTH_DISTS[2];
typedef struct {
    uint16_t start[GBT_KIT_SLOTS], length[GBT_KIT_SLOTS];   /* in samples   */
    char     name[GBT_KIT_SLOTS][4];                      /* e.g. "KIK"   */
    char     say[GBT_KIT_SLOTS][GBT_SAY_LEN];             /* words, if spoken */
    char     link[GBT_KIT_SLOTS][GBT_LINK_LEN];           /* .wav the song file links to */
    uint16_t used;                                        /* samples used */
    uint8_t  data[GBT_KIT_SAMPLES / 2];                   /* packed 4-bit */
} GbtKit;

typedef struct {
    uint8_t envelope;    /* pulse/noise: NRx2 = vol<<4 | up<<3 | period      */
    uint8_t volume;      /* wave: 0=mute 1=100% 2=50% 3=25%                  */
    uint8_t duty;        /* pulse: 0-3 = 12.5/25/50/75 %                     */
    uint8_t length;      /* 0 = unlimited, else 1/256 s (max 64; wave 255)   */
    uint8_t sweep;       /* PU1: NR10 value                                  */
    uint8_t pan;         /* GBT_PAN_*                                        */
    int8_t  finetune;    /* 1/256 semitone                                   */
    uint8_t vib_shape;   /* GBT_VIB_*                                        */
    uint8_t table;       /* table started on every note, or GBT_NONE         */
    uint8_t table_step;  /* 0: table advances every tick, 1: every row       */
    uint8_t wave;        /* wave: first wave index                           */
    uint8_t wave_frames; /* wave: frames to step through (0/1 = static)      */
    uint8_t wave_speed;  /* wave: ticks per frame                            */
    uint8_t wave_loop;   /* wave: GBT_LOOP_*                                 */
    uint8_t noise_7bit;  /* noise: 1 = metallic 7-bit LFSR                   */
    uint8_t kit;         /* wave: kit number, or GBT_NONE for a wave instr   */
    uint8_t kit_loop;    /* kit: 1 = loop the sample                         */
    uint8_t kit2;        /* kit: second kit layered on top, or GBT_NONE      */
    int8_t  kit2_offset; /* kit: slot offset of the layered sample           */
    uint8_t kit_grit;    /* kit: 1 = restart the channel every 32 samples    */
                         /*      like a real DMG driver (adds ~358 Hz buzz)  */
} GbtInstrument;

typedef struct {
    uint8_t       song[GBT_SONG_ROWS][GBT_CHANNELS];
    GbtChain      chains[GBT_NUM_CHAINS];
    GbtPhrase     phrases[GBT_NUM_PHRASES];
    GbtInstrument instr[GBT_NUM_INSTR];
    GbtTable      tables[GBT_NUM_TABLES];
    GbtGroove     grooves[GBT_NUM_GROOVES];
    uint8_t       waves[GBT_NUM_WAVES][16];   /* packed 4-bit, high nibble first */
    GbtSynth      synths[GBT_NUM_SYNTHS];     /* synth n renders waves n*16..n*16+15 */
    GbtKit        kits[GBT_NUM_KITS];
    int           tempo;                      /* BPM */
    /* for song files only; playback ignores these. Empty or 0 = not set */
    int           format;                     /* file format it was loaded from, and is saved in: 1 or 2 */
    char          instr_name[GBT_NUM_INSTR][GBT_NAME_LEN];
    uint8_t       instr_home[GBT_NUM_INSTR];  /* channel it is for, + 1 */
    uint8_t       instr_note[GBT_NUM_INSTR];  /* the note an `x` plays */
    char          row_name[GBT_SONG_ROWS][GBT_NAME_LEN];   /* section names */
} GbtSong;

/* ---------------- wave synth ---------------- */
void gbt_synth_default(GbtSynth *y);
/* render synth n into waves n*16 .. n*16+15; 0, or -1 for a bad n */
int  gbt_synth_render(GbtSong *s, int n);

/* ---------------- song building ---------------- */
void gbt_song_init(GbtSong *s);   /* everything empty; defaults; tempo 128 */

/* Phrase text: 1-16 rows of "NOTE INSTR CMD", whitespace/newline separated.
 *   NOTE  "C-4" "C#4" or "---"     INSTR "00".."3F" or "--"
 *   CMD   "V42" "K00" ... or "---"
 * Returns 0, or the 1-based row of the first parse error. */
int  gbt_phrase(GbtSong *s, int phrase, const char *text);
/* Chain text: rows of "PHRASE TRANSPOSE", e.g. "00 00  01 00  00 05" (hex,
 * transpose is signed: "F4" = -12). */
int  gbt_chain(GbtSong *s, int chain, const char *text);
/* Song text: rows of four chain numbers ("--" = empty), e.g. "00 01 02 03". */
int  gbt_song_rows(GbtSong *s, int first_row, const char *text);
/* Table row helper. vol = GBT_NONE to leave volume alone; cmd 0 = none. */
void gbt_table_row(GbtSong *s, int table, int row, int vol, int transpose,
                   char cmd1, int param1, char cmd2, int param2);
/* Groove: n entries of ticks per row. */
void gbt_groove(GbtSong *s, int groove, const uint8_t *ticks, int n);

/* Waves */
void gbt_wave_set(GbtSong *s, int wave, const uint8_t samples[32]);
void gbt_wave_shape(uint8_t out[32], int shape, int param); /* param: square width 1-31 */
/* LSDJ-style synth: fills `frames` waves starting at `first`, morphing from
 * wave a to wave b (both 32-sample arrays). */
void gbt_wave_morph(GbtSong *s, int first, int frames,
                    const uint8_t a[32], const uint8_t b[32]);

/* Kits */
void gbt_kit_clear(GbtSong *s, int kit);
/* Store mono 16-bit PCM in a kit slot: resampled to GBT_KIT_RATE, peak-
 * normalised and quantised to 4 bits. A slot's old sample is replaced and
 * its space reclaimed. Returns 0, or -1 if the kit is full or arguments
 * are bad. */
int  gbt_kit_sample(GbtSong *s, int kit, int slot, const int16_t *pcm, int len, int rate);
/* Same, from a .wav file (anything gbt_read_wav reads; stereo is mixed). The slot is named
 * after the file (first 3 letters/digits, upper case). */
int  gbt_kit_load_wav(GbtSong *s, int kit, int slot, const char *path);
/* Name a slot (up to 3 characters, shown instead of the note). */
void gbt_kit_name(GbtSong *s, int kit, int slot, const char *name);
/* Empty a slot and reclaim its space. */
void gbt_kit_remove(GbtSong *s, int kit, int slot);
/* Pack a kit's samples together, reclaiming unused space. */
void gbt_kit_compact(GbtSong *s, int kit);
/* Fill slots 0-7 with synthesised drums (GBT_KIT_KICK ...). */
void gbt_kit_builtin(GbtSong *s, int kit);
/* Copy one slot (sample, name, words, link) from another kit, which may be
 * in another song, replacing the slot. Returns 0, or -1 if the kit is full. */
int  gbt_kit_copy(GbtSong *s, int kit, int slot, const GbtKit *from, int from_slot);

/* ---------------- song files (.s8 text) ----------------
 * Format 1 (gbtsong.c) lists chains and phrases by number; format 2
 * (gbtsong2.c, docs/FORMAT.md) has named instruments and sections. Both
 * load; a song is saved in s->format. A song that format 2 can't hold (it
 * runs out of phrases, say) is saved as format 1, so nothing is lost. */
int  gbt_song_write(const GbtSong *s, FILE *f);           /* 0 or -1     */
int  gbt_song_save(const GbtSong *s, const char *path);   /* 0 or -1; written to PATH.tmp, then put in its place */
/* Parse/load replace the whole song. Return 0, -1 if the file can't be
 * read, or the line number of the first error; `err` (may be NULL) gets a
 * message like "line 12: bad phrase row". */
int  gbt_song_parse(GbtSong *s, const char *text, char *err, int errlen);
int  gbt_song_load(GbtSong *s, const char *path, char *err, int errlen);

/* ---------------- arrangement (gbtarr.c) ----------------
 * The song as sections, as song files of format 2 and the studio see it:
 * a section is up to 16 bars of steps on each channel, and the order lists
 * the sections the song plays. gbt_arr_to_song() makes the chains and
 * phrases that play it; gbt_arr_from_song() goes the other way. */
enum { GBT_PART_SILENT, GBT_PART_PLAY, GBT_PART_RESTART };
#define GBT_SECTION_STEPS (GBT_ROWS * GBT_ROWS)  /* 16 bars of 16 steps */
typedef struct {
    char    name[GBT_NAME_LEN];
    int     bars;                              /* 1-16 */
    uint8_t part[GBT_CHANNELS];                /* GBT_PART_*: silent = rests as long as the section */
    uint8_t length[GBT_CHANNELS];              /* bars the part lasts: `bars`, unless parts differ */
    GbtStep step[GBT_CHANNELS][GBT_SECTION_STEPS];   /* notes as they sound (no transposing) */
} GbtSection;
typedef struct {
    GbtSection *sec;                           /* nsec of them (cap allocated) */
    int     nsec, cap;
    int16_t order[GBT_SONG_ROWS];              /* a section, or -1: the end of a block (the */
    int     norder;                            /* song loops before it) */
} GbtArrangement;

void gbt_arr_init(GbtArrangement *a);          /* empty */
void gbt_arr_free(GbtArrangement *a);
int  gbt_arr_copy(GbtArrangement *to, const GbtArrangement *from);   /* 0 or -1 */
/* a new section at the end: silent, one bar. NULL if out of memory */
GbtSection *gbt_arr_add(GbtArrangement *a, const char *name);
void gbt_arr_remove(GbtArrangement *a, int section);   /* and its places in the order */
/* The song's rows as sections; chains and phrases the song doesn't play
 * become sections after the end. Section names come from s->row_name, or
 * are made up. Returns 0, or -1 if a note can't be known (a transposed wave
 * note that may be a drum sample) or memory runs out. */
int  gbt_arr_from_song(GbtArrangement *a, const GbtSong *s);
/* Replace the song's rows, chains and phrases (everything else stays).
 * Sections the order leaves out go after its end. Returns 0, or -1 with a
 * message in err (more than 255 different bars or 128 different parts). */
int  gbt_arr_to_song(const GbtArrangement *a, GbtSong *s, char *err, int errlen);

/* ---------------- playback ---------------- */
typedef struct {
    int active, song_row, chain_row, phrase_row, hop, loops;
    int ticks_left, groove, groove_pos;
    int instr, note, transpose, playing, muted, trig;
    /* sound parameters (from instrument, overridable by commands) */
    int env, wave_vol, duty, sweep, pan, finetune, width7, length;
    int wave, wave_frame, wave_tick, wave_dir;
    /* effects */
    int chord[3], chord_len, chord_pos;
    int slide, slide_step, bend, bend_speed;
    int vib_speed, vib_depth, vib_phase, vib_shape;
    int kill, retrig_every, retrig_count, retrig_vol;
    int table, table_row, table_tr, table_step, table_go;
    GbtStep delayed; int delay;
    int kit, kit_on, kit_fills, kit_pos, kit_start, kit_end, kit_loop, kit_last, kit_ramp, kit_done;
    int kit2, kit2_on, kit2_pos, kit2_start, kit2_end, kit2_offset, kit_grit;
    char last_cmd; int last_param;      /* for Z */
    int queued;                         /* live mode: GBT_LIVE_* or row */
    int pos_valid, pos_song_row, pos_chain_row, pos_phrase_row;  /* last row played */
    int pos_chain, pos_phrase;          /* chain/phrase of that row     */
    int solo, solo_id;                  /* GBT_SOLO_*: loop one chain/phrase */
    int last_reg;                       /* last frequency/NR43 written */
} GbtVoice;

typedef struct {
    GbApu apu;
    const GbtSong *song;
    GbtVoice v[GBT_CHANNELS];
    int playing, tempo, nr51, live;
    int clock_sync, clock_pending;      /* external (MIDI) clock */
    int stop_after;                     /* set after gbt_play: stop by itself after this many passes */
    int stop_armed, stop_ticks;
    uint64_t stopped_at;                /* when it did (apu.clock), else 0 */
    uint32_t rng;
    int tick_samples_left;
    uint32_t tick_acc;
    uint8_t noise_map[128];             /* MIDI note -> NR43 shift/divisor */
} GbtPlayer;

#define GBT_LIVE_NONE (-1)              /* nothing queued                   */
enum { GBT_SOLO_NONE, GBT_SOLO_CHAIN, GBT_SOLO_PHRASE };
#define GBT_LIVE_STOP (-2)              /* stop the channel at chain end    */

void gbt_init(GbtPlayer *p, const GbtSong *song, int sample_rate);
/* Same, reporting every sound register / wave RAM write (with its clock)
 * to `hook` from power-on on; used by the exporters. */
void gbt_init_logged(GbtPlayer *p, const GbtSong *song, int sample_rate,
                     void (*hook)(void *user, uint64_t clock, uint16_t addr, uint8_t value), void *user);
void gbt_set_model(GbtPlayer *p, int model);      /* GB_MODEL_DMG / _CGB  */
void gbt_seed(GbtPlayer *p, uint32_t seed);       /* random seed for Z    */
/* Live mode on/off. While on, channels loop their song row. */
void gbt_live(GbtPlayer *p, int on);
/* Queue song row `row` (or GBT_LIVE_STOP) on a channel. A running channel
 * switches at the end of its chain; a stopped one starts on the next
 * phrase boundary of any running channel (or at once if none run).
 * In live mode this also restarts a stopped player. */
void gbt_live_queue(GbtPlayer *p, int channel, int row);
void gbt_play(GbtPlayer *p, int song_row);
/* Loop one chain / one phrase on a channel; the other channels stop. */
void gbt_play_chain(GbtPlayer *p, int channel, int chain);
void gbt_play_phrase(GbtPlayer *p, int channel, int phrase);
void gbt_stop(GbtPlayer *p);                       /* soft-kills all notes */
void gbt_mute(GbtPlayer *p, int channel, int muted);
/* Master volume as in NR50 (0x77: full), until an M command or the next
 * gbt_play(), which starts at full volume. */
void gbt_master(GbtPlayer *p, int nr50);
/* Play a note right now (jamming / sound effects). Works while stopped.
 * The note sounds immediately, not at the next tick. */
void gbt_note(GbtPlayer *p, int channel, int note, int instr);
/* Release the note on a channel (soft, no click). */
void gbt_note_off(GbtPlayer *p, int channel);
/* External clock (MIDI clock is 24 pulses per beat, the same as the
 * tracker's ticks): when on, the player only advances on gbt_clock(),
 * one tick per call, applied at the start of the next gbt_render(). */
void gbt_clock_sync(GbtPlayer *p, int on);
void gbt_clock(GbtPlayer *p);
/* Render interleaved stereo int16. */
void gbt_render(GbtPlayer *p, int16_t *out, int frames);
/* How many times every active channel has looped its song block. */
int  gbt_loops(const GbtPlayer *p);

/* ---------------- offline rendering ---------------- */
/* Render a song from row 0 for `loops` passes plus a 1 s release, with
 * only the channels in `channel_mask` audible (bit n = channel n; 0xF =
 * the full mix). *pcm gets interleaved stereo int16 (free() it). Returns
 * the number of frames, or -1 on error. Capped at 10 minutes. */
int  gbt_render_song(const GbtSong *s, int rate, int model, int loops,
                     unsigned channel_mask, int16_t **pcm);
/* Write interleaved stereo int16 as a .wav file. Returns 0 or -1. */
int  gbt_write_wav(const char *path, const int16_t *pcm, int frames, int rate);
/* Read a .wav file (PCM 8/16/24/32-bit or 32-bit float, any channel count)
 * as interleaved stereo int16: channels 1 and 2, mono on both. *pcm gets
 * the samples (free() it), *rate the sample rate. Returns the number of
 * frames, or -1 if the file is missing, not a .wav or an unsupported one. */
int  gbt_read_wav(const char *path, int16_t **pcm, int *rate);

/* ---------------- export (gbtexport.c) ---------------- */
/* The song played once through, looping back to the start, as a .vgm
 * register log or as a .gbs (a small Game Boy sound driver plus the
 * writes, at 512 Hz: plays in GBS players and on hardware). Returns 0/-1.
 * Drum kits play in .gbs and .gb, but not faithfully in .vgm (see
 * gbt_song_uses_kits). */
int  gbt_export_vgm(const GbtSong *s, const char *path, const char *title);
int  gbt_export_gbs(const GbtSong *s, const char *path, const char *title);
/* The same driver and data as a Game Boy cartridge ROM (MBC5, blank
 * screen): runs on hardware via a flash cart, and in any emulator. */
int  gbt_export_rom(const GbtSong *s, const char *path, const char *title);
int  gbt_song_uses_kits(const GbtSong *s);

#ifdef __cplusplus
}
#endif
#endif
