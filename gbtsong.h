/* gbtsong.h - shared by the two song file formats; not for programs. */
#ifndef GBTSONG_H
#define GBTSONG_H
#include "gbtrack.h"

/* Set a field as format 1 writes it ("envelope", "C3"). Returns NULL, or
 * what is wrong. */
const char *s8_instr_field(GbtInstrument *in, const char *key, const char *value);

/* The song as format 2 text (free() it), or NULL if the format can't hold
 * it. `dir` is the folder it will be in, ending in a separator, for links to
 * .wav files; NULL = no files: samples go into the text. */
char *s8_song_text2(const GbtSong *s, const char *dir);

/* As gbt_song_parse. Links to .wav files are relative to `dir`; NULL = no
 * files, and a link is an error. */
int s8_song_parse2(GbtSong *s, const char *text, const char *dir, char *err, int errlen);
#endif
