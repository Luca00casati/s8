# The .s8 song format, version 2

A song is a plain text file. You can write it by hand, diff it and read it
without knowing how the tracker works inside. This is a whole song:

```
s8song 2
tempo 128

instrument lead  pulse1 volume 11 fade 3 vibrato sine
instrument chord pulse2 volume 7 fade 2 duty 25% pan left
instrument kick  noise  volume 15 fade 2 note C2
instrument snare noise  volume 13 fade 2 note A5
instrument hat   noise  volume 5 fade 1 metallic note C8

section verse
  lead   E5 . G5 . C6 . . B5 . . G5 . E5:V42 . . .
       | A5 . . . E5 . A5 . C6 . B5 . A5:V42 . . .
  chord  C4maj . . . . . . . . . . . . . . .
       | A3min . . . . . . . . . . . . . . .
  kick   x... .... x.x. ....
  snare  .... x... .... x...
  hat    ..x. ..x. .... ..x.

section chorus
  ...

song verse verse chorus verse
```

Lines at the left edge start something (an instrument, a section...); the
indented lines under them belong to it. `#` starts a comment, at the start of
a line or after a space (`C#4` is a note). Numbers are ordinary decimal ones.

`./song --convert old.s8 new.s8` rewrites a song of version 1 (the old
format, with numbered chains and phrases) in this one. It plays the result
and the original and makes the file only if they sound exactly the same,
sample for sample. Version 1 files still load everywhere.

## Instruments

```
instrument NAME CHANNEL settings...
```

The name is letters, digits, `-` and `_` (up to 15). The channel is where it
plays unless a part says otherwise: `pulse1`, `pulse2`, `wave` or `noise`.

| setting | meaning |
|---|---|
| `volume 0-15` | pulse and noise: start volume |
| `fade 1-7`, `rise 1-7` | volume goes down / up, 1 fast to 7 slow (none: it stays) |
| `volume 100%` `50%` `25%` `0%` | wave: its level |
| `duty 12.5%` `25%` `50%` `75%` | pulse: the shape of the square wave |
| `pan left` `right` `both` `off` | where it is heard |
| `vibrato hf` `saw` `sine` `square` | the shape of the `V` effect |
| `tune N` | fine tuning, in 1/256 of a semitone (-128 to 127) |
| `length N` | cut the note after N/256 s (0: no limit) |
| `table N`, `table_speed step` | run table N with each note, a row per tick (or per step) |
| `wave N`, `frames N`, `speed N`, `loop once` `forward` `pingpong` | wave: the waves it plays, and how |
| `synth N` | wave: play the 16 waves synth N makes (wave N×16, 16 frames) |
| `metallic` | noise: the short, metallic kind |
| `kit N`, `kit2 N`, `kit2_offset N`, `kit_loop`, `kit_grit` | wave: play drum samples from kit N |
| `note C2` | the note an `x` plays (drums) |

Anything else has the format 1 spelling, `name=HEX` (`sweep=15`,
`envelope=08`).

## Sections

A section is a few bars that every channel plays at once. Each line is a
**part**: an instrument's name, then steps. A bar is 16 steps (16ths at the
usual speed).

| step | meaning |
|---|---|
| `C4` `F#3` `Bb2` | a note (C4 is middle C) |
| `C4maj` `A3min` | a major / minor chord (an arpeggio, effect C47 / C37) |
| `.` | nothing new: the sound goes on |
| `x` | the instrument's `note` (drums) |
| `off` | stop the sound |
| `~` | switch to this instrument, without a note |
| `C4:V42` `x:R12` `.:P04` | with an effect: a letter and two hex digits |

- `x...x...` is several steps written together: one per letter, `x` or `.`.
- `|` separates bars; a line starting with `|` goes on with the part above.
- `%` plays the bar before again.
- A part shorter than the section repeats to fill it (1 bar of drums in a
  4-bar section plays 4 times). It must fit a whole number of times.
- Several parts can share a channel (kick, snare and hat on `noise`), but
  not the same step: a channel plays one sound at a time.
- `NAME@CHANNEL` plays an instrument on another channel (`lead@pulse2`).
- `DRUMS.KIK` plays the sample named KIK of a kit instrument.
- A part named after a channel (`pulse1 ...`) has notes without an
  instrument: they keep the sound the channel already has.
- A channel with no part is silent for the section.

After the name: `bars N` sets the section's length (otherwise its longest
part), and `free` lets each channel's part have its own length (when one
ends, that channel goes on to the next section by itself). `CHANNEL restart`
makes a channel jump back to the first section of the block instead
(format 1 songs that leave a cell empty need it).

## The song

```
song intro verse verse chorus verse - jam
```

The sections in order. When the song reaches the end, it goes back to the
start. A `-` ends a block: the song loops before it, and what follows is
only played on purpose (live mode in `./play`). Without a `song` line,
every section plays in turn. Sections the song leaves out go after its end,
past a `-`, so they are kept.

## Synths, waves, tables, grooves

```
synth 1 shape saw filter lowpass resonance 7 cutoff 208 to 48
wave 16 00112233445566778899AABBCCDDEEFF
table 0
  +24 | +14 | +8 | +4 | . | -4 | -8 | -12 H08
groove 1 8 4
```

- **synth N** makes waves N×16 to N×16+15, moving from the first value to
  the one after `to`: `shape` sine, triangle, saw, square; `filter` lowpass,
  highpass, bandpass, off; `resonance` 0-15; `distortion` clip, fold;
  `volume`, `cutoff`, `phase`, `shift` 0-255.
- **wave N** is 32 hex digits, one 4-bit sample each.
- **table N** has up to 16 rows, separated by `|` or new lines. A row has
  `volN` (volume 0-15), `+N` / `-N` (transpose) and up to two effects;
  `.` is an empty row.
- **groove N** is how many ticks each step lasts, in turn (6 = normal).

## Drum kits

```
kit 0
  C3  KIK builtin kick
  C#3 SNR wav samples/snare.wav
  D3  HEY say hey @160
  D#3 BOM data
    | 77B9CC9DAECCDBBFEDDEDDDDDD...
```

A line is the note that plays the sample, its name (up to 3 letters, `-`
for none), then where the sample comes from: `builtin` (kick, snare,
closed-hat, open-hat, clap, low-tom, high-tom, rim), a `.wav` file next to
the song, words to `say` (English or phonemes, `@` sets the pitch), or the
4-bit samples themselves as `data` (hex digits on the `|` lines below).

A song that links to `.wav` files needs them next to it; in the browser,
where there are no files, write it with `data`. When a song is saved, a
sample is written as `builtin`, `say` or `wav` only if that still makes
exactly the same sound; otherwise as `data`.

## What saving does

The studio saves format 2; programs that save songs through the library
keep the format a song was opened in. A format 2 file they save has the comments and the layout the writer
chooses, and instruments numbered in order. A song format 2 can't hold is
saved as format 1, so nothing is lost: more than 255 different bars or 128
different parts, or a transposed wave part whose first note has no
instrument and might be a drum sample.
