/* play.c - real-time playback through miniaudio, with a small keyboard
 * interface for muting channels, live mode and jamming over the song.
 *
 * Build: make play
 * Run:   ./play [song.s8] [--cgb] [--seconds N]
 *        (no file = built-in demo; --seconds = no UI, just play N seconds)
 *
 * Keys:  space play/stop    1-4 mute PU1/PU2/WAV/NOI    q quit
 *        z s x d c v g b h n j m ,  piano (C..C)   - =  octave down/up
 *        tab  jam channel     [ ]  jam instrument   < >  tempo
 *        p  live mode on/off      i o  queue previous/next song row (live)
 */
#define _DEFAULT_SOURCE
#include "demo.h"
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

static GbtSong   song;
static GbtPlayer player;
static ma_mutex  lock;           /* guards `player` between UI and audio thread */

static void audio_cb(ma_device *dev, void *out, const void *in, ma_uint32 frames) {
    (void)dev; (void)in;
    ma_mutex_lock(&lock);
    gbt_render(&player, (int16_t *)out, (int)frames);
    ma_mutex_unlock(&lock);
}

/* ---------- terminal raw mode ---------- */
static struct termios saved_tio;
static int raw_on;

static void raw_off(void) {
    if (raw_on) { tcsetattr(STDIN_FILENO, TCSANOW, &saved_tio); raw_on = 0; }
    printf("\x1b[?25h\n");                       /* show cursor */
    fflush(stdout);
}
static void on_signal(int sig) { raw_off(); signal(sig, SIG_DFL); raise(sig); }

static void raw_enable(void) {
    struct termios t;
    tcgetattr(STDIN_FILENO, &saved_tio);
    t = saved_tio;
    t.c_lflag &= (tcflag_t)~(ICANON | ECHO);     /* keep ISIG: ctrl-c still works */
    t.c_cc[VMIN] = 0; t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &t);
    raw_on = 1;
    atexit(raw_off);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    printf("\x1b[?25l");                         /* hide cursor */
}

static int read_key(int timeout_ms) {
    fd_set fds;
    struct timeval tv = { 0, timeout_ms * 1000 };
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) return -1;
    unsigned char c;
    return read(STDIN_FILENO, &c, 1) == 1 ? c : -1;
}

/* ---------- UI ---------- */
static const char *CH_NAME[4] = {"PU1", "PU2", "WAV", "NOI"};

static void status(int jam_ch, int jam_instr, int octave, int scene) {
    ma_mutex_lock(&lock);
    GbtPlayer p = player;                        /* snapshot (plain struct copy) */
    ma_mutex_unlock(&lock);
    printf("\r\x1b[K%s %3d BPM |", p.playing ? (p.live ? "LIVE" : "PLAY") : "STOP", p.tempo);
    if (p.live) printf(" row %02X%s |", scene, p.v[0].queued >= 0 || p.v[1].queued >= 0 ||
                       p.v[2].queued >= 0 || p.v[3].queued >= 0 ? " queued" : "");
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        const GbtVoice *v = &p.v[ch];
        if (v->muted)        printf(" %s ----- |", CH_NAME[ch]);
        else if (!v->active) printf(" %s  off  |", CH_NAME[ch]);
        else printf(" %s %02X.%X.%X |", CH_NAME[ch], v->song_row, v->chain_row, v->phrase_row);
    }
    printf(" jam %s i%02X oct %d", CH_NAME[jam_ch], jam_instr, octave);
    fflush(stdout);
}

static int piano_key(int c) {                    /* key -> semitone, or -1 */
    static const char keys[] = "zsxdcvgbhnjm,";
    const char *k = c > 0 ? strchr(keys, c) : NULL;
    return k ? (int)(k - keys) : -1;
}

/* queue song row `row` on every channel (empty cells stop the channel) */
static void queue_scene(int row) {
    for (int ch = 0; ch < GBT_CHANNELS; ch++)
        gbt_live_queue(&player, ch, song.song[row][ch] != GBT_NONE ? row : GBT_LIVE_STOP);
}

int main(int argc, char **argv) {
    int seconds = 0, cgb = 0;
    const char *file = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--cgb")) cgb = 1;
        else if (argv[i][0] != '-' && !file) file = argv[i];
        else { fprintf(stderr, "usage: play [song.s8] [--cgb] [--seconds N]\n"); return 2; }
    }

    if (file) {
        char err[128];
        if (gbt_song_load(&song, file, err, sizeof err)) { fprintf(stderr, "%s: %s\n", file, err); return 1; }
    } else demo_song(&song);
    int rows = 0;                                /* song length, for live mode */
    for (int r = 0; r < GBT_SONG_ROWS; r++)
        for (int ch = 0; ch < GBT_CHANNELS; ch++)
            if (song.song[r][ch] != GBT_NONE) rows = r + 1;
    if (rows == 0) rows = 1;

    gbt_init(&player, &song, RATE);
    if (cgb) gbt_set_model(&player, GB_MODEL_CGB);
    gbt_play(&player, 0);

    if (ma_mutex_init(&lock) != MA_SUCCESS) { fprintf(stderr, "mutex init failed\n"); return 1; }
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format   = ma_format_s16;
    cfg.playback.channels = 2;
    cfg.sampleRate        = RATE;
    cfg.periodSizeInMilliseconds = 10;           /* low latency for jamming */
    cfg.dataCallback      = audio_cb;
    ma_device dev;
    if (ma_device_init(NULL, &cfg, &dev) != MA_SUCCESS) {
        fprintf(stderr, "could not open an audio device\n");
        return 1;
    }
    if (ma_device_start(&dev) != MA_SUCCESS) {
        fprintf(stderr, "could not start the audio device\n");
        ma_device_uninit(&dev);
        return 1;
    }
    printf("playing on: %s\n", dev.playback.name);

    if (seconds > 0 || !isatty(STDIN_FILENO)) {  /* headless */
        sleep((unsigned)(seconds > 0 ? seconds : 10));
    } else {
        printf("space play/stop  1-4 mute  zsxdcvgbhnjm, piano  -= octave  "
               "tab jam ch  [] instr  <> tempo  p live  io row  q quit\n");
        raw_enable();
        int jam_ch = GBT_PU2, jam_instr = 1, octave = 4, quit = 0, scene = 0;
        while (!quit) {
            int c = read_key(50);
            ma_mutex_lock(&lock);
            int semi = piano_key(c);
            if (semi >= 0) {
                gbt_note(&player, jam_ch, (octave + 1) * 12 + semi, jam_instr);
            } else switch (c) {
            case 'q': quit = 1; break;
            case ' ':
                if (player.playing) gbt_stop(&player); else gbt_play(&player, 0);
                break;
            case '1': case '2': case '3': case '4':
                gbt_mute(&player, c - '1', !player.v[c - '1'].muted);
                break;
            case '-': if (octave > 1) octave--; break;
            case '=': if (octave < 8) octave++; break;
            case '\t': jam_ch = (jam_ch + 1) % GBT_CHANNELS; break;
            case '[': if (jam_instr > 0) jam_instr--; break;
            case ']': if (jam_instr < GBT_NUM_INSTR - 1) jam_instr++; break;
            case '<': if (player.tempo > 40) player.tempo -= 5; break;
            case '>': if (player.tempo < 255) player.tempo += 5; break;
            case 'p':
                if (!player.live) scene = player.v[0].active ? player.v[0].song_row : 0;
                gbt_live(&player, !player.live);
                break;
            case 'o': case 'i':
                if (!player.live) break;
                scene = (scene + (c == 'o' ? 1 : rows - 1)) % rows;
                queue_scene(scene);
                break;
            }
            ma_mutex_unlock(&lock);
            status(jam_ch, jam_instr, octave, scene);
        }
    }

    ma_device_uninit(&dev);
    ma_mutex_uninit(&lock);
    return 0;
}
