// web/worklet.js - the s8 player on the audio thread: it owns the emulator
// (s8.wasm) and renders 128 frames at a time, so a busy page cannot make
// the sound stutter. index.html sends it commands:
//   {open: Uint8Array, name}   {track: n}   {playing: bool}
// (with a game's ROM, open also has rip: what rip.js found in it)
// and it answers with {ready}, {opened}, {error} and, about 20 times a
// second, {state: {playing, track, frames}}.
// A game to play: {game: Uint8Array, name, key, sav, machine: see s8_machine()}, then {keys: buttons held},
// {playing}, {fast: bool}, {rewind: bool}, {mute: bool}, {colors}, {restart}, {saveState},
// {loadState: Uint8Array}, {flush} (answer: {flushed}) and, to use its memory again, {used: ArrayBuffer}.
// Answers: {game: {...}}, {picture: ArrayBuffer}, {rumble: bool}, and with the game's key
// {sav: Uint8Array} after the game has saved, {saved: Uint8Array}; {note: text}.
"use strict";
// A .gbs track has no length: most loop forever. One ends when it has gone
// round its loop (or after LENGTH, whatever it does) with a fade, or after
// QUIET seconds of silence.
const LENGTH = 300, FADE = 8, QUIET = 3;
const GAME = 4, PICTURE = 160 * 144 * 4;

class S8Player extends AudioWorkletProcessor {
  constructor(options) {
    super();
    this.kind = this.tracks = this.track = this.frames = this.unsent = 0;
    this.playing = false;
    this.fadeAt = LENGTH;
    this.spare = [];                        // memory for pictures
    this.pictures = this.dirty = 0;
    this.rewinding = this.muted = false;
    this.port.onmessage = e => {
      try { this.command(e.data); }
      catch (err) { this.fail(err); }
    };
    WebAssembly.instantiate(options.processorOptions.wasm).then(r => {
      this.wasm = r.instance.exports;
      this.port.postMessage({ ready: true });
    }).catch(err => this.fail(err));
  }

  fail(err) {                               // a broken file must not kill the audio thread
    this.kind = 0; this.playing = false;
    this.port.postMessage({ error: String(err && err.message || err) });
    this.report();
  }

  command(m) {
    if (m.used) { if (this.spare.length < 4) this.spare.push(m.used); }
    else if (m.flush) { this.flush(); this.port.postMessage({ flushed: true }); }
    else if (m.open) this.open(m.open, m.name, m.rip);
    else if (m.game) this.openGame(m);
    else if (!this.kind) return;
    else if (this.kind === GAME && m.playing === undefined) this.gameCommand(m);
    else if (m.track !== undefined) this.go(m.track);
    else if (m.playing !== undefined) { this.playing = m.playing; this.flush(); this.report(); }
  }

  str(ptr) {                                // a C string (no TextDecoder in worklets)
    const m = new Uint8Array(this.wasm.memory.buffer);
    let s = "";
    for (; m[ptr]; ptr++) s += String.fromCharCode(m[ptr]);
    return s;
  }

  put(ptr, bytes) { new Uint8Array(this.wasm.memory.buffer, ptr, bytes.length).set(bytes); }
  take(ptr, n) { return new Uint8Array(this.wasm.memory.buffer, ptr, n).slice(); }

  openGame(m) {
    if (!m.imported) this.flush();          // the game before; imported: sav replaces what it saved
    this.kind = 0;
    const w = this.wasm, p = w.s8_input(m.game.length);
    if (!p) throw new Error(m.name + ": the file is too big");
    this.put(p, m.game);
    w.s8_machine(m.machine || 0);
    if (w.s8_game(m.game.length, sampleRate) < 0) throw new Error(m.name + ": " + this.str(w.s8_error()));
    let used = false;
    if (m.sav && m.sav.length <= 0x20000 + 48) {
      this.put(w.s8_battery(), m.sav);
      used = w.s8_load_save(m.sav.length, Date.now() / 1000) === 0;
    }
    this.kind = GAME; this.key = m.key; this.tracks = 1; this.track = this.frames = this.dirty = 0;
    this.pictures = -1; this.rumble = 0; this.rewinding = false; this.playing = true;
    this.port.postMessage({ game: { name: m.name, title: this.str(w.s8_info(0)), note: m.sav && !used ? "This isn't a save of this game." : this.str(w.s8_info(1)) } });
    if (m.imported && used) this.port.postMessage({ sav: this.take(w.s8_battery(), w.s8_save(Date.now() / 1000)), key: this.key });
    this.report();
  }

  gameCommand(m) {
    const w = this.wasm;
    if (m.keys !== undefined) w.s8_keys(m.keys);
    else if (m.fast !== undefined) w.s8_fast(m.fast ? 1 : 0);
    else if (m.rewind !== undefined) { this.rewinding = m.rewind; w.s8_rewind(m.rewind ? 1 : 0); }
    else if (m.mute !== undefined) this.muted = m.mute;
    else if (m.colors) w.s8_colors();
    else if (m.restart) { w.s8_restart(); this.playing = true; this.report(); }
    else if (m.saveState) {
      w.s8_save_state();
      this.port.postMessage({ saved: this.take(w.s8_state(), w.s8_state_size()), key: this.key });
    } else if (m.loadState) {
      const n = m.loadState.length, fits = n === w.s8_state_size();
      if (fits) this.put(w.s8_state(), m.loadState);
      const ok = fits && w.s8_load_state(n) === 0;
      this.port.postMessage({ note: ok ? "State loaded." : "This state is of another game or version of s8." });
      if (ok) { this.playing = true; this.report(); }
    }
  }

  flush() {                                 // hand over what the game saved
    this.dirty = 0;
    if (this.kind !== GAME || !this.wasm.s8_dirty()) return;
    const n = this.wasm.s8_save(Date.now() / 1000);
    this.port.postMessage({ sav: this.take(this.wasm.s8_battery(), n), key: this.key });
  }

  gameRan(n) {                              // after a piece of a game
    const w = this.wasm, count = w.s8_pictures();
    if (count !== this.pictures) {
      this.pictures = count;
      const rumble = w.s8_rumble();
      if (rumble !== this.rumble) { this.rumble = rumble; this.port.postMessage({ rumble: !!rumble }); }
      const b = this.spare.pop() || new ArrayBuffer(PICTURE);
      new Uint8Array(b).set(new Uint8Array(w.memory.buffer, w.s8_picture(), PICTURE));
      this.port.postMessage({ picture: b }, [b]);
    }
    if (this.dirty || w.s8_dirty()) this.dirty += n;
    if (this.dirty > sampleRate) this.flush();              // a second later: games write for a while
  }

  open(bytes, name, rip) {
    this.flush();
    const w = this.wasm;
    const p = w.s8_input(bytes.length + (rip ? rip.length : 0));     // call first: memory may grow, which detaches .buffer
    if (!p) throw new Error(name + ": the file is too big");
    new Uint8Array(w.memory.buffer, p, bytes.length).set(bytes);
    if (rip) new Uint8Array(w.memory.buffer, p + bytes.length, rip.length).set(rip);
    const n = rip ? w.s8_open_rom(bytes.length, sampleRate) : w.s8_open(bytes.length, sampleRate);
    if (n < 0) throw new Error(name + ": " + this.str(w.s8_error()));
    this.kind = w.s8_kind(); this.tracks = n; this.frames = 0; this.fadeAt = LENGTH;
    this.track = w.s8_current();            // a .gbs names its first track
    this.playing = true;
    const names = rip ? Array.from({ length: n }, (_, i) => this.str(w.s8_track_name(i))) : [];
    this.port.postMessage({ opened: { name, names, tracks: n, track: this.track, info: [0, 1, 2].map(i => this.str(w.s8_info(i))) } });
    this.report();
  }

  go(t) {
    if (t < 0 || t >= this.tracks) return;
    this.wasm.s8_track(t);
    this.track = t; this.frames = 0; this.fadeAt = LENGTH; this.playing = true;
    this.report();
  }

  report() {
    this.unsent = 0;
    this.port.postMessage({ state: { playing: this.playing, track: this.track, frames: this.frames } });
  }

  process(inputs, outputs) {
    if (!this.playing && !(this.kind === GAME && this.rewinding)) return true;     // outputs start out silent
    try { this.render(outputs[0][0], outputs[0][1]); }
    catch (err) { this.fail(err); }
    return true;
  }

  render(L, R) {
    const w = this.wasm, n = L.length, t = this.frames / sampleRate;
    const ptr = w.s8_render(n);
    const pcm = new Int16Array(w.memory.buffer, ptr, 2 * n);
    if (this.kind === 2 && t < this.fadeAt && w.s8_looped()) this.fadeAt = t;
    const vol = this.kind === GAME && this.muted ? 0 : (this.kind === 2 && t > this.fadeAt ? Math.max(0, 1 - (t - this.fadeAt) / FADE) : 1) / 32768;
    for (let i = 0; i < n; i++) { L[i] = pcm[2 * i] * vol; R[i] = pcm[2 * i + 1] * vol; }
    this.frames += n;
    this.unsent += n;
    if (this.kind === GAME) this.gameRan(n);
    if (this.kind === 2 && (t > this.fadeAt + FADE || (t > 1 && w.s8_quiet_ms() > QUIET * 1000)))
      this.go(this.track + 1 < this.tracks ? this.track + 1 : 0);
    else if (this.kind === 3 && w.s8_ended()) { this.playing = false; this.report(); }
    else if (this.unsent > sampleRate / 20) this.report();
  }
}
registerProcessor("s8-player", S8Player);
