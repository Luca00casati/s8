// web/worklet.js - the s8 player on the audio thread: it owns the emulator
// (s8.wasm) and renders 128 frames at a time, so a busy page cannot make
// the sound stutter. index.html sends it commands:
//   {open: Uint8Array, name}   {track: n}   {playing: bool}
// (with a game's ROM, open also has rip: what rip.js found in it)
// and it answers with {ready}, {opened}, {error} and, about 20 times a
// second, {state: {playing, track, frames}}.
"use strict";
// A .gbs track has no length: most loop forever. One ends when it has gone
// round its loop (or after LENGTH, whatever it does) with a fade, or after
// QUIET seconds of silence.
const LENGTH = 300, FADE = 8, QUIET = 3;

class S8Player extends AudioWorkletProcessor {
  constructor(options) {
    super();
    this.kind = this.tracks = this.track = this.frames = this.unsent = 0;
    this.playing = false;
    this.fadeAt = LENGTH;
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
    if (m.open) this.open(m.open, m.name, m.rip);
    else if (!this.kind) return;
    else if (m.track !== undefined) this.go(m.track);
    else if (m.playing !== undefined) { this.playing = m.playing; this.report(); }
  }

  str(ptr) {                                // a C string (no TextDecoder in worklets)
    const m = new Uint8Array(this.wasm.memory.buffer);
    let s = "";
    for (; m[ptr]; ptr++) s += String.fromCharCode(m[ptr]);
    return s;
  }

  open(bytes, name, rip) {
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
    if (!this.playing) return true;         // outputs start out silent
    try { this.render(outputs[0][0], outputs[0][1]); }
    catch (err) { this.fail(err); }
    return true;
  }

  render(L, R) {
    const w = this.wasm, n = L.length, t = this.frames / sampleRate;
    const ptr = w.s8_render(n);
    const pcm = new Int16Array(w.memory.buffer, ptr, 2 * n);
    if (this.kind === 2 && t < this.fadeAt && w.s8_looped()) this.fadeAt = t;
    const vol = (this.kind === 2 && t > this.fadeAt ? Math.max(0, 1 - (t - this.fadeAt) / FADE) : 1) / 32768;
    for (let i = 0; i < n; i++) { L[i] = pcm[2 * i] * vol; R[i] = pcm[2 * i + 1] * vol; }
    this.frames += n;
    this.unsent += n;
    if (this.kind === 2 && (t > this.fadeAt + FADE || (t > 1 && w.s8_quiet_ms() > QUIET * 1000)))
      this.go(this.track + 1 < this.tracks ? this.track + 1 : 0);
    else if (this.kind === 3 && w.s8_ended()) { this.playing = false; this.report(); }
    else if (this.unsent > sampleRate / 20) this.report();
  }
}
registerProcessor("s8-player", S8Player);
