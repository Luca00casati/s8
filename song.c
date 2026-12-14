/* song.c - example: a tune written LSDJ-style, rendered to song.wav
 * Build: make      Run: ./song
 */
#include "demo.h"
#include <stdio.h>
#include <stdlib.h>

#define RATE 44100

static void write_wav(const char *path, const int16_t *pcm, int frames) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    uint32_t data = (uint32_t)frames * 4;
    #define W32(x) do { uint32_t v_ = (x); fwrite(&v_, 4, 1, f); } while (0)
    #define W16(x) do { uint16_t v_ = (x); fwrite(&v_, 2, 1, f); } while (0)
    fwrite("RIFF", 1, 4, f); W32(36 + data); fwrite("WAVEfmt ", 1, 8, f);
    W32(16); W16(1); W16(2); W32(RATE); W32(RATE * 4); W16(4); W16(16);
    fwrite("data", 1, 4, f); W32(data);
    fwrite(pcm, 4, (size_t)frames, f);
    fclose(f);
}

static GbtSong song;
static GbtPlayer player;

int main(void) {
    demo_song(&song);
    gbt_init(&player, &song, RATE);
    gbt_play(&player, 0);

    const int chunk = 256, max_frames = RATE * 120;
    int16_t *pcm = malloc((size_t)max_frames * 2 * sizeof *pcm);
    if (!pcm) return 1;
    int pos = 0;
    while (gbt_loops(&player) < 2 && pos + chunk <= max_frames) {
        gbt_render(&player, pcm + 2 * pos, chunk);
        pos += chunk;
    }
    gbt_stop(&player);
    int tail = RATE < max_frames - pos ? RATE : max_frames - pos;    /* 1 s release */
    gbt_render(&player, pcm + 2 * pos, tail);
    pos += tail;

    write_wav("song.wav", pcm, pos);
    printf("wrote song.wav (%.1f s)\n", (double)pos / RATE);
    free(pcm);
    return 0;
}
