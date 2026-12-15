/* term.c - the terminal: raw keyboard input and a double-buffered
 * character screen drawn with ANSI escapes. POSIX terminals, and the
 * Windows console in its VT mode (Windows 10 and later), which takes and
 * sends the same escape sequences. */
#define _DEFAULT_SOURCE
#include "term.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
#ifndef ENABLE_VIRTUAL_TERMINAL_INPUT
#define ENABLE_VIRTUAL_TERMINAL_INPUT 0x0200
#endif
#else
#include <signal.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#endif

/* ======================================================================
 * platform: raw mode, waiting for input, writing, size, sleeping
 * ==================================================================== */
static int term_mode;                     /* 0 off, 1 keys only, 2 full screen */
static void restore_mode(void);
static void term_write(const char *s, size_t n);

#ifdef _WIN32
static HANDLE hin, hout;
static DWORD in_mode0, out_mode0;
static UINT out_cp0;
static unsigned char pend[16];            /* bytes of a key not yet read */
static int npend, ipend;

static void handles(void) {
    if (!hin) { hin = GetStdHandle(STD_INPUT_HANDLE); hout = GetStdHandle(STD_OUTPUT_HANDLE); }
}
int term_is_tty(void) {
    DWORD m;
    handles();
    return GetConsoleMode(hin, &m) && GetConsoleMode(hout, &m);
}
static BOOL WINAPI on_ctrl(DWORD type) { (void)type; restore_mode(); return FALSE; }
static void raw_begin(int full) {
    handles();
    GetConsoleMode(hin, &in_mode0);
    GetConsoleMode(hout, &out_mode0);
    out_cp0 = GetConsoleOutputCP();
    /* full screen: every key, Ctrl-C included, is input; keys only: Ctrl-C quits */
    SetConsoleMode(hin, ENABLE_VIRTUAL_TERMINAL_INPUT | (full ? 0 : ENABLE_PROCESSED_INPUT));
    SetConsoleMode(hout, out_mode0 | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCtrlHandler(on_ctrl, TRUE);
}
static void raw_end(void) {
    SetConsoleMode(hin, in_mode0);
    SetConsoleMode(hout, out_mode0);
    SetConsoleOutputCP(out_cp0);
}
/* A key without a character (arrows, F-keys...) as the escape sequence a
   terminal sends, or NULL. Consoles in VT input mode send the sequences
   themselves; older ones, and wine, send these key events instead. */
static const char *vk_seq(const KEY_EVENT_RECORD *k, char *buf) {
    DWORD st = k->dwControlKeyState;
    int shift = (st & SHIFT_PRESSED) != 0, ctrl = (st & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
    const char *arrows = NULL;
    switch (k->wVirtualKeyCode) {
    case VK_UP: arrows = "A"; break;
    case VK_DOWN: arrows = "B"; break;
    case VK_RIGHT: arrows = "C"; break;
    case VK_LEFT: arrows = "D"; break;
    case VK_HOME: return "\x1b[H";
    case VK_END: return "\x1b[F";
    case VK_PRIOR: return "\x1b[5~";
    case VK_NEXT: return "\x1b[6~";
    case VK_DELETE: return "\x1b[3~";
    case VK_F1: return "\x1bOP"; case VK_F2: return "\x1bOQ";
    case VK_F3: return "\x1bOR"; case VK_F4: return "\x1bOS";
    case VK_F5: return "\x1b[15~"; case VK_F6: return "\x1b[17~"; case VK_F7: return "\x1b[18~";
    case VK_F8: return "\x1b[19~"; case VK_F9: return "\x1b[20~"; case VK_F10: return "\x1b[21~";
    case VK_SPACE: return ctrl ? "" : NULL;            /* Ctrl-Space: a NUL byte */
    default: return NULL;
    }
    if (shift) snprintf(buf, 16, "\x1b[1;2%s", arrows);
    else if (ctrl) snprintf(buf, 16, "\x1b[1;5%s", arrows);
    else snprintf(buf, 16, "\x1b[%s", arrows);
    return buf;
}
static int is_key(const INPUT_RECORD *r) {
    char buf[16];
    if (r->EventType != KEY_EVENT || !r->Event.KeyEvent.bKeyDown) return 0;
    return r->Event.KeyEvent.uChar.UnicodeChar || vk_seq(&r->Event.KeyEvent, buf);
}
/* a key waiting? other console events (focus, mouse, key up) are dropped */
static int key_waiting(void) {
    INPUT_RECORD r;
    DWORD n;
    while (PeekConsoleInputW(hin, &r, 1, &n) && n) {
        if (is_key(&r)) return 1;
        ReadConsoleInputW(hin, &r, 1, &n);
    }
    return 0;
}
static int input_ready(int ms) {
    if (ipend < npend) return 1;
    DWORD t0 = GetTickCount();
    for (;;) {
        if (key_waiting()) return 1;
        DWORD el = GetTickCount() - t0;
        if ((int)el >= ms) return 0;
        WaitForSingleObject(hin, (DWORD)ms - el);
    }
}
static int rd(void) {
    if (ipend < npend) return pend[ipend++];
    INPUT_RECORD r;
    DWORD n;
    for (;;) {
        if (!ReadConsoleInputW(hin, &r, 1, &n) || !n) return -1;
        if (!is_key(&r)) continue;
        const KEY_EVENT_RECORD *k = &r.Event.KeyEvent;
        unsigned c = k->uChar.UnicodeChar;
        if (!c) {
            char buf[16];
            const char *s = vk_seq(k, buf);
            if (!*s) return 0;                         /* Ctrl-Space */
            npend = ipend = 0;
            for (const char *p = s + 1; *p; p++) pend[npend++] = (unsigned char)*p;
            return (unsigned char)s[0];
        }
        if (c == 9 && (k->dwControlKeyState & SHIFT_PRESSED)) {    /* Shift-Tab */
            npend = ipend = 0;
            pend[npend++] = '['; pend[npend++] = 'Z';
            return 27;
        }
        if (c < 0x80) return (int)c;
        npend = ipend = 0;                /* as UTF-8, like a POSIX terminal sends */
        if (c < 0x800) { pend[npend++] = (unsigned char)(0x80 | (c & 63)); return 0xC0 | (int)(c >> 6); }
        pend[npend++] = (unsigned char)(0x80 | ((c >> 6) & 63));
        pend[npend++] = (unsigned char)(0x80 | (c & 63));
        return 0xE0 | (int)(c >> 12);
    }
}
static void term_write(const char *s, size_t n) {
    DWORD w;
    while (n && WriteFile(hout, s, (DWORD)n, &w, NULL) && w) { s += w; n -= w; }
}
static void window_size(int *w, int *h) {
    CONSOLE_SCREEN_BUFFER_INFO i;
    handles();
    if (GetConsoleScreenBufferInfo(hout, &i)) {
        *w = i.srWindow.Right - i.srWindow.Left + 1;
        *h = i.srWindow.Bottom - i.srWindow.Top + 1;
    }
}
void term_sleep_ms(int ms) { Sleep((DWORD)ms); }

#else
static struct termios saved_tio;

int term_is_tty(void) { return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO); }
static void on_fatal(int sig) { restore_mode(); signal(sig, SIG_DFL); raise(sig); }
static void raw_begin(int full) {
    tcgetattr(STDIN_FILENO, &saved_tio);
    struct termios t = saved_tio;
    if (full) {                           /* every key, Ctrl-C included, is input */
        t.c_iflag &= (tcflag_t)~(IXON | ICRNL | INLCR | ISTRIP);
        t.c_lflag &= (tcflag_t)~(ICANON | ECHO | ISIG | IEXTEN);
    } else {
        t.c_lflag &= (tcflag_t)~(ICANON | ECHO);      /* keep ISIG: Ctrl-C quits */
    }
    t.c_cc[VMIN] = 1; t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &t);
    signal(SIGINT, on_fatal); signal(SIGTERM, on_fatal); signal(SIGHUP, on_fatal);
    signal(SIGSEGV, on_fatal); signal(SIGABRT, on_fatal);
}
static void raw_end(void) { tcsetattr(STDIN_FILENO, TCSANOW, &saved_tio); }
static int input_ready(int ms) {
    fd_set fds;
    struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    return select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) > 0;
}
static int rd(void) { unsigned char c; return read(STDIN_FILENO, &c, 1) == 1 ? c : -1; }
static void term_write(const char *s, size_t n) {
    while (n) {
        ssize_t w = write(STDOUT_FILENO, s, n);
        if (w <= 0) break;
        s += w; n -= (size_t)w;
    }
}
static void window_size(int *w, int *h) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col && ws.ws_row) { *w = ws.ws_col; *h = ws.ws_row; }
}
void term_sleep_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}
#endif

static void restore_mode(void) {
    if (!term_mode) return;
    const char *s = term_mode == 2 ? "\x1b[0m\x1b[?25h\x1b[?1049l" : "\x1b[?25h\n";
    fflush(stdout);
    term_write(s, strlen(s));
    raw_end();
    term_mode = 0;
}
void term_restore(void) { restore_mode(); }

void term_setup(void) {
    raw_begin(1);
    term_mode = 2;
    atexit(term_restore);
    const char *s = "\x1b[?1049h\x1b[?25l\x1b[2J";
    term_write(s, strlen(s));
}

void term_keys_raw(void) {
    raw_begin(0);
    term_mode = 1;
    atexit(term_restore);
}

int term_byte(int timeout_ms) { return input_ready(timeout_ms) ? rd() : -1; }
/* ======================================================================
 * keyboard
 * ==================================================================== */

static int arrow(char f, int mod) {
    int base = f == 'A' ? 0 : f == 'B' ? 1 : f == 'D' ? 2 : 3;   /* up down left right */
    if (mod == 2) return K_S_UP + base;
    if (mod == 5 || mod == 6) return K_C_UP + base;
    return K_UP + base;
}

int read_key(int timeout_ms) {
    if (!input_ready(timeout_ms)) return K_NONE;
    int c = rd();
    if (c == 127) return K_BKSP;
    if (c != 27) return c;
    if (!input_ready(40)) return K_ESC;
    int c2 = rd();
    if (c2 == 'O') {                                   /* SS3: F1-F4, some arrows */
        int c3 = input_ready(25) ? rd() : -1;
        switch (c3) {
        case 'P': return K_F1; case 'Q': return K_F2; case 'R': return K_F3; case 'S': return K_F4;
        case 'H': return K_HOME; case 'F': return K_END;
        case 'A': case 'B': case 'C': case 'D': return arrow((char)c3, 1);
        }
        return K_NONE;
    }
    if (c2 != '[') return K_NONE;                      /* alt+key: ignored */
    char seq[16];
    int n = 0;
    while (n < 15 && input_ready(25)) {
        int ch = rd();
        seq[n++] = (char)ch;
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '~') break;
    }
    seq[n] = 0;
    if (!n) return K_ESC;
    char f = seq[n - 1];
    int p1 = atoi(seq), mod = 1;
    const char *semi = strchr(seq, ';');
    if (semi) mod = atoi(semi + 1);
    if (f >= 'A' && f <= 'D') return arrow(f, mod);
    if (f == 'H') return K_HOME;
    if (f == 'F') return K_END;
    if (f == 'Z') return K_BTAB;
    if (f == '~') {
        switch (p1) {
        case 1: case 7: return K_HOME;
        case 4: case 8: return K_END;
        case 3: return K_DEL;
        case 5: return K_PGUP;
        case 6: return K_PGDN;
        case 11: return K_F1; case 12: return K_F2; case 13: return K_F3; case 14: return K_F4;
        case 15: return K_F5; case 17: return K_F6; case 18: return K_F7; case 19: return K_F8;
        case 20: return K_F9; case 21: return K_F10;
        }
    }
    return K_NONE;
}

/* ======================================================================
 * terminal + screen buffer
 * ==================================================================== */
static const char *const ATTR_ESC[A_COUNT] = {
    "\x1b[0m", "\x1b[0;90m", "\x1b[0;7m", "\x1b[0;1m", "\x1b[0;1;32m",
    "\x1b[0;1;36m", "\x1b[0;33m", "\x1b[0;1;7;36m", "\x1b[0;36m", "\x1b[0;1;31m", "\x1b[0;30;46m" };

typedef struct { uint32_t ch; uint8_t attr; } Px;
static Px *scr, *prev;
int W, H;
static int prevW, prevH;

void screen_size(void) {
    int w = 80, h = 24;
    window_size(&w, &h);
    if (w > 300) w = 300;
    if (h > 120) h = 120;
    if (w != W || h != H || !scr) {
        W = w; H = h;
        free(scr);
        scr = calloc((size_t)W * H, sizeof *scr);
    }
    for (int i = 0; i < W * H; i++) { scr[i].ch = ' '; scr[i].attr = A_NORM; }
}

void put_ch(int x, int y, uint32_t ch, int attr) {
    if (x < 0 || y < 0 || x >= W || y >= H) return;
    scr[y * W + x].ch = ch;
    scr[y * W + x].attr = (uint8_t)attr;
}
void put(int x, int y, int attr, const char *s) {
    for (; *s; s++, x++) put_ch(x, y, (unsigned char)*s, attr);
}
void putf(int x, int y, int attr, const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    put(x, y, attr, buf);
}

static char *out_buf;
size_t out_len, out_cap;
void out(const char *s, size_t n) {
    if (out_len + n > out_cap) {
        out_cap = (out_len + n) * 2 + 4096;
        out_buf = realloc(out_buf, out_cap);
    }
    memcpy(out_buf + out_len, s, n);
    out_len += n;
}
static void out_s(const char *s) { out(s, strlen(s)); }

void flush_screen(void) {
    int full = !prev || prevW != W || prevH != H;
    if (full) {
        free(prev);
        prev = calloc((size_t)W * H, sizeof *prev);
        prevW = W; prevH = H;
        out_s("\x1b[0m\x1b[2J");
    }
    for (int y = 0; y < H; y++) {
        if (!full && !memcmp(&scr[y * W], &prev[y * W], (size_t)W * sizeof *scr)) continue;
        char pos[24];
        snprintf(pos, sizeof pos, "\x1b[%d;1H", y + 1);
        out_s(pos);
        int attr = -1;
        for (int x = 0; x < W; x++) {
            if (y == H - 1 && x == W - 1) break;          /* avoid scrolling */
            const Px *p = &scr[y * W + x];
            if (p->attr != attr) { attr = p->attr; out_s(ATTR_ESC[attr]); }
            char u[4];
            uint32_t c = p->ch;
            if (c < 0x80) { u[0] = (char)c; out(u, 1); }
            else if (c < 0x800) { u[0] = (char)(0xC0 | c >> 6); u[1] = (char)(0x80 | (c & 63)); out(u, 2); }
            else { u[0] = (char)(0xE0 | c >> 12); u[1] = (char)(0x80 | ((c >> 6) & 63)); u[2] = (char)(0x80 | (c & 63)); out(u, 3); }
        }
    }
    memcpy(prev, scr, (size_t)W * H * sizeof *scr);
    if (out_len) { term_write(out_buf, out_len); out_len = 0; }
}

void term_free(void) { free(scr); free(prev); free(out_buf); scr = prev = NULL; out_buf = NULL; }
