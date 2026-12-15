/* tests/romtest.c - run a Game Boy test ROM headless and report its result.
 *
 *   romtest ROM.gb [max_seconds]
 *   romtest ROM.gb --screen HASH [out.ppm]
 *
 * Understands both of blargg's result channels: text on the serial port
 * ("Passed" / "Failed"), and the $A000 block in cartridge RAM
 * (status byte, signature DE B0 61, then text); and mooneye's (LD B,B with
 * 3, 5, 8, 13, 21, 34 in the registers). With --screen, the picture after a
 * second must have this hash ("-": just show it). Exit status 0 = passed.
 * The APU runs at 4 CPU clocks per sample, so sound timing is exact.
 */
#include "../gbsys.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RATE 1048576

static GbSys sys;

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: romtest ROM.gb [max_seconds]\n"); return 2; }
    int want_screen = argc > 3 && !strcmp(argv[2], "--screen");
    double max_s = argc > 2 ? atof(argv[2]) : 60;
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 2; }
    static uint8_t data[1 << 22];
    size_t n = fread(data, 1, sizeof data, f);
    fclose(f);
    if (gb_sys_load_rom(&sys, data, n, RATE)) { fprintf(stderr, "%s: not a ROM\n", argv[1]); return 2; }

    const char *name = strrchr(argv[1], '/');
    name = name ? name + 1 : argv[1];
    if (want_screen) {
        static uint16_t screen[GB_SCREEN_W * GB_SCREEN_H];
        uint32_t h = 2166136261u;
        sys.screen = screen;
        for (int i = 0; i < 60; i++) gb_sys_run_frame(&sys, NULL, 0);
        for (int i = 0; i < GB_SCREEN_W * GB_SCREEN_H; i++) h = ((h ^ (screen[i] & 255)) * 16777619u ^ screen[i] >> 8) * 16777619u;
        if (argc > 4 && (f = fopen(argv[4], "wb"))) {
            fprintf(f, "P6 %d %d 255\n", GB_SCREEN_W, GB_SCREEN_H);
            for (int i = 0; i < GB_SCREEN_W * GB_SCREEN_H; i++)
                for (int k = 0; k < 15; k += 5) { int c = screen[i] >> k & 31; fputc(c << 3 | c >> 2, f); }
            fclose(f);
        }
        char got[9];
        snprintf(got, sizeof got, "%08X", (unsigned)h);
        int bad = strcmp(argv[3], "-") && strcmp(argv[3], got);
        printf("%-36s %s  (screen %s)\n", name, bad ? "FAIL" : "PASS", got);
        gb_sys_free(&sys);
        return bad;
    }
    int result = -1;                                  /* -1 running, 0 pass, 1 fail */
    double t = 0;
    for (; t < max_s && result < 0; t += 1.0 / 16) {
        for (uint64_t end = sys.real_clock + GB_CPU_HZ / 16; sys.real_clock < end && result < 0; ) {
            const GbCpu *c = &sys.cpu;
            gb_cpu_step(&sys.cpu);
            if (sys.cpu.read(&sys, c->pc) == 0x40) {
                if (c->b == 3 && c->c == 5 && c->d == 8 && c->e == 13 && c->h == 21 && c->l == 34) result = 0;
                else if (c->b == 0x42 && c->c == 0x42 && c->d == 0x42 && c->h == 0x42) result = 1;
            }
        }
        gb_sys_run(&sys, NULL, 1);
        sys.pcm_len = 0;
        if (strstr(sys.serial, "Passed")) result = 0;
        else if (strstr(sys.serial, "Failed")) result = 1;
        const uint8_t *e = sys.eram;
        if (e[1] == 0xDE && e[2] == 0xB0 && e[3] == 0x61 && e[0] != 0x80) result = e[0] ? 1 : 0;
    }
    const char *text = sys.eram[1] == 0xDE ? (const char *)sys.eram + 4 : sys.serial;
    char clean[600];
    int j = 0;
    for (int i = 0; text[i] && j < (int)sizeof clean - 1; i++) clean[j++] = text[i] == '\n' ? ' ' : text[i];
    clean[j] = 0;
    printf("%-36s %s  (%.1f s emulated)  %.160s\n", name,
           result == 0 ? "PASS" : result == 1 ? "FAIL" : "TIMEOUT", t, clean);
    gb_sys_free(&sys);
    return result == 0 ? 0 : 1;
}
