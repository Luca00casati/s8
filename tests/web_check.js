// tests/web_check.js - the browser build (web/s8.wasm) must sound exactly like
// the native library: prints the same hash as ./tests/run_tests --example-hash.
// Run from the repository root: node tests/web_check.js
"use strict";
const fs = require("fs");
const w = new WebAssembly.Instance(new WebAssembly.Module(fs.readFileSync("web/s8.wasm"))).exports;
if (WebAssembly.Module.imports(new WebAssembly.Module(fs.readFileSync("web/s8.wasm"))).length) {
  console.error("web/s8.wasm should need no imports"); process.exit(1);
}
const song = fs.readFileSync("examples/first_song.s8");
const at = w.s8_input(song.length);                 // may grow memory: read .buffer after
new Uint8Array(w.memory.buffer, at, song.length).set(song);
if (w.s8_open(song.length, 44100) !== 1) { console.error("could not open the example song"); process.exit(1); }
let h = 2166136261;
for (let done = 0; done < 2 * 44100; ) {
  // 128 frames at a time, like web/worklet.js
  const n = Math.min(128, 2 * 44100 - done);
  const ptr = w.s8_render(n);
  const q = new Uint8Array(w.memory.buffer, ptr, n * 4);
  for (let i = 0; i < q.length; i++) { h ^= q[i]; h = Math.imul(h, 16777619) >>> 0; }
  done += n;
}
console.log(h.toString(16).toUpperCase().padStart(8, "0"));
