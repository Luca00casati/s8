/* song.c - render a song to WAV files.
 *
 *   ./song                          render the built-in demo to song.wav
 *   ./song my.s8 [out.wav]          render a .s8 song file
 *   ./song --stems my.s8 out.wav    also write out_pu1.wav ... out_noi.wav
 *   ./song -o out.wav               choose the output file (any form)
 *   ./song my.s8 --vgm out.vgm      export a .vgm register log
 *   ./song my.s8 --gbs out.gbs      export a .gbs (plays in GBS players)
 *   ./song my.s8 --rom out.gb       export a Game Boy ROM (hardware, emulators)
 *   ./song --convert old.s8 new.s8  rewrite a song in format 2 (docs/FORMAT.md)
 *   ./song --save-demo demo.s8      write the built-in demo as a .s8 file
 *   ./song --say "HH AH L OW" [-o out.wav] [--pitch 110]
 *                                   speak a word (ARPAbet) as the tracker plays it
 *   options: --cgb (Game Boy Color sound), --loops N (default 2)
 */
#include "demo.h"
#include "speech.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RATE 44100

static GbtSong song;

static int usage(void) {
    fprintf(stderr, "usage: song [--cgb] [--loops N] [--stems] [-o out.wav] [song.s8 [out.wav]]\n"
                    "       song [song.s8] --vgm out.vgm | --gbs out.gbs | --rom out.gb\n"
                    "       song --say \"HH AH L OW\" [-o out.wav] [--pitch HZ]\n"
                    "       song --convert old.s8 new.s8\n"
                    "       song --save-demo out.s8\n");
    return 2;
}

static int render(const char *path, int model, int loops, unsigned mask) {
    int16_t *pcm;
    int n = gbt_render_song(&song, RATE, model, loops, mask, &pcm);
    if (n < 0) { fprintf(stderr, "out of memory\n"); return 1; }
    int r = gbt_write_wav(path, pcm, n, RATE);
    free(pcm);
    if (r) { perror(path); return 1; }
    printf("wrote %s (%.1f s)\n", path, (double)n / RATE);
    return 0;
}

/* Rewrite a song in format 2, then load the result and check that it plays
   the same, sample for sample. Never writes over a file. */
static int convert(const char *in, const char *out) {
    static GbtSong made;
    char err[160];
    if (gbt_song_load(&song, in, err, sizeof err)) { fprintf(stderr, "%s: %s\n", in, err); return 1; }
    FILE *f = fopen(out, "rb");
    if (f) { fclose(f); fprintf(stderr, "%s already exists: choose another name\n", out); return 1; }
    song.format = 2;
    if (gbt_song_save(&song, out)) { perror(out); return 1; }
    if (gbt_song_load(&made, out, err, sizeof err) || made.format != 2) {
        fprintf(stderr, "%s can't be written in format 2 (too many different bars, or notes below C0)\n", in);
        remove(out);
        return 1;
    }
    int16_t *a = NULL, *b = NULL;
    int na = gbt_render_song(&song, RATE, GB_MODEL_DMG, 2, 0xF, &a), nb = gbt_render_song(&made, RATE, GB_MODEL_DMG, 2, 0xF, &b);
    int same = na >= 0 && na == nb && !memcmp(a, b, (size_t)na * 4);
    free(a);
    free(b);
    if (!same) {
        fprintf(stderr, "%s doesn't sound the same in format 2, so %s was not made\n", in, out);
        remove(out);
        return 1;
    }
    printf("wrote %s: it plays exactly the same (%.1f s compared)\n", out, (double)na / RATE);
    return 0;
}

int main(int argc, char **argv) {
    const char *in = NULL, *out = "song.wav", *vgm = NULL, *gbs = NULL, *rom = NULL, *say = NULL;
    int pitch = 110;
    int cgb = 0, loops = 2, stems = 0, nfiles = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--save-demo")) {
            if (i + 1 >= argc) return usage();
            demo_song(&song);
            if (gbt_song_save(&song, argv[i + 1])) { perror(argv[i + 1]); return 1; }
            printf("wrote %s\n", argv[i + 1]);
            return 0;
        }
        else if (!strcmp(argv[i], "--convert")) return argc == 4 && i == 1 ? convert(argv[2], argv[3]) : usage();
        else if (!strcmp(argv[i], "--cgb")) cgb = 1;
        else if (!strcmp(argv[i], "--stems")) stems = 1;
        else if (!strcmp(argv[i], "--loops") && i + 1 < argc) loops = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "--vgm") && i + 1 < argc) vgm = argv[++i];
        else if (!strcmp(argv[i], "--gbs") && i + 1 < argc) gbs = argv[++i];
        else if (!strcmp(argv[i], "--rom") && i + 1 < argc) rom = argv[++i];
        else if (!strcmp(argv[i], "--say") && i + 1 < argc) say = argv[++i];
        else if (!strcmp(argv[i], "--pitch") && i + 1 < argc) pitch = atoi(argv[++i]);
        else if (argv[i][0] == '-') return usage();
        else if (nfiles == 0) { in = argv[i]; nfiles++; }
        else if (nfiles == 1) { out = argv[i]; nfiles++; }
        else return usage();
    }
    if (loops < 1) loops = 1;

    if (say) {                               /* a word through a kit slot, as in the tracker */
        static GbtPlayer p;
        char err[96];
        gbt_song_init(&song);
        if (gbt_kit_speak(&song, 0, 0, say, pitch, err, sizeof err)) { fprintf(stderr, "%s\n", err); return 1; }
        song.instr[0].kit = 0;
        gbt_init(&p, &song, RATE);
        gbt_note(&p, GBT_WAV, GBT_KIT_NOTE(0), 0);
        int frames = song.kits[0].length[0] * RATE / GBT_KIT_RATE + RATE / 4;
        int16_t *pcm = malloc((size_t)frames * 4);
        if (!pcm) return 1;
        gbt_render(&p, pcm, frames);
        /* one channel alone is at most a quarter of the Game Boy's mix:
           normalise this audition file to just under full scale */
        int peak = 1;
        for (int i = 0; i < 2 * frames; i++) { int a = pcm[i] < 0 ? -pcm[i] : pcm[i]; if (a > peak) peak = a; }
        for (int i = 0; i < 2 * frames; i++) pcm[i] = (int16_t)((long)pcm[i] * 29000 / peak);
        int r = gbt_write_wav(out, pcm, frames, RATE);
        free(pcm);
        if (r) { perror(out); return 1; }
        printf("wrote %s (%.2f s)\n", out, (double)frames / RATE);
        return 0;
    }
    if (in) {
        char err[128];
        if (gbt_song_load(&song, in, err, sizeof err)) { fprintf(stderr, "%s: %s\n", in, err); return 1; }
    } else demo_song(&song);

    if (vgm || gbs || rom) {
        char title[64] = "s8 demo";                  /* the file's name, without folders or .s8 */
        if (in) {
            const char *b = strrchr(in, '/');
            snprintf(title, sizeof title, "%s", b ? b + 1 : in);
            char *dot = strrchr(title, '.');
            if (dot && dot != title) *dot = 0;
        }
        if (vgm && gbt_song_uses_kits(&song))
            fprintf(stderr, "warning: drum kits sound wrong in .vgm (--gbs and --rom play them)\n");
        if (vgm) { if (gbt_export_vgm(&song, vgm, title)) { perror(vgm); return 1; } printf("wrote %s\n", vgm); }
        if (gbs) { if (gbt_export_gbs(&song, gbs, title)) { perror(gbs); return 1; } printf("wrote %s\n", gbs); }
        if (rom) { if (gbt_export_rom(&song, rom, title)) { perror(rom); return 1; } printf("wrote %s\n", rom); }
        return 0;
    }
    int model = cgb ? GB_MODEL_CGB : GB_MODEL_DMG;
    if (render(out, model, loops, 0xF)) return 1;
    if (stems) {
        static const char *const NAME[GBT_CHANNELS] = { "pu1", "pu2", "wav", "noi" };
        char base[512];
        snprintf(base, sizeof base, "%s", out);
        size_t len = strlen(base);
        if (len > 4 && !strcmp(base + len - 4, ".wav")) base[len - 4] = 0;
        for (int ch = 0; ch < GBT_CHANNELS; ch++) {
            char path[600];
            snprintf(path, sizeof path, "%s_%s.wav", base, NAME[ch]);
            if (render(path, model, loops, 1u << ch)) return 1;
        }
    }
    return 0;
}
