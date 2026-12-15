/* gbsys.h - a Game Boy without a screen: CPU + memory + timer + APU.
 *
 * Enough of the machine to run sound code: cartridge ROMs (test ROMs,
 * MBC1-style banking, cartridge RAM) and .gbs music files. Video is only
 * timing (LY, STAT, the vertical blank interrupt); nothing is drawn.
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

typedef struct GbSys GbSys;
struct GbSys {
    GbCpu cpu;
    GbApu apu;
    uint8_t *rom;                     /* whole cartridge image (malloc'd) */
    size_t rom_size;
    int rom_bank, banks;
    int mbc;                          /* 0 none (or .gbs), 1, 2, 3, 5 */
    int bank_lo, bank_hi, ram_bank;   /* as written to the MBC's registers */
    uint8_t vram[0x2000], wram[0x2000], eram[0x8000], oam[0xA0], hram[0x7F];
    uint8_t keys;                     /* buttons held: GB_KEY_* */
    int stat_line;                    /* LCD interrupt line, for its rising edge */
    uint8_t io[0x80], ie;
    uint16_t div;                     /* internal 16-bit divider; DIV = div >> 8 */
    uint8_t tima, tma, tac;
    uint32_t lcd_clock;               /* position within the 70224-clock frame */
    uint64_t real_clock;              /* time at normal speed (APU, video)     */
    /* Game Boy Color: KEY1 speed switching; double speed makes the CPU,
       timer and DIV twice as fast, while sound and video keep real time */
    int cgb_pref, cgb, double_speed, key1_armed;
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
/* Run as a Game Boy Color (CGB sound, KEY1 double speed). Kept across
 * resets and track changes. .gbs files that ask for double speed (TAC
 * bit 7) always run as a CGB, in double speed. */
void gb_sys_set_cgb(GbSys *s, int on);
/* Run until `frames` stereo frames are produced (out may be NULL). */
void gb_sys_run(GbSys *s, int16_t *out, int frames);
void gb_sys_free(GbSys *s);

#ifdef __cplusplus
}
#endif
#endif
