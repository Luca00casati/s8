/* gbapu.h - Game Boy (DMG) sound chip emulator.
 *
 * Pure C99, no libm. Register-accurate core with event-based stepping and
 * band-limited (windowed-sinc) synthesis, so high notes do not alias.
 *
 * Usage:
 *     static GbApu apu;
 *     gb_apu_init(&apu, 44100);
 *     gb_apu_write(&apu, 0xFF12, 0xF3);   // poke registers exactly like a GB game
 *     ...
 *     gb_apu_render(&apu, buf, frames);   // interleaved stereo int16
 *
 * Register writes take effect at the current emulated time, i.e. between
 * render calls. Render in small chunks for finer timing.
 */
#ifndef GBAPU_H
#define GBAPU_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define GB_CPU_HZ        4194304
enum { GB_MODEL_DMG, GB_MODEL_CGB };
#define GB_BLIP_PHASES   32      /* sub-sample positions of the step kernel */
#define GB_BLIP_WIDTH    24      /* kernel taps (aliasing ~ -75 dB)            */
#define GB_CHUNK         512     /* frames synthesised per internal pass      */

typedef struct {
    int enabled, dac;
    int length, length_en;           /* length counts DOWN to 0                */
    int timer, freq;
    int duty, duty_pos;              /* pulse                                  */
    int vol, env_init, env_up, env_period, env_timer, env_stopped;
    int triggered;                   /* set by every trigger (hook support)    */
    int sw_period, sw_down, sw_shift, sw_timer, sw_en, sw_shadow, sw_negated;
    int wave_pos, wave_shift, wave_sample;   /* wave                           */
    uint64_t wave_read_at;           /* clock of the last wave RAM read        */
    uint16_t lfsr;                   /* noise                                  */
    int width7, div, shift;
} GbChannel;

typedef struct GbApu GbApu;

/* Called when the wave channel wraps back to sample 0, at the exact emulated
 * time, so it may refill apu->wave[] (models a timer-synced streaming driver,
 * e.g. LSDJ-style drum kits). */
typedef void (*GbWaveHook)(void *user, GbApu *apu);

struct GbApu {
    GbChannel ch[4];
    int model;                       /* GB_MODEL_DMG (default) or _CGB         */
    uint8_t regs[0x20];              /* last written FF10..FF2F                */
    uint8_t wave[16];                /* wave RAM FF30..FF3F                    */
    int power;
    int fs_timer, fs_step;           /* 512 Hz frame sequencer; fs_step = next */

    /* band-limited output stage */
    uint64_t pos, pos_step;          /* 32.32 sample position / per CPU clock  */
    uint64_t clock;                  /* CPU clocks emulated so far             */
    int last_l, last_r;              /* last mixed level, integer units        */
    float kernel[GB_BLIP_PHASES][GB_BLIP_WIDTH];
    float buf[2][GB_CHUNK + GB_BLIP_WIDTH];
    float integ[2], hp[2], hp_charge, gain;
    int sample_rate;
    GbWaveHook wave_hook;            /* optional, see above                    */
    void *hook_user;
    /* optional: called for every register / wave RAM write, with the clock
       it happens at (for logging, e.g. VGM or GBS export) */
    void (*write_hook)(void *user, uint64_t clock, uint16_t addr, uint8_t value);
    void *write_user;
};

/* Power on with sensible defaults (NR50=0x77, NR51=0xFF). */
void    gb_apu_init(GbApu *apu, int sample_rate);
void    gb_apu_write(GbApu *apu, uint16_t addr, uint8_t val);
/* Reads return hardware values: unused bits read as 1, NR52 shows status.
 * CGB model also answers PCM12 (FF76) and PCM34 (FF77). */
uint8_t gb_apu_read(const GbApu *apu, uint16_t addr);
/* Render interleaved stereo 16-bit samples (frames = L/R pairs). */
void    gb_apu_render(GbApu *apu, int16_t *out, int frames);
/* Output gain, 1.0 = default (full mix reaches about -3 dBFS). */
void    gb_apu_set_gain(GbApu *apu, float gain);
/* DMG or CGB: power-off/length behaviour, wave RAM access, PCM registers.
 * Both models emulate "zombie mode": writing NRx2 while a channel plays
 * changes its volume without a retrigger (used for click-free volume). */
void    gb_apu_set_model(GbApu *apu, int model);
/* The output high-pass ("capacitor"). The default, for every model, is the
 * DMG one (~28 Hz), as in SameBoy and libgme. GB_MODEL_CGB selects Pan Docs'
 * CGB factor (0.998943 per clock, a much stronger cut, ~700 Hz). */
void    gb_apu_set_output_filter(GbApu *apu, int model);
/* Write wave RAM directly, even while channel 3 plays (a sound driver's
 * shortcut; on a DMG the CPU couldn't). Reported to write_hook. */
void    gb_apu_poke_wave(GbApu *apu, int index, uint8_t value);
/* Write the master volume (NR50) without the thump it makes on the real
 * chip, where the idle channels' DC level jumps with it. Reported to
 * write_hook as a plain write. */
void    gb_apu_set_master(GbApu *apu, uint8_t value);

#ifdef __cplusplus
}
#endif
#endif
