#!/usr/bin/env python3
"""tests/editor_test.py - a scripted session with the real ./editor.

Runs it in a pseudo-terminal, types keys, and checks the screen it draws and
the files it writes. No guessed delays: every step waits for what it expects
on the screen. From the repository root, after ./nob (Linux, macOS):

    python3 tests/editor_test.py [-v]          (-v: show the screen each step)
"""
import codecs, fcntl, os, pty, re, select, shutil, struct, sys, tempfile, termios, time, traceback

EDITOR = os.path.abspath("editor")
VERBOSE = "-v" in sys.argv
UP, DOWN, RIGHT, LEFT = "\x1b[A", "\x1b[B", "\x1b[C", "\x1b[D"
S_UP, S_DOWN = "\x1b[1;2A", "\x1b[1;2B"
HOME, DEL, F5, F6, ESC, ENTER, TAB, BTAB = "\x1b[H", "\x1b[3~", "\x1b[15~", "\x1b[17~", "\x1b", "\r", "\t", "\x1b[Z"
SCREENS = "SONG CHAIN PHRASE INSTR TABLE GROOVE WAVE SYNTH KIT PROJECT".split()
checks = 0


def ctrl(c):
    return chr(ord(c) & 31)


class Editor:
    """./editor on a pty, and the little of a terminal that it uses."""

    def __init__(self, *args, cols=100, rows=30):
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            # silent: no PulseAudio, so miniaudio ends at its null device
            os.environ.update(TERM="xterm", PULSE_SERVER="unix:/nonexistent")
            os.execv(EDITOR, [EDITOR, *args])
        self.decode = codecs.getincrementaldecoder("utf-8")("replace").decode
        self.buf, self.raw, self.alive = "", "", True
        self.resize(cols, rows)

    def resize(self, cols, rows):
        self.cols, self.rows = cols, rows
        self.clear()
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

    def clear(self):
        self.cells = [[(" ", "0")] * self.cols for _ in range(self.rows)]
        self.x = self.y = 0
        self.attr = "0"

    def pump(self, seconds):
        if not select.select([self.fd], [], [], seconds)[0]:
            return
        try:
            data = os.read(self.fd, 65536)
        except OSError:                             # Linux: the program has exited
            data = b""
        if not data:
            self.alive = False
            return
        text = self.decode(data)
        self.raw = (self.raw + text)[-400:]
        self.buf += text
        while self.buf:
            if self.buf[0] == "\x1b":
                m = re.match(r"\x1b\[([?\d;]*)([A-Za-z])", self.buf)
                if not m:
                    if len(self.buf) > 32:
                        raise SystemExit("unknown escape sequence %r" % self.buf[:32])
                    return                          # the rest comes with the next read
                self.buf = self.buf[m.end():]
                arg, kind = m.groups()
                if kind == "m":
                    self.attr = arg
                elif kind == "H":
                    self.y, self.x = (int(v) - 1 for v in arg.split(";"))
                elif kind == "J":
                    self.clear()
                continue
            c, self.buf = self.buf[0], self.buf[1:]
            if 0 <= self.y < self.rows and 0 <= self.x < self.cols:
                self.cells[self.y][self.x] = (c, self.attr)
            self.x += 1

    def line(self, y):
        return "".join(c for c, _ in self.cells[y]).rstrip()

    def cursor(self):
        """the text under the editor's cursor (its reverse-video cells)"""
        return "".join(c for row in self.cells[:-1] for c, a in row if a == "0;7").strip()

    def screen(self):
        return "\n".join(self.line(y) for y in range(self.rows))

    def until(self, what, test, seconds=10):
        global checks
        checks += 1
        end = time.time() + seconds
        while not test():
            if time.time() > end or not self.alive:
                raise SystemExit("FAIL  %s%s\n%s\nlast output: %r" % (
                    what, "" if self.alive else " (the editor has exited)", self.screen(), self.raw))
            self.pump(0.05)
        print("ok    " + what)
        if VERBOSE:
            print(self.screen())

    def type(self, *keys):
        for k in keys:
            os.write(self.fd, k.encode())
            if k == ESC:                            # alone: not the start of a sequence
                end = time.time() + 0.15
                while time.time() < end:
                    self.pump(0.02)

    # what a step can expect
    def title(self, what, title):
        self.until(what, lambda: self.line(1).split("  ")[0].strip() == title)

    def row(self, what, r, text):                   # row r of a 16-row screen
        self.until(what, lambda: text in self.line(3 + r)[:40])

    def shows(self, what, text):
        self.until(what, lambda: text in self.screen())

    def message(self, what, text):
        self.until(what, lambda: text in self.line(self.rows - 1))

    def at(self, what, text):
        self.until(what, lambda: self.cursor() == text)

    def quits(self, what):
        self.until(what, lambda: not self.alive or self.pump(0.05))
        status = os.waitpid(self.pid, 0)[1]
        check("with status 0", os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0)
        check("and the terminal restored", self.raw.rstrip().endswith("\x1b[?25h\x1b[?1049l"), self.raw[-80:])
        os.close(self.fd)


def check(what, ok, seen=""):
    global checks
    checks += 1
    if not ok:
        raise SystemExit("FAIL  " + what + (" - got %r" % seen if seen else ""))
    print("ok    " + what)


def write_a_song():
    e = Editor("my.s8")
    e.title("a new song opens on SONG", "SONG")
    e.shows("its name is in the title bar", "my.s8")

    e.type(ENTER)
    e.title("Enter on an empty cell makes a chain", "CHAIN 00")
    e.type(ENTER)
    e.title("and then a phrase", "PHRASE 00")
    e.type("z", "c", "b")
    e.row("piano keys enter notes: C", 0, "C-4  00")
    e.row("E", 1, "E-4  00")
    e.row("G", 2, "G-4  00")
    e.type(UP, RIGHT, RIGHT, "v", "4", "7")
    e.row("a command and its parameter", 2, "V47")
    e.type(ctrl("Z"))
    e.row("undo", 2, "V04")
    e.type(ctrl("Y"))
    e.row("redo", 2, "V47")

    e.type(LEFT, LEFT, LEFT, HOME)
    e.at("the cursor is back on the first note", "C-4")
    e.type(ctrl("B"), DOWN, DOWN, S_UP)
    e.row("a selected block goes up an octave", 0, "C-5")
    e.row("all of it", 2, "G-5")
    e.type(ctrl("C"))
    e.message("copy the block", "copied 3x1 block")
    e.type(DOWN, ctrl("V"))
    e.row("paste it below", 3, "C-5")
    e.row("the whole block", 5, "G-5")
    e.type(DOWN, DEL)
    e.row("Del clears a note", 4, "---")

    e.type(UP, UP, RIGHT, ENTER)
    e.title("Enter on the instrument opens it", "INSTR 00")
    e.type("a", "3")
    e.at("hex digits set the envelope", "A3")
    e.type(ESC)
    e.title("Esc goes back", "PHRASE 00")

    for i in range(1, len(SCREENS) + 1):            # all the way round
        name = SCREENS[(2 + i) % len(SCREENS)]
        e.type(TAB)
        e.until("Tab: " + name, lambda: e.line(1).split()[0] == name)

    e.type(*[TAB] * 5)
    e.title("the SYNTH screen", "SYNTH 00")
    was = e.cursor()
    e.type("+")
    e.until("+ picks another shape", lambda: e.cursor() not in ("", was))
    e.type(TAB)
    e.title("the KIT screen", "KIT 00")
    e.type("b")
    e.message("b: built-in drums", "built-in drums")
    e.type(*[DOWN] * 8, "w")
    e.message("w asks for words", "say (")
    e.type(*"hello", ENTER)
    e.message("and speaks them into the slot", "said it into kit 0 slot 8")
    e.type(TAB)
    e.title("the PROJECT screen", "PROJECT")
    e.type(S_UP)
    e.at("Shift-Up: tempo +10", "138")

    e.type(" ")
    e.until("Space plays", lambda: "PLAY" in e.line(2))
    e.until("and the song moves on", lambda: re.search(r"PU1 00 00 00\.[1-9A-F]", e.line(4)))
    e.type(" ")
    e.until("Space stops", lambda: "STOP" in e.line(2))

    e.type(ctrl("S"))
    e.message("Ctrl-S saves", "saved my.s8")
    e.type("+")
    e.shows("an edit marks the file as changed", "my.s8*")
    e.type(ctrl("Q"))
    e.message("Ctrl-Q warns about it", "unsaved changes")
    e.type(ctrl("Q"))
    e.quits("a second Ctrl-Q quits")

    song = open("my.s8").read()
    for line in ("tempo 138", "instr 00 envelope=A3", "say 0 08 hello"):
        check("the file has: " + line, re.search("^" + re.escape(line), song, re.M))
    check("and the phrase", re.search(
        r"^phrase 00\n\s*C-5 00 ---\n\s*E-5 00 ---\n\s*G-5 00 V47\n\s*C-5 -- ---\n\s*--- -- ---\n\s*G-5 -- ---", song, re.M))


def open_it_again():
    before = open("my.s8", "rb").read()
    e = Editor("my.s8", cols=80, rows=24)
    e.title("the saved song opens, at 80x24", "SONG")
    e.until("with its chain", lambda: e.cursor() == "00")
    e.type(F5)
    e.message("F5: live mode", "live mode")
    e.type(" ")
    e.until("Space queues the row and it plays", lambda: "LIVE" in e.line(2))
    e.type(F6, F5)
    e.message("live mode off", "live mode off")

    for name, magic in (("out.wav", b"RIFF"), ("out.vgm", b"Vgm "), ("out.gb", None), ("out.gbs", b"GBS\x01")):
        e.type(ctrl("E"), ctrl("U"), *name, ENTER)
        e.message("export " + name, "exported " + name)
        data = open(name, "rb").read()
        check("which is one", data.startswith(magic) if magic else len(data) >= 32768 and len(data) % 16384 == 0)

    e.type(ctrl("O"), ctrl("U"), *"nothere.s8", ENTER)
    e.until("opening a missing file is an error", lambda: "0;1;31" in {a for _, a in e.cells[-1]})
    e.title("and the song is still there", "SONG")
    e.type("?")
    e.shows("? shows the keys", "any key closes")
    e.type(" ")
    e.title("any key closes them", "SONG")

    e.resize(60, 20)
    e.shows("a small terminal gets a message", "needs an 80x24 terminal")
    e.resize(120, 40)
    e.title("and it comes back when it grows", "SONG")

    e.type(ctrl("S"))
    e.message("save again", "saved my.s8")
    e.type(ctrl("Q"))
    e.quits("nothing unsaved: one Ctrl-Q quits")
    check("load and save keep the file identical", open("my.s8", "rb").read() == before)


def main():
    if not os.path.exists(EDITOR):
        raise SystemExit("no ./editor here: run ./nob first, from the repository root")
    tmp = tempfile.mkdtemp(prefix="s8edit-")
    os.chdir(tmp)
    try:
        write_a_song()
        open_it_again()
    finally:
        os.chdir("/")
        shutil.rmtree(tmp)
    print("editor ok: %d checks" % checks)


try:
    main()
except BaseException as err:
    if os.environ.get("GITHUB_ACTIONS"):            # on the run's page, readable without the log
        text = str(err) if isinstance(err, SystemExit) else traceback.format_exc()
        print("::error title=editor_test.py::" + text.replace("%", "%25").replace("\r", "").replace("\n", "%0A"))
    raise
