/* gbrip.h - find the music inside a Game Boy ROM, without a .gbs rip.
 *
 * A ROM has no list of songs, so gb_rip() finds out by experiment:
 *  1. it runs the game for a while, pressing buttons, and watches which
 *     routine writes to the sound chip about once a frame: the player;
 *  2. it looks at how the rest of the game talks to the player (functions it
 *     calls, variables it sets), and tries those with every number from a
 *     snapshot of the running game: the one that makes the player read new
 *     song data is how songs are started;
 *  3. it keeps the numbers that play something new, and sorts music from
 *     sound effects.
 * Then a GbSys plays any of them by running only the player routine.
 * This takes some seconds, and doesn't work for every game. Pure C99.
 */
#ifndef GBRIP_H
#define GBRIP_H
#include "gbsys.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Load a ROM into `s` and find its music. On success returns the number of
 * tracks (music first, then effects) and `s` is ready to play track 0:
 * s->gbs.tracks, s->gbs.title and gb_sys_start_track() work as for a .gbs.
 * Returns 0 if no music was found, -1 if the file is no ROM.
 * log: optional progress and findings (or NULL). */
int gb_rip(GbSys *s, const uint8_t *rom, size_t size, int sample_rate,
           void (*log)(void *user, const char *line), void *user);

/* The number of music tracks (the rest are effects), and what a track is:
 * the game's own number for it, and the bank variable's value or -1. */
int gb_rip_music(const GbSys *s);
int gb_rip_id(const GbSys *s, int track, int *bank);

#ifdef __cplusplus
}
#endif
#endif
