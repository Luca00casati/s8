# Your first song with s8

This walks you through making a short chiptune loop in the studio, step by
step. The finished song is in [`examples/first_song.s8`](../examples/first_song.s8):
open it any time to compare (`./studio examples/first_song.s8`).

## 0. Build and start

```sh
cc -o nob nob.c && ./nob     # Windows: see the README (nob fetch-sdl2 gets SDL2)
./studio                     # a new song
```

A new song has one section, `A`, four bars long, and six instruments: `lead`
and `harmony` for the pulse channels, `bass` for the wave channel, `kick`,
`snare` and `hat` for the noise channel.

## 1. How a song is organised

- The Game Boy has four **channels**: two pulse waves (`Pulse 1`, `Pulse 2`),
  a `Wave` channel that plays a 32-sample waveform, and `Noise`. Each plays
  one note at a time.
- A song is made of **sections** (a verse, a chorus...), each up to 16 bars
  of 16 steps on every channel. At the default speed a step is a 16th note.
- The **song** is the order the sections play in, along the top of the
  window. When it gets to the end it starts again.
- **Instruments** set the sound, on the right.

## 2. The melody

1. The `Notes` page is open, on `1 Pulse 1`, with `lead` chosen on the right.
2. Click on the piano roll to put a note in: the row is the pitch (the keys
   on the left are labelled at each C), the column is the step. Drag to the
   right before letting go to say how long the note lasts; otherwise it
   lasts until the next one. Right click takes a note away.

   The example's first bar: E5 on step 1, G5 on 3, C6 on 5, B5 on 8, G5 on
   11, E5 on 13. The wheel scrolls up and down; `z s x d c v...` on the
   keyboard try the instrument without writing anything.
3. Press `enter` to loop the section, `enter` again (or `esc`) to stop.

Made a mistake? `ctrl+z` undoes, `ctrl+y` redoes.

## 3. The lead instrument

With `lead` chosen, the right side shows its sound:

- **Volume** 11 of 15, **Fade** 3: the note fades out slowly. Fade 0 holds
  the note; the `fade` button turns it into a swell.
- **Duty** 50%: a square wave. 12% is thin and nasal, 25% in between.
- **Pan**: left, right or both speakers.

Release a slider to hear the change.

## 4. More bars, and moving notes

Bars 2 to 4 follow the chords Am, F and G. To start from bar 1: shift+drag a
box round its notes, `ctrl+c`, move the mouse to the start of bar 2 and
`ctrl+v`. Then change a few notes: drag one to move it, or choose notes and
use the arrow keys (up/down a semitone, shift: an octave; left/right a step,
shift: a bar). `delete` removes the chosen notes.

## 5. Effects: vibrato, chords

Choose the last note of a bar (click it): under the piano roll, click
`vibrato`, and set **speed** 4 and **depth** 2. A small dot on the note
shows it has an effect.

Now `2 Pulse 2`, with `harmony`: one long note per bar, C4, A3, F3 and G3.
Choose all four (`ctrl+a`) and give them the `chord` effect: **2nd +** 4 and
**3rd +** 7 play the note, 4 and 7 semitones up, in turn, fast: a major
chord. The A3 is minor: choose it alone and set 3 and 7. `harmony` has
Volume 7, Fade 2, Duty 25% and Pan left, so the chords sit on the left.

## 6. Bass on the wave channel

`3 Wave`, with `bass`: C3 and C4 an octave apart, bouncing (C3 on step 1,
C4 on 5, C3 on 9, 11 and 13, C4 on 15), then the same on A2, F2 and G2.
On the right, the wave's shape: `sine`, `tri`, `saw` or `square`, with a
picture of the 32 samples it plays. A saw sounds like a classic synth bass.

The example's bass moves: it plays a **wave synth**. On the right, click
`a synth`: `Synth 1`, `Speed` 2 (ticks a wave), `pingpong`. Then `edit`
opens the `Synths` page: synth 1 makes 16 waves, shown along the top, from
the start values to the end values. The example's is a `saw` through a
`lowpass` filter that closes (**Cutoff** 208 at the start, 48 at the end),
with **resonance** 7. Let go of a slider to hear it, or click `try it`.

## 7. Drums

`4 Noise` is a grid: a row for each drum instrument, a column for each step.
Click to put a hit in, drag to put in several, right click to take them
away.

- **Kick**: steps 1, 9 and 11 of each bar. On the right, `kick` has
  Pitch C2, and a **table**: choose `Table 0` with its slider, then `edit`.
- The `Tables` page shows table 0: a row each tick, with a transpose
  (+24, +14, +8, +4, 0, -4, -8, -12) that makes the noise drop quickly, and
  `hop` on row 8 that holds the last row. That drop is the kick's thump.
- **Snare** (Pitch A5) on 5 and 13; **hat** (Pitch C8, `metallic`) on 3, 7
  and 15.

The last bar has a snare roll: choose the last snare and give it the
`retrig` effect, **fade** 1, **every** 2: it plays again every 2 ticks.

## 8. Sections and the song

`copy` on the left makes a copy of the section (`A2`); change something in
it, and `+ add` puts the chosen section in the song again. Click a section
along the top to edit it, `<` `>` to move it, `remove` to take it out.
`space` plays the song from the chosen place, `M` next to a channel mutes
it. `Bars` on the left makes the section longer or shorter.

`Grooves` sets how long each step lasts: `swing` makes every other step
longer.

## 9. Samples and speech

The wave channel can also play **drum kits**: short samples, as in LSDJ. On
the `Kits` page, choose a slot (C3, C#3...) and:

- click `kick`, `snare`, `clap`... for a built-in drum;
- `load .wav` for a sample of your own;
- `say...` speaks words into it: English (`game over`) or, when a word comes
  out wrong, phonemes (`G EY M  OW V ER`). The `pitch` slider sets the
  voice.

`make one` makes an instrument for the kit (or choose a kit on a wave
instrument). Play it on the wave channel: C3 plays the first slot, C#3 the
next, and the piano keys show the samples' names.

## 10. Save and share

- `ctrl+s` saves the `.s8` file. It is plain text: you can read it, diff it
  and write it by hand. [`FORMAT.md`](FORMAT.md) explains it, and
  `./song --convert old.s8 new.s8` brings a song of the first version to
  the current one.
- From the command line, `./song` makes the rest:
  - `./song my_song.s8 out.wav`: audio (`./song --stems my_song.s8 out.wav`:
    one file per channel too);
  - `./song my_song.s8 --vgm out.vgm`: a chip register log;
  - `--gbs out.gbs`: Game Boy music that plays in GBS players;
  - `--rom out.gb`: a **Game Boy ROM** for emulators or a flash cartridge.

## 11. Performing: live mode

`./play my_song.s8` plays it with a small keyboard interface: `p` turns
live mode on, and `i` / `o` queue the previous or next song row; channels
switch at the end of what they are playing, so you can launch sections like
clips.
