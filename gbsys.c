/* gbsys.c - a Game Boy without a screen: CPU + memory + timer + APU. */
#include "gbsys.h"
#include <stdlib.h>
#include <string.h>

#define FRAME_CLOCKS 70224             /* one video frame */
#define LINE_CLOCKS  456

/* ---------------- APU sync ---------------- */
static void apu_sync(GbSys *s) {
    if (s->sound_write) return;
    uint64_t target = s->real_clock * (uint64_t)s->sample_rate / GB_CPU_HZ;
    while (s->frames_done < target) {
        int n = (int)(target - s->frames_done);
        if (s->pcm_len + n > s->pcm_cap) {
            int cap = s->pcm_cap ? s->pcm_cap * 2 : 8192;
            while (cap < s->pcm_len + n) cap *= 2;
            int16_t *p = realloc(s->pcm, (size_t)cap * 4);
            if (!p) { s->frames_done = target; return; }       /* out of memory: drop */
            s->pcm = p; s->pcm_cap = cap;
        }
        gb_apu_render(&s->apu, s->pcm + 2 * s->pcm_len, n);
        s->pcm_len += n;
        s->frames_done += (uint64_t)n;
    }
}

/* ---------------- timer, video timing ---------------- */
static const int TIMA_BIT[4] = { 9, 3, 5, 7 };   /* 4096, 262144, 65536, 16384 Hz */

static void tima_inc(GbSys *s) {
    if (++s->tima == 0) { s->tima = s->tma; s->io[0x0F] |= 0x04; }
}

/* the LCD interrupt: LY = LYC, or a mode the game asked for, beginning */
static void stat_check(GbSys *s) {
    int en = s->io[0x41], ly = (int)(s->lcd_clock / LINE_CLOCKS), dot = (int)(s->lcd_clock % LINE_CLOCKS);
    int line = ((en & 0x40) && ly == s->io[0x45]) ||
               (ly >= 144 ? (en & 0x10) : dot < 80 ? (en & 0x20) : dot >= 252 ? (en & 0x08) : 0);
    if (line && !s->stat_line) s->io[0x0F] |= 0x02;
    s->stat_line = line;
}

static void tick(void *user, int clocks) {
    GbSys *s = user;
    int real = s->double_speed ? 2 : 4;          /* real time per M-cycle */
    for (int i = 0; i < clocks; i += 4) {
        uint16_t old = s->div;                   /* DIV and timer run at CPU speed */
        s->div = (uint16_t)(s->div + 4);
        if (s->tac & 4) {
            uint16_t m = (uint16_t)(1u << TIMA_BIT[s->tac & 3]);
            if ((old & m) && !(s->div & m)) tima_inc(s);
        }
        s->real_clock += (uint64_t)real;
        int lcd_on = (s->io[0x40] & 0x80) || s->is_gbs;
        if (lcd_on) {                            /* video runs in real time */
            uint32_t before = s->lcd_clock;
            s->lcd_clock = (s->lcd_clock + (uint32_t)real) % FRAME_CLOCKS;
            if (before < 144 * LINE_CLOCKS && s->lcd_clock >= 144 * LINE_CLOCKS) s->io[0x0F] |= 0x01;
            if ((s->io[0x41] & 0x78) && !s->is_gbs) stat_check(s);
        }
    }
}

/* STOP with KEY1 armed switches speed (CGB) */
static void stop(void *user) {
    GbSys *s = user;
    if (s->cgb && s->key1_armed) { s->double_speed = !s->double_speed; s->key1_armed = 0; }
}

/* ---------------- memory map ---------------- */
static uint8_t io_read(GbSys *s, uint16_t a) {
    uint8_t r = (uint8_t)(a & 0x7F);
    if (a >= 0xFF10 && a <= 0xFF3F) {
        if (s->sound_write) return r == 0x26 ? 0xFF : s->io[r];
        apu_sync(s);
        return gb_apu_read(&s->apu, a);
    }
    switch (r) {
    case 0x00: {                                              /* joypad: 0 = pressed */
        int low = 0x0F;
        if (!(s->io[0] & 0x10)) low &= ~(s->keys & 15);
        if (!(s->io[0] & 0x20)) low &= ~(s->keys >> 4);
        return (uint8_t)(0xC0 | (s->io[0] & 0x30) | low);
    }
    case 0x04: return (uint8_t)(s->div >> 8);
    case 0x05: return s->tima;
    case 0x06: return s->tma;
    case 0x07: return (uint8_t)(s->tac | 0xF8);
    case 0x0F: return (uint8_t)(s->io[0x0F] | 0xE0);
    case 0x41: {                                              /* STAT mode from timing */
        if (!(s->io[0x40] & 0x80)) return (uint8_t)(s->io[0x41] & 0xF8) | 0x80;
        int ly = (int)(s->lcd_clock / LINE_CLOCKS), dot = (int)(s->lcd_clock % LINE_CLOCKS);
        int mode = ly >= 144 ? 1 : dot < 80 ? 2 : dot < 252 ? 3 : 0;
        return (uint8_t)(0x80 | (s->io[0x41] & 0x78) | (ly == s->io[0x45] ? 4 : 0) | mode);
    }
    case 0x44: return (s->io[0x40] & 0x80) ? (uint8_t)(s->lcd_clock / LINE_CLOCKS) : 0;
    case 0x4D:                                                /* KEY1 */
        return s->cgb ? (uint8_t)(0x7E | s->double_speed << 7 | s->key1_armed) : 0xFF;
    }
    return s->io[r];
}

static void io_write(GbSys *s, uint16_t a, uint8_t v) {
    uint8_t r = (uint8_t)(a & 0x7F);
    if (a >= 0xFF10 && a <= 0xFF3F) {
        if (s->sound_write) { s->io[r] = v; s->sound_write(s->sound_user, a, v); return; }
        apu_sync(s);
        gb_apu_write(&s->apu, a, v);
        return;
    }
    switch (r) {
    case 0x02:                                                /* serial: transfer at once */
        if ((v & 0x81) == 0x81) {
            if (s->serial_len < (int)sizeof s->serial - 1) s->serial[s->serial_len++] = (char)s->io[0x01];
            s->serial[s->serial_len] = 0;
            s->io[0x01] = 0xFF;
            s->io[0x0F] |= 0x08;
            v &= 0x7F;
        }
        break;
    case 0x04: {                                              /* DIV reset (+ TIMA glitch) */
        if ((s->tac & 4) && (s->div & (1u << TIMA_BIT[s->tac & 3]))) tima_inc(s);
        s->div = 0;
        return;
    }
    case 0x05: s->tima = v; return;
    case 0x06: s->tma = v; return;
    case 0x07: s->tac = v & 7; return;
    case 0x40:
        if ((v & 0x80) && !(s->io[0x40] & 0x80)) s->lcd_clock = 0;
        break;
    case 0x4D: if (s->cgb) s->key1_armed = v & 1; return;
    case 0x46:                                                /* OAM DMA (instant) */
        for (int i = 0; i < 0xA0; i++) s->oam[i] = s->cpu.read(s, (uint16_t)(v << 8 | i));
        break;
    }
    s->io[r] = v;
}

/* a .gbs track reads ROM: remember when it last saw something new */
static void note_read(GbSys *s, uint16_t a) {
    size_t off = a < 0x4000 ? a : (size_t)s->rom_bank * 0x4000 + (a - 0x4000);
    if (off >= s->rom_size) return;
    uint8_t bit = (uint8_t)(1 << (off & 7));
    if (!(s->seen[off >> 3] & bit)) { s->seen[off >> 3] |= bit; s->new_at = s->real_clock; }
}

int gb_sys_looped(const GbSys *s) {
    uint64_t least = 10ull * GB_CPU_HZ;
    return (s->is_gbs || s->ripped) && s->seen && s->real_clock - s->new_at > (s->new_at > least ? s->new_at : least);
}

static uint8_t bus_read(void *user, uint16_t a) {
    GbSys *s = user;
    if (a < 0x8000 && s->seen) note_read(s, a);
    if (a < 0x4000) return a < s->rom_size ? s->rom[a] : 0xFF;
    if (a < 0x8000) {
        size_t off = (size_t)s->rom_bank * 0x4000 + (a - 0x4000);
        return off < s->rom_size ? s->rom[off] : 0xFF;
    }
    if (a < 0xA000) return s->vram[a - 0x8000];
    if (a < 0xC000) return s->eram[s->ram_bank * 0x2000 + (a - 0xA000)];
    if (a < 0xE000) return s->wram[a - 0xC000];
    if (a < 0xFE00) return s->wram[a - 0xE000];                /* echo */
    if (a < 0xFEA0) return s->oam[a - 0xFE00];
    if (a < 0xFF00) return 0xFF;
    if (a < 0xFF80) return io_read(s, a);
    if (a < 0xFFFF) return s->hram[a - 0xFF80];
    return s->ie;
}

/* the cartridge's bank registers (RAM is always enabled) */
static void bank_write(GbSys *s, uint16_t a, uint8_t v) {
    int bank;
    switch (s->mbc) {
    case 1:
        if (a >= 0x2000 && a < 0x4000) s->bank_lo = (v & 0x1F) ? v & 0x1F : 1;
        else if (a >= 0x4000 && a < 0x6000) s->bank_hi = v & 3;
        else return;
        bank = s->banks > 32 ? s->bank_hi << 5 | s->bank_lo : s->bank_lo;
        s->ram_bank = s->banks > 32 ? 0 : s->bank_hi;          /* close enough to modes 0 and 1 */
        break;
    case 2:
        if (a >= 0x4000 || !(a & 0x100)) return;
        bank = (v & 15) ? v & 15 : 1;
        break;
    case 3:
        if (a >= 0x4000 && a < 0x6000 && v < 4) s->ram_bank = v;
        if (a < 0x2000 || a >= 0x4000) return;
        bank = (v & 0x7F) ? v & 0x7F : 1;
        break;
    case 5:                                                   /* 9 bits, bank 0 allowed */
        if (a >= 0x2000 && a < 0x3000) s->bank_lo = v;
        else if (a >= 0x3000 && a < 0x4000) s->bank_hi = v & 1;
        else { if (a >= 0x4000 && a < 0x6000) s->ram_bank = v & 3; return; }
        s->rom_bank = s->banks ? (s->bank_hi << 8 | s->bank_lo) % s->banks : 0;
        return;
    default:
        if (a < 0x2000 || a >= 0x4000) return;
        bank = s->is_gbs ? v : v & 0x1F;
        if (!bank) bank = 1;
    }
    s->rom_bank = s->banks ? bank % s->banks : 1;
    if (s->rom_bank == 0 && s->banks > 1) s->rom_bank = 1;
}

static void bus_write(void *user, uint16_t a, uint8_t v) {
    GbSys *s = user;
    if (a < 0x8000) { bank_write(s, a, v); return; }
    if (a < 0xA000) { s->vram[a - 0x8000] = v; return; }
    if (a < 0xC000) { s->eram[s->ram_bank * 0x2000 + (a - 0xA000)] = v; return; }
    if (a < 0xE000) { s->wram[a - 0xC000] = v; return; }
    if (a < 0xFE00) { s->wram[a - 0xE000] = v; return; }
    if (a < 0xFEA0) { s->oam[a - 0xFE00] = v; return; }
    if (a < 0xFF00) return;
    if (a < 0xFF80) { io_write(s, a, v); return; }
    if (a < 0xFFFF) { s->hram[a - 0xFF80] = v; return; }
    s->ie = v;
}

/* ---------------- reset / loading ---------------- */
static void reset(GbSys *s, int sample_rate) {
    uint8_t *rom = s->rom;
    size_t size = s->rom_size;
    int16_t *pcm = s->pcm;
    int cap = s->pcm_cap, is_gbs = s->is_gbs, cgb_pref = s->cgb_pref;
    GbsInfo info = s->gbs;
    uint8_t *seen = s->seen;
    memset(s, 0, sizeof *s);
    s->seen = seen;
    s->rom = rom; s->rom_size = size; s->pcm = pcm; s->pcm_cap = cap;
    s->is_gbs = is_gbs; s->gbs = info; s->cgb_pref = cgb_pref;
    s->banks = (int)((size + 0x3FFF) / 0x4000);
    s->rom_bank = s->bank_lo = 1;
    int type = !is_gbs && size > 0x147 ? rom[0x147] : 0;
    s->mbc = type >= 0x19 && type <= 0x1E ? 5 : type >= 0x0F && type <= 0x13 ? 3 :
             type == 5 || type == 6 ? 2 : type >= 1 && type <= 3 ? 1 : 0;
    s->sample_rate = sample_rate;
    gb_cpu_init(&s->cpu, s, bus_read, bus_write, tick);
    s->cpu.stop = stop;
    gb_apu_init(&s->apu, sample_rate);
    s->cgb = s->cgb_pref || (is_gbs && (info.tac & 0x80));
    if (s->cgb) gb_apu_set_model(&s->apu, GB_MODEL_CGB);
    s->io[0x40] = 0x91;                                       /* LCD on, as after boot */
    s->io[0x0F] = 0xE1;
    s->div = 0xABCC;
}

int gb_sys_load_rom(GbSys *s, const uint8_t *data, size_t size, int sample_rate) {
    if (size < 0x150) return -1;
    uint8_t *rom = malloc(size);
    if (!rom) return -1;
    memcpy(rom, data, size);
    free(s->rom); free(s->seen); free(s->ripped);
    s->ripped = NULL; s->rip_start = NULL; s->rip_step = NULL;
    s->seen = NULL;
    s->rom = rom; s->rom_size = size; s->is_gbs = 0;
    reset(s, sample_rate);
    return 0;
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

int gb_sys_load_gbs(GbSys *s, const uint8_t *data, size_t size, int sample_rate) {
    if (size < 0x70 || memcmp(data, "GBS", 3) || data[3] != 1) return -1;
    GbsInfo g;
    memset(&g, 0, sizeof g);
    g.tracks = data[4];
    g.first_track = data[5] ? data[5] - 1 : 0;
    g.load = le16(data + 6); g.init = le16(data + 8); g.play = le16(data + 10); g.sp = le16(data + 12);
    g.tma = data[14]; g.tac = data[15];
    memcpy(g.title, data + 0x10, 32); memcpy(g.author, data + 0x30, 32); memcpy(g.copyright, data + 0x50, 32);
    if (g.load < 0x200 || g.tracks < 1) return -1;            /* need room for the driver */

    size_t body = size - 0x70, total = (size_t)g.load + body;
    total = (total + 0x3FFF) & ~(size_t)0x3FFF;
    if (total < 0x8000) total = 0x8000;
    uint8_t *rom = calloc(1, total);
    if (!rom) return -1;
    memcpy(rom + g.load, data + 0x70, body);

    /* driver in the space below the load address */
    for (int n = 0; n < 0x40; n += 8) {                       /* RST n -> load + n */
        rom[n] = 0xC3; rom[n + 1] = (uint8_t)(g.load + n); rom[n + 2] = (uint8_t)((g.load + n) >> 8);
    }
    static const int vec[2] = { 0x40, 0x50 };                 /* vblank, timer: CALL play; RETI */
    for (int i = 0; i < 2; i++) {
        uint8_t *p = rom + vec[i];
        p[0] = 0xCD; p[1] = (uint8_t)g.play; p[2] = (uint8_t)(g.play >> 8); p[3] = 0xD9;
    }
    uint8_t *p = rom + 0x100;                                 /* entry */
    p[0] = 0x31; p[1] = (uint8_t)g.sp; p[2] = (uint8_t)(g.sp >> 8);   /* LD SP,sp     */
    p[3] = 0x3E; p[4] = 0;                                            /* LD A,track   */
    p[5] = 0xCD; p[6] = (uint8_t)g.init; p[7] = (uint8_t)(g.init >> 8); /* CALL init  */
    p[8] = 0xFB;                                                      /* EI           */
    p[9] = 0x76;                                                      /* loop: HALT   */
    p[10] = 0x18; p[11] = 0xFD;                                       /* JR loop      */

    free(s->rom); free(s->seen); free(s->ripped);
    s->ripped = NULL; s->rip_start = NULL; s->rip_step = NULL;
    s->seen = calloc(1, total / 8);                           /* optional: NULL = never "looped" */
    s->rom = rom; s->rom_size = total;
    s->is_gbs = 1; s->gbs = g;
    s->sample_rate = sample_rate;
    gb_sys_start_track(s, g.first_track);
    return 0;
}

void gb_sys_start_track(GbSys *s, int track) {
    if (s->rip_start) { s->rip_start(s, track); return; }
    if (!s->is_gbs) return;
    int rate = s->sample_rate ? s->sample_rate : 44100;
    reset(s, rate);
    if (s->seen) memset(s->seen, 0, s->rom_size / 8);
    GbsInfo *g = &s->gbs;
    s->rom[0x104] = (uint8_t)(track < 0 ? 0 : track >= g->tracks ? g->tracks - 1 : track);
    s->cpu.pc = 0x100;
    s->cpu.a = 0;
    s->tma = g->tma;
    s->tima = g->tma;                                         /* first period is a full one */
    s->tac = g->tac & 7;
    s->double_speed = (g->tac & 0x80) != 0;                   /* CGB double-speed rip */
    s->ie = (g->tac & 4) ? 0x04 : 0x01;                       /* play on timer or vblank */
    s->io[0x0F] = 0;
    s->lcd_clock = 0;
    s->pcm_len = 0;
}

void gb_sys_set_cgb(GbSys *s, int on) {
    s->cgb_pref = on != 0;
    s->cgb = s->cgb_pref || (s->is_gbs && (s->gbs.tac & 0x80));
    gb_apu_set_model(&s->apu, s->cgb ? GB_MODEL_CGB : GB_MODEL_DMG);
}

void gb_sys_run(GbSys *s, int16_t *out, int frames) {
    while (s->pcm_len < frames) {
        if (s->rip_step) s->rip_step(s);
        else gb_cpu_step(&s->cpu);
        apu_sync(s);
    }
    if (out) memcpy(out, s->pcm, (size_t)frames * 4);
    s->pcm_len -= frames;
    memmove(s->pcm, s->pcm + 2 * frames, (size_t)s->pcm_len * 4);
}

void gb_sys_free(GbSys *s) {
    free(s->rom); free(s->pcm); free(s->seen); free(s->ripped);
    s->ripped = NULL; s->rip_start = NULL; s->rip_step = NULL;
    s->rom = NULL; s->rom_size = 0; s->seen = NULL;
    s->pcm = NULL; s->pcm_len = s->pcm_cap = 0;   /* the GbSys can be loaded again */
}
