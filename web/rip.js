// web/rip.js - finds the music in a game's ROM, in a worker of its own: it takes
// up to a minute or two, and neither the page nor the sound may wait for it.
// Gets {wasm, bytes}; answers {state} (for worklet.js, which runs the same
// s8.wasm) or {error}.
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
    const at = w.s8_rip_state();
    if (!at) throw new Error("out of memory");
    postMessage({ state: new Uint8Array(w.memory.buffer, at, w.s8_rip_state_size()).slice() });
  } catch (err) { postMessage({ error: String(err && err.message || err) }); }
};
