/* s8audio.c - lock-free UI -> audio bridge on top of miniaudio. C11. */
#define _DEFAULT_SOURCE
#include "s8audio.h"
#include <stdatomic.h>
#include <string.h>
#include <time.h>

#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#include "third_party/miniaudio.h"

enum { MSG_PATCH, MSG_PLAY, MSG_STOP, MSG_NOTE, MSG_MUTE, MSG_LIVE, MSG_QUEUE, MSG_MODEL, MSG_TEMPO,
       MSG_PLAY_CHAIN, MSG_PLAY_PHRASE };

#define PATCH_BYTES 56
#define QUEUE_SIZE  8192                      /* power of two */

typedef struct {
    uint8_t  type;
    int16_t  a, b, c;
    uint32_t offset;
    uint16_t len;
    uint8_t  data[PATCH_BYTES];
} Msg;

/* ---- SPSC queue ---- */
static Msg queue[QUEUE_SIZE];
static atomic_uint q_head, q_tail;            /* head: consumer, tail: producer */

static int q_push(const Msg *m) {
    unsigned t = atomic_load_explicit(&q_tail, memory_order_relaxed);
    unsigned h = atomic_load_explicit(&q_head, memory_order_acquire);
    if (t - h >= QUEUE_SIZE) return 0;
    queue[t & (QUEUE_SIZE - 1)] = *m;
    atomic_store_explicit(&q_tail, t + 1, memory_order_release);
    return 1;
}

/* ---- state ---- */
static const GbtSong *ui_song;                /* UI thread's song              */
static GbtSong shadow;                        /* what the audio thread has     */
static GbtSong play_song;                     /* audio thread only             */
static GbtPlayer player;                      /* audio thread only             */
static ma_device device;
static int device_open;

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
    }
}

static void audio_cb(ma_device *dev, void *out, const void *in, ma_uint32 frames) {
    (void)dev; (void)in;
    unsigned h = atomic_load_explicit(&q_head, memory_order_relaxed);
    unsigned t = atomic_load_explicit(&q_tail, memory_order_acquire);
    for (; h != t; h++) handle(&queue[h & (QUEUE_SIZE - 1)]);
    atomic_store_explicit(&q_head, h, memory_order_release);
    gbt_render(&player, (int16_t *)out, (int)frames);
    publish_status();
}

/* ---- UI thread ---- */
int s8a_sync(void) {
    if (!ui_song) return 1;
    const uint8_t *a = (const uint8_t *)ui_song;
    uint8_t *b = (uint8_t *)&shadow;
    for (size_t off = 0; off < sizeof shadow; off += PATCH_BYTES) {
        size_t len = sizeof shadow - off < PATCH_BYTES ? sizeof shadow - off : PATCH_BYTES;
        if (!memcmp(a + off, b + off, len)) continue;
        Msg m = { .type = MSG_PATCH, .offset = (uint32_t)off, .len = (uint16_t)len };
        memcpy(m.data, a + off, len);
        if (!q_push(&m)) return 0;
        memcpy(b + off, a + off, len);
    }
    return 1;
}

static void send(uint8_t type, int a, int b, int c) {
    s8a_sync();                                   /* edits first, then the command */
    Msg m = { .type = type, .a = (int16_t)a, .b = (int16_t)b, .c = (int16_t)c };
    while (!q_push(&m)) {                         /* queue full: wait for audio */
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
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

int s8a_start(const GbtSong *song, int rate, const char **device_name) {
    ui_song = song;
    shadow = *song;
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

void s8a_close(void) {
    if (device_open) ma_device_uninit(&device);
    device_open = 0;
}
