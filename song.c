/* song.c - render a song to a WAV file.
 *
 *   ./song                          render the built-in demo to song.wav
 *   ./song my.s8 [out.wav]          render a .s8 song file
 *   ./song --save-demo demo.s8      write the built-in demo as a .s8 file
 *   options: --cgb (Game Boy Color sound), --loops N (default 2)
 */
#include "demo.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static int usage(void) {
    fprintf(stderr, "usage: song [--cgb] [--loops N] [song.s8 [out.wav]]\n"
                    "       song --save-demo out.s8\n");
    return 2;
}

int main(int argc, char **argv) {
    const char *in = NULL, *out = "song.wav";
    int cgb = 0, loops = 2, nfiles = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--save-demo")) {
            if (i + 1 >= argc) return usage();
            demo_song(&song);
            if (gbt_song_save(&song, argv[i + 1])) { perror(argv[i + 1]); return 1; }
            printf("wrote %s\n", argv[i + 1]);
            return 0;
        }
        else if (!strcmp(argv[i], "--cgb")) cgb = 1;
        else if (!strcmp(argv[i], "--loops") && i + 1 < argc) loops = atoi(argv[++i]);
        else if (argv[i][0] == '-') return usage();
        else if (nfiles == 0) { in = argv[i]; nfiles++; }
        else if (nfiles == 1) { out = argv[i]; nfiles++; }
        else return usage();
    }
    if (loops < 1) loops = 1;

    if (in) {
        char err[128];
        if (gbt_song_load(&song, in, err, sizeof err)) { fprintf(stderr, "%s: %s\n", in, err); return 1; }
    } else demo_song(&song);

    gbt_init(&player, &song, RATE);
    if (cgb) gbt_set_model(&player, GB_MODEL_CGB);
    gbt_play(&player, 0);

    const int chunk = 256, max_frames = RATE * 600;     /* 10 min cap */
    int16_t *pcm = malloc((size_t)max_frames * 2 * sizeof *pcm);
    if (!pcm) return 1;
    int pos = 0;
    while (gbt_loops(&player) < loops && pos + chunk <= max_frames) {
        gbt_render(&player, pcm + 2 * pos, chunk);
        pos += chunk;
    }
    gbt_stop(&player);
    int tail = RATE < max_frames - pos ? RATE : max_frames - pos;    /* 1 s release */
    gbt_render(&player, pcm + 2 * pos, tail);
    pos += tail;

    write_wav(out, pcm, pos);
    printf("wrote %s (%.1f s)\n", out, (double)pos / RATE);
    free(pcm);
    return 0;
}
