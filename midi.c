/* midi.c - MIDI byte-stream parser. */
#include "midi.h"
#include <string.h>

void midi_parser_init(MidiParser *p) { memset(p, 0, sizeof *p); }

int midi_parse(MidiParser *p, uint8_t b, MidiEvent *ev) {
    if (b >= 0xF8) {                         /* real-time: may appear anywhere */
        int t = b == 0xF8 ? MIDI_CLOCK : b == 0xFA ? MIDI_START :
                b == 0xFB ? MIDI_CONTINUE : b == 0xFC ? MIDI_STOP : 0;
        if (!t) return 0;
        ev->type = t; ev->channel = 0; ev->data1 = ev->data2 = 0;
        return 1;
    }
    if (b >= 0x80) {                         /* status byte */
        p->sysex = b == 0xF0;
        p->count = 0;
        p->skip = 0;
        if (b >= 0xF0) {                     /* system common: no running status */
            p->status = 0;
            p->skip = b == 0xF1 || b == 0xF3 ? 1 : b == 0xF2 ? 2 : 0;
            return 0;
        }
        p->status = b;
        p->need = (b & 0xF0) == 0xC0 || (b & 0xF0) == 0xD0 ? 1 : 2;
        return 0;
    }
    if (p->sysex) return 0;                  /* data inside SysEx */
    if (p->skip) { p->skip--; return 0; }    /* data of a system common message */
    if (!p->status) return 0;                /* stray data */
    p->data[p->count++] = b;
    if (p->count < p->need) return 0;
    p->count = 0;                            /* running status: same status again */
    int kind = p->status & 0xF0;
    ev->channel = p->status & 0x0F;
    ev->data1 = p->data[0];
    ev->data2 = p->need > 1 ? p->data[1] : 0;
    switch (kind) {
    case 0x90: ev->type = ev->data2 ? MIDI_NOTE_ON : MIDI_NOTE_OFF; return 1;
    case 0x80: ev->type = MIDI_NOTE_OFF; return 1;
    case 0xC0: ev->type = MIDI_PROGRAM; return 1;
    }
    return 0;                                /* other messages: ignored */
}

int midi_message_length(uint8_t status) {
    if (status >= 0xF8 || status == 0xF6 || status == 0xF0 || status == 0xF7) return 1;   /* realtime, tune, SysEx */
    if (status == 0xF1 || status == 0xF3) return 2;                  /* time code, song select */
    if (status == 0xF2) return 3;                                    /* song position */
    switch (status & 0xF0) {
    case 0xC0: case 0xD0: return 2;                                  /* program, channel pressure */
    default: return 3;                                               /* notes, CC, bend... */
    }
}
