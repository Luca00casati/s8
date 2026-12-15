/* web/s8web.c - the s8 player for the browser: open a .s8 song, a .gbs
 * file, a .vgm/.vgz log or a game's ROM from bytes, render stereo PCM. Built with plain
 * clang for wasm32 (./nob web); index.html drives it. */
#include "../gbtrack.h"
#include "../gbsys.h"
#include "../gbrip.h"
#include "../vgm.h"
#include "../inflate.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#define EXPORT(name) __attribute__((export_name(#name)))
#define MAX_FRAMES 8192

void s8w_heap_reset(void);

enum { K_NONE, K_SONG, K_GBS, K_VGM };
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
EXPORT(s8_rip_state_size) int s8_rip_state_size(void) { return (int)gb_rip_state_size(); }
EXPORT(s8_rip_state) void *s8_rip_state(void) {
    void *state = malloc(gb_rip_state_size());
    if (state) gb_rip_save(&sys, state);
    return state;
}
/* ...2. the player opens the ROM (n bytes), followed by that state. Only the
   music: the sound effects would be hundreds of tracks. */
EXPORT(s8_open_rom) int s8_open_rom(int n, int sample_rate) {
    rate = sample_rate > 8000 && sample_rate <= 192000 ? sample_rate : 44100;
    err[0] = 0;
    for (int i = 0; i < 3; i++) info[i][0] = 0;
    memset(&sys, 0, sizeof sys);
    if (!input || gb_rip_load(&sys, input, (size_t)n, rate, input + n)) { snprintf(err, sizeof err, "can't open this ROM"); return -1; }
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

/* interleaved stereo int16, `frames` <= 8192 */
EXPORT(s8_render) int16_t *s8_render(int frames) {
    if (frames > MAX_FRAMES) frames = MAX_FRAMES;
    if (kind == K_GBS) gb_sys_run(&sys, pcm, frames);
    else if (kind == K_VGM) vgm_render(&vgm, pcm, frames);
    else if (kind == K_SONG) gbt_render(&player, pcm, frames);
    else memset(pcm, 0, sizeof pcm[0] * 2 * (size_t)frames);
    int loud = 0;
    for (int i = 0; i < 2 * frames && !loud; i++) loud = pcm[i] > 96 || pcm[i] < -96;
    quiet = loud ? 0 : quiet + frames;
    return pcm;
}

EXPORT(s8_kind) int s8_kind(void) { return kind; }                 /* 1 song, 2 gbs, 3 vgm */
EXPORT(s8_current) int s8_current(void) { return kind == K_GBS ? track : 0; }
EXPORT(s8_ended) int s8_ended(void) { return kind == K_VGM && vgm.ended; }
EXPORT(s8_looped) int s8_looped(void) { return kind == K_GBS && gb_sys_looped(&sys); }
EXPORT(s8_quiet_ms) int s8_quiet_ms(void) { return (int)(quiet * 1000 / rate); }
EXPORT(s8_error) const char *s8_error(void) { return err; }
/* 0 title, 1 author, 2 copyright / game */
EXPORT(s8_info) const char *s8_info(int i) { return i >= 0 && i < 3 ? info[i] : ""; }
