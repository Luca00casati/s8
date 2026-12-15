/* palettes.h - colours for black and white games (./gb and the browser). */
#ifndef PALETTES_H
#define PALETTES_H
#include <stdint.h>

/* background, object palettes 0 and 1: GbSys.dmg_colors */
#define RGB15(r, g, b) ((uint16_t)((r) >> 3 | (g) >> 3 << 5 | (b) >> 3 << 10))
static const struct { const char *name; uint16_t c[3][4]; } PALETTES[] = {
    { "gray",  { { RGB15(255,255,255), RGB15(170,170,170), RGB15(85,85,85), RGB15(0,0,0) },
                 { RGB15(255,255,255), RGB15(170,170,170), RGB15(85,85,85), RGB15(0,0,0) },
                 { RGB15(255,255,255), RGB15(170,170,170), RGB15(85,85,85), RGB15(0,0,0) } } },
    { "green", { { RGB15(200,208,80), RGB15(144,160,64), RGB15(72,104,56), RGB15(24,48,32) },
                 { RGB15(200,208,80), RGB15(144,160,64), RGB15(72,104,56), RGB15(24,48,32) },
                 { RGB15(200,208,80), RGB15(144,160,64), RGB15(72,104,56), RGB15(24,48,32) } } },
    { "color", { { RGB15(255,255,255), RGB15(123,255,49), RGB15(0,99,197), RGB15(0,0,0) },       /* objects stand out */
                 { RGB15(255,255,255), RGB15(255,132,132), RGB15(148,58,58), RGB15(0,0,0) },
                 { RGB15(255,255,255), RGB15(255,173,99), RGB15(131,49,0), RGB15(0,0,0) } } },
};
#define N_PALETTES (int)(sizeof PALETTES / sizeof *PALETTES)

#endif
