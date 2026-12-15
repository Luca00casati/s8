// tests/cxx_check.cpp - the public headers compile and link from C++.
#include "../gbtrack.h"
#include "../midi.h"
#include "../gbstate.h"
#include <stdio.h>      // not <cstdio>: Visual Studio's C++ library refuses older Clangs
#include <string.h>

static GbtSong song;
static GbtPlayer player;

int main() {
    gbt_song_init(&song);
    gbt_init(&player, &song, 44100);
    int16_t buf[2 * 256];
    gbt_render(&player, buf, 256);
    MidiParser mp;
    midi_parser_init(&mp);
    bool ok = strcmp(gbt_version(), S8_VERSION) == 0;
    printf("C++ header check: %s (library %s)\n", ok ? "ok" : "VERSION MISMATCH", gbt_version());
    return ok ? 0 : 1;
}
