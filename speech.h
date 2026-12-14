/* speech.h - a small formant speech synthesizer for drum kits.
 *
 * Words are written in ARPAbet phonemes, the usual English phoneme set:
 *   "HH AH L OW"  (hello)   "W ER L D" (world)   "G EY M  B OY" (game boy)
 * Stress digits are ignored (AH0 = AH); "_" or "." is a short pause.
 *
 *   vowels   AA AE AH AO AW AY EH ER EY IH IY OW OY UH UW
 *   others   B CH D DH F G HH JH K L M N NG P R S SH T TH V W Y Z ZH
 *
 * The voice is a glottal pulse train (vowels, voiced consonants) and noise
 * (fricatives, aspiration, bursts), shaped by three formant resonators
 * that glide between phonemes. A word rendered into a kit slot plays on
 * the wave channel like any drum sample: 4-bit, ~11.5 kHz, as on LSDJ.
 * Pure C99, no libm.
 */
#ifndef SPEECH_H
#define SPEECH_H
#include <stdint.h>
#include "gbtrack.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Render phonemes as mono PCM at `rate`. pitch_hz: the voice's pitch
 * (about 70-300; 110 is a low voice); speed_pct: 100 = normal, 150 =
 * faster. Returns the number of samples (at most `max`), or -1 with a
 * message in err (e.g. "unknown phoneme 'XX'"). */
int speech_render(const char *phonemes, int pitch_hz, int speed_pct,
                  int16_t *out, int max, int rate, char *err, int errlen);

/* Speak into a kit slot (replacing it; named after the text, e.g. "HHA").
 * Returns 0, or -1 with a message in err. */
int gbt_kit_speak(GbtSong *s, int kit, int slot, const char *phonemes,
                  int pitch_hz, char *err, int errlen);

#ifdef __cplusplus
}
#endif
#endif
