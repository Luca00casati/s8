/* gbapu.c - Game Boy (DMG) sound chip emulator. No libm. */
#include "gbapu.h"
#include <string.h>

#define NEVER (1 << 30)              /* timer value for "does not clock"       */
/* Wave channel timing, pinned down by blargg's dmg_sound 09, 10 and 12:
   - after a trigger, the first wave RAM read comes 4 clocks later than a
     normal sample period;
   - the CPU's wave RAM access lands 2 clocks before the end of its M-cycle,
     and on DMG only reaches wave RAM in the same 2 MHz cycle as a channel read;
   - retriggering at the exact clock of a read corrupts wave RAM. */
#define WAVE_TRIGGER_DELAY 4
#define CPU_ACCESS_OFFSET  2

/* DMG: did the wave channel read wave RAM in the CPU access's 2 MHz cycle? */
static int wave_access_ok(const GbApu *a) {
    return a->clock - CPU_ACCESS_OFFSET - a->ch[2].wave_read_at < 2;
}
#define MIX_MAX 480                  /* 4 channels * 15 * 8 (master volume)    */

static const uint8_t DUTY[4][8] = {
    {0,0,0,0,0,0,0,1}, /* 12.5% */
    {1,0,0,0,0,0,0,1}, /* 25%   */
    {1,0,0,0,0,1,1,1}, /* 50%   */
    {0,1,1,1,1,1,1,0}, /* 75%   */
};
static const int NOISE_DIV[8] = {8,16,32,48,64,80,96,112};
static const int WAVE_SHIFT[4] = {4,0,1,2};
/* bits that read back as 1, FF10..FF2F */
static const uint8_t READ_MASK[0x20] = {
    0x80,0x3F,0x00,0xFF,0xBF, 0xFF,0x3F,0x00,0xFF,0xBF,
    0x7F,0xFF,0x9F,0xFF,0xBF, 0xFF,0xFF,0x00,0x00,0xBF,
    0x00,0x00,0x70, 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF };

/* ---------- tiny math (init only, replaces libm) ---------- */
#define PI 3.14159265358979323846

static double m_sin(double x) {
    x -= 2 * PI * (double)(long long)(x / (2 * PI));
    if (x > PI) x -= 2 * PI; else if (x < -PI) x += 2 * PI;
    if (x > PI / 2) x = PI - x; else if (x < -PI / 2) x = -PI - x;
    double x2 = x * x, term = x, sum = x;
    for (int n = 1; n < 12; n++) { term *= -x2 / ((2 * n) * (2 * n + 1)); sum += term; }
    return sum;
}
static double m_cos(double x) { return m_sin(x + PI / 2); }

static double m_exp(double x) {          /* range-halving + Taylor */
    int k = 0;
    while (x > 0.5 || x < -0.5) { x *= 0.5; k++; }
    double term = 1, sum = 1;
    for (int n = 1; n < 20; n++) { term *= x / n; sum += term; }
    while (k--) sum *= sum;
    return sum;
}
static double m_log(double x) {          /* x > 0: ln x = 2 atanh((x-1)/(x+1)) */
    int e = 0;
    while (x > 2) { x *= 0.5; e++; }
    while (x < 0.5) { x *= 2; e--; }
    double y = (x - 1) / (x + 1), y2 = y * y, term = y, sum = 0;
    for (int n = 1; n < 60; n += 2) { sum += term / n; term *= y2; }
    return 2 * sum + e * 0.69314718055994530942;
}

static void build_kernel(GbApu *a) {
    const double cutoff = 0.86;          /* fraction of Nyquist */
    const int W = GB_BLIP_WIDTH;
    for (int p = 0; p < GB_BLIP_PHASES; p++) {
        double frac = (double)p / GB_BLIP_PHASES, k[GB_BLIP_WIDTH], sum = 0;
        for (int i = 0; i < W; i++) {
            double x = i - W / 2 - frac;                /* distance from impulse */
            double t = (x + W / 2) / W;                 /* window position 0..1  */
            double win = 0.42 - 0.5 * m_cos(2 * PI * t) + 0.08 * m_cos(4 * PI * t);
            double s = (x == 0) ? 1.0 : m_sin(PI * cutoff * x) / (PI * cutoff * x);
            k[i] = s * win;
            sum += k[i];
        }
        for (int i = 0; i < W; i++) a->kernel[p][i] = (float)(k[i] / sum);
    }
}

/* ---------- output: band-limited steps ---------- */
static void add_delta(GbApu *a, int side, int delta) {
    int i = (int)(a->pos >> 32);
    int ph = (int)(a->pos >> (32 - 5)) & (GB_BLIP_PHASES - 1);
    const float *k = a->kernel[ph];
    float *b = &a->buf[side][i], d = (float)delta;
    for (int j = 0; j < GB_BLIP_WIDTH; j++) b[j] += d * k[j];
}

/* digital channel output 0..15 */
static int chan_digital(const GbApu *a, int i) {
    const GbChannel *c = &a->ch[i];
    if (!c->enabled) return 0;
    switch (i) {
    case 0: case 1: return DUTY[c->duty][c->duty_pos] ? c->vol : 0;
    case 2:         return c->wave_sample >> c->wave_shift;
    default:        return (~c->lfsr & 1) ? c->vol : 0;
    }
}

/* DAC output, -15..+15 (0 when the DAC is off) */
static int chan_level(const GbApu *a, int i) {
    return a->ch[i].dac ? 2 * chan_digital(a, i) - 15 : 0;
}

static void mix(const GbApu *a, int *left, int *right) {
    int l = 0, r = 0;
    if (a->power) {
        uint8_t nr50 = a->regs[0x14], nr51 = a->regs[0x15];
        for (int i = 0; i < 4; i++) {
            int lv = chan_level(a, i);
            if (nr51 & (0x10 << i)) l += lv;
            if (nr51 & (0x01 << i)) r += lv;
        }
        l *= ((nr50 >> 4) & 7) + 1;
        r *= (nr50 & 7) + 1;
    }
    *left = l; *right = r;
}

static void update_output(GbApu *a) {
    int l, r;
    mix(a, &l, &r);
    if (l != a->last_l) { add_delta(a, 0, l - a->last_l); a->last_l = l; }
    if (r != a->last_r) { add_delta(a, 1, r - a->last_r); a->last_r = r; }
}

/* ---------- channel helpers ---------- */
static int noise_period(const GbChannel *c) {
    return c->shift >= 14 ? NEVER : NOISE_DIV[c->div] << c->shift;
}

static int sweep_calc(GbChannel *c) {
    int d = c->sw_shadow >> c->sw_shift, nf;
    if (c->sw_down) { nf = c->sw_shadow - d; c->sw_negated = 1; }
    else nf = c->sw_shadow + d;
    if (nf > 2047) c->enabled = 0;
    return nf;
}

static void trigger(GbApu *a, int n) {
    GbChannel *c = &a->ch[n];
    c->enabled = c->dac;
    c->triggered = 1;
    c->env_stopped = 0;
    if (c->length == 0) {
        c->length = (n == 2) ? 256 : 64;
        if (c->length_en && (a->fs_step & 1)) c->length--;   /* extra clock quirk */
    }
    c->vol = c->env_init;
    c->env_timer = c->env_period ? c->env_period : 8;
    switch (n) {
    case 0:
        c->sw_shadow = c->freq;
        c->sw_timer = c->sw_period ? c->sw_period : 8;
        c->sw_en = c->sw_period || c->sw_shift;
        c->sw_negated = 0;
        if (c->sw_shift) sweep_calc(c);
        /* fallthrough */
    case 1: c->timer = (2048 - c->freq) * 4; break;
    case 2:
        /* DMG: retriggering while the channel reads a byte corrupts wave RAM */
        if (a->model == GB_MODEL_DMG && c->enabled && c->wave_read_at == a->clock) {
            int off = (c->wave_pos >> 1) & 15;           /* the byte just read */
            if (off < 4) a->wave[0] = a->wave[off];
            else memcpy(a->wave, a->wave + (off & ~3), 4);
        }
        c->timer = (2048 - c->freq) * 2 + WAVE_TRIGGER_DELAY; c->wave_pos = 0; break; /* buffer kept */
    case 3: c->timer = noise_period(c); c->lfsr = 0x7FFF; break;
    }
}

static void write_envelope(GbChannel *c, uint8_t v) {
    if (c->enabled) {                        /* "zombie mode" volume change */
        if (c->env_period == 0 && !c->env_stopped) c->vol++;
        else if (!c->env_up) c->vol += 2;
        if (c->env_up != ((v >> 3) & 1)) c->vol = 16 - c->vol;
        c->vol &= 15;
    }
    c->env_init = v >> 4;
    c->env_up = (v >> 3) & 1;
    c->env_period = v & 7;
    c->dac = (v & 0xF8) != 0;
    if (!c->dac) c->enabled = 0;
}

/* NRx4: length enable + optional trigger, with the extra-length-clock quirk */
static void write_control(GbApu *a, int n, uint8_t v) {
    GbChannel *c = &a->ch[n];
    int was_en = c->length_en;
    if (n != 3) c->freq = (c->freq & 0xFF) | ((v & 7) << 8);
    c->length_en = (v >> 6) & 1;
    if ((a->fs_step & 1) && !was_en && c->length_en && c->length > 0)
        if (--c->length == 0 && !(v & 0x80)) c->enabled = 0;
    if (v & 0x80) trigger(a, n);
}

static void power_off(GbApu *a) {
    for (int i = 0; i < 4; i++) {           /* DMG keeps length counters */
        int len = a->model == GB_MODEL_DMG ? a->ch[i].length : 0;
        memset(&a->ch[i], 0, sizeof a->ch[i]);
        a->ch[i].length = len;
    }
    memset(a->regs, 0, sizeof a->regs);
}

void gb_apu_write(GbApu *a, uint16_t addr, uint8_t v) {
    if (addr < 0xFF10 || addr > 0xFF3F) return;
    if (a->write_hook) a->write_hook(a->write_user, a->clock, addr, v);
    if (addr >= 0xFF30) {
        GbChannel *w = &a->ch[2];
        if (w->enabled) {          /* playing: only the byte being read, and on DMG only then */
            if (a->model == GB_MODEL_CGB || wave_access_ok(a)) a->wave[w->wave_pos >> 1] = v;
            return;
        }
        a->wave[addr - 0xFF30] = v;
        return;
    }
    if (!a->power && addr != 0xFF26) {      /* DMG: only length writable when off */
        if (a->model != GB_MODEL_DMG) return;
        switch (addr) {
        case 0xFF11: a->ch[0].length = 64 - (v & 63); break;
        case 0xFF16: a->ch[1].length = 64 - (v & 63); break;
        case 0xFF1B: a->ch[2].length = 256 - v; break;
        case 0xFF20: a->ch[3].length = 64 - (v & 63); break;
        }
        return;
    }
    a->regs[addr - 0xFF10] = v;
    GbChannel *c;
    switch (addr) {
    case 0xFF10: c = &a->ch[0];
        c->sw_period = (v >> 4) & 7; c->sw_down = (v >> 3) & 1; c->sw_shift = v & 7;
        if (c->sw_negated && !c->sw_down) c->enabled = 0;   /* negate-mode quirk */
        break;
    case 0xFF11: c = &a->ch[0]; c->duty = v >> 6; c->length = 64 - (v & 63); break;
    case 0xFF12: write_envelope(&a->ch[0], v); break;
    case 0xFF13: c = &a->ch[0]; c->freq = (c->freq & 0x700) | v; break;
    case 0xFF14: write_control(a, 0, v); break;

    case 0xFF16: c = &a->ch[1]; c->duty = v >> 6; c->length = 64 - (v & 63); break;
    case 0xFF17: write_envelope(&a->ch[1], v); break;
    case 0xFF18: c = &a->ch[1]; c->freq = (c->freq & 0x700) | v; break;
    case 0xFF19: write_control(a, 1, v); break;

    case 0xFF1A: c = &a->ch[2]; c->dac = (v & 0x80) != 0; if (!c->dac) c->enabled = 0; break;
    case 0xFF1B: a->ch[2].length = 256 - v; break;
    case 0xFF1C: a->ch[2].wave_shift = WAVE_SHIFT[(v >> 5) & 3]; break;
    case 0xFF1D: c = &a->ch[2]; c->freq = (c->freq & 0x700) | v; break;
    case 0xFF1E: write_control(a, 2, v); break;

    case 0xFF20: a->ch[3].length = 64 - (v & 63); break;
    case 0xFF21: write_envelope(&a->ch[3], v); break;
    case 0xFF22: c = &a->ch[3]; c->shift = v >> 4; c->width7 = (v >> 3) & 1; c->div = v & 7; break;
    case 0xFF23: write_control(a, 3, v); break;

    case 0xFF26: {
        int on = (v & 0x80) != 0;
        if (a->power && !on) power_off(a);
        /* power-on resets the step counter but not the divider phase (it runs
           off the CPU divider; see blargg dmg_sound 07) */
        if (!a->power && on) a->fs_step = 0;
        a->power = on;
        break;
    }
    }
    update_output(a);
}

uint8_t gb_apu_read(const GbApu *a, uint16_t addr) {
    if (a->model == GB_MODEL_CGB && (addr == 0xFF76 || addr == 0xFF77)) {
        int i = (addr - 0xFF76) * 2;
        return (uint8_t)(chan_digital(a, i) | chan_digital(a, i + 1) << 4);
    }
    if (addr >= 0xFF30 && addr <= 0xFF3F) {
        const GbChannel *w = &a->ch[2];
        if (!w->enabled) return a->wave[addr - 0xFF30];
        if (a->model == GB_MODEL_CGB || wave_access_ok(a)) return a->wave[w->wave_pos >> 1];
        return 0xFF;
    }
    if (addr < 0xFF10 || addr > 0xFF2F) return 0xFF;
    if (addr == 0xFF26) {
        uint8_t s = (uint8_t)(a->power << 7) | 0x70;
        for (int i = 0; i < 4; i++) if (a->ch[i].enabled) s |= (uint8_t)(1 << i);
        return s;
    }
    return a->regs[addr - 0xFF10] | READ_MASK[addr - 0xFF10];
}

/* ---------- 512 Hz frame sequencer ---------- */
static void clock_length(GbApu *a) {
    for (int i = 0; i < 4; i++) {
        GbChannel *c = &a->ch[i];
        if (c->length_en && c->length > 0 && --c->length == 0) c->enabled = 0;
    }
}
static void clock_envelope(GbApu *a) {
    for (int i = 0; i < 4; i++) {
        if (i == 2) continue;
        GbChannel *c = &a->ch[i];
        if (--c->env_timer > 0) continue;
        c->env_timer = c->env_period ? c->env_period : 8;
        if (!c->env_period) continue;
        if (c->env_up && c->vol < 15) c->vol++;
        else if (!c->env_up && c->vol > 0) c->vol--;
        else c->env_stopped = 1;
    }
}
static void clock_sweep(GbApu *a) {
    GbChannel *c = &a->ch[0];
    if (--c->sw_timer > 0) return;
    c->sw_timer = c->sw_period ? c->sw_period : 8;
    if (c->sw_en && c->sw_period) {
        int nf = sweep_calc(c);
        if (nf <= 2047 && c->sw_shift) {
            c->sw_shadow = c->freq = nf;
            sweep_calc(c);
        }
    }
}
static void frame_sequencer(GbApu *a) {
    switch (a->fs_step) {
    case 0: case 4: clock_length(a); break;
    case 2: case 6: clock_length(a); clock_sweep(a); break;
    case 7: clock_envelope(a); break;
    }
    a->fs_step = (a->fs_step + 1) & 7;
}

/* ---------- event-driven core ---------- */
static void advance(GbApu *a, int clocks) {
    a->clock += (uint64_t)clocks;
    a->fs_timer -= clocks;
    for (int i = 0; i < 4; i++) if (a->ch[i].enabled) a->ch[i].timer -= clocks;
    a->pos += (uint64_t)clocks * a->pos_step;
}

static void run_until(GbApu *a, uint64_t end) {
    while (a->pos < end) {
        int left = (int)((end - a->pos + a->pos_step - 1) / a->pos_step);
        int next = a->fs_timer;
        for (int i = 0; i < 4; i++)
            if (a->ch[i].enabled && a->ch[i].timer < next) next = a->ch[i].timer;
        if (next > left) { advance(a, left); break; }
        advance(a, next);

        GbChannel *c;
        for (int i = 0; i < 2; i++) {
            c = &a->ch[i];
            if (c->enabled && c->timer <= 0) {
                c->timer += (2048 - c->freq) * 4;
                c->duty_pos = (c->duty_pos + 1) & 7;
            }
        }
        c = &a->ch[2];
        if (c->enabled && c->timer <= 0) {
            c->timer += (2048 - c->freq) * 2;
            c->wave_pos = (c->wave_pos + 1) & 31;
            c->wave_read_at = a->clock;
            c->triggered = 0;
            if (c->wave_pos == 0 && a->wave_hook) a->wave_hook(a->hook_user, a);
            if (!c->triggered) {             /* a retrigger keeps the old sample */
                uint8_t b = a->wave[c->wave_pos >> 1];
                c->wave_sample = (c->wave_pos & 1) ? (b & 15) : (b >> 4);
            }
        }
        c = &a->ch[3];
        if (c->enabled && c->timer <= 0) {
            c->timer += noise_period(c);
            int x = (c->lfsr ^ (c->lfsr >> 1)) & 1;
            c->lfsr = (uint16_t)((c->lfsr >> 1) | (x << 14));
            if (c->width7) c->lfsr = (uint16_t)((c->lfsr & ~(1 << 6)) | (x << 6));
        }
        if (a->fs_timer <= 0) {
            a->fs_timer += 8192;
            if (a->power) frame_sequencer(a);
        }
        update_output(a);
    }
}

void gb_apu_render(GbApu *a, int16_t *out, int frames) {
    const float scale = a->gain * 23000.0f / MIX_MAX;
    while (frames > 0) {
        int n = frames < GB_CHUNK ? frames : GB_CHUNK;
        uint64_t end = (uint64_t)n << 32;
        run_until(a, end);
        for (int j = 0; j < n; j++) {
            float s[2];
            for (int ch = 0; ch < 2; ch++) {
                a->integ[ch] += a->buf[ch][j];
                float o = a->integ[ch] - a->hp[ch];       /* DC-blocking capacitor */
                a->hp[ch] = a->integ[ch] - o * a->hp_charge;
                s[ch] = o * scale;
            }
            for (int ch = 0; ch < 2; ch++) {
                int v = (int)(s[ch] + (s[ch] >= 0 ? 0.5f : -0.5f));
                out[2 * j + ch] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
            }
        }
        for (int ch = 0; ch < 2; ch++) {
            memmove(a->buf[ch], a->buf[ch] + n, GB_BLIP_WIDTH * sizeof(float));
            memset(a->buf[ch] + GB_BLIP_WIDTH, 0, (size_t)n * sizeof(float));
        }
        a->pos -= end;
        out += 2 * n;
        frames -= n;
    }
}

void gb_apu_set_gain(GbApu *a, float gain) { a->gain = gain; }

/* output capacitor charge factor per CPU clock -> per output sample */
static void set_filter_for(GbApu *a, int model) {
    double per_clock = model == GB_MODEL_CGB ? 0.998943 : 0.999958;
    a->hp_charge = (float)m_exp(m_log(per_clock) * GB_CPU_HZ / a->sample_rate);
}

static void set_filter(GbApu *a) { set_filter_for(a, GB_MODEL_DMG); }

/* The model changes the chip's behaviour, not the output filter: SameBoy,
   libgme and GBS rips all use the DMG capacitor (0.999958) for every model.
   Pan Docs' CGB factor stays available via gb_apu_set_output_filter. */
void gb_apu_set_model(GbApu *a, int model) {
    a->model = model == GB_MODEL_CGB ? GB_MODEL_CGB : GB_MODEL_DMG;
}

void gb_apu_set_output_filter(GbApu *a, int model) { set_filter_for(a, model); }

void gb_apu_poke_wave(GbApu *a, int i, uint8_t v) {
    a->wave[i & 15] = v;
    if (a->write_hook) a->write_hook(a->write_user, a->clock, (uint16_t)(0xFF30 + (i & 15)), v);
}

void gb_apu_set_master(GbApu *a, uint8_t v) {
    if (a->write_hook) a->write_hook(a->write_user, a->clock, 0xFF24, v);
    if (!a->power) return;
    a->regs[0x14] = v;
    mix(a, &a->last_l, &a->last_r);          /* go on from here: no step in the output */
}

void gb_apu_init(GbApu *a, int sample_rate) {
    memset(a, 0, sizeof *a);
    a->sample_rate = sample_rate;
    a->gain = 1.0f;
    a->pos_step = ((uint64_t)sample_rate << 32) / GB_CPU_HZ;
    set_filter(a);
    a->fs_timer = 8192;
    build_kernel(a);
    gb_apu_write(a, 0xFF26, 0x80);
    gb_apu_write(a, 0xFF24, 0x77);
    gb_apu_write(a, 0xFF25, 0xFF);
}
