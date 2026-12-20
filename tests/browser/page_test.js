// tests/browser/page_test.js - the browser player (web/) in a real Firefox:
// clicks the buttons a person would and checks that the page plays.
//
//   ./nob test && ./nob web && (cd tests/browser && npm ci) && node tests/browser/page_test.js
//
// Uses the installed Firefox (no browser download); FIREFOX=path overrides.
// Firefox only runs audio with an output device: on a machine without one,
// start PulseAudio, which then makes a null sink.
"use strict";
const fs = require("fs"), http = require("http"), os = require("os"), path = require("path");
const puppeteer = require("puppeteer-core");
const WEB = path.join(__dirname, "../../web");
const FIREFOX = process.env.FIREFOX || ["/usr/bin/firefox", "/Applications/Firefox.app/Contents/MacOS/firefox"].find(fs.existsSync);
const TYPES = { ".html": "text/html", ".js": "text/javascript", ".wasm": "application/wasm" };

let failed = 0;
function report(what) {                                 // on the run's page, readable without the log
  if (process.env.GITHUB_ACTIONS) console.log("::error title=page_test.js::" + what.replace(/%/g, "%25").replace(/\n/g, "%0A"));
}
function check(ok, what) {
  console.log((ok ? "ok    " : "FAIL  ") + what);
  if (!ok) { failed++; report(what); }
}

// a .gbs with three tracks: a tone, silence (the player skips it after 3 s), a tone
function tinyGbs() {
  const b = Buffer.alloc(0x70 + 64);
  b.write("GBS\x01", 0, "latin1");
  b[4] = 3; b[5] = 1;                                   // tracks, first (from 1)
  [0x400, 0x400, 0x43f, 0xfffe].forEach((v, i) => b.writeUInt16LE(v, 6 + 2 * i));   // load init play sp
  b.write("Tiny test", 0x10); b.write("s8", 0x30);
  Buffer.from([
    0x47, 0xaf, 0xe0, 0x26,                             // ld b,a; NR52 = 0 (all off)
    0x78, 0xfe, 0x01, 0xc8,                             // track 2: return, silent
    0x3e, 0x80, 0xe0, 0x26, 0x3e, 0x77, 0xe0, 0x24, 0x3e, 0xff, 0xe0, 0x25,   // power, volume, panning
    0x3e, 0xf0, 0xe0, 0x12, 0x3e, 0x00, 0xe0, 0x13, 0x3e, 0x87, 0xe0, 0x14,   // pulse 1: about 512 Hz
    0xc9 ]).copy(b, 0x70);
  b[0x70 + 0x3f] = 0xc9;                                // play: ret
  return b;
}

// a game: a tone, and a screen that's white; black while A is held; gray once
// Start was pressed, which it keeps in its battery RAM
function tinyGame() {
  const b = Buffer.alloc(0x8000), code = [
    0x3e, 0x0a, 0xea, 0x00, 0x00,                       // RAM on
    0x3e, 0x80, 0xe0, 0x26, 0x3e, 0x77, 0xe0, 0x24, 0x3e, 0xff, 0xe0, 0x25,
    0x3e, 0xf0, 0xe0, 0x12, 0x3e, 0x00, 0xe0, 0x13, 0x3e, 0x87, 0xe0, 0x14 ];
  const loop = code.length;
  code.push(
    0x3e, 0x10, 0xe0, 0x00, 0xf0, 0x00, 0xf0, 0x00, 0x47,           // B = A, B, Select, Start
    0xfa, 0x00, 0xa0, 0xfe, 0x42, 0x3e, 0x00, 0x20, 0x02, 0x3e, 0x55, 0x4f,
    0xcb, 0x40, 0x20, 0x02, 0x0e, 0xff, 0x79, 0xe0, 0x47,           // BGP
    0xcb, 0x58, 0x20, 0x05, 0x3e, 0x42, 0xea, 0x00, 0xa0);
  code.push(0x18, 256 + loop - (code.length + 2));
  Buffer.from([0, 0xc3, 0x50, 0x01]).copy(b, 0x100);
  b.write("TINY GAME", 0x134);
  b[0x147] = 3; b[0x149] = 2;
  Buffer.from(code).copy(b, 0x150);
  return b;
}

async function main() {
  if (!FIREFOX) throw new Error("Firefox not found: set FIREFOX=path");
  const missing = [];
  const server = http.createServer((req, res) => {
    const name = path.basename(new URL(req.url, "http://x").pathname);
    const file = path.join(WEB, name || "index.html");
    if (name === "favicon.ico") { res.writeHead(204).end(); return; }
    if (name === "web.gbs") { res.writeHead(200).end(tinyGbs()); return; }
    if (!fs.existsSync(file)) { missing.push(req.url); res.writeHead(404).end(); return; }
    res.writeHead(200, { "Content-Type": TYPES[path.extname(file)] || "application/octet-stream" });
    fs.createReadStream(file).pipe(res);
  });
  await new Promise(r => server.listen(0, "127.0.0.1", r));
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "s8page-"));
  const browser = await puppeteer.launch({ browser: "firefox", executablePath: FIREFOX, headless: true });
  try {
    console.log(await browser.version());
    const page = await browser.newPage(), errors = [];
    page.on("pageerror", e => errors.push(String(e)));
    page.on("console", m => { if (m.type() === "error") errors.push(m.text()); });
    await page.goto(`http://127.0.0.1:${server.address().port}/`);

    const now = () => page.evaluate(() => {
      const d = new Float32Array(2048);
      let peak = 0;
      if (analyser) { analyser.getFloatTimeDomainData(d); for (const v of d) peak = Math.max(peak, Math.abs(v)); }
      return { peak, frames: state.frames, track: state.track, playing: state.playing, rate: ctx && ctx.sampleRate,
               title: $("title").textContent, sub: $("sub").textContent, err: $("err").textContent,
               play: $("play").textContent, select: $("tracks").value, next: $("next").disabled,
               note: $("note").textContent, share: $("share").checkVisibility(),
               shown: $("now").style.display === "block" };
    });
    const until = async (what, test, ms = 15000) => {      // poll: no guessed delays
      const end = Date.now() + ms;
      let s;
      do { s = await now(); if (test(s)) { check(true, what); return s; } await new Promise(r => setTimeout(r, 50)); } while (Date.now() < end);
      check(false, what + " - last seen " + JSON.stringify(s));
      return s;
    };
    const choose = async (name, bytes) => {
      const p = path.join(tmp, name);
      fs.writeFileSync(p, bytes);
      await (await page.$("#file")).uploadFile(p);
    };

    await page.click("#example");
    let s = await until("the example song plays for a second", s => s.playing && s.frames > s.rate);
    if (!s.frames) throw new Error("the audio clock never started. No sound device? PulseAudio's null sink is enough: pulseaudio --start");
    await until("and is not silent", s => s.peak > 0.02);
    check(s.shown && s.title === "first_song.s8" && s.next && !s.err, "title shown, one track, no error");

    await page.click("#play");
    s = await until("Pause stops it", s => !s.playing && s.play === "Play");
    await until("and it goes quiet", s => s.peak < 0.001);
    check((await now()).frames === s.frames, "and the time stands still");
    await page.click("#play");
    await until("Play goes on from there", t => t.playing && t.frames > s.frames);

    await choose("tiny.gbs", tinyGbs());
    s = await until("a .gbs file opens", s => s.title === "Tiny test" && s.playing);
    check(s.sub === "s8" && s.track === 0 && !s.next, "its author and tracks are shown");
    await until("and is not silent", s => s.peak > 0.02);
    await page.click("#next");
    await until("> goes to track 2", s => s.track === 1 && s.select === "1");
    await until("a silent track is skipped", s => s.track === 2 && s.select === "2" && s.peak > 0.02);
    await page.click("#prev");
    await until("< goes back", s => s.track === 1 && s.select === "1");
    await page.select("#tracks", "0");
    await until("the track list works", s => s.track === 0 && s.peak > 0.02);

    await until("a tune that loops ends and goes on to the next", s => s.track === 1, 30000);

    // a game's ROM (made up, by the native tests)
    const game = path.join(tmp, "game.gb");
    require("child_process").execFileSync(path.join(__dirname, "../run_tests"), ["--write-rom", game]);
    await choose("game.gb", fs.readFileSync(game));
    await page.waitForSelector("#music", { visible: true });
    await page.click("#music");
    check(await page.waitForSelector("#busy", { visible: true }).then(() => true, () => false), "a ROM: the page says it's searching");
    await until("its music is found and plays", s => s.title === "TEST GAME" && s.playing && s.peak > 0.02, 120000);
    check(await page.evaluate(() => $("tracks").length === 4 && $("tracks").options[3].text === "4: Song $04" && $("busy").hidden), "four songs, with the game's numbers");
    await page.select("#tracks", "3");
    await until("the last one plays", s => s.track === 3 && s.frames > 0 && s.peak > 0.02);
    await choose("tiny.gbs", tinyGbs());
    await until("something else plays", s => s.title === "Tiny test" && s.playing);
    const began = Date.now();
    await choose("again.gb", fs.readFileSync(game));
    await page.waitForSelector("#music", { visible: true });
    await page.click("#music");
    await until("the same ROM again needs no search", s => s.title === "TEST GAME" && s.playing && s.peak > 0.02, 5000);
    console.log("      " + (Date.now() - began) + " ms");
    check(await page.evaluate(() => $("tracks").length === 4 && $("busy").hidden), "and has its four songs");
    const changed = fs.readFileSync(game);
    changed[0x7000] = 1;                                  // another game, as far as the page knows
    await choose("slow.gb", changed);
    await page.waitForSelector("#music", { visible: true });
    await page.click("#music");
    await page.waitForSelector("#busy", { visible: true });
    await choose("tiny.gbs", tinyGbs());
    await until("another file stops a search", s => s.title === "Tiny test" && s.playing);
    check(await page.evaluate(() => $("busy").hidden && ripper === null), "which is gone");
    await choose("junk.gb", Buffer.alloc(40000));
    await page.waitForSelector("#music", { visible: true });
    await page.click("#music");
    await until("a ROM without music is an error message", s => /no music found/.test(s.err), 120000);

    // playing a game
    const screen = async (what, test, ms = 10000) => {     // the middle of the picture: 255 white, 173 gray, 0 black
      const end = Date.now() + ms;
      let v;
      do {
        v = await page.evaluate(() => ({ c: lcd.getImageData(80, 72, 1, 1).data[0], shown: $("game").checkVisibility(), note: $("gamenote").textContent,
                                         title: $("gametitle").textContent, playing: state.playing, err: $("err").textContent }));
        if (test(v)) { check(true, what); return v; }
        await new Promise(r => setTimeout(r, 30));
      } while (Date.now() < end);
      check(false, what + " - last seen " + JSON.stringify(v));
      return v;
    };
    const white = v => v.c === 255, gray = v => v.c === 173, black = v => v.c === 0;
    const fakePad = p => page.evaluate(p => { navigator.getGamepads = () => p ? [{ connected: true, id: "pad " + p.mapping, index: 0, mapping: p.mapping, axes: p.axes || [0, 0],
      buttons: Array.from({ length: 17 }, (_, i) => ({ pressed: p.on.includes(i), value: p.on.includes(i) ? 1 : 0 })) }] : []; }, p);
    await choose("tiny.gb", tinyGame());
    await screen("a game starts", v => v.shown && v.title === "TINY GAME" && v.playing && white(v));
    await until("with sound", s => s.peak > 0.02 && !s.shown);
    await page.keyboard.down("f");
    await new Promise(r => setTimeout(r, 500));            // what was played before is over
    await until("fast, too", s => s.peak > 0.02);
    await page.keyboard.up("f");
    await page.keyboard.down("x");
    await screen("X is A", black);
    await page.keyboard.up("x");
    await screen("and is released", white);
    await page.keyboard.press("x");
    await fakePad({ mapping: "standard", on: [0] });
    await screen("a controller works", black);
    await fakePad({ mapping: "", on: [1] });
    await new Promise(r => setTimeout(r, 200));
    await screen("and one that the browser doesn't know", black);
    await fakePad(null);
    await screen("released", white);
    await page.keyboard.press("s");
    await screen("S saves the state", v => v.note === "State saved.");
    await page.keyboard.press("Enter");
    await screen("Start", gray);
    await new Promise(r => setTimeout(r, 500));
    await page.keyboard.down("r");
    await screen("R rewinds to before it", white);
    await page.keyboard.up("r");
    await page.keyboard.press("Enter");
    await screen("Start again", gray);
    await page.keyboard.press("l");
    await screen("L loads the state", v => white(v) && v.note === "State loaded.");
    await page.keyboard.press("p");
    await screen("P pauses", v => !v.playing);
    await fakePad({ mapping: "standard", on: [9] });
    await screen("Start on a controller goes on", v => v.playing);
    await fakePad(null);
    await screen("and is Start in the game", gray);
    await page.keyboard.press("l");
    await screen("back to the state", white);
    await page.keyboard.press("m");
    await until("M mutes", s => s.peak < 0.001);
    await page.keyboard.press("m");
    await until("and unmutes", s => s.peak > 0.02);
    await page.evaluate(() => { window.saved = ""; HTMLAnchorElement.prototype.click = function () { window.saved = this.download; }; });
    await page.keyboard.press("F12");
    await new Promise(r => setTimeout(r, 500));
    check(await page.evaluate(() => /^tiny-\d{8}-\d{6}\.png$/.test(window.saved)), "F12 saves a picture");
    await page.keyboard.down("x");
    await screen("A", black);
    await page.keyboard.up("x");
    await page.evaluate(() => { window.told = []; const post = node.port.postMessage.bind(node.port); node.port.postMessage = (m, t) => { told.push(Object.keys(m)[0]); post(m, t); }; });
    await page.keyboard.down("Control"); await page.keyboard.press("r"); await page.keyboard.up("Control");
    check(await page.evaluate(() => window.told && told.includes("restart") && !told.includes("rewind")), "Ctrl+R restarts the game, not the page");
    await page.keyboard.press("F11");
    await page.waitForFunction(() => document.fullscreenElement && document.fullscreenElement.id === "game", { timeout: 10000 });
    check(true, "F11: full screen");
    await page.keyboard.press("F11");
    await page.waitForFunction(() => !document.fullscreenElement, { timeout: 10000 });
    check(true, "and back");
    // F2: A is button 5, B 4, no Select, Start 7, then a d-pad that is one axis
    const hat = v => [0, 0, v], REST = 9 / 7;
    await fakePad({ mapping: "", on: [], axes: hat(REST) });
    await page.keyboard.press("F2");
    await screen("F2 sets a controller up", v => /press A /.test(v.note) && !v.playing);
    await fakePad({ mapping: "", on: [5], axes: hat(REST) });
    await screen("B is next", v => /press B /.test(v.note));
    await fakePad({ mapping: "", on: [4], axes: hat(REST) });
    await screen("then Select", v => /press SELECT /.test(v.note));
    await page.keyboard.press(" ");
    await screen("which can be skipped", v => /press START /.test(v.note));
    await fakePad({ mapping: "", on: [7], axes: hat(REST) });
    await screen("then UP", v => /press UP /.test(v.note));
    for (const [next, v] of [["DOWN", -1], ["LEFT", 1 / 7], ["RIGHT", 5 / 7], ["", -3 / 7]]) {
      await fakePad({ mapping: "", on: [], axes: hat(v) });
      await screen(next ? "then " + next : "it's set up", s => next ? s.note.includes("press " + next + " ") : /set up/.test(s.note) && s.playing);
    }
    check(await page.evaluate(() => gamepads().keys === 1), "right");
    await fakePad({ mapping: "", on: [], axes: hat(-5 / 7) });
    check(await page.evaluate(() => gamepads().keys === 5), "up and right");
    await fakePad({ mapping: "", on: [5], axes: hat(REST) });
    await screen("A as set up", black);
    await fakePad({ mapping: "", on: [1], axes: hat(REST) });
    await screen("the guess is gone", white);
    await fakePad(null);
    await page.keyboard.press("p");
    await screen("paused again", v => !v.playing);
    await page.click("#gplay");
    await screen("the button goes on", v => v.playing);
    await page.keyboard.press("Enter");                    // the screen has the keys, not the button
    await screen("and Start works after that click", v => gray(v) && v.playing);
    await choose("tiny.gbs", tinyGbs());                   // at once: what it saved must not be lost
    await until("something else", s => s.title === "Tiny test" && s.playing && s.shown);
    check(await page.evaluate(() => $("game").hidden), "the game is gone");
    await choose("renamed.gb", tinyGame());
    await screen("the game has its save", v => v.shown && gray(v));
    await choose("other.sav", Buffer.alloc(0x2000));
    await screen("a .sav file replaces it", white);
    await page.reload();
    await choose("tiny.gb", tinyGame());
    await screen("which is kept, too", v => v.shown && v.playing && white(v));
    await page.click("#loadstate");
    await screen("and so is the state", v => v.note === "State loaded.");
    const el = await page.$("#touch span[data-key='16']");
    await page.evaluate(() => { $("touch").style.display = "flex"; });
    const box = await el.boundingBox();
    await page.mouse.move(box.x + 20, box.y + 20); await page.mouse.down();
    await screen("the touch buttons", black);
    await page.mouse.up();
    await screen("released", white);
    if (process.env.SHOT) await page.screenshot({ path: process.env.SHOT, fullPage: true });
    // which machine: the screen is white on a Game Boy, gray on a Color, black on a GBA
    const other = (type, code) => { const b = tinyGame(); b.fill(0, 0x134, 0x143); b.write("OTHER GAME", 0x134); b.fill(0, 0x150, 0x200); b[0x147] = type; Buffer.from(code).copy(b, 0x150); return b; };
    await choose("machine.gb", other(0, [0x48, 0xcb, 0x21, 0xcb, 0x37, 0xe6, 0x01, 0xb1, 0xe0, 0x47, 0x18, 0xfe]));
    await screen("a Game Boy game runs on a Game Boy", v => v.title === "OTHER GAME" && v.shown && v.playing && white(v));
    await page.select("#machine", "1");
    await screen("or on a Color", v => gray(v) && v.playing);
    await page.select("#machine", "2");
    await screen("or on a Game Boy Advance", v => black(v) && v.playing);
    await page.select("#machine", "0");
    await screen("and back", v => white(v) && v.playing);
    // a cartridge with a motor
    await page.evaluate(() => {
      window.shakes = 0; window.stops = 0;
      const pad = { connected: true, id: "rumble", index: 0, mapping: "standard", axes: [0, 0], buttons: [],
        vibrationActuator: { playEffect: async () => { shakes++; }, reset: async () => { stops++; } } };
      navigator.getGamepads = () => [pad];
    });
    await choose("rumble.gb", other(0x1c, [0x3e, 0x08, 0xea, 0x00, 0x40, 0x18, 0xfe]));
    await page.waitForFunction(() => shakes > 3 && !stops, { timeout: 10000 });
    check(true, "the controller rumbles");
    await page.evaluate(() => { window.dispatchEvent(new Event("gamepaddisconnected")); });
    await screen("unplugged: the game pauses", v => !v.playing && /unplugged/.test(v.note));
    await page.waitForFunction(() => stops === 1, { timeout: 10000 });
    check(true, "and the rumble stops");
    await page.evaluate(() => { navigator.getGamepads = () => []; });
    await choose("bad.gb", Buffer.alloc(100));
    await screen("a broken ROM is an error message", v => /not a Game Boy ROM/.test(v.err) && !v.shown);
    await choose("lost.sav", Buffer.alloc(0x2000));
    await screen("a .sav without its game, too", v => /open its game first/.test(v.err));

    const dropOn = (where, files) => page.evaluate((where, files) => {
      const d = new DataTransfer();
      for (const [name, text] of files) d.items.add(new File([text], name));
      const e = new DragEvent("drop", { bubbles: true, cancelable: true, dataTransfer: d });
      document.querySelector(where).dispatchEvent(e);
      return e.defaultPrevented;
    }, where, files);
    const example = fs.readFileSync(path.join(WEB, "first_song.s8"), "latin1");
    check(await dropOn("footer", [["dropped.s8", example]]), "a file dropped outside the box isn't left to the browser");
    await until("it plays", s => s.title === "dropped.s8" && s.frames > 0);
    await dropOn("body", []);
    await until("a drop without a file says so", s => /Choose a file/.test(s.err));

    await choose("broken.s8", Buffer.from("this is not a song\n"));
    await until("a broken file is an error message", s => s.err.startsWith("broken.s8: ") && !s.playing && !s.shown);
    await page.click("#example");
    await until("and the player still works after it", s => s.playing && s.shown && !s.err && s.frames > 0 && s.peak > 0.02);

    // links
    const root = `http://127.0.0.1:${server.address().port}/`;
    const address = () => page.evaluate(() => location.href);
    const visit = async url => { await page.goto("about:blank"); await page.goto(url); };
    const copy = async what => {
      await page.click("#share");
      await until(what, s => /^(Link copied|The link is in)/.test(s.note));
      return address();
    };
    const offered = () => page.evaluate(() => !$("playlink").checkVisibility() ? "" : $("playlink").textContent);

    check(await copy("Copy link works on the example") === root + "?song=first_song.s8", "and links to its file");

    const mine = fs.readFileSync(path.join(WEB, "first_song.s8"), "latin1").replace("tempo 128", "tempo 131");
    await choose("my söng & co.s8", Buffer.from(mine, "latin1"));
    await until("my own song plays", s => s.title === "my söng & co.s8" && s.frames > 0);
    check(await address() === root, "the old link is gone from the address");
    const link = await copy("Copy link works on my own song");
    console.log("      " + mine.length + " bytes of song, " + link.length + " characters of link");
    check(link.startsWith(root + "#"), "the song is after the #, which no server sees");
    await visit(link);
    check(await offered() === "Play my söng & co.s8", "the link offers the song");
    await page.click("#playlink");
    await until("and plays it", s => s.title === "my söng & co.s8" && s.peak > 0.02);
    check(await page.evaluate(() => new TextDecoder("latin1").decode(source.bytes)) === mine, "every byte of it");
    check(await offered() === "", "the offer is gone");

    await visit(root + "?song=web.gbs&track=3");
    await page.click("#playlink");
    await until("a linked .gbs starts at its track", s => s.title === "Tiny test" && s.track === 2 && s.select === "2" && s.peak > 0.02);
    await page.click("#prev");
    await until("another track", s => s.track === 1);
    check(await copy("Copy link works on it") === root + "?song=web.gbs&track=2", "and links to the track playing");
    await choose("tiny.gbs", tinyGbs());
    await until("a .gbs from disk has no link", s => s.shown && !s.share);

    await visit(link.slice(0, -40));
    await page.click("#playlink");
    await until("a cut-off link is an error message", s => /damaged/.test(s.err));
    await visit(root + "?song=javascript:alert(1)");
    check(/no usable/.test((await now()).err) && await offered() === "", "only http(s) addresses are opened");
    const before = errors.length;
    await visit(root + "?song=http://127.0.0.1:1/x.s8");
    await page.click("#playlink");
    await until("an address that doesn't answer is an error message", s => /can't get/.test(s.err));
    errors.length = before;                                // Firefox logs the failed request itself

    check(!missing.length, "every file the page asks for exists " + missing);
    check(!errors.length, "no errors in the console " + errors.join("; "));
  } finally {
    await browser.close();
    server.close();
    fs.rmSync(tmp, { recursive: true, force: true });
  }
  console.log(failed ? failed + " checks FAILED" : "page ok");
  process.exit(failed ? 1 : 0);
}
main().catch(e => { console.error(e); report(String(e.stack || e)); process.exit(1); });
