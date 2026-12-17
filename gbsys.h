/* gbsys.h - a whole Game Boy or Game Boy Color: CPU, memory, timer, APU, PPU.
 *
 * Runs cartridge ROMs (MBC1, 2, 3 with its clock, 5) and .gbs music files.
 * The picture is only drawn if you ask for it (GbSys.screen); without it,
 * video is just timing, which keeps music players fast.
 * Serial output is captured as text (blargg's test ROMs report there).
 *
 * The APU is kept in step with the CPU: it is advanced to the CPU's clock
 * before every sound register access.
 */
#ifndef GBSYS_H
#define GBSYS_H
#include <stddef.h>
#include <stdint.h>
#include "gbapu.h"
#include "gbcpu.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char title[33], author[33], copyright[33];
    int tracks, first_track;          /* first_track is 0-based */
    uint16_t load, init, play, sp;
    uint8_t tma, tac;
} GbsInfo;

#define GB_SCREEN_W 160
#define GB_SCREEN_H 144
#define GB_NO_WINDOW (-1000)

typedef struct { uint8_t x, attr, lo, hi; } GbObj;      /* an object's 8 pixels on this line */

typedef struct GbSys GbSys;
struct GbSys {
    GbCpu cpu;
    GbApu apu;
    uint8_t *rom;                     /* whole cartridge image (malloc'd) */
    size_t rom_size;
    uint32_t rom_id;                  /* its hash, once it was needed (gbstate.c) */
    int rom_bank, banks;
    int mbc;                          /* 0 none (or .gbs), 1, 2, 3, 5 */
    int bank_lo, bank_hi, ram_bank;   /* as written to the MBC's registers */
    int low_bank, mbc1_mode, ram_on, ram_always, ram_banks;    /* low_bank: at 0000-3FFF */
    uint8_t vram[0x4000], wram[0x8000], eram[0x20000], oam[0xA0], hram[0x7F];
    uint8_t keys;                     /* buttons held: GB_KEY_* (gb_sys_set_keys) */
    int ram_dirty;                    /* set by writes to cartridge RAM or clock */
    int rumble;                       /* the cartridge's motor is on */
    uint8_t rtc[5], rtc_latch[5];     /* MBC3 clock: S, M, H, day, day high + flags */
    uint64_t rtc_at;
    int stat_line;                    /* LCD interrupt line, for its rising edge */
    uint8_t io[0x80], ie;
    uint16_t div;                     /* internal 16-bit divider; DIV = div >> 8 */
    uint8_t tima, tma, tac;
    int tima_state;                   /* 1 just overflowed, 2 just reloaded */
    uint32_t lcd_clock;               /* position within the 70224-clock frame */
    uint32_t lcd_next;                /* ...where the next thing happens */
    int ly, mode;                     /* the line, and the STAT mode, */
    int old_mode;                     /* which the CPU sees a moment later */
    uint32_t mode_at;
    int lyc_hit;                      /* LY = LYC; stays as it was while the LCD is off */
    uint64_t real_clock;              /* time at normal speed (APU, video)     */
    /* Game Boy Color: KEY1 speed switching; double speed makes the CPU,
       timer and DIV twice as fast, while sound and video keep real time */
    int cgb_pref, cgb, double_speed, key1_armed;
    int gba;                          /* ...in a Game Boy Advance (gb_sys_set_cgb 2) */
    int color;                        /* ...and the game uses the colour hardware */
    uint8_t bg_pal[64], obj_pal[64];
    uint16_t hdma_from, hdma_to;
    int hdma_left, hdma_on;           /* blocks of 16 bytes */
    uint16_t dma_from;                /* object table DMA in progress */
    int dma_at, dma_wait, dma_again;
    int stall;                        /* clocks the CPU still waits for DMA */
    /* the picture: 160 x 144 pixels, 15-bit colour (red in the low bits).
       Point it at your own buffer; NULL: nothing is drawn. Complete after
       gb_sys_run_frame(). Kept across resets. */
    uint16_t *screen;
    uint16_t dmg_colors[3][4];        /* background, object palettes 0 and 1 */
    uint64_t video_frames;            /* pictures finished */
    GbObj obj[10];
    int n_obj, drawn, blank, win_seen, win_x, win_row;
    /* audio */
    int sample_rate;
    uint64_t frames_done;             /* APU frames rendered so far */
    int16_t *pcm;                     /* rendered, not yet returned (stereo) */
    int pcm_len, pcm_cap;
    /* serial port output */
    char serial[8192];
    int serial_len;
    /* .gbs */
    int is_gbs;
    GbsInfo gbs;
    uint8_t *seen;                    /* a bit per ROM byte read by this track */
    uint64_t new_at;                  /* real_clock of the last first-time read */
    /* no sound chip, for speed: its register writes go here instead */
    void (*sound_write)(void *user, uint16_t addr, uint8_t v);
    void *sound_user;
    /* music found in a plain ROM (gbrip.h): how to start and play it */
    struct GbRipped *ripped;
    void (*rip_start)(GbSys *s, int track);
    void (*rip_step)(GbSys *s);
};

enum { GB_KEY_RIGHT = 1, GB_KEY_LEFT = 2, GB_KEY_UP = 4, GB_KEY_DOWN = 8,
       GB_KEY_A = 16, GB_KEY_B = 32, GB_KEY_SELECT = 64, GB_KEY_START = 128 };

/* Load a cartridge ROM (MBC1, 2, 3, 5) and reset. Returns 0 or -1. */
int  gb_sys_load_rom(GbSys *s, const uint8_t *data, size_t size, int sample_rate);
/* Load a .gbs file and start its first track. Returns 0 or -1. */
int  gb_sys_load_gbs(GbSys *s, const uint8_t *data, size_t size, int sample_rate);
/* .gbs, or after gb_rip(): restart with another track (0-based). */
void gb_sys_start_track(GbSys *s, int track);
/* The same: has the track gone round its loop? True once it has read no new ROM
 * byte (no new song data) for as long as it took to see all of it, and for at
 * least 10 seconds: about twice through the music. */
int  gb_sys_looped(const GbSys *s);
/* Which machine: 1 Game Boy Color, -1 original Game Boy, 0 (the default) what
 * the game asks for, 2 a Game Boy Advance: a Game Boy Color that games can
 * tell is in a GBA (register B is 1 at the start), some of which then use
 * brighter colours for its darker screen (gb_sys_rgb with lcd 2). Kept across resets and track changes. Call it before
 * loading a ROM or right after: a game looks at its machine when it starts.
 * .gbs files that ask for double speed (TAC bit 7) always run as a CGB. */
void gb_sys_set_cgb(GbSys *s, int on);
/* Run until `frames` stereo frames are produced (out may be NULL). */
void gb_sys_run(GbSys *s, int16_t *out, int frames);
/* Run one video frame, to the end of the picture (or as long, if the LCD is
 * off). Returns the stereo frames of sound it made; at most max are copied. */
int  gb_sys_run_frame(GbSys *s, int16_t *out, int max);
/* A pixel of GbSys.screen as 0xRRGGBB: plain (lcd 0), or as a screen shows
 * it: the Game Boy Color's (1), less bright and with its colours mixed, or
 * the Game Boy Advance's (2), darker still. */
uint32_t gb_sys_rgb(uint16_t color, int lcd);
/* Press and release buttons: the set of GB_KEY_* held from now on. */
void gb_sys_set_keys(GbSys *s, int keys);
/* Start the game again, with the cartridge RAM and clock as they are. */
void gb_sys_restart(GbSys *s);
/* Can the cartridge's hardware be emulated? 0 for e.g. the camera. */
int  gb_sys_supported(const GbSys *s);
/* Battery saves, in the usual .sav layout (RAM, then the clock if there is
 * one; `now` is the time as seconds since 1970). gb_sys_save() returns the
 * size, 0 without a battery; out may be NULL. Up to GB_SAVE_MAX bytes. */
#define GB_SAVE_MAX (0x20000 + 48)
size_t gb_sys_save(GbSys *s, uint8_t *out, int64_t now);
void   gb_sys_load_save(GbSys *s, const uint8_t *data, size_t size, int64_t now);
void gb_sys_free(GbSys *s);

#ifdef __cplusplus
}
#endif
#endif
