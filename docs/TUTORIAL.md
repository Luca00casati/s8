# Your first song with s8

This walks you through making a short chiptune loop in the `editor`, step by
step. The finished song is in [`examples/first_song.s8`](../examples/first_song.s8):
open it any time to compare (`./editor examples/first_song.s8`).

You need a terminal of at least 80x24. Press `?` in the editor whenever you
want the full list of keys.

## 0. Build and start

```sh
cc -o nob nob.c && ./nob
./editor my_song.s8          # a new, empty song
```

## 1. How a song is organised

s8 works like LSDJ:

- the **SONG** screen has one column per channel: `PU1` and `PU2` (pulse
  waves), `WAV` (wave channel) and `NOI` (noise). Each cell holds a **chain**;
- a **chain** is a list of up to 16 **phrases**, each with a transpose;
- a **phrase** is 16 rows of `NOTE INSTRUMENT COMMAND`; at the default speed
  one row is a 16th note;
- **instruments** set the sound; **tables** change it while a note plays.

`Tab` moves between screens, `Enter` opens what is under the cursor
(creating it if the cell is empty), `Esc` goes back.

## 2. The melody

1. On the SONG screen, row `00`, column `PU1`: press `Enter`. A new chain
   `00` is created and opened.
2. On the CHAIN screen, row `0`: press `Enter` again. Phrase `00` opens.
3. Type the melody with the piano keys. With the default octave 4, the upper
   row `q 2 w 3 e r 5 t 6 y 7 u i` plays C-5 to C-6, and the lower row
   `z s x d c v g b h n j m ,` plays C-4 to C-5. Each note moves the cursor
   down a row; press `Down` to leave a row empty.

   Phrase `00` of the example: `e` (E-5), down, `t` (G-5), down, `i` (C-6),
   down twice, `u` (B-5), and so on. Notes play as you type them.
4. Add vibrato to the last note: move right to the CMD column, type `V`,
   then `42` (speed 4, depth 2). Press `?` to see what each command does,
   or just look at the help on the right of the screen.

## 3. The lead instrument

The phrase's instrument column filled in `00` for you. Move the cursor onto
it and press `Enter`: the INSTR screen opens.

- `envelope` `B3`: volume B (11 of 15), fading slowly (period 3).
- `duty` `02`: a 50% square wave. `00` is thin, `03` sounds like `01`.
- `vibrato` `sine`: change it with `+` / `-`.

Type hex values directly; `+` / `-` step them; `Del` clears.

## 4. More phrases

Go back to the chain (`Esc` twice) and fill rows 1 to 3 with phrases for the
chords Am, F and G: put the cursor on an empty row and press `Ctrl-N` for a
new phrase, or `Ctrl-K` on a filled row to **clone** it and change only a
few notes. `<` and `>` step through phrases on the PHRASE screen.

Press `Space` on the CHAIN screen to loop the chain; `Space` again stops.

## 5. Chords on the second channel

On the SONG screen, row `00`, column `PU2`: `Enter` for a new chain, and give
it four phrases with one long note each (C-4, A-3, F-3, G-3).

On each note, the command `C47` plays an **arpeggio**: the note, +4 and +7
semitones (a major chord), cycling every tick. Use `C37` for minor (A-3).

Use a new instrument (`01`) with `envelope` `72`, `duty` `01` and `pan` `L`,
so the chords sit on the left.

## 6. Bass on the wave channel

The wave channel plays a 32-sample waveform. On the WAVE screen, `s`, `t`,
`w` and `q` fill the current wave with a sine, triangle, saw or square, and
`Up` / `Down` change single samples.

For a bass that moves, use the **wave synth**. On the SYNTH screen (after
WAVE), synth `01` renders 16 waves, `10` to `1F`, that morph from the start
values of its parameters to the end values. The example's synth is a saw
through a lowpass filter that closes (`cutoff` `D0`, `cutoff end` `30`),
with a little `resonance` (`7`). The two small pictures show the first and
last wave as you edit.

Then instrument `02` plays the 16 waves in turn: `wave` `10`,
`wave_frames` `10` (16), `wave_speed` `02`, `wave_loop` `pingpong`. Bass
notes are C-3, A-2, F-2 and G-2, on the beat.

## 7. Drums

The noise channel plays noise; the note sets its pitch.

- **Snare**: instrument `04`, `envelope` `D2`, note A-5.
- **Hi-hat**: instrument `05`, `envelope` `51`, `noise_7bit` `01` (metallic),
  note C-8.
- **Kick**: instrument `03`, `envelope` `F2`, note C-2, with **table** `00`.
  A table runs one row per tick: the example's transposes `18 0E 08 04 00
  FC F8 F4` make the noise drop in pitch quickly, and `H08` holds the last
  row. Open it from the instrument's `table` field with `Enter`.

The last bar uses `R12` on a snare: it retriggers every 2 ticks, a roll.

## 8. Listening

- `Space` on the SONG screen plays from the cursor row; on CHAIN or PHRASE
  it loops just that one.
- `F9` makes the cursor follow the music.
- `F1`-`F4` mute channels.
- `Ctrl-Z` undoes, `Ctrl-Y` redoes.

## 9. Samples and speech

The wave channel can also play **drum kits**: short samples streamed through
it, as in LSDJ. On the KIT screen:

- `b` fills the kit with built-in drums (kick, snare, hats, clap, toms, rim);
- `Enter` loads a `.wav` of your own into a slot;
- `w` **speaks** words into a slot: type English (`game over`) or, when a
  word comes out wrong, phonemes (`G EY M  OW V ER`). `@160` raises the
  pitch. Press `w` again to edit the words.

Then set an instrument's `kit` field to that kit and play it on the WAV
channel: C-3 plays slot 0, C#3 slot 1, and so on.

## 10. Save and share

- `Ctrl-S` saves the `.s8` file. It is plain text: you can read it, diff it
  and write it by hand. [`FORMAT.md`](FORMAT.md) explains it, and
  `./song --convert old.s8 new.s8` brings a song of the first version to
  the current one.
- `Ctrl-E` exports. The name you type picks the format:
  - `song.wav`: audio;
  - `song.vgm`: a chip register log;
  - `song.gbs`: Game Boy music that plays in GBS players;
  - `song.gb`: a **Game Boy ROM** for emulators or a flash cartridge.
- `Ctrl-T` exports one `.wav` per channel (stems).

From the command line: `./song my_song.s8 out.wav`, `./song my_song.s8 --rom
out.gb`, and so on.

## 11. Performing: live mode

Press `F5`. Now `Space` on a SONG cell queues that row on its channel, and
`Ctrl-Space` queues the whole row: channels switch at the end of their
current chain, so you can launch sections like clips. `Del` stops a channel.
