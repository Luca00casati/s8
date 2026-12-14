/* play.c - real-time playback through miniaudio, with a small keyboard
 * interface for muting channels, live mode and jamming over the song.
 * (For editing songs, use the tracker: ./editor)
 *
 * Build: make play
 * Run:   ./play [song.s8] [--cgb] [--seconds N] [--midi DEVICE [--midi-sync]]
 *        (no file = built-in demo; --seconds = no UI, just play N seconds)
 *
 * Keys:  space play/stop    1-4 mute PU1/PU2/WAV/NOI    q quit
 *        z s x d c v g b h n j m ,  piano (C..C)   - =  octave down/up
 *        tab  jam channel     [ ]  jam instrument   < >  tempo
 *        p  live mode on/off      i o  queue previous/next song row (live)
 */
#define _DEFAULT_SOURCE
#include "demo.h"
#include "s8audio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <termios.h>
#include <unistd.h>
#include <sys/select.h>

#define RATE 44100

static GbtSong  song;
static S8Status st;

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
    s8a_status(&st);
    printf("\r\x1b[K%s %3d BPM |", st.playing ? (st.live ? "LIVE" : "PLAY") : "STOP", st.tempo);
    if (st.live) printf(" row %02X%s |", scene, st.ch[0].queued >= 0 || st.ch[1].queued >= 0 ||
                        st.ch[2].queued >= 0 || st.ch[3].queued >= 0 ? " queued" : "");
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        if (st.ch[ch].muted)          printf(" %s ----- |", CH_NAME[ch]);
        else if (!st.ch[ch].pos_valid) printf(" %s  off  |", CH_NAME[ch]);
        else printf(" %s %02X.%X.%X |", CH_NAME[ch], st.ch[ch].song_row, st.ch[ch].chain_row, st.ch[ch].phrase_row);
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
        s8a_live_queue(ch, song.song[row][ch] != GBT_NONE ? row : GBT_LIVE_STOP);
}

int main(int argc, char **argv) {
    int seconds = 0, cgb = 0, sync = 0;
    const char *file = NULL, *midi = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--cgb")) cgb = 1;
        else if (!strcmp(argv[i], "--midi") && i + 1 < argc) midi = argv[++i];
        else if (!strcmp(argv[i], "--midi-sync")) sync = 1;
        else if (argv[i][0] != '-' && !file) file = argv[i];
        else { fprintf(stderr, "usage: play [song.s8] [--cgb] [--seconds N] [--midi DEVICE [--midi-sync]]\n"); return 2; }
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

    const char *dev = NULL;
    if (s8a_start(&song, RATE, &dev)) { fprintf(stderr, "could not open an audio device\n"); return 1; }
    if (cgb) s8a_model(GB_MODEL_CGB);
    if (midi) {
        if (s8a_midi_open(midi)) { s8a_close(); fprintf(stderr, "cannot open MIDI input %s\n", midi); return 1; }
        if (sync) s8a_clock_sync(1);
        printf("MIDI in: %s%s\n", midi, sync ? " (clock sync: waiting for Start)" : "");
    }
    if (!sync) s8a_play(0);
    printf("playing on: %s\n", dev);

    if (seconds > 0 || !isatty(STDIN_FILENO)) {  /* headless */
        sleep((unsigned)(seconds > 0 ? seconds : 10));
    } else {
        printf("space play/stop  1-4 mute  zsxdcvgbhnjm, piano  -= octave  "
               "tab jam ch  [] instr  <> tempo  p live  io row  q quit\n");
        raw_enable();
        int jam_ch = GBT_PU2, jam_instr = 1, octave = 4, quit = 0, scene = 0;
        while (!quit) {
            int c = read_key(50);
            s8a_status(&st);
            int semi = piano_key(c);
            if (semi >= 0) {
                s8a_note(jam_ch, (octave + 1) * 12 + semi, jam_instr);
            } else switch (c) {
            case 'q': quit = 1; break;
            case ' ': if (st.playing) s8a_stop(); else s8a_play(0); break;
            case '1': case '2': case '3': case '4':
                s8a_mute(c - '1', !st.ch[c - '1'].muted);
                break;
            case '-': if (octave > 1) octave--; break;
            case '=': if (octave < 8) octave++; break;
            case '\t': jam_ch = (jam_ch + 1) % GBT_CHANNELS; break;
            case '[': if (jam_instr > 0) jam_instr--; break;
            case ']': if (jam_instr < GBT_NUM_INSTR - 1) jam_instr++; break;
            case '<': if (st.tempo > 40) s8a_tempo(st.tempo - 5); break;
            case '>': if (st.tempo < 255) s8a_tempo(st.tempo + 5); break;
            case 'p':
                if (!st.live) scene = st.ch[0].pos_valid ? st.ch[0].song_row : 0;
                s8a_live(!st.live);
                break;
            case 'o': case 'i':
                if (!st.live) break;
                scene = (scene + (c == 'o' ? 1 : rows - 1)) % rows;
                queue_scene(scene);
                break;
            }
            status(jam_ch, jam_instr, octave, scene);
        }
    }
    s8a_close();
    return 0;
}
