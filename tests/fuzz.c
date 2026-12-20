/* tests/fuzz.c - throw malformed input at every parser (./nob fuzz).
 *
 * Built with AddressSanitizer and UndefinedBehaviorSanitizer: any memory
 * error or undefined behaviour aborts. Deterministic (fixed seed), so a
 * failure always reproduces. Inputs are valid files, then mutated:
 * byte flips, truncation, insertions, deletions, random garbage.
 */
#include "../gbtrack.h"
#include "../gbsys.h"
#include "../gbstate.h"
#include "../gbrip.h"
#include "../vgm.h"
#include "../inflate.h"
#include "../m3u.h"
#include "../midi.h"
#include "../speech.h"
#include "../demo.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t rng = 12345;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

/* mutate src (n bytes) into dst (capacity cap); returns the new size */
static size_t mutate(const uint8_t *src, size_t n, uint8_t *dst, size_t cap) {
    if (n > cap) n = cap;
    memcpy(dst, src, n);
    int ops = 1 + (int)(rnd() % 8);
    for (int k = 0; k < ops && n; k++) {
        size_t at = rnd() % n;
        switch (rnd() % 6) {
        case 0: dst[at] ^= (uint8_t)(1 << (rnd() % 8)); break;                 /* bit flip */
        case 1: dst[at] = (uint8_t)rnd(); break;                               /* byte */
        case 2: n = at + (n - at) / 2; break;                                  /* truncate */
        case 3: if (n < cap) { memmove(dst + at + 1, dst + at, n - at); dst[at] = (uint8_t)rnd(); n++; } break;
        case 4: memmove(dst + at, dst + at + 1, n - at - 1); n--; break;      /* delete */
        case 5: {                                                              /* duplicate a chunk, */
            size_t len = 1 + rnd() % (n - at < 64 ? n - at : 64);              /* repeatedly: long fields */
            int reps = 1 + (int)(rnd() % 16);
            for (int r = 0; r < reps && n + len <= cap; r++) {
                memmove(dst + at + len, dst + at, n - at);
                n += len;
            }
            break;
        }
        }
    }
    return n;
}

static GbtSong song;
static GbSys sys;
static VgmPlayer vgm;
static int16_t pcm[2 * 4096];
static uint8_t a[1 << 17], b[1 << 17];

static void fuzz_s8(int iters) {
    demo_song(&song);
    song.synths[3].filter = GBT_FLT_BANDPASS; song.synths[3].cutoff_end = 0x40;   /* a synth line too */
    FILE *f = tmpfile();
    gbt_song_write(&song, f);
    size_t n = (size_t)ftell(f);
    rewind(f);
    if (n > sizeof a - 1) n = sizeof a - 1;
    n = fread(a, 1, n, f);
    fclose(f);
    char err[128];
    for (int i = 0; i < iters; i++) {
        size_t m = mutate(a, n, b, sizeof b - 1);
        b[m] = 0;
        gbt_song_parse(&song, (const char *)b, err, sizeof err);
    }
    demo_song(&song);                                         /* format 2 */
    song.format = 2;
    f = tmpfile();
    gbt_song_write(&song, f);
    n = (size_t)ftell(f);
    rewind(f);
    if (n > sizeof a - 1) n = sizeof a - 1;
    n = fread(a, 1, n, f);
    fclose(f);
    for (int i = 0; i < iters; i++) {
        size_t m = mutate(a, n, b, sizeof b - 1);
        b[m] = 0;
        if (!gbt_song_parse(&song, (const char *)b, err, sizeof err) && i % 16 == 0) {   /* what loads, writes */
            song.format = 2;
            f = tmpfile();
            if (f) { gbt_song_write(&song, f); fclose(f); }
        }
    }
}

static void fuzz_m3u(int iters) {
    static const char base[] = "file.gbs::GBS,$01,Title\\, with comma,1:02:03.5,-,0:05\n# comment\nx.gbs::GBS,12,T,,,\n";
    M3uEntry e[8];
    for (int i = 0; i < iters; i++) {
        size_t m = mutate((const uint8_t *)base, sizeof base - 1, b, 4000);
        b[m] = 0;
        m3u_parse((const char *)b, e, 8);
    }
}

static void fuzz_gbs(int iters) {
    static const uint8_t code[] = { 0xEA,0x01,0xC0, 0x3E,0x80, 0xE0,0x26, 0x3E,0xF0, 0xE0,0x12, 0xC9 };
    memset(a, 0, 0x70);
    memcpy(a, "GBS", 3); a[3] = 1; a[4] = 3; a[5] = 1;
    a[6] = 0x00; a[7] = 0x04; a[8] = 0x00; a[9] = 0x04; a[10] = 0x00; a[11] = 0x04;
    a[12] = 0xFE; a[13] = 0xFF;
    memcpy(a + 0x70, code, sizeof code);
    size_t n = 0x70 + 0x200;
    for (int i = 0; i < iters; i++) {
        size_t m = mutate(a, n, b, 0x4000);
        if (i % 4 == 0) for (size_t k = 0x70; k < m; k++) b[k] = (uint8_t)rnd();   /* random code */
        if (gb_sys_load_gbs(&sys, b, m, 44100) == 0) {
            gb_sys_start_track(&sys, (int)(rnd() % 4));
            gb_sys_run(&sys, pcm, 2048);
        }
    }
    gb_sys_free(&sys);
}

/* random code on every kind of cartridge, with the picture on, and random saves */
static void fuzz_rom(int iters) {
    static const uint8_t TYPE[] = { 0x00, 0x03, 0x06, 0x10, 0x13, 0x1B, 0x1E, 0xFF };
    static uint16_t screen[GB_SCREEN_W * GB_SCREEN_H];
    static uint8_t save[GB_SAVE_MAX];
    for (int i = 0; i < iters; i++) {
        size_t m = i % 5 ? 0x8000 * (1 + rnd() % 2) : 0x150 + rnd() % 0xFEB0;
        for (size_t k = 0; k < m; k++) a[k] = (uint8_t)rnd();
        a[0x147] = TYPE[rnd() % sizeof TYPE]; a[0x149] = (uint8_t)(rnd() % 8);
        memset(&sys, 0, sizeof sys);
        sys.screen = screen;
        gb_sys_set_cgb(&sys, (int)(rnd() % 3) - 1);
        if (gb_sys_load_rom(&sys, a, m, 44100) == 0) {
            for (size_t k = 0; k < sizeof save; k++) save[k] = (uint8_t)rnd();
            gb_sys_load_save(&sys, save, rnd() % (sizeof save + 1), rnd());
            for (int k = 0; k < 300; k++) {                    /* video registers get strange values, too */
                sys.cpu.write(&sys, (uint16_t)(0xFF40 + rnd() % 0x38), (uint8_t)rnd());
                sys.cpu.write(&sys, (uint16_t)rnd(), (uint8_t)rnd());
                for (int n = 0; n < 40; n++) gb_cpu_step(&sys.cpu);
            }
            sys.cpu.write(&sys, 0xFF40, (uint8_t)(0x80 | rnd()));
            for (int k = 0; k < 3; k++) { gb_sys_set_keys(&sys, (int)(rnd() & 255)); gb_sys_run_frame(&sys, pcm, 100); }
            gb_sys_run(&sys, pcm, 2048);
            gb_sys_save(&sys, save, rnd());
            size_t sn = gb_state_save(&sys, NULL);             /* a damaged state must not break anything */
            uint8_t *st = malloc(sn);
            if (st && gb_state_save(&sys, st) == sn) {
                for (int k = 0; k < 200; k++) {
                    size_t at = k % 2 ? 20 + rnd() % (sn - 20) : sn - 1 - rnd() % 2000;
                    st[at] = k % 3 ? (uint8_t)rnd() : 0xFF;
                }
                gb_state_load(&sys, st, sn);
                for (int k = 0; k < 3; k++) gb_sys_run_frame(&sys, pcm, 100);
            }
            free(st);
            gb_sys_restart(&sys);
        }
        gb_sys_free(&sys);
    }
}

static size_t make_vgm(uint8_t *f) {
    memset(f, 0, 0x100);
    memcpy(f, "Vgm ", 4);
    f[8] = 0x71; f[9] = 0x01; f[0x34] = 0xCC; f[0x82] = 0x40;
    size_t p = 0x100;
    for (int i = 0; i < 40; i++) { f[p++] = 0xB3; f[p++] = (uint8_t)(rnd() % 0x30); f[p++] = (uint8_t)rnd(); f[p++] = 0x70 + (rnd() & 15); }
    f[p++] = 0x67; f[p++] = 0x66; f[p++] = 0; f[p++] = 4; f[p++] = 0; f[p++] = 0; f[p++] = 0; p += 4;
    f[p++] = 0x66;
    uint32_t eof = (uint32_t)(p - 4), loop = 0x100 - 0x1C;
    memcpy(f + 4, &eof, 4); memcpy(f + 0x1C, &loop, 4);
    return p;
}

/* what `gbs` keeps of a ROM's music; those that load are played */
static void fuzz_songs(int iters) {
    static uint8_t rom[0x10000];
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < sizeof rom; i++) rom[i] = i < 0x150 ? 0 : (uint8_t)(i % 7 ? rnd() : 0xC9);
    for (size_t i = 0; i < sizeof rom; i++) h = (h ^ rom[i]) * 16777619u;
    int n = snprintf((char *)a, sizeof a, "s8-songs 1\n# a comment\nrom 10000 %X\nsong 01 0 - A name\nsong 02 1 2\neffect 7F 0 -\n"
        "player 300 11250 1 C0EF 0102030405060708\ncall 24000 2 0102030405060708\nset C100 0 0000000000000000\n"
        "state DFF0 1 1 0 0 0 ABCC 0 0 5 1234\nwram 1FE0 %064d\ncart 7FE0 %064d\nhram 60 %062d\nio 0 %064d\nend\n", (unsigned)h, 1, 2, 3, 4);
    int loaded = 0;
    for (int i = 0; i < iters; i++) {
        size_t m = i ? mutate(a, (size_t)n, b, sizeof b - 1) : (memcpy(b, a, (size_t)n), (size_t)n);
        b[m] = 0;
        int tracks = gb_rip_from_text(&sys, rom, sizeof rom, 44100, (const char *)b);
        if (!i && tracks != 3) { printf("the .songs seed doesn't load: %d\n", tracks); exit(1); }
        if (sys.ripped) gb_rip_take_names(&sys, (const char *)b, NULL);
        if (tracks <= 0) continue;
        loaded++;
        gb_sys_start_track(&sys, (int)(rnd() % (unsigned)tracks));
        gb_sys_run(&sys, pcm, 4096);
    }
    if (loaded < iters / 200) { printf("only %d .songs files loaded\n", loaded); exit(1); }
    gb_sys_free(&sys);
}

static void fuzz_vgm(int iters) {
    size_t n = make_vgm(a);
    for (int i = 0; i < iters; i++) {
        size_t m = mutate(a, n, b, 4000);
        if (vgm_load(&vgm, b, m, 44100) == 0) { vgm_render(&vgm, pcm, 4096); vgm_free(&vgm); }
    }
}

static void fuzz_inflate(int iters) {
    /* a gzip stream with a stored block around random data */
    size_t n = 0;
    static const uint8_t hdr[10] = { 0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 0xFF };
    memcpy(a, hdr, 10); n = 10;
    a[n++] = 1; a[n++] = 200; a[n++] = 0; a[n++] = 55; a[n++] = 255;
    for (int i = 0; i < 200; i++) a[n++] = (uint8_t)rnd();
    for (int i = 0; i < 8; i++) a[n++] = 0;
    for (int i = 0; i < iters; i++) {
        size_t m = mutate(a, n, b, 4000);
        uint8_t *out; size_t on;
        if (gz_decompress(b, m, &out, &on, 1 << 20) == 0) free(out);
        if (inflate_raw(b + 10, m > 10 ? m - 10 : 0, &out, &on, 1 << 20) == 0) free(out);
        for (size_t k = 0; k < m; k++) b[k] = (uint8_t)rnd();               /* pure garbage too */
        if (inflate_raw(b, m, &out, &on, 1 << 16) == 0) free(out);
    }
}

static void fuzz_midi(int iters) {
    MidiParser p;
    midi_parser_init(&p);
    MidiEvent ev;
    for (int i = 0; i < iters * 64; i++) midi_parse(&p, (uint8_t)rnd(), &ev);
}

static void fuzz_wav(int iters) {
    static const uint8_t hdr[44] = { 'R','I','F','F', 0,0,0,0, 'W','A','V','E', 'f','m','t',' ', 16,0,0,0, 1,0, 1,0,
                                     0x22,0x56,0,0, 0x44,0xAC,0,0, 2,0, 16,0, 'd','a','t','a', 0,4,0,0 };
    memcpy(a, hdr, 44);
    for (int i = 44; i < 44 + 1024; i++) a[i] = (uint8_t)rnd();
    gbt_song_init(&song);
    for (int i = 0; i < iters; i++) {
        size_t m = mutate(a, 44 + 1024, b, 4000);
        FILE *f = fopen("tests_tmp_fuzz.wav", "wb");
        if (!f) return;
        fwrite(b, 1, m, f);
        fclose(f);
        if (i % 16 == 0) gbt_kit_clear(&song, 0);
        gbt_kit_load_wav(&song, 0, (int)(rnd() % 15), "tests_tmp_fuzz.wav");
    }
    remove("tests_tmp_fuzz.wav");
}

static void fuzz_speech(int iters) {
    static const char *const tok[] = { "AA", "IY", "S", "SH", "T", "D", "HH", "_", "OY", "NG", "ZH", "XQ", "a1", "", "  " };
    static int16_t out[44100];
    char text[256], err[80];
    for (int i = 0; i < iters; i++) {
        text[0] = 0;
        int k = (int)(rnd() % 12);
        for (int j = 0; j < k; j++) { strcat(text, tok[rnd() % 15]); strcat(text, rnd() % 3 ? " " : ","); }
        speech_render(text, (int)(rnd() % 600) - 50, (int)(rnd() % 400), out, (int)(rnd() % 44100), 11460, err, sizeof err);
        char eng[200], ph[300];                   /* English: random letters, punctuation */
        int m = (int)(rnd() % 199);
        for (int j = 0; j < m; j++) eng[j] = (char)(32 + rnd() % 95);
        eng[m] = 0;
        speech_to_phonemes(eng, ph, (int)(1 + rnd() % sizeof ph));
        if (i % 8 == 0) { gbt_song_init(&song); gbt_kit_speak(&song, 0, (int)(rnd() % 15), eng, 110, err, sizeof err); }
    }
}

int main(int argc, char **argv) {
    int scale = argc > 1 ? atoi(argv[1]) : 1;
    if (scale < 1) scale = 1;
    struct { const char *name; void (*fn)(int); int iters; } T[] = {
        { ".s8 songs", fuzz_s8, 3000 }, { ".m3u playlists", fuzz_m3u, 5000 }, { ".gbs files", fuzz_gbs, 1500 },
        { "ROMs", fuzz_rom, 600 }, { ".songs files", fuzz_songs, 10000 }, { ".vgm files", fuzz_vgm, 3000 }, { "gzip/deflate", fuzz_inflate, 5000 },
        { "MIDI bytes", fuzz_midi, 2000 }, { ".wav samples", fuzz_wav, 1500 }, { "speech", fuzz_speech, 400 },
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
        T[i].fn(T[i].iters * scale);
        printf("fuzz %-16s %6d inputs: ok\n", T[i].name, T[i].iters * scale);
        fflush(stdout);
    }
    return 0;
}
