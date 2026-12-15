// web/rip.js - finds the music in a game's ROM, in a worker of its own: it takes
// up to a minute or two, and neither the page nor the sound may wait for it.
// Gets {wasm, bytes}; answers {text} (the bytes of a .songs file, as ./gbs keeps
// next to a ROM: worklet.js plays from it) or {error}.
"use strict";
onmessage = async e => {
  try {
    const { wasm, bytes } = e.data, w = (await WebAssembly.instantiate(wasm)).instance.exports;
    const p = w.s8_input(bytes.length);     // call first: memory may grow, which detaches .buffer
    if (!p) throw new Error("the file is too big");
    new Uint8Array(w.memory.buffer, p, bytes.length).set(bytes);
    const n = w.s8_rip(bytes.length);
    if (n < 0) throw new Error("not a Game Boy ROM");
    if (!n) throw new Error("no music found in this game. The search doesn't work for every game");
    const at = w.s8_rip_text();
    if (!at) throw new Error("out of memory");
    const m = new Uint8Array(w.memory.buffer);
    postMessage({ text: m.slice(at, m.indexOf(0, at)) });
  } catch (err) { postMessage({ error: String(err && err.message || err) }); }
};
