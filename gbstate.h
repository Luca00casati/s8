/* gbstate.h - save states of a GbSys, and rewinding.
 *
 * A state is the whole machine at one moment. The bytes are the same on every
 * system: a state from Linux loads on Windows or in the browser. Going on from
 * a state gives exactly the same picture and sound again.
 */
#ifndef GBSTATE_H
#define GBSTATE_H
#include "gbsys.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Write the state to out; NULL: only the size, which stays the same for a game.
 * 0 if this isn't a running cartridge (.gbs files and ripped music aren't). */
size_t gb_state_save(GbSys *s, uint8_t *out);
/* Go to a state. 0; -1 not a state of this version or damaged; -2 of another
 * game. After an error s is as it was. The next frame draws the picture. */
int gb_state_load(GbSys *s, const uint8_t *data, size_t size);

/* The last minutes of a game, as differences between states. Call push every
 * frame or two while playing, and pop to go back one push. */
typedef struct {
    uint8_t *ring, *cur, *work;
    size_t cap, start, used, size;    /* size: of a state */
    int have;                         /* cur is the newest state */
} GbRewind;

int  gb_rewind_init(GbRewind *r, size_t memory);      /* 0 or -1 */
void gb_rewind_free(GbRewind *r);
void gb_rewind_clear(GbRewind *r);
void gb_rewind_push(GbRewind *r, GbSys *s);
/* 1: went back; 0: this is as far as it goes (s is at the oldest state); -1: nothing to go to */
int  gb_rewind_pop(GbRewind *r, GbSys *s);

#ifdef __cplusplus
}
#endif
#endif
