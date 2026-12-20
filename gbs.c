/* gbs.c - play Game Boy music: .gbs files (on the emulated CPU), NEZplug
 * .m3u playlists, and .vgm / .vgz register logs.
 *
 *   ./gbs FILE.gbs [track]                  play live (space pause, n/p next/prev,
 *                                           left/right seek 10 s, l repeat,
 *                                           s shuffle, q quit)
 *   ./gbs LIST.m3u [entry]                  play a playlist: each entry for its
 *                                           length, faded out, then the next.
 *                                           A one-track .m3u (as in most rips)
 *                                           plays the whole folder from there.
 *   ./gbs FOLDER                            play all the .m3u files in a folder
 *   ./gbs GAME.gb [track]                   find the music in a game's ROM (takes
 *                                           up to a minute) and play it
 *   ./gbs FILE.vgm|FILE.vgz                 play a VGM log (once + one loop, faded)
 *   ... -o out.wav [-s N]                   render instead (one track/entry;
 *                                           -s seconds, default: entry length
 *                                           or 120)
 *   ... -o FOLDER/                          render every track into a folder
 *   ./gbs GAME.gb -o out.gbs                make a .gbs file of the game's music, and
 *                                           out.m3u with the names and lengths
 *   --rescan                                GAME.gb: search again. The result is kept
 *                                           in GAME.songs next to it, where you can
 *                                           name the songs
 *   --effects                               GAME.gb: the sound effects too
 *   --cgb                                   run as a Game Boy Color
 *   --cgb-filter                            use Pan Docs' CGB output filter (much
 *                                           less bass) instead of the DMG one that
 *                                           SameBoy, libgme and players use
 *   --tone raw|player|speaker               output tone preset (default player:
 *                                           like common GBS players; speaker: a
 *                                           rough take on the built-in speaker)
 *   --lowcut HZ / --highcut HZ              output tone: bass cut (default 90)
 *                                           and treble roll-off (default 13000),
 *                                           matching common GBS players; 0 = off
 *
 * Tracks and entries are numbered from 1, like most players.
 */
#define _DEFAULT_SOURCE
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include "gbsys.h"
#include "gbrip.h"
#include "gbtrack.h"                            /* gbt_write_wav */
#include "m3u.h"
#include "vgm.h"
#include "term.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef M_SQRT1_2
#define M_SQRT1_2 0.70710678118654752440
#endif
#include <time.h>
#ifdef _MSC_VER
#include "msvc.h"
#else
#include <sys/stat.h>
#include <strings.h>
#include <dirent.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>                             /* mkdir */
#endif
#endif

#define RATE 44100
#define MAX_ENTRIES 512
#define DEFAULT_SECONDS 150             /* tracks without a length */
#define DEFAULT_FADE    8
#define SILENCE_SECONDS 3               /* this much silence ends a track */
#define SILENCE_LEVEL   64

/* ---------------- what to play ---------------- */
static M3uEntry entries[MAX_ENTRIES];
static int n_entries, is_playlist, cgb, cgb_filter, effects, rescan;
static int open_ended;                          /* no length known: fade once it has looped */
static char base_dir[1024];                     /* playlist directory */
static char loaded_file[1400];                  /* .gbs currently in `sys` */

/* Playback state. While the device runs, the audio thread owns `sys` and
   `pos`; the UI thread changes them only with the device stopped, and
   otherwise reads the published position and the `finished` flag. */
static GbSys sys;
static VgmPlayer vgm;                           /* used instead of `sys` for .vgm/.vgz */
static int is_vgm;
static long long pos, play_frames, fade_frames; /* play_frames < 0: forever */
static atomic_llong pos_pub;
static atomic_int finished, paused;
static long long silent_frames;
static double lowcut_hz = 90, lc_a, lc_x[2], lc_y[2];   /* one-pole high-pass */
static double highcut_hz = 13000;                       /* 2-pole Butterworth low-pass */
static double hc_b0, hc_b1, hc_b2, hc_a1, hc_a2, hc_z1[2], hc_z2[2];

/* tiny math for the filters (as in gbapu.c): no libm */
static double m_sin(double x) {                         /* |x| <= pi here */
    if (x > M_PI / 2) x = M_PI - x; else if (x < -M_PI / 2) x = -M_PI - x;
    double x2 = x * x, term = x, sum = x;
    for (int n = 1; n < 12; n++) { term *= -x2 / ((2 * n) * (2 * n + 1)); sum += term; }
    return sum;
}
static double m_cos(double x) { return m_sin(M_PI / 2 - x); }
static double m_exp(double x) {                         /* range-halving + Taylor */
    int k = 0;
    while (x > 0.5 || x < -0.5) { x *= 0.5; k++; }
    double term = 1, sum = 1;
    for (int n = 1; n < 20; n++) { term *= x / n; sum += term; }
    while (k--) sum *= sum;
    return sum;
}

static void tone_init(void) {
    if (lowcut_hz > 0) lc_a = m_exp(-2 * M_PI * lowcut_hz / RATE);
    if (highcut_hz > 0 && highcut_hz < RATE / 2) {      /* RBJ cookbook low-pass, Q = 1/sqrt(2) */
        double w = 2 * M_PI * highcut_hz / RATE, cw = m_cos(w), al = m_sin(w) / (2 * M_SQRT1_2), a0 = 1 + al;
        hc_b0 = (1 - cw) / 2 / a0; hc_b1 = (1 - cw) / a0; hc_b2 = hc_b0;
        hc_a1 = -2 * cw / a0; hc_a2 = (1 - al) / a0;
    } else highcut_hz = 0;
}
static char cur_title[160];

static int is_rom(const char *path) {
    size_t n = strlen(path);
    return (n > 3 && !strcasecmp(path + n - 3, ".gb")) || (n > 4 && !strcasecmp(path + n - 4, ".gbc"));
}

/* clear-line prefix, only when writing to a terminal */
static const char *clr(FILE *f) { return isatty(fileno(f)) ? "\r\x1b[K" : ""; }

static uint8_t *read_file(const char *path, long *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = *size > 0 ? malloc((size_t)*size + 1) : NULL;
    if (d && fread(d, 1, (size_t)*size, f) != (size_t)*size) { free(d); d = NULL; }
    fclose(f);
    if (d) d[*size] = 0;
    return d;
}

/* Playlists and .gbs headers are often Latin-1 (the (c) sign is A9):
   convert to UTF-8 unless the text already is valid UTF-8. */
static void to_utf8(const char *in, char *out, size_t size) {
    const unsigned char *s = (const unsigned char *)in;
    int valid = 1;
    for (size_t i = 0; s[i] && valid; ) {
        int n = s[i] < 0x80 ? 0 : (s[i] & 0xE0) == 0xC0 ? 1 : (s[i] & 0xF0) == 0xE0 ? 2 : (s[i] & 0xF8) == 0xF0 ? 3 : -1;
        if (n < 0) { valid = 0; break; }
        for (int k = 1; k <= n; k++) if ((s[i + k] & 0xC0) != 0x80) valid = 0;
        i += (size_t)n + 1;
    }
    size_t o = 0;
    for (size_t i = 0; s[i] && o + 3 < size; i++) {
        if (valid || s[i] < 0x80) out[o++] = (char)s[i];
        else { out[o++] = (char)(0xC0 | s[i] >> 6); out[o++] = (char)(0x80 | (s[i] & 0x3F)); }
    }
    out[o] = 0;
}

static void rip_log(void *user, const char *line) { (void)user; fprintf(stderr, "  %s\n", line); }

/* open a game's ROM: its music from GAME.songs if that is there, else search
   for it and write that file. As gb_rip(). */
static int open_rom(const char *path, const uint8_t *data, size_t size) {
    char file[1410], tmp[1420];
    long n;
    int r = 0, keep = 0;
    snprintf(file, sizeof file, "%.*s.songs", (int)(strrchr(path, '.') - path), path);
    char *text = rescan ? NULL : (char *)read_file(file, &n);
    if (text) {
        r = gb_rip_from_text(&sys, data, size, RATE, text);
        free(text);
        if (r > 0) { fprintf(stderr, "songs from %s\n", file); return r; }
        if (r < 0) fprintf(stderr, "%s: line %d is wrong, so searching again. ", file, -r);
        else fprintf(stderr, "%s is for another ROM, so searching again. ", file);
        fprintf(stderr, "That file is left as it is (--rescan replaces it)\n");
        keep = 1;                                /* it may have the user's names */
    }
    fprintf(stderr, "looking for the music in this game, up to a minute...\n");
    r = gb_rip(&sys, data, size, RATE, rip_log, NULL);
    if (r <= 0 || keep) return r;
    if (rescan && (text = (char *)read_file(file, &n))) {      /* the names in the old file */
        int total, taken = gb_rip_take_names(&sys, text, &total);
        free(text);
        if (total) fprintf(stderr, "kept %d of the %d names in %s\n", taken, total, file);
        if (taken < total) {
            snprintf(tmp, sizeof tmp, "%s.old", file);
            remove(tmp);
            if (rename(file, tmp)) { fprintf(stderr, "could not rename it, so it stays as it is\n"); return r; }
            fprintf(stderr, "the old file is now %s\n", tmp);
        }
    }
    if (!(text = gb_rip_to_text(&sys))) return r;
    snprintf(tmp, sizeof tmp, "%s.tmp", file);   /* never half a file */
    FILE *f = fopen(tmp, "wb");
    int ok = f && fputs(text, f) >= 0;
    if (f && fclose(f)) ok = 0;
    if (ok) { remove(file); ok = !rename(tmp, file); }
    if (ok) fprintf(stderr, "saved in %s: next time it opens at once. You can name the songs there\n", file);
    else { if (f) remove(tmp); fprintf(stderr, "could not write %s: it will search again next time\n", file); }
    free(text);
    return r;
}

/* a track found in a ROM: its name in GAME.songs, or the game's own number */
static void track_name(int track, char *out, size_t size) {
    if (gb_rip_name(&sys, track)[0]) { snprintf(out, size, "%s", gb_rip_name(&sys, track)); return; }
    int bank, id = gb_rip_id(&sys, track, &bank);
    int n = snprintf(out, size, "%s $%02X", track < gb_rip_music(&sys) ? "Song" : "Effect", (unsigned)id);
    if (bank >= 0) snprintf(out + n, size - (size_t)n, " bank %d", bank);
}

/* load entry i (reading its .gbs only when it changes); 0 or -1 */
static int load_entry(int i, int seconds_override) {
    const M3uEntry *e = &entries[i];
    if (is_vgm) {                                /* one entry: the whole log */
        vgm_restart(&vgm);
        pos = 0;
        atomic_store(&pos_pub, 0);
        long long once = vgm.total_samples ? (long long)vgm.total_samples * RATE / 44100 : (long long)DEFAULT_SECONDS * RATE;
        if (seconds_override > 0) { play_frames = (long long)seconds_override * RATE; fade_frames = 0; }
        else if (vgm.loop && vgm.loop_samples) {
            play_frames = once + (long long)vgm.loop_samples * RATE / 44100;
            fade_frames = (long long)DEFAULT_FADE * RATE;
        } else { play_frames = once; fade_frames = 0; }
        silent_frames = 0;
        to_utf8(vgm.title[0] ? vgm.title : "VGM", cur_title, sizeof cur_title);
        atomic_store(&finished, 0);
        return 0;
    }
    char path[1400];
    if (is_playlist && e->file[0] != '/') snprintf(path, sizeof path, "%s%s", base_dir, e->file);
    else snprintf(path, sizeof path, "%s", e->file);
    if (strcmp(path, loaded_file)) {
        long size;
        uint8_t *data = read_file(path, &size);
        if (!data) { fprintf(stderr, "%scannot read %s\n", clr(stderr), path); return -1; }
        int r;
        if (is_rom(path)) {
            r = open_rom(path, data, (size_t)size);
            free(data);
            if (r <= 0) {
                fprintf(stderr, r ? "%s: not a Game Boy ROM\n" : "%s: no music found; this doesn't work for every game\n", path);
                return -1;
            }
            r = 0;
        } else {
            r = gb_sys_load_gbs(&sys, data, (size_t)size, RATE);
            free(data);
        }
        if (r) { fprintf(stderr, "%s%s: not a supported .gbs file\n", clr(stderr), path); return -1; }
        if (cgb) gb_sys_set_cgb(&sys, 1);
        snprintf(loaded_file, sizeof loaded_file, "%s", path);
    }
    int track = e->track < sys.gbs.tracks ? e->track : sys.gbs.tracks - 1;
    gb_sys_start_track(&sys, track);
    if (cgb_filter) gb_apu_set_output_filter(&sys.apu, GB_MODEL_CGB);    /* Pan Docs' CGB factor */
    pos = 0;
    open_ended = seconds_override <= 0 && e->time_ms < 0;
    atomic_store(&pos_pub, 0);
    if (seconds_override > 0) { play_frames = (long long)seconds_override * RATE; fade_frames = 0; }
    else if (e->time_ms >= 0) {
        play_frames = (long long)e->time_ms * RATE / 1000;
        fade_frames = e->fade_ms > 0 ? (long long)e->fade_ms * RATE / 1000 : 0;
    } else { play_frames = (long long)DEFAULT_SECONDS * RATE; fade_frames = (long long)DEFAULT_FADE * RATE; }
    silent_frames = 0;
    /* playlist titles read "Song - Composer - Game - (c) ...": keep the song */
    char raw[200];
    if (is_playlist && e->title[0]) {
        snprintf(raw, sizeof raw, "%s", e->title);
        char *sep = strstr(raw, " - ");
        if (sep && sep != raw && strstr(sep + 3, " - ")) *sep = 0;      /* but not "Boss - Phase 2" */
    }
    else if (sys.ripped) track_name(track, raw, sizeof raw);
    else snprintf(raw, sizeof raw, "Track %d", track + 1);
    to_utf8(raw, cur_title, sizeof cur_title);
    atomic_store(&finished, 0);
    return 0;
}

/* render the next block of the current entry, with the fade-out */
static void render(int16_t *out, int frames) {
    if (is_vgm) vgm_render(&vgm, out, frames);
    else {
        gb_sys_run(&sys, out, frames);
        if (open_ended && pos < play_frames && gb_sys_looped(&sys)) { play_frames = pos; open_ended = 0; }
    }
    if (lowcut_hz > 0 || highcut_hz > 0)                /* output tone */
        for (int i = 0; i < 2 * frames; i++) {
            int ch = i & 1;
            double y = out[i];
            if (lowcut_hz > 0) {
                double x = y;
                y = lc_a * (lc_y[ch] + x - lc_x[ch]);
                lc_x[ch] = x; lc_y[ch] = y;
            }
            if (highcut_hz > 0) {                       /* transposed direct form II */
                double x = y;
                y = hc_b0 * x + hc_z1[ch];
                hc_z1[ch] = hc_b1 * x - hc_a1 * y + hc_z2[ch];
                hc_z2[ch] = hc_b2 * x - hc_a2 * y;
            }
            out[i] = (int16_t)(y > 32767 ? 32767 : y < -32768 ? -32768 : y);
        }
    if (play_frames >= 0) {
        long long end = play_frames + fade_frames;
        for (int i = 0; i < frames; i++) {
            long long p = pos + i;
            double g = p < play_frames ? 1.0 : p >= end ? 0.0
                     : 1.0 - (double)(p - play_frames) / (double)fade_frames;
            out[2 * i] = (int16_t)(out[2 * i] * g);
            out[2 * i + 1] = (int16_t)(out[2 * i + 1] * g);
        }
        if (pos + frames >= end) atomic_store(&finished, 1);
    }
    for (int i = 0; i < frames; i++) {              /* long silence: the track is over */
        int l = out[2 * i], r = out[2 * i + 1];
        if (l > SILENCE_LEVEL || l < -SILENCE_LEVEL || r > SILENCE_LEVEL || r < -SILENCE_LEVEL) silent_frames = 0;
        else silent_frames++;
    }
    if (silent_frames >= (long long)SILENCE_SECONDS * RATE) atomic_store(&finished, 1);
    pos += frames;
    atomic_store(&pos_pub, pos);
}

static void audio_cb(void *user, Uint8 *out, int bytes) {
    int frames = bytes / 4;
    (void)user;
    if (atomic_load(&finished) || atomic_load(&paused)) {   /* silence; time stands still */
        memset(out, 0, (size_t)frames * 4);
        return;
    }
    render((int16_t *)out, frames);
}

/* Jump to `target` frames into the current entry (with the device locked):
   going back restarts the entry, then everything up to the target is
   rendered silently (the emulator has no other way to get there). */
static void seek_to(int i, long long target, int seconds) {
    if (target < 0) target = 0;
    if (play_frames >= 0 && target > play_frames + fade_frames) target = play_frames + fade_frames;
    if (target < pos) load_entry(i, seconds);
    static int16_t scratch[2 * 4096];
    while (pos < target && !atomic_load(&finished)) {
        long long n = target - pos;
        render(scratch, (int)(n < 4096 ? n : 4096));
    }
}

static int repeat_one, shuffle;

/* ---------------- terminal ---------------- */
static int get_key(int ms) {
    int c = term_byte(ms);
    if (c != 27) return c;
    int s0 = term_byte(40), s1 = term_byte(40);  /* arrows: ESC [ C / ESC [ D */
    if (s0 < 0 || s1 < 0) return 27;
    if (s0 == '[' && s1 == 'C') return 'R';
    if (s0 == '[' && s1 == 'D') return 'L';
    return -1;
}

static void fmt_time(long long frames, char buf[32]) {
    long s = (long)(frames / RATE);
    snprintf(buf, 32, "%ld:%02ld", s / 60, s % 60);
}

/* status line; reads only UI-owned state and the published position */
static void show(int i, int live) {
    char len[32] = "", at[32];
    if (play_frames >= 0) fmt_time(play_frames, len);
    fmt_time(atomic_load(&pos_pub), at);
    printf("%s%d/%d  %s  %s%s%s", clr(stdout), i + 1, n_entries, cur_title, at, len[0] ? " / " : "", len);
    if (live) printf("%s%s%s   space pause  n/p next/prev  <- -> seek  l repeat  s shuffle  q quit",
                     atomic_load(&paused) ? "  [paused]" : "", repeat_one ? "  [repeat]" : "", shuffle ? "  [shuffle]" : "");
    else printf("\n");
    fflush(stdout);
}

static int name_cmp(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* All the .m3u files of a folder, in name order, as one playlist. Returns
   the index of the first entry of `first` (a file name in the folder), or
   0; -1 if the folder has no playlists. */
static int load_album(const char *dir, const char *first) {
    DIR *d = opendir(dir);
    if (!d) return -1;
    char *names[MAX_ENTRIES];
    int n = 0;
    for (struct dirent *de; (de = readdir(d)) && n < MAX_ENTRIES; ) {
        size_t l = strlen(de->d_name);
        if (l > 4 && (!strcmp(de->d_name + l - 4, ".m3u") || !strcmp(de->d_name + l - 4, ".M3U")))
            names[n++] = strdup(de->d_name);
    }
    closedir(d);
    if (!n) return -1;
    qsort(names, (size_t)n, sizeof *names, name_cmp);
    int start = 0;
    n_entries = 0;
    for (int i = 0; i < n; i++) {
        char path[2048];
        snprintf(path, sizeof path, "%s%s", base_dir, names[i]);
        long size;
        char *text = (char *)read_file(path, &size);
        if (first && !strcmp(names[i], first)) start = n_entries;
        if (text) {
            n_entries += m3u_parse(text, entries + n_entries, MAX_ENTRIES - n_entries);
            free(text);
        }
        free(names[i]);
    }
    return n_entries ? start : -1;
}

/* render the current entry to a .wav; 0 or -1 */
static int write_entry(int i, const char *wav) {
    if (play_frames < 0) { play_frames = (long long)DEFAULT_SECONDS * RATE; fade_frames = 0; }
    int frames = (int)(play_frames + fade_frames), done = 0, trim = open_ended;
    int16_t *pcm = malloc((size_t)frames * 4 + 4);
    if (!pcm) return -1;
    while (done < frames && !(trim && atomic_load(&finished))) {
        int n = frames - done < 4096 ? frames - done : 4096;
        render(pcm + 2 * done, n);
        done += n;
    }
    int r = gbt_write_wav(wav, pcm, done, RATE);
    free(pcm);
    if (r) { perror(wav); return -1; }
    char t[32];
    fmt_time(done, t);
    printf("%d/%d %s: wrote %s (%s)\n", i + 1, n_entries, cur_title, wav, t);
    return 0;
}

/* how long does a track of a .gbs play? Until it has looped or goes silent */
static void measure(GbSys *g, int track, int *len_ms, int *fade_ms) {
    static int16_t pcm[2 * 400];
    int rate = g->sample_rate, at = 0, loud = 0;
    gb_sys_start_track(g, track);
    while (at < DEFAULT_SECONDS * rate && !gb_sys_looped(g)) {
        gb_sys_run(g, pcm, 400);
        at += 400;
        for (int i = 0; i < 800; i++) if (pcm[i] > 96 || pcm[i] < -96) { loud = at; break; }
        if (at - loud >= SILENCE_SECONDS * rate) {
            *len_ms = (int)((loud + rate / 2) * 1000LL / rate); *fade_ms = 0;
            return;
        }
    }
    *len_ms = (int)(at * 1000LL / rate); *fade_ms = DEFAULT_FADE * 1000;
}

/* the .m3u that goes with a .gbs made from a ROM: names and lengths.
   list: which track of the ROM each one is. 0, 1 = someone else's is there, -1 */
static int write_playlist(const char *gbs_path, const uint8_t *gbs, size_t size, const int *list, int n) {
    static const char MADE[] = "# made by s8 gbs";
    char path[1400], old[sizeof MADE];
    size_t l = strlen(gbs_path) - 4;
    if (l + 5 > sizeof path) return -1;
    snprintf(path, sizeof path, "%.*s.m3u", (int)l, gbs_path);
    FILE *f = fopen(path, "rb");
    if (f) {
        size_t got = fread(old, 1, sizeof MADE - 1, f);
        fclose(f);
        if (got != sizeof MADE - 1 || memcmp(old, MADE, got)) {
            fprintf(stderr, "%s is already there and not from s8: left as it is\n", path);
            return 1;
        }
    }
    const char *base = gbs_path;
    for (const char *c = gbs_path; *c; c++) if (*c == '/' || *c == '\\') base = c + 1;
    static GbSys g;
    if (gb_sys_load_gbs(&g, gbs, size, 8000)) return -1;
    f = fopen(path, "wb");
    if (!f) { gb_sys_free(&g); perror(path); return -1; }
    fprintf(f, "%s: names and lengths for %s\n", MADE, base);
    for (int i = 0; i < n; i++) {
        char name[200];
        int len, fade;
        track_name(list[i], name, sizeof name);
        measure(&g, i, &len, &fade);
        fprintf(f, "%s::GBS,%d,", base, i);
        for (const char *c = name; *c; c++) {
            if (*c == ',' || *c == '\\') fputc('\\', f);
            fputc(*c, f);
        }
        len = (len + 999) / 1000;
        fprintf(f, ",%d:%02d,,%d\n", len / 60, len % 60, fade / 1000);
    }
    gb_sys_free(&g);
    int bad = ferror(f) != 0;
    if (fclose(f) || bad) { perror(path); return -1; }
    printf("wrote %s: their names and lengths\n", path);
    return 0;
}

/* every entry into a folder, as "01 Title.wav" */
static int write_all(const char *dir, int seconds) {
#ifdef _WIN32
    mkdir(dir);
#else
    mkdir(dir, 0777);                            /* may exist already */
#endif
    size_t l = strlen(dir);
    int bad = 0;
    for (int i = 0; i < n_entries; i++) {
        char name[160], path[1600];
        if (load_entry(i, seconds)) { bad = 1; continue; }
        int k = 0;                               /* $ is trouble in a shell */
        for (const char *c = cur_title; *c; c++) if (*c != '$') name[k++] = *c;
        name[k] = 0;
        for (char *c = name; *c; c++) if (strchr("/\\:*?\"<>|", *c) || (unsigned char)*c < 32) *c = '_';
        snprintf(path, sizeof path, "%s%s%02d %s.wav", dir, l && dir[l - 1] == '/' ? "" : "/", i + 1, name);
        if (write_entry(i, path)) return -1;
    }
    return bad ? -1 : 0;
}

static int usage(void) {
    fprintf(stderr, "usage: gbs FILE.gbs|GAME.gb|LIST.m3u|FOLDER [track|entry] [-o out.wav|FOLDER/|out.gbs [-s seconds]]\n"
                    "           [--effects] [--rescan] [--cgb] [--cgb-filter]\n"
                    "           [--tone raw|player|speaker] [--lowcut HZ] [--highcut HZ]\n");
    return 2;
}

int main(int argc, char **argv) {
    const char *file = NULL, *wav = NULL;
    int start = -1, seconds = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) wav = argv[++i];
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--effects")) effects = 1;
        else if (!strcmp(argv[i], "--rescan")) rescan = 1;
        else if (!strcmp(argv[i], "--cgb")) cgb = 1;
        else if (!strcmp(argv[i], "--cgb-filter")) cgb_filter = 1;
        else if (!strcmp(argv[i], "--tone") && i + 1 < argc) {
            const char *t = argv[++i];
            if (!strcmp(t, "raw")) lowcut_hz = highcut_hz = 0;
            else if (!strcmp(t, "player")) { lowcut_hz = 90; highcut_hz = 13000; }
            else if (!strcmp(t, "speaker")) { lowcut_hz = 400; highcut_hz = 3500; }
            else return usage();
        }
        else if (!strcmp(argv[i], "--lowcut") && i + 1 < argc) lowcut_hz = atof(argv[++i]);
        else if (!strcmp(argv[i], "--highcut") && i + 1 < argc) highcut_hz = atof(argv[++i]);
        else if (argv[i][0] != '-' && !file) file = argv[i];
        else if (argv[i][0] != '-' && start < 0) start = atoi(argv[i]) - 1;
        else return usage();
    }
    if (!file) return usage();
    tone_init();

    size_t fl = strlen(file);
    struct stat stt;
    if (fl > 4 && (!strcasecmp(file + fl - 4, ".vgm") || !strcasecmp(file + fl - 4, ".vgz"))) {
        long size;
        uint8_t *data = read_file(file, &size);
        if (!data) { perror(file); return 1; }
        int r = vgm_load(&vgm, data, (size_t)size, RATE);
        free(data);
        if (r) { fprintf(stderr, "%s: not a Game Boy VGM file\n", file); return 1; }
        if (cgb) gb_apu_set_model(&vgm.apu, GB_MODEL_CGB);
        is_vgm = 1;
        n_entries = 1;
        start = 0;
        tone_init();
        load_entry(0, seconds);
        char g[200], a[200];
        to_utf8(vgm.game, g, sizeof g); to_utf8(vgm.author, a, sizeof a);
        printf("%s\n%s\n%s\n", g[0] ? g : "(no game tag)", a, vgm.date);
        printf("VGM %X.%02X%s\n", vgm.version >> 8, vgm.version & 0xFF, vgm.loop ? ", loops" : "");
        goto play;
    }
    int is_dir = stat(file, &stt) == 0 && S_ISDIR(stt.st_mode);
    is_playlist = is_dir || (fl > 4 && (!strcmp(file + fl - 4, ".m3u") || !strcmp(file + fl - 4, ".M3U")));
    if (is_dir) {                                /* a folder: all its playlists */
        snprintf(base_dir, sizeof base_dir, "%s%s", file, file[fl - 1] == '/' ? "" : "/");
        int first = load_album(base_dir, NULL);
        if (first < 0) { fprintf(stderr, "%s: no .m3u playlists with GBS entries\n", file); return 1; }
        if (start < 0) start = first;
    } else if (is_playlist) {
        long size;
        char *text = (char *)read_file(file, &size);
        if (!text) { perror(file); return 1; }
        n_entries = m3u_parse(text, entries, MAX_ENTRIES);
        free(text);
        if (!n_entries) { fprintf(stderr, "%s: no GBS entries\n", file); return 1; }
        const char *slash = strrchr(file, '/');
        if (slash) snprintf(base_dir, sizeof base_dir, "%.*s/", (int)(slash - file), file);
        if (n_entries == 1) {                    /* one track per .m3u: play the album */
            int saved = n_entries;
            M3uEntry one = entries[0];
            int first = load_album(base_dir[0] ? base_dir : ".", slash ? slash + 1 : file);
            if (first < 0 || n_entries <= 1) { n_entries = saved; entries[0] = one; }
            else if (start < 0) start = first;
        }
    } else {
        /* A .gbs: one entry per track, in the file's own order. If .m3u
           playlists next to it name its tracks (the usual rip layout), they
           supply song names and lengths. */
        static M3uEntry named[MAX_ENTRIES];
        const char *slash = strrchr(file, '/');
        const char *base = slash ? slash + 1 : file;
        if (slash) snprintf(base_dir, sizeof base_dir, "%.*s/", (int)(slash - file), file);
        int n_named = 0;
        if (load_album(base_dir[0] ? base_dir : ".", NULL) >= 0)
            for (int i = 0; i < n_entries; i++)
                if (!strcmp(entries[i].file, base)) named[n_named++] = entries[i];
        is_playlist = 1;                                  /* paths are base_dir + file */
        memset(&entries[0], 0, sizeof entries[0]);
        snprintf(entries[0].file, sizeof entries[0].file, "%s", base);
        entries[0].time_ms = entries[0].fade_ms = -1;
        n_entries = 1;
        if (load_entry(0, seconds)) return 1;
        if (sys.ripped && !effects && gb_rip_music(&sys)) sys.gbs.tracks = gb_rip_music(&sys);
        n_entries = sys.gbs.tracks < MAX_ENTRIES ? sys.gbs.tracks : MAX_ENTRIES;
        for (int t = 0; t < n_entries; t++) {
            M3uEntry e = entries[0];
            e.track = t;
            for (int i = 0; i < n_named; i++) if (named[i].track == t) { e = named[i]; break; }
            snprintf(e.file, sizeof e.file, "%s", base);
            entries[t] = e;
        }
        if (start < 0) start = sys.gbs.first_track;
    }
    if (start < 0) start = 0;
    if (start >= n_entries) start = n_entries - 1;
    if (load_entry(start, seconds)) return 1;

    {
    char t1[100], t2[100], t3[100];
    to_utf8(sys.gbs.title, t1, sizeof t1); to_utf8(sys.gbs.author, t2, sizeof t2);
    to_utf8(sys.gbs.copyright, t3, sizeof t3);
    if (sys.ripped) printf("%s\n", t1);
    else printf("%s\n%s\n%s\n", t1, t2, t3);
    if (sys.ripped) printf("%d tracks found in the ROM%s\n", n_entries, effects ? "" : " (--effects adds the sound effects)");
    else printf("%d %s, play driven by %s%s\n", n_entries, is_playlist ? "playlist entries" : "tracks",
           (sys.gbs.tac & 4) ? "the timer" : "vblank", (sys.gbs.tac & 0x80) ? ", CGB double speed" : "");
    }
play:

    if (wav && strlen(wav) > 4 && !strcasecmp(wav + strlen(wav) - 4, ".gbs")) {
        size_t size = 0;
        int kept = 0, ok = 0, list[255];
        if (!sys.ripped) { fprintf(stderr, "only a game's ROM (.gb) can be made into a .gbs\n"); return 1; }
        fprintf(stderr, "making a .gbs and checking every track...\n");
        uint8_t *gbs = gb_rip_gbs(&sys, n_entries, &size, &kept, list, rip_log, NULL);
        if (!gbs) fprintf(stderr, "this game's music can't be made into a .gbs (-o FOLDER/ makes .wav files)\n");
        else {
            FILE *f = fopen(wav, "wb");
            ok = f && fwrite(gbs, 1, size, f) == size;
            if (f && fclose(f)) ok = 0;
            if (ok) printf("wrote %s: %d of %d tracks, %d KB\n", wav, kept, n_entries, (int)((size + 1023) / 1024));
            else perror(wav);
            if (ok && write_playlist(wav, gbs, size, list, kept) < 0) ok = 0;
        }
        free(gbs);
        gb_sys_free(&sys);
        return ok ? 0 : 1;
    }
    if (wav) {                                   /* offline: one entry, or all into a folder */
        size_t wl = strlen(wav);
        int dir = (wl && (wav[wl - 1] == '/' || wav[wl - 1] == '\\')) || (stat(wav, &stt) == 0 && S_ISDIR(stt.st_mode));
        int r = dir ? write_all(wav, seconds) : write_entry(start, wav);
        gb_sys_free(&sys);
        return r ? 1 : 0;
    }

    SDL_SetMainReady();
    SDL_AudioSpec want;
    SDL_zero(want);
    want.freq = RATE; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 2048; want.callback = audio_cb;
    SDL_AudioDeviceID dev = SDL_InitSubSystem(SDL_INIT_AUDIO) ? 0 : SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
    if (!dev) {
        fprintf(stderr, "could not open an audio device (%s)\n", SDL_GetError());
        return 1;
    }
    SDL_PauseAudioDevice(dev, 0);
    int live = term_is_tty();
    if (live) term_keys_raw();                   /* restored at exit, also on Ctrl-C */
    int cur = start, quit = 0;
    srand((unsigned)time(NULL));
    if (!live) show(cur, 0);
    while (!quit) {
        int c = live ? get_key(200) : (term_sleep_ms(100), -1);
        int next = cur, ended = atomic_load(&finished);
        if (c == 'q') quit = 1;
        else if (c == ' ') atomic_store(&paused, !atomic_load(&paused));
        else if (c == 'l') repeat_one = !repeat_one;
        else if (c == 's') shuffle = !shuffle;
        else if (c == 'R' || c == 'L') {               /* seek 10 s */
            SDL_LockAudioDevice(dev);                  /* the audio thread waits meanwhile */
            seek_to(cur, pos + (c == 'R' ? 10 : -10) * (long long)RATE, seconds);
            SDL_UnlockAudioDevice(dev);
        }
        else if (ended && repeat_one) next = -2;      /* restart the same entry */
        else if (c == 'n' || ended) next = shuffle && n_entries > 1 ? (cur + 1 + rand() % (n_entries - 1)) % n_entries : cur + 1;
        else if (c == 'p') next = cur - 1;
        if (next == -2) {
            SDL_LockAudioDevice(dev);
            load_entry(cur, seconds);
            SDL_UnlockAudioDevice(dev);
            next = cur;
        }
        if (next >= n_entries) { if (ended) quit = 1; next = n_entries - 1; }
        if (next < 0) next = 0;
        if (!quit && next != cur) {
            SDL_LockAudioDevice(dev);              /* the audio thread waits meanwhile */
            if (load_entry(next, seconds) == 0) cur = next;
            else load_entry(cur, seconds);
            SDL_UnlockAudioDevice(dev);
            if (!live) show(cur, 0);
        }
        if (live && !quit) show(cur, 1);
    }
    SDL_CloseAudioDevice(dev);
    SDL_Quit();
    gb_sys_free(&sys);
    return 0;
}
