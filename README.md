# s8

A Game Boy sound chip emulator and an LSDJ-style tracker, in plain C99.

- **`gbapu`**: register-accurate DMG/CGB APU. Event-driven and band-limited
  (aliasing around −75 dB). Emulates the frame sequencer, sweep, length and
  envelope quirks, "zombie mode" and the output high-pass filter.
  Needs no libm.
- **`gbtrack`**: tracker / sound driver modelled on how Game Boy trackers
  work: song → chains → phrases, instruments, tables, grooves, wave synth,
  sample drum kits, live mode.
- **`.s8`**: a plain-text song format you can read, diff and write by hand.
- **`play`**: real-time player with keyboard jamming (uses miniaudio).

## Build

```sh
make          # builds ./song and ./play
make test     # regression tests
```

The library itself (`gbapu.c gbtrack.c gbtsong.c`) has no dependencies, not
even libm. `play` links miniaudio (vendored in `third_party/`), which needs
`-lpthread -lm -ldl`.

## Use

```sh
./song                         # render the built-in demo to song.wav
./song --save-demo demo.s8     # write the demo as an editable .s8 file
./song demo.s8 out.wav         # render a .s8 file (--cgb, --loops N)
./play demo.s8                 # play live (--cgb, --seconds N)
```

`play` keys:

| key | action |
|---|---|
| `space` | play / stop |
| `1`–`4` | mute PU1 / PU2 / WAV / NOI |
| `z s x d c v g b h n j m ,` | piano |
| `-` `=` | octave down / up |
| `tab`, `[` `]` | jam channel, jam instrument |
| `<` `>` | tempo |
| `p`, `i` `o` | live mode, queue previous / next song row |
| `q` | quit |

## Song format (`.s8`)

```
s8song 1
tempo 140
instr 00 envelope=C3 vib=sine        # only non-default fields
instr 06 kit=00                      # drum kit instrument (WAV channel)

chain 00                             # PHRASE TRANSPOSE (hex, signed)
  00 00
  01 00

phrase 00                            # NOTE INSTR CMD, 16 rows
  E-5 00 ---
  --- -- ---
  G-5 00 V43
  ...

song                                 # ROW PU1 PU2 WAV NOI
  00 00 01 02 03
```

Tables, grooves, waves and kit samples have their own blocks. The full
description is at the top of [`gbtsong.c`](gbtsong.c), and the command list
(`A C D E F G H K L M O P R S T V W Z`) is at the top of
[`gbtrack.h`](gbtrack.h).

## Library

```c
#include "gbtrack.h"

static GbtSong song;
static GbtPlayer player;

gbt_song_load(&song, "demo.s8", err, sizeof err);
gbt_init(&player, &song, 44100);
gbt_play(&player, 0);
gbt_render(&player, pcm, frames);      /* interleaved stereo int16 */
```

Drum kits: `gbt_kit_builtin()` synthesises 8 drums, `gbt_kit_load_wav()`
imports your own samples (resampled to ~11.46 kHz, 4-bit). Notes pick the
sample: C-3 = slot 0, C#3 = slot 1, and so on.

## Tests

`make test` checks registers, power and length behaviour, zombie mode, CGB
PCM registers, pitch accuracy, table volume, kits (plain, grit, layered),
the WAV loader, the Z command, live mode, the song format (round trip and
error lines) and a checksum of the rendered demo. After an intentional
change to the sound, run `make golden` to re-record the checksum.

## License

Public domain ([Unlicense](LICENSE)). `third_party/miniaudio.h` is by
David Reid, public domain or MIT-0.
