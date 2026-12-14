/* tests/romtest.c - run a Game Boy test ROM headless and report its result.
 *
 *   romtest ROM.gb [max_seconds]
 *
 * Understands both of blargg's result channels: text on the serial port
 * ("Passed" / "Failed"), and the $A000 block in cartridge RAM
 * (status byte, signature DE B0 61, then text). Exit status 0 = passed.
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
    double max_s = argc > 2 ? atof(argv[2]) : 60;
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 2; }
    static uint8_t data[1 << 22];
    size_t n = fread(data, 1, sizeof data, f);
    fclose(f);
    if (gb_sys_load_rom(&sys, data, n, RATE)) { fprintf(stderr, "%s: not a ROM\n", argv[1]); return 2; }

    const char *name = strrchr(argv[1], '/');
    name = name ? name + 1 : argv[1];
    int result = -1;                                  /* -1 running, 0 pass, 1 fail */
    double t = 0;
    for (; t < max_s && result < 0; t += 1.0 / 16) {
        gb_sys_run(&sys, NULL, RATE / 16);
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
