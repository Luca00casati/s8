/* vgm.h - play Game Boy VGM / VGZ files (logged sound register writes).
 *
 * VGM stores the writes a game made to the sound chip, with timing, so it
 * drives the APU directly (no CPU). .vgz files are gzip-compressed VGM.
 * Only the Game Boy DMG chip is played; other chips' commands are skipped.
 */
#ifndef VGM_H
#define VGM_H
#include <stddef.h>
#include <stdint.h>
#include "gbapu.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t *data;                    /* whole (decompressed) file */
    size_t size;
    size_t start, loop, end, pos;     /* command offsets */
    uint32_t total_samples, loop_samples, version;
    double wait;                      /* output frames still to render before the next command */
    double frames_per_sample;         /* output rate / 44100 */
    int ended, loops;
    GbApu apu;
    /* GD3 tags, UTF-8 */
    char title[128], game[128], system[64], author[128], date[32], ripper[64];
} VgmPlayer;

/* Load a .vgm or .vgz image (copied). Returns 0, or -1 if it isn't a VGM
 * with a Game Boy DMG chip. */
int  vgm_load(VgmPlayer *v, const uint8_t *data, size_t size, int sample_rate);
void vgm_restart(VgmPlayer *v);
/* Render interleaved stereo int16; after the end (no loop) it renders the
 * chip's silence. v->loops counts completed loops. */
void vgm_render(VgmPlayer *v, int16_t *out, int frames);
void vgm_free(VgmPlayer *v);

#ifdef __cplusplus
}
#endif
#endif
