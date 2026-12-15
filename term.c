/* term.c - the editor's terminal: raw keyboard input and a double-buffered
 * character screen drawn with ANSI escapes. */
#define _DEFAULT_SOURCE
#include "term.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/select.h>
/* ======================================================================
 * keyboard
 * ==================================================================== */

static int input_ready(int ms) {
    fd_set fds;
    struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    return select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) > 0;
}
static int rd(void) { unsigned char c; return read(STDIN_FILENO, &c, 1) == 1 ? c : -1; }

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
static struct termios saved_tio;
static int term_raw;

void term_restore(void) {
    if (!term_raw) return;
    const char *s = "\x1b[0m\x1b[?25h\x1b[?1049l";
    if (write(STDOUT_FILENO, s, strlen(s)) < 0) { /* nothing to do */ }
    tcsetattr(STDIN_FILENO, TCSANOW, &saved_tio);
    term_raw = 0;
}
static void on_fatal(int sig) { term_restore(); signal(sig, SIG_DFL); raise(sig); }

void term_setup(void) {
    tcgetattr(STDIN_FILENO, &saved_tio);
    struct termios t = saved_tio;
    t.c_iflag &= (tcflag_t)~(IXON | ICRNL | INLCR | ISTRIP);
    t.c_lflag &= (tcflag_t)~(ICANON | ECHO | ISIG | IEXTEN);
    t.c_cc[VMIN] = 1; t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &t);
    term_raw = 1;
    atexit(term_restore);
    signal(SIGTERM, on_fatal); signal(SIGSEGV, on_fatal); signal(SIGABRT, on_fatal);
    signal(SIGHUP, on_fatal);
    const char *s = "\x1b[?1049h\x1b[?25l\x1b[2J";
    if (write(STDOUT_FILENO, s, strlen(s)) < 0) { /* ignore */ }
}

static const char *const ATTR_ESC[A_COUNT] = {
    "\x1b[0m", "\x1b[0;90m", "\x1b[0;7m", "\x1b[0;1m", "\x1b[0;1;32m",
    "\x1b[0;1;36m", "\x1b[0;33m", "\x1b[0;1;7;36m", "\x1b[0;36m", "\x1b[0;1;31m", "\x1b[0;30;46m" };

typedef struct { uint32_t ch; uint8_t attr; } Px;
static Px *scr, *prev;
int W, H;
static int prevW, prevH;

void screen_size(void) {
    struct winsize ws;
    int w = 80, h = 24;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col && ws.ws_row) { w = ws.ws_col; h = ws.ws_row; }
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
    if (out_len) {
        size_t off = 0;
        while (off < out_len) {
            ssize_t n = write(STDOUT_FILENO, out_buf + off, out_len - off);
            if (n <= 0) break;
            off += (size_t)n;
        }
        out_len = 0;
    }
}

/* ======================================================================
 * editor state
 * ==================================================================== */

void term_free(void) { free(scr); free(prev); free(out_buf); scr = prev = NULL; out_buf = NULL; }
