/* s8audio.h - real-time playback of a GbtSong through SDL2's audio, without
 * locks between the UI thread and the audio thread.
 *
 * The UI owns its song. s8a_sync() diffs it against what the audio thread
 * has and sends the changed bytes as patches through a single-producer /
 * single-consumer queue; commands (play, notes, mute...) use the same queue,
 * so they arrive in order. The audio thread publishes a status snapshot the
 * UI can read at any time.
 *
 * All functions are for the UI thread (one thread).
 */
#ifndef S8AUDIO_H
#define S8AUDIO_H
#include "gbtrack.h"

typedef struct {
    int playing, live, tempo, model, clock_sync, midi_events;
    struct {
        int active, muted, sounding, note, instr, queued;
        int pos_valid, song_row, chain, chain_row, phrase, phrase_row, solo;
    } ch[GBT_CHANNELS];
} S8Status;

/* Open the default device and start playing silence. `song` is the UI's
 * song: it is copied now and followed by s8a_sync() later. */
int  s8a_start(const GbtSong *song, int sample_rate, const char **device_name);
void s8a_close(void);

/* Instead of a song: play interleaved stereo int16 `pcm` once (a .wav),
 * then silence. `pcm` must stay valid until s8a_close(). s8a_pcm_pos() is
 * the number of frames played so far. Returns 0 or -1. */
int  s8a_start_pcm(const int16_t *pcm, int frames, int rate, const char **device_name);
int  s8a_pcm_pos(void);
void s8a_pcm_pause(int paused);

/* Send pending song edits. Call after edits (commands below call it too).
 * Returns 1 if everything was sent, 0 if the queue was full (try again). */
int  s8a_sync(void);
void s8a_status(S8Status *out);

void s8a_play(int song_row);
void s8a_play_chain(int channel, int chain);     /* loop one chain  */
void s8a_play_phrase(int channel, int phrase);   /* loop one phrase */
void s8a_stop(void);
void s8a_note(int channel, int note, int instr);
/* like s8a_note, but the note is cut after one beat (the studio's previews) */
void s8a_preview(int channel, int note, int instr);
void s8a_cut(int channel, int ticks);         /* the note sounding there ends in so many ticks (24 a beat) */
void s8a_mute(int channel, int muted);
void s8a_master(int nr50);                    /* 0x77: full volume */
void s8a_live(int on);
void s8a_live_queue(int channel, int row);   /* row or GBT_LIVE_STOP */
void s8a_model(int model);
void s8a_tempo(int bpm);

/* MIDI input. `device` is a number from s8a_midi_list, or: on Windows and
 * macOS, part of a device's name ("keystep"); on Linux, the path of a raw
 * MIDI device (/dev/snd/midiC1D0) or a FIFO. Channels 1-4 play PU1 PU2 WAV
 * NOI; program change picks the instrument (0-63). Returns 0 or -1. */
int  s8a_midi_open(const char *device);
/* Print the MIDI inputs ("0  KeyStep 37"); returns how many. */
int  s8a_midi_list(void);
/* Follow MIDI clock (24 pulses per beat), Start and Stop. */
void s8a_clock_sync(int on);

#endif
