/* web/s8web.c - the s8 player for the browser: open a .s8 song, a .gbs
 * file, a .vgm/.vgz log or a game's ROM from bytes, render stereo PCM (and
 * the picture, when a game is played). Built with plain
 * clang for wasm32 (./nob web); index.html drives it. */
#include "../gbtrack.h"
#include "../gbsys.h"
#include "../gbrip.h"
#include "../gbstate.h"
#include "../gbvideo.h"
#include "../palettes.h"
#include "../vgm.h"
#include "../inflate.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#define EXPORT(name) __attribute__((export_name(#name)))
#define MAX_FRAMES 8192

void s8w_heap_reset(void);

enum { K_NONE, K_SONG, K_GBS, K_VGM, K_GAME };
static int kind, rate = 44100, track;
static GbtSong song;
static GbtPlayer player;
static GbSys sys;
static VgmPlayer vgm;
static uint8_t *input;
static int16_t pcm[2 * MAX_FRAMES];
static char err[160], info[3][160];
static long quiet;                                   /* frames of silence in a row */

/* 1. the page asks for room for the file, copies it in, 2. opens it */
EXPORT(s8_input) uint8_t *s8_input(int n) {
    s8w_heap_reset();                                /* forget the previous file */
    kind = K_NONE;
    input = malloc((size_t)n + 1);
    if (input) input[n] = 0;                         /* text formats are NUL-terminated */
    return input;
}

static void copy_info(char *dst, const char *src) { snprintf(dst, 160, "%s", src ? src : ""); }

/* returns the number of tracks (1 for songs and logs), or -1: see s8_error */
EXPORT(s8_open) int s8_open(int n, int sample_rate) {
    rate = sample_rate > 8000 && sample_rate <= 192000 ? sample_rate : 44100;
    err[0] = 0;
    for (int i = 0; i < 3; i++) info[i][0] = 0;
    if (!input || n < 4) { snprintf(err, sizeof err, "empty file"); return -1; }
    if (!memcmp(input, "GBS", 3)) {
        memset(&sys, 0, sizeof sys);
        if (gb_sys_load_gbs(&sys, input, (size_t)n, rate)) { snprintf(err, sizeof err, "not a supported .gbs file"); return -1; }
        kind = K_GBS;
        copy_info(info[0], sys.gbs.title); copy_info(info[1], sys.gbs.author); copy_info(info[2], sys.gbs.copyright);
        track = sys.gbs.first_track;
        gb_sys_start_track(&sys, track);
        quiet = 0;
        return sys.gbs.tracks;
    }
    if (!memcmp(input, "Vgm ", 4) || gz_is_gzip(input, (size_t)n)) {
        memset(&vgm, 0, sizeof vgm);
        if (vgm_load(&vgm, input, (size_t)n, rate)) { snprintf(err, sizeof err, "not a Game Boy .vgm/.vgz file"); return -1; }
        kind = K_VGM;
        copy_info(info[0], vgm.title); copy_info(info[1], vgm.author); copy_info(info[2], vgm.game);
        return 1;
    }
    gbt_song_init(&song);                            /* else: an .s8 song */
    if (gbt_song_parse(&song, (const char *)input, err, sizeof err)) return -1;
    kind = K_SONG;
    gbt_init(&player, &song, rate);
    gbt_play(&player, 0);
    return 1;
}

/* A ROM takes two steps, in two instances of this module. 1. A worker finds
   the music: returns the number of tracks, 0 for none, -1 if it's no ROM... */
EXPORT(s8_rip) int s8_rip(int n) {
    memset(&sys, 0, sizeof sys);
    return input && n > 0 ? gb_rip(&sys, input, (size_t)n, rate, NULL, NULL) : -1;
}
EXPORT(s8_rip_text) const char *s8_rip_text(void) { return gb_rip_to_text(&sys); }
/* ...2. the player opens the ROM (n bytes), followed by that text. Only the
   music: the sound effects would be hundreds of tracks. */
EXPORT(s8_open_rom) int s8_open_rom(int n, int sample_rate) {
    rate = sample_rate > 8000 && sample_rate <= 192000 ? sample_rate : 44100;
    err[0] = 0;
    for (int i = 0; i < 3; i++) info[i][0] = 0;
    memset(&sys, 0, sizeof sys);
    if (!input || gb_rip_from_text(&sys, input, (size_t)n, rate, (const char *)input + n) <= 0) { snprintf(err, sizeof err, "can't open this ROM"); return -1; }
    if (gb_rip_music(&sys)) sys.gbs.tracks = gb_rip_music(&sys);
    kind = K_GBS;
    copy_info(info[0], sys.gbs.title);
    track = 0;
    quiet = 0;
    return sys.gbs.tracks;
}
/* the game's own number for a track of a ROM, with its bank; else "" */
EXPORT(s8_track_name) const char *s8_track_name(int t) {
    static char name[40];
    int bank = -1, id = kind == K_GBS ? gb_rip_id(&sys, t, &bank) : -1;
    name[0] = 0;
    if (gb_rip_name(&sys, t)[0]) return gb_rip_name(&sys, t);
    if (id >= 0 && bank >= 0) snprintf(name, sizeof name, "Song $%02X bank %d", (unsigned)id, bank);
    else if (id >= 0) snprintf(name, sizeof name, "Song $%02X", (unsigned)id);
    return name;
}

EXPORT(s8_track) void s8_track(int t) {
    quiet = 0;
    if (kind == K_GBS) { track = t; gb_sys_start_track(&sys, t); }
    else if (kind == K_VGM) vgm_restart(&vgm);
    else if (kind == K_SONG) { gbt_init(&player, &song, rate); gbt_play(&player, 0); }
}

/* ---- playing a game: s8_input() as above, then s8_game(); s8_render() runs it ---- */
#define REWIND_MEMORY (32 << 20)                       /* like ./gb */
#define FAST 4
static GbRewind history;
static uint16_t screen[GB_SCREEN_W * GB_SCREEN_H];
static uint32_t picture[GB_SCREEN_W * GB_SCREEN_H], rgba[3][32768];       /* colours: plain, the GBC's screen, the GBA's */
static int pictures, held, tapped, fast, rewinding, machine, palette, lcd_colors = 1;
static uint64_t seen, shown_at;
/* Fast, the music keeps its pitch: of every FAST pieces of sound the first is
   played, and what would have come after it fades into the next one. */
#define PIECE (rate / 30)
#define FADE  (rate / 200)
static int16_t piece[(192000 / 30 + 192000 / 200) * 2];        /* PIECE, then FADE more */
static int piece_fast, piece_at, fade_left;                    /* piece_at: samples of it played */
static uint8_t battery[GB_SAVE_MAX], *state;

static void set_colors(void) { memcpy(sys.dmg_colors, PALETTES[palette].c, sizeof sys.dmg_colors); }
static void new_picture(void) {
    const uint32_t *map = rgba[sys.color && lcd_colors ? (sys.gba ? 2 : 1) : 0];
    for (int i = 0; i < GB_SCREEN_W * GB_SCREEN_H; i++) picture[i] = map[screen[i] & 0x7FFF];
    pictures++;
    seen = sys.video_frames;
    shown_at = sys.real_clock;
}

/* for the next s8_game(): 0 what the game is for, -1 Game Boy, 1 Color, 2 Game Boy Advance */
EXPORT(s8_machine) void s8_machine(int m) { machine = m; }

EXPORT(s8_game) int s8_game(int n, int sample_rate) {
    rate = sample_rate > 8000 && sample_rate <= 192000 ? sample_rate : 44100;
    err[0] = 0;
    for (int i = 0; i < 3; i++) info[i][0] = 0;
    memset(&sys, 0, sizeof sys);
    memset(&history, 0, sizeof history);
    gb_sys_set_cgb(&sys, machine);
    if (!input || n < 0x8000 || n > 8 << 20 || gb_sys_load_rom(&sys, input, (size_t)n, rate)) { snprintf(err, sizeof err, "not a Game Boy ROM"); return -1; }
    state = malloc(gb_state_save(&sys, NULL));
    if (!state) { snprintf(err, sizeof err, "out of memory"); return -1; }
    gb_rewind_init(&history, REWIND_MEMORY);                   /* without memory: no rewinding */
    for (int i = 0; i < 16 && sys.rom[0x134 + i] >= 0x20 && sys.rom[0x134 + i] < 0x7F; i++) { info[0][i] = (char)sys.rom[0x134 + i]; info[0][i + 1] = 0; }
    if (!gb_sys_supported(&sys)) copy_info(info[1], "This cartridge has hardware that s8 doesn't know: the game may not work");
    if (!rgba[0][0])
        for (int i = 0; i < 3 * 32768; i++) {
            uint32_t c = gb_sys_rgb((uint16_t)(i & 0x7FFF), i >> 15);
            rgba[i >> 15][i & 0x7FFF] = 0xFF000000u | (c & 0xFF) << 16 | (c & 0xFF00) | c >> 16;
        }
    sys.screen = screen;
    set_colors();
    kind = K_GAME;
    held = tapped = fast = rewinding = piece_fast = piece_at = fade_left = 0;
    new_picture();
    return 0;
}

/* buttons held from now on; one that is only tapped still reaches the game */
EXPORT(s8_keys) void s8_keys(int keys) { held = keys; tapped |= keys; }
EXPORT(s8_fast) void s8_fast(int on) { fast = on; }
EXPORT(s8_rewind) void s8_rewind(int on) { rewinding = on; }
EXPORT(s8_restart) void s8_restart(void) { if (kind == K_GAME) gb_sys_restart(&sys); }
EXPORT(s8_colors) void s8_colors(void) {                       /* the next ones */
    if (sys.color) lcd_colors = !lcd_colors;
    else { palette = (palette + 1) % N_PALETTES; set_colors(); }
}
/* 160 x 144 pixels, RGBA; s8_pictures() counts them */
EXPORT(s8_picture) uint32_t *s8_picture(void) { return picture; }
/* the cartridge's motor is on */
EXPORT(s8_rumble) int s8_rumble(void) { return kind == K_GAME && sys.rumble; }
EXPORT(s8_pictures) int s8_pictures(void) { return pictures; }

/* the battery save: has it changed since the last s8_save()?; its buffer;
   write it there (returns the size); take what is there */
EXPORT(s8_dirty) int s8_dirty(void) { return kind == K_GAME && sys.ram_dirty && gb_sys_save(&sys, NULL, 0); }
EXPORT(s8_battery) uint8_t *s8_battery(void) { return battery; }
EXPORT(s8_save) int s8_save(double now) { sys.ram_dirty = 0; return (int)gb_sys_save(&sys, battery, (int64_t)now); }
EXPORT(s8_load_save) int s8_load_save(int n, double now) { if (n <= 0 || n > GB_SAVE_MAX || !gb_sys_save(&sys, NULL, 0)) return -1; gb_sys_load_save(&sys, battery, (size_t)n, (int64_t)now); return 0; }
/* the same for save states, which always have the same size */
EXPORT(s8_state) uint8_t *s8_state(void) { return state; }
EXPORT(s8_state_size) int s8_state_size(void) { return (int)gb_state_save(&sys, NULL); }
EXPORT(s8_save_state) void s8_save_state(void) { gb_state_save(&sys, state); }
EXPORT(s8_load_state) int s8_load_state(int n) {
    gb_rewind_push(&history, &sys);                            /* loaded by mistake? rewind */
    return gb_state_load(&sys, state, (size_t)n);
}

static void run_game(int16_t *out, int frames) {
    while (frames > 0) {
        int n = rate / 3000 < frames ? rate / 3000 : frames;   /* about 3 lines: a picture is taken before the next begins */
        if (!piece_at) piece_fast = fast;                      /* a piece is always finished */
        if (piece_fast && n > PIECE - piece_at) n = PIECE - piece_at;
        for (int k = 0; k < (piece_fast ? FAST : 1); k++) {
            gb_sys_run(&sys, out, n);
            if (rewinding) memset(out, 0, sizeof *out * 2 * (size_t)n);
            for (int i = 0, at = FAST * piece_at + k * n; piece_fast && i < n && at + i < PIECE + FADE; i++) {
                piece[2 * (at + i)] = out[2 * i];
                piece[2 * (at + i) + 1] = out[2 * i + 1];
            }
            if (sys.video_frames == seen && sys.real_clock - shown_at < GB_FRAME_CLOCKS + 10 * GB_LINE_CLOCKS) continue;
            new_picture();
            if (rewinding && gb_rewind_pop(&history, &sys) >= 0) { shown_at = sys.real_clock; continue; }
            gb_sys_set_keys(&sys, held | tapped);
            tapped = 0;
            if (pictures & 1) gb_rewind_push(&history, &sys);
        }
        if (piece_fast) memcpy(out, piece + 2 * piece_at, sizeof *out * 2 * (size_t)n);
        for (int i = 0; i < n && fade_left; i++, fade_left--)
            for (int c = 0; c < 2; c++)
                out[2 * i + c] = (int16_t)((out[2 * i + c] * (FADE - fade_left) + piece[2 * (PIECE + FADE - fade_left) + c] * fade_left) / FADE);
        if (piece_fast && (piece_at += n) == PIECE) { piece_at = 0; fade_left = FADE; }
        out += 2 * n;
        frames -= n;
    }
}

/* interleaved stereo int16, `frames` <= 8192 */
EXPORT(s8_render) int16_t *s8_render(int frames) {
    if (frames > MAX_FRAMES) frames = MAX_FRAMES;
    if (kind == K_GBS) gb_sys_run(&sys, pcm, frames);
    else if (kind == K_GAME) run_game(pcm, frames);
    else if (kind == K_VGM) vgm_render(&vgm, pcm, frames);
    else if (kind == K_SONG) gbt_render(&player, pcm, frames);
    else memset(pcm, 0, sizeof pcm[0] * 2 * (size_t)frames);
    int loud = 0;
    for (int i = 0; i < 2 * frames && !loud; i++) loud = pcm[i] > 96 || pcm[i] < -96;
    quiet = loud ? 0 : quiet + frames;
    return pcm;
}

EXPORT(s8_kind) int s8_kind(void) { return kind; }                 /* 1 song, 2 gbs, 3 vgm, 4 a game */
EXPORT(s8_current) int s8_current(void) { return kind == K_GBS ? track : 0; }
EXPORT(s8_ended) int s8_ended(void) { return kind == K_VGM && vgm.ended; }
EXPORT(s8_looped) int s8_looped(void) { return kind == K_GBS && gb_sys_looped(&sys); }
EXPORT(s8_quiet_ms) int s8_quiet_ms(void) { return (int)(quiet * 1000 / rate); }
EXPORT(s8_error) const char *s8_error(void) { return err; }
/* 0 title, 1 author, 2 copyright / game */
EXPORT(s8_info) const char *s8_info(int i) { return i >= 0 && i < 3 ? info[i] : ""; }
