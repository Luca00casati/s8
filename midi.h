/* midi.h - MIDI byte-stream parser. Pure C99, no dependencies.
 *
 * Feed it raw MIDI bytes (e.g. read from /dev/snd/midiC1D0); it returns
 * complete events. Handles running status, real-time bytes (clock, start,
 * stop) arriving in the middle of a message, and skips SysEx.
 */
#ifndef MIDI_H
#define MIDI_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { MIDI_NOTE_ON = 1, MIDI_NOTE_OFF, MIDI_PROGRAM,
       MIDI_CLOCK, MIDI_START, MIDI_CONTINUE, MIDI_STOP };

typedef struct {
    int type;          /* MIDI_*                                  */
    int channel;       /* 0-15 for channel messages               */
    int data1, data2;  /* note + velocity, or program number      */
} MidiEvent;

typedef struct {
    uint8_t status;    /* running status, 0 = none                */
    uint8_t data[2];
    int count, need, skip, sysex;
} MidiParser;

void midi_parser_init(MidiParser *p);
/* Bytes in a message starting with this status byte (1-3; SysEx: 1). */
int  midi_message_length(uint8_t status);
/* Returns 1 and fills *ev when `byte` completes an event, else 0.
 * Note-on with velocity 0 is reported as MIDI_NOTE_OFF. */
int  midi_parse(MidiParser *p, uint8_t byte, MidiEvent *ev);

#ifdef __cplusplus
}
#endif
#endif
