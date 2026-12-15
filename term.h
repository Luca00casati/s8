/* term.h - raw keyboard and a character screen (POSIX and Windows). */
#ifndef S8_TERM_H
#define S8_TERM_H
#include <stddef.h>
#include <stdint.h>

#undef CTRL
#define CTRL(c) ((c) & 0x1F)

enum {
    K_NONE = -1,
    K_UP = 1000, K_DOWN, K_LEFT, K_RIGHT,
    K_S_UP, K_S_DOWN, K_S_LEFT, K_S_RIGHT,          /* shift + arrow */
    K_C_UP, K_C_DOWN, K_C_LEFT, K_C_RIGHT,          /* ctrl + arrow  */
    K_PGUP, K_PGDN, K_HOME, K_END, K_DEL, K_BTAB, K_ESC,
    K_F1, K_F2, K_F3, K_F4, K_F5, K_F6, K_F7, K_F8, K_F9, K_F10,
    K_BKSP = 8, K_TAB = 9, K_ENTER = 13
};

enum { A_NORM, A_DIM, A_CUR, A_HEAD, A_PLAY, A_TITLE, A_MSG, A_TAB, A_BAR, A_WARN, A_SEL, A_COUNT };

int read_key(int timeout_ms);
void term_restore(void);
void term_setup(void);
void screen_size(void);
void put_ch(int x, int y, uint32_t ch, int attr);
void put(int x, int y, int attr, const char *s);
void putf(int x, int y, int attr, const char *fmt, ...);
void out(const char *s, size_t n);
void flush_screen(void);
extern int W, H;                 /* screen size, in characters */
void term_free(void);

int  term_is_tty(void);            /* stdin and stdout are a terminal */
void term_keys_raw(void);          /* keys without Enter or echo; Ctrl-C still
                                      quits; undone at exit */
int  term_byte(int timeout_ms);    /* next input byte, or -1 after the timeout */
void term_sleep_ms(int ms);
#endif
