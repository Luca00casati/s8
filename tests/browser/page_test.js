// tests/browser/page_test.js - the browser player (web/) in a real Firefox:
// clicks the buttons a person would and checks that the page plays.
//
//   ./nob web && (cd tests/browser && npm ci) && node tests/browser/page_test.js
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

async function main() {
  if (!FIREFOX) throw new Error("Firefox not found: set FIREFOX=path");
  const missing = [];
  const server = http.createServer((req, res) => {
    const file = path.join(WEB, path.basename(req.url) || "index.html");
    if (path.basename(req.url) === "favicon.ico") { res.writeHead(204).end(); return; }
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
               shown: $("now").style.display === "block" };
    });
    const until = async (what, test, ms = 15000) => {      // poll: no guessed delays
      const end = Date.now() + ms;
      let s;
      do { s = await now(); if (test(s)) { check(true, what); return s; } await new Promise(r => setTimeout(r, 50)); } while (Date.now() < end);
      check(false, what + " - last seen " + JSON.stringify(s));
      return s;
    };
    const file = await page.$("#file");
    const choose = async (name, bytes) => {
      const p = path.join(tmp, name);
      fs.writeFileSync(p, bytes);
      await file.uploadFile(p);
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

    await choose("broken.s8", Buffer.from("this is not a song\n"));
    await until("a broken file is an error message", s => s.err.startsWith("broken.s8: ") && !s.playing && !s.shown);
    await page.click("#example");
    await until("and the player still works after it", s => s.playing && s.shown && !s.err && s.frames > 0 && s.peak > 0.02);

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
