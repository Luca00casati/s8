/* gbs.c - play Game Boy music files (.gbs) on the emulated CPU + APU.
 *
 *   ./gbs FILE.gbs [track]                     play live (n/p: next/prev, q: quit)
 *   ./gbs FILE.gbs [track] -o out.wav [-s N]   render N seconds (default 120) to a .wav
 *   options: --cgb (Game Boy Color sound filter)
 *
 * Tracks are numbered from 1, like most players.
 */
#define _DEFAULT_SOURCE
#include "gbsys.h"
#include "gbtrack.h"                            /* gbt_write_wav */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <termios.h>
#include <unistd.h>
#include <sys/select.h>

#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#include "third_party/miniaudio.h"

#define RATE 44100

static GbSys sys;                               /* owned by the audio thread while playing */
static atomic_int want_track, cur_track;
static int n_tracks;                            /* read-only copy for the UI thread */

static void audio_cb(ma_device *dev, void *out, const void *in, ma_uint32 frames) {
    (void)dev; (void)in;
    int t = atomic_load(&want_track);
    if (t != atomic_load(&cur_track)) { gb_sys_start_track(&sys, t); atomic_store(&cur_track, t); }
    gb_sys_run(&sys, (int16_t *)out, (int)frames);
}

static struct termios saved_tio;
static int raw_on;
static void raw_off(void) {
    if (raw_on) { tcsetattr(STDIN_FILENO, TCSANOW, &saved_tio); raw_on = 0; }
    printf("\n");
}
static void on_signal(int sig) { raw_off(); signal(sig, SIG_DFL); raise(sig); }

static int read_key(int ms) {
    fd_set fds;
    struct timeval tv = { 0, ms * 1000 };
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) return -1;
    unsigned char c;
    return read(STDIN_FILENO, &c, 1) == 1 ? c : -1;
}

static void show(void) {
    printf("\r\x1b[Ktrack %d/%d   n next  p previous  q quit", atomic_load(&want_track) + 1, n_tracks);
    fflush(stdout);
}

int main(int argc, char **argv) {
    const char *file = NULL, *wav = NULL;
    int track = -1, seconds = 120, cgb = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) wav = argv[++i];
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--cgb")) cgb = 1;
        else if (argv[i][0] != '-' && !file) file = argv[i];
        else if (argv[i][0] != '-' && track < 0) track = atoi(argv[i]) - 1;
        else { fprintf(stderr, "usage: gbs FILE.gbs [track] [-o out.wav [-s seconds]] [--cgb]\n"); return 2; }
    }
    if (!file) { fprintf(stderr, "usage: gbs FILE.gbs [track] [-o out.wav [-s seconds]] [--cgb]\n"); return 2; }

    FILE *f = fopen(file, "rb");
    if (!f) { perror(file); return 1; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = size > 0 ? malloc((size_t)size) : NULL;
    if (!data || fread(data, 1, (size_t)size, f) != (size_t)size) { fclose(f); fprintf(stderr, "%s: read error\n", file); return 1; }
    fclose(f);
    if (gb_sys_load_gbs(&sys, data, (size_t)size, RATE)) { fprintf(stderr, "%s: not a supported .gbs file\n", file); return 1; }
    free(data);
    if (cgb) gb_sys_set_cgb(&sys, 1);                  /* kept across track changes */
    if (track < 0) track = sys.gbs.first_track;
    if (track >= sys.gbs.tracks) track = sys.gbs.tracks - 1;
    gb_sys_start_track(&sys, track);

    printf("%s\n%s\n%s\n", sys.gbs.title, sys.gbs.author, sys.gbs.copyright);
    printf("%d tracks, play driven by %s%s\n", sys.gbs.tracks, (sys.gbs.tac & 4) ? "the timer" : "vblank",
           (sys.gbs.tac & 0x80) ? ", CGB double speed" : "");

    if (wav) {                                   /* offline render */
        int frames = seconds * RATE;
        int16_t *pcm = malloc((size_t)frames * 4);
        if (!pcm) return 1;
        gb_sys_run(&sys, pcm, frames);
        int r = gbt_write_wav(wav, pcm, frames, RATE);
        free(pcm);
        gb_sys_free(&sys);
        if (r) { perror(wav); return 1; }
        printf("track %d: wrote %s (%d s)\n", track + 1, wav, seconds);
        return 0;
    }

    n_tracks = sys.gbs.tracks;
    atomic_store(&want_track, track);
    atomic_store(&cur_track, track);
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_s16;
    cfg.playback.channels = 2;
    cfg.sampleRate = RATE;
    cfg.dataCallback = audio_cb;
    ma_device dev;
    if (ma_device_init(NULL, &cfg, &dev) != MA_SUCCESS || ma_device_start(&dev) != MA_SUCCESS) {
        fprintf(stderr, "could not open an audio device\n");
        return 1;
    }
    if (!isatty(STDIN_FILENO)) {                 /* headless: just play */
        sleep((unsigned)seconds);
    } else {
        tcgetattr(STDIN_FILENO, &saved_tio);
        struct termios t = saved_tio;
        t.c_lflag &= (tcflag_t)~(ICANON | ECHO);
        tcsetattr(STDIN_FILENO, TCSANOW, &t);
        raw_on = 1;
        atexit(raw_off);
        signal(SIGINT, on_signal);
        signal(SIGTERM, on_signal);
        show();
        for (int c; (c = read_key(100)) != 'q'; ) {
            int tr = atomic_load(&want_track);
            if (c == 'n' && tr + 1 < n_tracks) atomic_store(&want_track, tr + 1);
            if (c == 'p' && tr > 0) atomic_store(&want_track, tr - 1);
            if (c == 'n' || c == 'p') show();
        }
    }
    ma_device_uninit(&dev);
    gb_sys_free(&sys);
    return 0;
}
