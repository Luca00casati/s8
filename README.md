# s8

A Game Boy sound chip emulator, an LSDJ-style tracker and a Game Boy (Color)
emulator, in plain C99.

- **`gbapu`**: register-accurate DMG/CGB APU. Event-driven and band-limited
  (aliasing around −75 dB). Emulates the frame sequencer, sweep, length and
  envelope quirks, "zombie mode" and the output high-pass filter.
  Needs no libm.
- **`gbtrack`**: tracker / sound driver modelled on how Game Boy trackers
  work: song → chains → phrases, instruments, tables, grooves, wave synth,
  sample drum kits, live mode.
- **`.s8`**: a plain-text song format you can read, diff and write by hand:
  named instruments, sections, and parts written as lines of steps
  ([`docs/FORMAT.md`](docs/FORMAT.md)). `./song --convert old.s8 new.s8`
  rewrites a song of the first version, and checks it sounds the same.
- **`studio`**: write songs in a window: sections, a piano roll, a drum grid,
  instruments with sliders (SDL2).
- **`editor`**: a terminal tracker editor, for every detail of a song: edit while it plays.
- **`play`**: a minimal real-time player with keyboard jamming. `./play sound.wav`
  plays a `.wav`, such as one from `./song`.
- **`gbcpu` / `gbsys`**: the whole Game Boy and Game Boy Color: CPU (SM83,
  M-cycle accurate), picture, memory, cartridges, timer, interrupts.
- **`gb`**: play games: a window, sound, keyboard and game controllers (SDL2).
- **`gbs`**: a player for Game Boy music: `.gbs` files (run on the emulated
  CPU), their `.m3u` playlists, the music inside plain `.gb` game ROMs, and `.vgm` / `.vgz` register logs.

**New here?** [`docs/TUTORIAL.md`](docs/TUTORIAL.md) walks you through making
a first song, and [`examples/first_song.s8`](examples/first_song.s8) is the
result.

## Build

The build script is [nob](https://github.com/tsoding/nob.h): a C program,
so all you need is a C compiler.

```sh
cc -o nob nob.c   # once; nob rebuilds itself when nob.c changes
./nob             # builds libs8.a, ./song and (with SDL2) ./studio, ./gb, ./editor, ./play, ./gbs
./nob test        # all tests
./nob fetch-roms  # download the test ROMs into tests/roms (curl)
./nob romtest     # run them on the emulated CPU
./nob clean
```

Builds are incremental and compile in parallel; `CC` and `CXX` are honoured.
The library itself (`gbapu.c gbtrack.c gbtsong.c gbtsong2.c gbtarr.c midi.c`) has no
dependencies, not even libm. The programs with a window or sound (`studio`, `gb`, `play`,
`editor`, `gbs`) need SDL2 (`apt install libsdl2-dev`, `brew install sdl2`, on Windows
`nob fetch-sdl2`); without it, `song` and the tests are still built.

### Downloads

Ready-to-run builds for Linux (x86-64) and Windows (x86-64) are on the [releases page](https://github.com/Luca00casati/s8/releases).
On macOS, build from source as above (v0.2.0 also has an Apple silicon build).
Each has the five programs, this README, the tutorial and the example song;
the browser player is `s8-VERSION-web.zip`. On Linux, `gb` needs SDL2 to be
installed (`apt install libsdl2-2.0-0`); the Windows download includes it. Releases are automatic
(`.github/workflows/release.yml`): every push to `main` builds and tests on
both systems, then publishes a release of `S8_VERSION` from
`gbtrack.h` if that version has none yet (so releasing means bumping it),
and otherwise replaces the rolling pre-release `latest`. Pushing a `v*` tag
publishes that exact version.
`./nob dist NAME` makes the same folder locally in `dist/NAME`.

### Windows

Windows 10 and later, with any of three compilers.

**Visual Studio** (2022 17.5 or later, with "Desktop development with C++"), in
its *x64 Native Tools Command Prompt*:

```bat
cl nob.c
nob fetch-sdl2
nob
nob test
```

**Clang**, in the same prompt (Visual Studio's "C++ Clang tools", or LLVM's own
installer; it uses Visual Studio's headers and libraries): the same, but begin with
`clang -o nob.exe nob.c`. `nob` uses the compiler it was built with;
`set CC=clang` or `set CC=cl` changes that (run `nob clean` in between).

`nob fetch-sdl2` downloads SDL2 (for `studio`, `gb` and the programs with sound) into `third_party/` and puts `SDL2.dll` here;
without it, the other programs are still built.

**MinGW-w64** (for example
[MSYS2](https://www.msys2.org/): `pacman -S mingw-w64-x86_64-gcc`):

```sh
gcc -o nob nob.c
CC=gcc CXX=g++ ./nob        # song.exe, and with SDL2 studio.exe, gb.exe, play.exe, editor.exe, gbs.exe
CC=gcc CXX=g++ ./nob test
```

`./nob fetch-sdl2` works here too, or set `S8_SDL2` to the options for another
SDL2: `S8_SDL2="-I.../include/SDL2 -L.../lib -lSDL2"`.

The editor, `play` and `gbs` run in the Windows console (Windows Terminal or
the classic console). `./nob fuzz` is for Linux and macOS.

Cross-compiling from Linux, and running the tests with wine:

```sh
./nob clean   # objects from another target are not rebuilt by themselves
export CC=x86_64-w64-mingw32-gcc CXX=x86_64-w64-mingw32-g++ AR=x86_64-w64-mingw32-ar
./nob && S8_RUNNER=wine ./nob test
```

Output is bit-identical on every platform: the tests' golden hashes, `.wav`
renders and exported ROMs match Linux byte for byte.

## Studio (`./studio`)

```sh
./studio mysong.s8     # open a song (or drop a .s8 file on the window)
./studio               # a new song
```

A song is a few **sections** (a verse, a chorus...) and the order they play
in, along the top: click a section there or in the list on the left, `+ add`
puts it in the song again. Each section has up to 16 bars on each of the four
channels; pick the channel with the tabs (or `1`-`4`). On the pulse and wave
channels, notes go on a piano roll: a left click puts one in with the
instrument chosen on the right, dragging to the right says how long it lasts,
a right click takes it away. The noise channel is a drum grid: a row for each
of its instruments. The same bars in two sections, or the same a few notes
higher, are stored once.

Click a note to choose it (ctrl+click: one more, shift+drag: all in a box)
and drag it to move it; dragging its last step makes it longer or shorter.
The arrows move the chosen notes (shift: by an octave or a bar), `delete`
removes them, `ctrl+c` / `ctrl+v` copy and paste them where the mouse is, and
`ctrl+d` copies them right after themselves. Under the notes you give the
chosen ones an effect: chord, vibrato, slide, bend, retrigger, cut, delay
and the rest, each with its values named.

The right side sets the chosen instrument: volume, fade (or swell), duty,
pitch for drums, the wave's shape or a drum kit, a table, pan. The other
pages edit **tables** (a volume, a transpose and effects a tick or a step at
a time), **grooves** (how long each step lasts: swing) and **kits** (drum
samples for the wave channel: the built-in ones, a `.wav`, or words to say).

`space` plays the song from the place chosen along the top, `enter` loops
the section, `z s x d c v...` try the instrument; `ctrl+z` / `ctrl+y` undo
and redo, `ctrl+o` opens and `ctrl+s` saves (format 2,
[`docs/FORMAT.md`](docs/FORMAT.md)) with the system's file dialogs (zenity or
kdialog on Linux). Songs that don't fit sections (made in the editor with
chains in unusual places) open in `./editor`.

## Tracker editor (`./editor`)

```sh
./editor mysong.s8     # open, or create if it doesn't exist
./editor               # start from the built-in demo
```

A full-screen terminal tracker (80x24 or larger, any ANSI terminal) with
the screens **SONG CHAIN PHRASE INSTR TABLE GROOVE WAVE KIT PROJECT**. Edits
are heard immediately, even while the song plays. Press `?` in the editor
for every key; the essentials:

| key | action |
|---|---|
| `Tab` / `Shift-Tab` | next / previous screen |
| `Enter`, `Esc` | open the chain/phrase/instrument/table under the cursor, go back |
| `0`-`9` `A`-`F` | type a hex value; `Del` clears |
| `+` `-`, `Shift`+arrows | value ±1, ±16 (notes: semitone, octave) |
| `z s x d c v g b h n j m ,` and `q 2 w 3 e r 5 t 6 y 7 u i` | notes in the phrase screen (`F7`/`F8` octave) |
| letters in a CMD column | command (`V`, `K`, `C`...), then type its parameter |
| `<` `>` or `Ctrl`+left/right | previous / next chain, phrase, instrument... |
| `Ctrl-N`, `Ctrl-K` | new item / clone item in the cell |
| `Ctrl-C`, `Ctrl-V` | copy / paste the whole item (or song row) |
| `Ctrl-B`, `Ctrl-A` | start a block selection (arrows extend it) / select all |
| with a selection | `Ctrl-C` copy, `Ctrl-X` cut, `Del` clear, `+` `-` `Shift`+Up/Down transpose, `Esc` cancel |
| `Ctrl-Z`, `Ctrl-Y` | undo / redo |
| `Space` | play from the song cursor row / stop; on CHAIN or PHRASE: loop just that chain or phrase |
| `F9` or `Ctrl-F` | follow: the cursor tracks the playing row, screens show what plays |
| `F1`-`F4`, `F5`, `F6` | mute a channel, live mode, stop |
| `Ctrl-S`, `Ctrl-W`, `Ctrl-O`, `Ctrl-Q` | save, save as, open, quit |
| `Ctrl-E`, `Ctrl-T` | export .wav, export stems (one .wav per channel) |

Block selection works on the SONG, CHAIN, PHRASE, TABLE, GROOVE and WAVE
screens. `Ctrl-V` pastes the last thing copied: a block lands at the cursor
and only fills cells of the same kind (notes onto notes, chains onto
chains...). Transposing a block changes its notes, or its values when it has
no notes; empty cells stay empty.

In live mode (`F5`), `Space` queues the cursor's song row on that channel,
`Ctrl-Space` queues the whole row and `Del` stops that channel; channels
switch (or stop) at the end of their chain. The KIT screen loads `.wav` samples into slots (`Enter`), names them (`n`;
phrases then show `KIK`, `SNR`... instead of notes), previews them (`p`),
removes them (`Del`, the memory is reclaimed) or fills the kit with built-in
drums (`b`).

The UI and audio threads never share a lock: edits travel to the audio
thread as small patches through a lock-free queue (`s8audio.c`).

## Speech

A small formant synthesizer (`speech.c`) turns words into drum-kit samples,
which then play on the wave channel like any kit sound: 4-bit, ~11.5 kHz,
as LSDJ's speech does. Write words in English or in ARPAbet phonemes:

```sh
./song --say "hello, world" -o hello.wav              # English
./song --say "G EY M B OY" --pitch 160 -o gameboy.wav  # phonemes
```

English goes through a dictionary of ~140 common words, then spelling
rules (approximate: when a word sounds wrong, spell it in phonemes). Text
in capitals made only of phonemes is used as phonemes.

In the editor, `w` on the KIT screen speaks into the selected slot
(`hello @160` sets the pitch); `p` plays it, and phrases show the slot's
name. The words are kept with the slot and saved in the `.s8` file, so `w`
again shows them for editing. Phonemes: vowels `AA AE AH AO AW AY EH ER EY IH IY OW OY UH UW`, and
`B CH D DH F G HH JH K L M N NG P R S SH T TH V W Y Z ZH`; `_` is a pause,
stress digits (`AH0`) are ignored. A glottal pulse (voiced sounds) and noise
(fricatives, bursts, aspiration) go through three formant resonators that
glide between phonemes, then a compressor and soft clipper make the
words use the full 4 bits (as loud as the built-in drums). Measured: every
vowel's first two formants within 7% of their targets, fricatives centred
where they should be (S 4.9 kHz, SH 3.0 kHz). `--say` files are normalised,
since one channel alone is only a quarter of the Game Boy's mix.

## Wave synth

The SYNTH screen (and `synth` lines in `.s8`) makes wave-channel sounds that
move, like LSDJ's synth: synth `n` renders 16 waves, `n0` to `nF`, morphing
from the start values to the end values. An instrument plays them with
`wave` `n0`, `wave_frames` `10`.

- **shape**: sine, triangle, saw, square;
- **filter**: lowpass, highpass, bandpass or off, with **resonance** 0-F;
- **distortion**: clip, or fold (brighter when driven);
- start and end values: **volume** (over `80` drives the distortion),
  **cutoff**, **phase** (squeezes the wave into the start of the period),
  **vshift** (shifts it up, wrapping round).

Each wave is computed at 512 samples per period (state-variable filter run
until it settles), then averaged to 32 samples and quantised to 4 bits; no
libm. Editing a synth overwrites its 16 waves.

## Browser player (`web/`)

**<https://luca00casati.github.io/s8/>**, updated on every push to main.

The player also runs in a web page: `.s8` songs, `.gbs` files (with track
selection; a track that loops forever ends after its music has repeated once),
`.vgm`/`.vgz` logs and game ROMs (`.gb`, `.gbc`), dropped onto the page or
picked from disk. Files never leave the browser.

A ROM is played as a game, with the keyboard, a controller or buttons on a
touch screen; "Keys and controllers" on the page lists them; they are
the same as `./gb`'s, below. What the game saves, one save state and the
controllers set up with F2 are kept in the browser. While a game is open, Ctrl+R
restarts it instead of reloading the page (F5 still does). "Download save" gives
the usual `.sav` file, and opening a `.sav` while its game runs uses it. A game
in a hidden tab is paused. "Run as" chooses the machine, like `--dmg`, `--cgb`
and `--gba`; the game starts again. Rumble works where the browser has it.

"Find its music" plays the game's music instead. It is searched
for in the background (`web/rip.js`, a worker), in a minute or so, and
remembered by the browser for the next time; effects are left out.

```sh
./nob web                                  # web/s8.wasm, plus the example song
cd web && python3 -m http.server 8000      # then open http://localhost:8000
```

**Copy link** makes a link that opens the song in the player. For a `.s8`
song from your disk, the link contains the whole song (compressed, after the
`#`, so it is never sent to a server); the example song fits in about
1,000 characters. Any file on the web can be linked too:

```
https://luca00casati.github.io/s8/?song=https://example.com/tune.gbs&track=3
```

The site with the file must allow other pages to read it (CORS); GitHub does,
and ordinary `github.com/.../blob/...` addresses work.

It is compiled with plain **clang** for `wasm32`: no Emscripten, no WASI.
`web/libc.c` is the whole C library it needs (string functions, an arena
allocator, `snprintf`); the module imports nothing. Needs clang and `lld`
(`wasm-ld`), e.g. `apt install clang lld`. The page has no
dependencies. The emulator runs on the audio thread (`web/worklet.js`, an
AudioWorklet), so a busy page doesn't interrupt the sound, and goes through
Web Audio with the same 90 Hz / 13 kHz "player" tone as `./gbs`.

The browser build sounds exactly like the native one: CI renders the
example song in both and compares (`tests/web_check.js`). CI also clicks
through the page in a real Firefox (`tests/browser/page_test.js`; to run it:
`./nob web`, `npm ci` in `tests/browser`, then `node
tests/browser/page_test.js`). Releases include
it as `s8-VERSION-web.zip`, ready to put on any static web host. Opening
`index.html` straight from disk does not work, nor does plain `http://` from
another machine: browsers only allow AudioWorklet over https or on localhost.

## Exporting songs (`.vgm`, `.gbs`, `.gb`)

`./song --vgm` / `--gbs` / `--rom`, or `Ctrl-E` in the editor with a `.vgm`,
`.gbs` or `.gb` name, export a song played once through and looping back to
the start.

- **VGM** is the sound register log at 44.1 kHz timing.
- **GBS** is a real Game Boy program: a small sound driver (hand-assembled
  SM83 machine code, `gbtexport.c`) replays the register writes from ROM on a
  timer interrupt (512 Hz), switching banks for long songs. It plays in GBS
  players, e.g. libgme, and could run on hardware via a GBS-to-ROM tool.
  On a DMG the CPU can't write wave RAM while channel 3 plays, so wave
  changes are wrapped as real drivers do it (DAC off, write, DAC on,
  retrigger); timing is quantised to 512 Hz.
- **ROM** (`.gb`) is the same driver and data as a cartridge: MBC5 banking
  and a valid header (boot logo and checksums, which the boot ROM checks).
  The screen shows the song's title and a meter per channel that jumps on
  each note: a 7-byte hook in the driver mirrors the register writes into
  RAM, and the main loop redraws two meters per frame in vblank. It boots and plays on the emulated machine; on hardware it
  needs a flash cartridge. Not yet tried on a real Game Boy.
- **Drum kits** play in `.gbs` and `.gb`: while a hit sounds, the timer
  interrupt comes exactly each time the wave channel has played its 32
  samples (~358 times a second) and refills them, with the DAC off for 76 us
  as a DMG requires, so drums are slightly grittier than in the tracker. Each
  32-sample block is stored once, however often the drum plays. In `.vgm` kits
  sound wrong, and the export says so.

Checked against the tracker's own output and libgme: the exported GBS plays
the same in libgme as in `./gbs` (timing identical, level within 3%).

## Game Boy music files (`./gbs`)

```sh
./gbs music.gbs            # play live: space pause, n / p next / previous,
                           # <- -> seek 10 s, l repeat, s shuffle, q quit
                           # (song names come from .m3u files next to it, if any)
./gbs music.gbs 3          # start at track 3
./gbs music.gbs 3 -o t3.wav -s 90   # render 90 s of track 3 to a .wav
./gbs "music/01 Title.m3u"          # play a playlist (see below)
./gbs music/                        # play every .m3u in a folder, in order
./gbs list.m3u 4 -o t4.wav          # render entry 4 with its length and fade
./gbs game.gb                       # find the music in a game's ROM and play it
./gbs game.gb -o music/             # ... or render all of it, a .wav per song
./gbs game.gb -o game.gbs           # ... or make a .gbs file of it
./gbs song.vgz                      # a VGM log: once, one more loop, then fade
```

VGM files record the writes a game made to the sound chip, so they drive the
APU directly without the CPU. `.vgz` (gzip) is decompressed by a small
built-in decoder, so the library still has no dependencies.

Playlists are NEZplug-style `.m3u` files, the kind that come with `.gbs`
rips (`file.gbs::GBS,$00,Title,0:29,,10`): each entry names a `.gbs`
(relative to the playlist), a track (`$hex` or decimal, from 0), a title,
a length and a fade-out. The player plays each entry for its length, fades
out, then moves on; `n` / `p` skip. Rips usually come with one `.m3u` per
track: opening one of those plays the whole folder in name order, starting
there. Tracks without a length play for 2:30 with an 8 s fade, and any
track ends after 3 s of silence.

`gbs` shapes its output like common GBS players: a gentle 90 Hz bass cut
and a 13 kHz treble roll-off. The emulated output capacitor is the DMG one
for every model, as in SameBoy and libgme.
Checked against a reference recording of Pokemon Blue and, with libgme as a
reference, across nine tracks of Pokemon Blue, Bubble Bobble and Aladdin
(GBC): timing and note envelopes are identical, pitch is within about a
cent, and every frequency band from 100 Hz to 15 kHz is within 1 dB.
`--tone raw` gives the raw chip output, `--tone speaker` a rough take on the
built-in speaker, and `--lowcut` / `--highcut` set the filters directly;
`--cgb-filter` uses
Pan Docs' CGB output filter on Color rips (much less bass).

`.gbs` files hold a game's sound driver and music data; they run on the
emulated CPU with a small built-in driver (init once, then play on the
timer or vertical-blank interrupt, as the file asks). Game Boy Color rips
that ask for double speed run as a CGB at double CPU speed (timer and DIV
too; sound and video keep real time), and drivers that switch speed
themselves with KEY1 + STOP work as well. `--cgb` runs any file on a Game
Boy Color. No `.gbs` files are included: use your own.

### Music straight from a game (`.gb`)

A ROM has no list of songs, so `gbs` (and `gbrip.h` in the library) finds them
by experiment, in up to a minute: it runs the game, pressing buttons, and
watches which routine writes to the sound chip every frame and how the game
asks it for a song. Then it tries every song number, keeps those that play
new data, and sorts music from sound effects (`--effects` adds those). Tracks
are named by the game's own numbers (`Song $C3 bank 31`).

The result is kept in a text file next to the ROM (`game.songs`), so the next
start takes no time. Write a name at the end of a song's line there and the
player and the `.wav` files use it: `song C3 0 1F Title Screen`. `--rescan`
searches again and keeps your names.

`-o FOLDER/` renders every track (this works for `.gbs` and playlists too).
Without a known length, a track fades once it has gone round its loop twice.

`-o game.gbs` makes a `.gbs` file that other players can play: the banks with
sound code and data, the memory the player needs, and a small driver. Each
track is played back from it and compared with the game's, note by note;
tracks that differ are left out. Next to it goes `game.m3u`, a playlist with
the names and lengths, which most players (and `./gbs`) read. The three games below came out complete
(80 to 512 KB), and play in libgme too. Such a file contains the game's code
and music: it's for your own use, like the ROM.

It was tried on three games: Pokemon Blue, Kirby's Pinball Land and Super
Mario Land 2. In Pokemon Blue, 50 of the 51 tracks of a `.gbs` rip came out
with the same notes and timing. It won't work for every game: it needs a
player that runs about once a frame or more, and songs chosen by a number in
register A or in one variable. Games for both machines are searched as Game
Boy games. Games for the Color only are
searched too, but that hasn't found music yet (tried on one homebrew game). No ROMs are included: use your own.

## Playing games (`./gb`)

```sh
./gb game.gb            # or game.gbc; or start ./gb and drop a ROM on the window
./gb --scale 6 game.gb  # bigger; --fullscreen
./gb --dmg game.gbc     # on an original Game Boy (--cgb: on a Color)
./gb --gba game.gbc     # as a Game Boy Advance plays it
```

The keys and controllers, here and in the browser:

| | Keyboard | Controller |
|---|---|---|
| D-pad | arrows | d-pad or left stick |
| A, B | X, Z | A or Y, B or X |
| Start, Select | Enter, right Shift or Backspace | Start, Back |
| Rewind (hold) | R | left trigger |
| Save, load the state | S, L | press the left, right stick |
| Fast (hold) | F | right shoulder |
| Pause | P | left shoulder; Start goes on |
| Colours | C | |
| Mute, screenshot (`.png`) | M, F12 | |
| Full screen | F11, Alt+Enter or a double click; Esc leaves | |
| Restart | Ctrl+R | |
| Controller setup | F2 | |
| Quit (`gb` only) | Esc in a window | |

Controllers can be plugged in at any time; if one is unplugged, the game
pauses. For those that SDL doesn't know, such as most USB NES pads, `gb` guesses
the buttons. If they're wrong, press F2 and then each button that blinks in the
picture (Space skips one); it's remembered. A
[`gamecontrollerdb.txt`](https://github.com/mdqinc/SDL_GameControllerDB) in the
folder you start `gb` from works too. WSL doesn't see USB controllers: use the
Windows `gb.exe` there. Games with a rumble motor use the controller's.

Saved games go to `game.sav` next to the ROM, two seconds after the game
writes and on exit, in the layout that other emulators use, including the
clock of games like Pokemon Gold. Black and white games have three palettes
(`--palette gray`, `green` or `color`); for colour games, C switches between
colours like the real LCD's and plain ones.

Fast is four times the speed. The music goes on: quicker, but at its own pitch,
with parts left out.

`--gba` runs a game the way a Game Boy Advance does: as a Game Boy Color that
the game can tell is inside a GBA. Some colour games then add extras and use
brighter colours, made for the GBA's darker screen, which C shows or not.

A save state (`game.state`, one for each game) is the whole machine at one
moment, so you can go on from anywhere. Rewinding goes back through about the
last half hour, at double speed, and also undoes a restart or a state loaded by
mistake. Loading a state or rewinding also brings back the game's own save as
it was then.

Supported: cartridges without a mapper and with MBC1, MBC2, MBC3 (with clock)
and MBC5; Game Boy Color double speed, memory banks, palettes and DMA. Not
supported: the link cable, infrared, Super Game Boy borders, and rare
cartridges (camera, MBC6, MBC7, HuC1, HuC3, MMM01). No ROMs are included: use
your own.

In the library, point `GbSys.screen` at 160 x 144 pixels and call
`gb_sys_run_frame()` and `gb_sys_set_keys()` (`gbsys.h`). `gbstate.h` has save
states and rewinding; states are the same bytes on every system.

## MIDI

`editor` and `play` take MIDI input on Linux, macOS and Windows, with no
extra libraries: raw MIDI device files on Linux, Core MIDI on macOS, the
system MIDI API (winmm) on Windows.

```sh
./editor --midi-list                     # the MIDI inputs, numbered
./editor song.s8 --midi 0                # play notes from input 0
./editor song.s8 --midi keystep          # macOS, Windows: part of the name
./editor song.s8 --midi /dev/snd/midiC1D0 --midi-sync   # Linux: a device path;
                                                        # also follow MIDI clock
```

- MIDI channels 1-4 play PU1, PU2, WAV and NOI (one note at a time, like the
  hardware); program change picks the instrument (0-63).
- With `--midi-sync`, the song follows MIDI clock: 24 pulses per beat are
  exactly the tracker's 24 ticks per beat, so grooves and tables stay in
  time. Start plays from the top, Stop stops. The panel shows `EXT CLK`.
- Clock pulses are applied at the start of each audio buffer (about 10 ms),
  which is the timing resolution of the sync.
- On Linux, any file that delivers MIDI bytes works, including a named pipe
  (`mkfifo`), which is handy for scripting.
- The Linux backend is tested here with real input; the Windows build is
  tested to list and open devices (under wine), and the macOS one is built
  by CI. Neither has been tried with a real keyboard yet.

## Use

```sh
./song                         # render the built-in demo to song.wav
./song --save-demo demo.s8     # write the demo as an editable .s8 file
./song demo.s8 out.wav         # render a .s8 file (--cgb, --loops N)
./song --stems demo.s8 out.wav # also out_pu1/pu2/wav/noi.wav, one per channel
./song demo.s8 --vgm out.vgm   # export a .vgm register log
./song demo.s8 --gbs out.gbs   # export a .gbs: plays in any GBS player
./song demo.s8 --rom out.gb    # export a Game Boy ROM: emulators, flash carts
./play demo.s8                 # just play, with jamming (--cgb, --seconds N)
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
s8song 2
tempo 128

instrument lead  pulse1 volume 11 fade 3 vibrato sine
instrument chord pulse2 volume 7 fade 2 duty 25% pan left
instrument kick  noise  volume 15 fade 2 note C2
instrument hat   noise  volume 5 fade 1 metallic note C8

section verse
  lead   E5 . G5 . C6 . . B5 . . G5 . E5:V42 . . .
       | A5 . . . E5 . A5 . C6 . B5 . A5:V42 . . .
  chord  C4maj . . . . . . . . . . . . . . .
       | A3min . . . . . . . . . . . . . . .
  kick   x... .... x.x. ....
  hat    ..x. ..x. .... ..x.

song verse verse
```

A section is a few bars all four channels play together; a part shorter
than its section repeats. Effects are written after a colon (`E5:V42`); the
command list (`A C D E F G H K L M O P R S T V W Z`) is at the top of
[`gbtrack.h`](gbtrack.h). [`docs/FORMAT.md`](docs/FORMAT.md) has all of it:
tables, grooves, synths, waves and drum kits.

Songs of the first version (`s8song 1`: numbered chains and phrases, in
hex; described at the top of [`gbtsong.c`](gbtsong.c)) still load, and the
editor saves a song in the version it was opened in. `./song --convert
old.s8 new.s8` rewrites one in the new version, then plays both and keeps
the result only if they sound exactly the same.

## Library

The engine builds as a static library with no dependencies (not even
libm), usable from C or C++:

```sh
./nob                                       # libs8.a
./nob install --prefix /usr/local           # include/s8/*.h, lib/libs8.a, s8.pc
cc app.c $(pkg-config --cflags --libs s8)   # then #include <s8/gbtrack.h>
```

The version is in `S8_VERSION` (header) and `gbt_version()` (library);
it is before 1.0, so the API may still change. `gbt_render_song()`
renders a song offline (with a channel mask for stems) and
`gbt_write_wav()` saves it.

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

Every push is built and tested on Linux and Windows by GitHub Actions
(`.github/workflows/ci.yml`): the build, `./nob test` and the test ROMs
everywhere, plus an editor session, a fuzzing run and an install on Linux.
macOS is off for now (GitHub's macOS machines are often not available); it last
passed on 15 December 2026.

`python3 tests/editor_test.py` types a whole session into the real editor in
a pseudo-terminal (notes, undo, blocks, every screen, playback, saving,
exports) and checks what it draws and the files it writes.

`./nob fuzz [SCALE]` feeds about 20,000 malformed inputs (times SCALE) to
every parser (`.s8`, `.m3u`, `.gbs`, ROMs, `.vgm`/`.vgz`, gzip, MIDI, `.wav`,
speech) under AddressSanitizer and UndefinedBehaviorSanitizer. It is
deterministic, so any failure reproduces. Builds use `-ffp-contract=off`, so floating-point results (and
the rendered-audio checksums) are the same with GCC and Clang.

`./nob romtest` runs test ROMs on the emulated machine (fetch them
with `./nob fetch-roms`; they are not part of this repository). All 30 pass: `dmg-acid2` and `cgb-acid2` (the
picture, exact to the pixel), and blargg's
`cpu_instrs` 01-11, `instr_timing`, `mem_timing` 01-03, `halt_bug` and
`dmg_sound` 01-12, including the DMG wave RAM access quirks (09, 10, 12).

`./nob test` runs three suites (the third checks the headers from C++), and with SDL2
a fourth: `tests/gb_test.c` plays a made-up game with keys and a virtual controller. `tests/accuracy.c` ports the cases of blargg's
`dmg_sound` test ROMs (registers, length counters, trigger, sweep, overflow,
frame-sequencer timing, power) to the APU, plus duty, noise, wave and
envelope checks. `tests/test.c` checks registers, power and length behaviour, zombie mode, CGB
PCM registers, pitch accuracy, table volume, kits (plain, grit, layered),
the WAV loader, the Z command, live mode, the song format (round trip and
error lines) and a checksum of the rendered demo. After an intentional
change to the sound, run `./nob golden` to re-record the checksum.

## License

Public domain ([Unlicense](LICENSE)).
