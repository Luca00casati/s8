/* s8audio.c - lock-free UI -> audio bridge on top of miniaudio. C11. */
#define _DEFAULT_SOURCE
#include "s8audio.h"
#include "midi.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static void sleep_ms(int ms) { Sleep((DWORD)ms); }
#else
#include <time.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <unistd.h>
static void sleep_ms(int ms) { struct timespec ts = { 0, ms * 1000000L }; nanosleep(&ts, NULL); }
#endif

#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#include "third_party/miniaudio.h"

enum { MSG_PATCH, MSG_PLAY, MSG_STOP, MSG_NOTE, MSG_MUTE, MSG_LIVE, MSG_QUEUE, MSG_MODEL, MSG_TEMPO,
       MSG_PLAY_CHAIN, MSG_PLAY_PHRASE, MSG_MIDI, MSG_SYNC };

#define PATCH_BYTES 56
#define QUEUE_SIZE  8192                      /* power of two */

typedef struct {
    uint8_t  type;
    int16_t  a, b, c;
    uint32_t offset;
    uint16_t len;
    uint8_t  data[PATCH_BYTES];
} Msg;

/* ---- SPSC queues: one per producer thread (UI, MIDI), consumer = audio ---- */
#define MIDI_QUEUE_SIZE 1024
typedef struct { Msg *buf; unsigned size; atomic_uint head, tail; } Queue;
static Msg ui_buf[QUEUE_SIZE], midi_buf[MIDI_QUEUE_SIZE];
static Queue ui_q = { .buf = ui_buf, .size = QUEUE_SIZE }, midi_q = { .buf = midi_buf, .size = MIDI_QUEUE_SIZE };

static int q_push(Queue *q, const Msg *m) {
    unsigned t = atomic_load_explicit(&q->tail, memory_order_relaxed);
    unsigned h = atomic_load_explicit(&q->head, memory_order_acquire);
    if (t - h >= q->size) return 0;
    q->buf[t & (q->size - 1)] = *m;
    atomic_store_explicit(&q->tail, t + 1, memory_order_release);
    return 1;
}

/* ---- state ---- */
static const GbtSong *ui_song;                /* UI thread's song              */
static GbtSong audio_song;                        /* what the audio thread has     */
static GbtSong play_song;                     /* audio thread only             */
static GbtPlayer player;                      /* audio thread only             */
static ma_device device;
static int device_open;
static int midi_events;                       /* audio thread: MIDI events seen */

/* status: seqlock, written by the audio thread. The payload is copied word
   by word with relaxed atomics, so reader and writer never race. */
#define STATUS_WORDS (sizeof(S8Status) / sizeof(int))
static atomic_int status_words[STATUS_WORDS];
static atomic_uint status_seq;

static void publish_status(void) {
    S8Status s;
    memset(&s, 0, sizeof s);
    s.playing = player.playing; s.live = player.live;
    s.tempo = player.tempo; s.model = player.apu.model;
    s.clock_sync = player.clock_sync; s.midi_events = midi_events;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        const GbtVoice *v = &player.v[ch];
        s.ch[ch].active = v->active;
        s.ch[ch].muted = v->muted;
        s.ch[ch].sounding = v->playing;
        s.ch[ch].note = v->note;
        s.ch[ch].instr = v->instr;
        s.ch[ch].queued = v->queued;
        s.ch[ch].pos_valid = v->pos_valid && player.playing && v->active;
        s.ch[ch].song_row = v->pos_song_row;
        s.ch[ch].chain_row = v->pos_chain_row;
        s.ch[ch].phrase_row = v->pos_phrase_row;
        s.ch[ch].chain = v->pos_chain;
        s.ch[ch].phrase = v->pos_phrase;
        s.ch[ch].solo = v->solo;
    }
    int w[STATUS_WORDS];
    memcpy(w, &s, sizeof w);
    unsigned seq = atomic_load_explicit(&status_seq, memory_order_relaxed);
    atomic_store_explicit(&status_seq, seq + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    for (size_t i = 0; i < STATUS_WORDS; i++) atomic_store_explicit(&status_words[i], w[i], memory_order_relaxed);
    atomic_store_explicit(&status_seq, seq + 2, memory_order_release);
}

void s8a_status(S8Status *out) {
    int w[STATUS_WORDS];
    for (;;) {
        unsigned s1 = atomic_load_explicit(&status_seq, memory_order_acquire);
        if (s1 & 1) continue;
        for (size_t i = 0; i < STATUS_WORDS; i++) w[i] = atomic_load_explicit(&status_words[i], memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&status_seq, memory_order_relaxed) == s1) break;
    }
    memcpy(out, w, sizeof w);
}

/* ---- audio thread ---- */
static int midi_instr[GBT_CHANNELS];          /* instrument per MIDI channel 1-4 */

static void handle_midi(const Msg *m) {
    int type = m->a, ch = m->b, d1 = m->c, d2 = (int)m->offset;
    midi_events++;
    switch (type) {
    case MIDI_NOTE_ON:
        if (ch < GBT_CHANNELS) gbt_note(&player, ch, d1, midi_instr[ch]);
        break;
    case MIDI_NOTE_OFF:                       /* monophonic: only the sounding note */
        if (ch < GBT_CHANNELS && player.v[ch].note == d1) gbt_note_off(&player, ch);
        break;
    case MIDI_PROGRAM: if (ch < GBT_CHANNELS) midi_instr[ch] = d1 % GBT_NUM_INSTR; break;
    case MIDI_CLOCK:    gbt_clock(&player); break;
    case MIDI_START:    if (player.clock_sync) gbt_play(&player, 0); break;
    case MIDI_CONTINUE: if (player.clock_sync && !player.playing) gbt_play(&player, 0); break;
    case MIDI_STOP:     if (player.clock_sync) gbt_stop(&player); break;
    }
    (void)d2;
}

static void handle(const Msg *m) {
    switch (m->type) {
    case MSG_PATCH: memcpy((uint8_t *)&play_song + m->offset, m->data, m->len); break;
    case MSG_PLAY:  gbt_play(&player, m->a); break;
    case MSG_STOP:  gbt_stop(&player); break;
    case MSG_NOTE:
        gbt_note(&player, m->a & 3, m->b, m->c);
        if (m->a & 4) player.v[m->a & 3].kill = 24;          /* preview: one beat */
        break;
    case MSG_MUTE:  gbt_mute(&player, m->a, m->b); break;
    case MSG_LIVE:  gbt_live(&player, m->a); break;
    case MSG_QUEUE: gbt_live_queue(&player, m->a, m->c); break;
    case MSG_MODEL: gbt_set_model(&player, m->a); break;
    case MSG_TEMPO: if (m->c >= 20) player.tempo = m->c; break;
    case MSG_PLAY_CHAIN:  gbt_play_chain(&player, m->a, m->c); break;
    case MSG_PLAY_PHRASE: gbt_play_phrase(&player, m->a, m->c); break;
    case MSG_MIDI: handle_midi(m); break;
    case MSG_SYNC: gbt_clock_sync(&player, m->a); break;
    }
}

static void audio_cb(ma_device *dev, void *out, const void *in, ma_uint32 frames) {
    (void)dev; (void)in;
    Queue *qs[2] = { &ui_q, &midi_q };
    for (int i = 0; i < 2; i++) {
        Queue *q = qs[i];
        unsigned h = atomic_load_explicit(&q->head, memory_order_relaxed);
        unsigned t = atomic_load_explicit(&q->tail, memory_order_acquire);
        for (; h != t; h++) handle(&q->buf[h & (q->size - 1)]);
        atomic_store_explicit(&q->head, h, memory_order_release);
    }
    gbt_render(&player, (int16_t *)out, (int)frames);
    publish_status();
}

/* ---- UI thread ---- */
int s8a_sync(void) {
    if (!ui_song) return 1;
    const uint8_t *a = (const uint8_t *)ui_song;
    uint8_t *b = (uint8_t *)&audio_song;
    for (size_t off = 0; off < sizeof audio_song; off += PATCH_BYTES) {
        size_t len = sizeof audio_song - off < PATCH_BYTES ? sizeof audio_song - off : PATCH_BYTES;
        if (!memcmp(a + off, b + off, len)) continue;
        Msg m = { .type = MSG_PATCH, .offset = (uint32_t)off, .len = (uint16_t)len };
        memcpy(m.data, a + off, len);
        if (!q_push(&ui_q, &m)) return 0;
        memcpy(b + off, a + off, len);
    }
    return 1;
}

static void send(uint8_t type, int a, int b, int c) {
    s8a_sync();                                   /* edits first, then the command */
    Msg m = { .type = type, .a = (int16_t)a, .b = (int16_t)b, .c = (int16_t)c };
    while (!q_push(&ui_q, &m)) {                  /* queue full: wait for audio */
        sleep_ms(1);
        s8a_sync();
    }
}

void s8a_play(int row)              { send(MSG_PLAY, row, 0, 0); }
void s8a_stop(void)                 { send(MSG_STOP, 0, 0, 0); }
void s8a_note(int ch, int n, int i) { send(MSG_NOTE, ch & 3, n, i); }
void s8a_preview(int ch, int n, int i) { send(MSG_NOTE, (ch & 3) | 4, n, i); }
void s8a_mute(int ch, int muted)    { send(MSG_MUTE, ch, muted, 0); }
void s8a_live(int on)               { send(MSG_LIVE, on, 0, 0); }
void s8a_live_queue(int ch, int r)  { send(MSG_QUEUE, ch, 0, r); }
void s8a_model(int model)           { send(MSG_MODEL, model, 0, 0); }
void s8a_tempo(int bpm)             { send(MSG_TEMPO, 0, 0, bpm); }
void s8a_play_chain(int ch, int c)  { send(MSG_PLAY_CHAIN, ch, 0, c); }
void s8a_play_phrase(int ch, int p) { send(MSG_PLAY_PHRASE, ch, 0, p); }
void s8a_clock_sync(int on)         { send(MSG_SYNC, on, 0, 0); }

/* ---- MIDI input ----
   Three backends: raw MIDI device files on Linux and other Unixes, winmm on
   Windows, Core MIDI on macOS. Each has one input thread (the system's
   callback thread, or ours), the only producer of midi_q. */
static MidiParser midi_parser;

static void midi_feed(const uint8_t *b, int n) {
    for (int i = 0; i < n; i++) {
        MidiEvent ev;
        if (!midi_parse(&midi_parser, b[i], &ev)) continue;
        Msg m = { .type = MSG_MIDI, .a = (int16_t)ev.type, .b = (int16_t)ev.channel,
                  .c = (int16_t)ev.data1, .offset = (uint32_t)ev.data2 };
        q_push(&midi_q, &m);                          /* full: drop (audio stalled) */
    }
}

/* device spec: a number (index in the list), else part of the name */
static int spec_index(const char *spec) {
    if (!*spec) return -1;
    for (const char *p = spec; *p; p++) if (*p < '0' || *p > '9') return -1;
    return atoi(spec);
}
#if defined(_WIN32) || defined(__APPLE__)
static int name_matches(const char *name, const char *spec) {
    size_t n = strlen(spec);
    for (const char *p = name; *p; p++) {
        size_t k = 0;
        while (k < n && p[k]) {
            char a = p[k], b = spec[k];
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if (a != b) break;
            k++;
        }
        if (k == n) return 1;
    }
    return 0;
}
#endif

#if defined(_WIN32)
#include <mmsystem.h>
static HMIDIIN midi_in;

static void CALLBACK midi_cb(HMIDIIN h, UINT msg, DWORD_PTR inst, DWORD_PTR p1, DWORD_PTR p2) {
    (void)h; (void)inst; (void)p2;
    if (msg != MIM_DATA) return;                      /* SysEx (MIM_LONGDATA): ignored */
    uint8_t b[3] = { (uint8_t)p1, (uint8_t)(p1 >> 8), (uint8_t)(p1 >> 16) };
    midi_feed(b, midi_message_length(b[0]));
}

int s8a_midi_list(void) {
    UINT n = midiInGetNumDevs();
    for (UINT i = 0; i < n; i++) {
        MIDIINCAPSA caps;
        if (midiInGetDevCapsA(i, &caps, sizeof caps) == MMSYSERR_NOERROR) printf("%u  %s\n", i, caps.szPname);
    }
    return (int)n;
}

int s8a_midi_open(const char *spec) {
    UINT n = midiInGetNumDevs();
    int id = spec_index(spec);
    for (UINT i = 0; id < 0 && i < n; i++) {
        MIDIINCAPSA caps;
        if (midiInGetDevCapsA(i, &caps, sizeof caps) == MMSYSERR_NOERROR && name_matches(caps.szPname, spec)) id = (int)i;
    }
    if (id < 0 || (UINT)id >= n) return -1;
    midi_parser_init(&midi_parser);
    if (midiInOpen(&midi_in, (UINT)id, (DWORD_PTR)midi_cb, 0, CALLBACK_FUNCTION) != MMSYSERR_NOERROR) { midi_in = NULL; return -1; }
    midiInStart(midi_in);
    return 0;
}

static void midi_close(void) {
    if (!midi_in) return;
    midiInStop(midi_in);
    midiInReset(midi_in);
    midiInClose(midi_in);
    midi_in = NULL;
}

#elif defined(__APPLE__)
#include <CoreMIDI/CoreMIDI.h>
static MIDIClientRef midi_client;
static MIDIPortRef midi_port;
static MIDIEndpointRef midi_src;

static void midi_read(const MIDIPacketList *list, void *a, void *b) {
    (void)a; (void)b;
    const MIDIPacket *p = &list->packet[0];
    for (UInt32 i = 0; i < list->numPackets; i++) {
        midi_feed(p->data, p->length);
        p = MIDIPacketNext(p);
    }
}

static void source_name(MIDIEndpointRef src, char *buf, size_t size) {
    CFStringRef s = NULL;
    buf[0] = 0;
    if (MIDIObjectGetStringProperty(src, kMIDIPropertyDisplayName, &s) == noErr && s) {
        CFStringGetCString(s, buf, (CFIndex)size, kCFStringEncodingUTF8);
        CFRelease(s);
    }
}

int s8a_midi_list(void) {
    ItemCount n = MIDIGetNumberOfSources();
    for (ItemCount i = 0; i < n; i++) {
        char name[128];
        source_name(MIDIGetSource(i), name, sizeof name);
        printf("%lu  %s\n", (unsigned long)i, name);
    }
    return (int)n;
}

int s8a_midi_open(const char *spec) {
    ItemCount n = MIDIGetNumberOfSources();
    long id = spec_index(spec);
    for (ItemCount i = 0; id < 0 && i < n; i++) {
        char name[128];
        source_name(MIDIGetSource(i), name, sizeof name);
        if (name_matches(name, spec)) id = (long)i;
    }
    if (id < 0 || (ItemCount)id >= n) return -1;
    midi_parser_init(&midi_parser);
    if (MIDIClientCreate(CFSTR("s8"), NULL, NULL, &midi_client) != noErr) return -1;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    OSStatus st = MIDIInputPortCreate(midi_client, CFSTR("s8 in"), midi_read, NULL, &midi_port);
#pragma clang diagnostic pop
    if (st != noErr) { MIDIClientDispose(midi_client); midi_client = 0; return -1; }
    midi_src = MIDIGetSource((ItemCount)id);
    if (MIDIPortConnectSource(midi_port, midi_src, NULL) != noErr) {
        MIDIClientDispose(midi_client);
        midi_client = 0;
        return -1;
    }
    return 0;
}

static void midi_close(void) {
    if (!midi_client) return;
    MIDIPortDisconnectSource(midi_port, midi_src);
    MIDIClientDispose(midi_client);
    midi_client = 0;
}

#else
#include <dirent.h>
static pthread_t midi_thread;
static atomic_int midi_run;
static int midi_fd = -1, midi_started;

static void *midi_main(void *arg) {
    (void)arg;
    uint8_t buf[256];
    while (atomic_load(&midi_run)) {
        struct pollfd pfd = { midi_fd, POLLIN, 0 };
        if (poll(&pfd, 1, 50) <= 0) continue;
        ssize_t n = read(midi_fd, buf, sizeof buf);
        if (n <= 0) { sleep_ms(10); continue; }      /* FIFO without writer: wait */
        midi_feed(buf, (int)n);
    }
    return NULL;
}

/* raw MIDI device files: ALSA's /dev/snd/midiC*D*, OSS's /dev/midi* */
static int list_dir(const char *dir, const char *prefix, int n, const char *spec, char *found, size_t size) {
    DIR *d = opendir(dir);
    if (!d) return n;
    for (struct dirent *e; (e = readdir(d)); ) {
        if (strncmp(e->d_name, prefix, strlen(prefix))) continue;
        char path[300];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (!spec) printf("%d  %s\n", n, path);
        else if (spec_index(spec) == n && !found[0]) snprintf(found, size, "%s", path);
        n++;
    }
    closedir(d);
    return n;
}

int s8a_midi_list(void) {
    int n = list_dir("/dev/snd", "midi", 0, NULL, NULL, 0);
    return list_dir("/dev", "midi", n, NULL, NULL, 0);
}

int s8a_midi_open(const char *spec) {
    char path[300] = "";
    if (spec_index(spec) >= 0) {                      /* a number from --midi list */
        int n = list_dir("/dev/snd", "midi", 0, spec, path, sizeof path);
        list_dir("/dev", "midi", n, spec, path, sizeof path);
        if (!path[0]) return -1;
    } else {
        snprintf(path, sizeof path, "%s", spec);      /* a path: device or FIFO */
    }
    midi_parser_init(&midi_parser);
    midi_fd = open(path, O_RDONLY | O_NONBLOCK);
    if (midi_fd < 0) return -1;
    atomic_store(&midi_run, 1);
    if (pthread_create(&midi_thread, NULL, midi_main, NULL)) { close(midi_fd); midi_fd = -1; return -1; }
    midi_started = 1;
    return 0;
}

static void midi_close(void) {
    if (!midi_started) return;
    atomic_store(&midi_run, 0);
    pthread_join(midi_thread, NULL);
    close(midi_fd);
    midi_fd = -1;
    midi_started = 0;
}
#endif

int s8a_start(const GbtSong *song, int rate, const char **device_name) {
    ui_song = song;
    audio_song = *song;
    play_song = *song;
    gbt_init(&player, &play_song, rate);
    publish_status();

    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format   = ma_format_s16;
    cfg.playback.channels = 2;
    cfg.sampleRate        = (ma_uint32)rate;
    cfg.periodSizeInMilliseconds = 10;            /* low latency for previews */
    cfg.dataCallback      = audio_cb;
    if (ma_device_init(NULL, &cfg, &device) != MA_SUCCESS) return -1;
    device_open = 1;
    if (ma_device_start(&device) != MA_SUCCESS) { s8a_close(); return -1; }
    if (device_name) *device_name = device.playback.name;
    return 0;
}

/* ---- plain PCM playback (a .wav), on its own device ---- */
static const int16_t *pcm_data;
static int pcm_frames;
static atomic_int pcm_at;                         /* frames played, audio thread */

static void pcm_cb(ma_device *dev, void *out, const void *in, ma_uint32 frames) {
    (void)dev; (void)in;
    int at = atomic_load_explicit(&pcm_at, memory_order_relaxed);
    int n = pcm_frames - at < (int)frames ? pcm_frames - at : (int)frames;
    if (n > 0) memcpy(out, pcm_data + 2 * (size_t)at, (size_t)n * 4);
    else n = 0;
    memset((int16_t *)out + 2 * n, 0, ((size_t)frames - (size_t)n) * 4);
    atomic_store_explicit(&pcm_at, at + n, memory_order_release);
}

int s8a_start_pcm(const int16_t *pcm, int frames, int rate, const char **device_name) {
    pcm_data = pcm;
    pcm_frames = frames;
    atomic_store(&pcm_at, 0);
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format   = ma_format_s16;
    cfg.playback.channels = 2;
    cfg.sampleRate        = (ma_uint32)rate;  /* miniaudio converts if the device can't */
    cfg.dataCallback      = pcm_cb;
    if (ma_device_init(NULL, &cfg, &device) != MA_SUCCESS) return -1;
    device_open = 1;
    if (ma_device_start(&device) != MA_SUCCESS) { s8a_close(); return -1; }
    if (device_name) *device_name = device.playback.name;
    return 0;
}

int s8a_pcm_pos(void) { return atomic_load_explicit(&pcm_at, memory_order_acquire); }

void s8a_pcm_pause(int paused) {
    if (!device_open) return;
    if (paused) ma_device_stop(&device); else ma_device_start(&device);
}

void s8a_close(void) {
    midi_close();
    if (device_open) ma_device_uninit(&device);
    device_open = 0;
}
