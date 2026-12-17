/* gbsys.c - a whole Game Boy (Color): CPU + memory + timer + APU + PPU. */
#include "gbsys.h"
#include "gbvideo.h"

#define GB_DMA_LENGTH 160
#include <stdlib.h>
#include <string.h>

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
    if (++s->tima == 0) s->tima_state = 1;       /* 0 for one cycle, then TMA and the interrupt */
}

/* one byte of the DMA that fills the object table; dma_at: bytes to go + 1 */
static void oam_dma(GbSys *s) {
    if (s->dma_wait) { s->dma_wait--; return; }
    if (--s->dma_at) { int i = GB_DMA_LENGTH - s->dma_at; s->oam[i] = s->cpu.read(s, (uint16_t)(s->dma_from + i)); }
}
/* the CPU can't see the table meanwhile */
static int oam_busy(const GbSys *s) { return s->dma_at && (s->dma_at <= GB_DMA_LENGTH || s->dma_again); }

static void tick(void *user, int clocks) {
    GbSys *s = user;
    int real = s->double_speed ? 2 : 4;          /* real time per M-cycle */
    int lcd_on = (s->io[0x40] & 0x80) || s->is_gbs;
    clocks += s->stall;                          /* DMA held the CPU up */
    s->stall = 0;
    for (int i = 0; i < clocks; i += 4) {
        uint16_t old = s->div;                   /* DIV and timer run at CPU speed */
        s->div = (uint16_t)(s->div + 4);
        if (s->tima_state && (s->tima_state = (s->tima_state + 1) % 3) == 2) { s->tima = s->tma; s->io[0x0F] |= 0x04; }
        if (s->tac & 4) {
            uint16_t m = (uint16_t)(1u << TIMA_BIT[s->tac & 3]);
            if ((old & m) && !(s->div & m)) tima_inc(s);
        }
        s->real_clock += (uint64_t)real;
        if (s->dma_at) oam_dma(s);
        if (lcd_on && (s->lcd_clock += (uint32_t)real) >= s->lcd_next) gb_video_event(s);
    }
}

/* STOP with KEY1 armed switches speed (CGB) */
static void stop(void *user) {
    GbSys *s = user;
    if (s->cgb && s->key1_armed) { s->double_speed = !s->double_speed; s->key1_armed = 0; s->div = 0; }
}

/* ---------------- CGB video memory DMA ---------------- */
static void hdma_block(GbSys *s) {
    for (int i = 0; i < 16; i++) {
        uint16_t a = s->hdma_from++;
        s->vram[(s->io[0x4F] & 1) << 13 | (s->hdma_to++ & 0x1FFF)] =
            (a >= 0x8000 && a < 0xA000) || a >= 0xE000 ? 0xFF : s->cpu.read(s, a);
    }
    s->hdma_left--;
}

void gb_sys_hblank_dma(GbSys *s) {
    if (s->cpu.halted) return;
    hdma_block(s);
    s->stall += 32 << s->double_speed;
    if (!s->hdma_left) s->hdma_on = 0;
}

static void hdma_start(GbSys *s, uint8_t v) {
    s->hdma_left = (v & 0x7F) + 1;
    if (s->hdma_on && !(v & 0x80)) { s->hdma_on = 0; return; }     /* cancelled */
    s->hdma_from &= 0xFFF0; s->hdma_to &= 0x1FF0;
    if (v & 0x80) {
        s->hdma_on = 1;
        if (!(s->io[0x40] & 0x80) || s->mode == 0) gb_sys_hblank_dma(s);
        return;
    }
    while (s->hdma_left) { hdma_block(s); tick(s, 32 << s->double_speed); }
}

/* ---------------- cartridge clock (MBC3) ---------------- */
static void rtc_add(GbSys *s, uint64_t seconds) {
    static const int WRAP[3] = { 60, 60, 24 }, MASK[3] = { 63, 63, 31 };
    uint8_t *r = s->rtc;
    if (r[4] & 0x40) return;                                   /* stopped */
    /* values past the end (a game can write them) count up to the register's size */
    while (seconds && (r[0] > 59 || r[1] > 59 || r[2] > 23)) {
        int k = 0;
        seconds--;
        for (; k < 3; k++) {
            r[k] = (uint8_t)((r[k] + 1) & MASK[k]);
            if (r[k] != WRAP[k]) break;
            r[k] = 0;
        }
        if (k == 3 && ++r[3] == 0) { if (r[4] & 1) r[4] |= 0x80; r[4] ^= 1; }
    }
    uint64_t t = r[0] + 60u * (r[1] + 60u * (uint64_t)r[2]) + seconds;
    uint64_t days = (r[3] | (r[4] & 1) << 8) + t / 86400;
    if (!seconds) return;
    r[0] = (uint8_t)(t % 60); r[1] = (uint8_t)(t / 60 % 60); r[2] = (uint8_t)(t / 3600 % 24);
    r[3] = (uint8_t)days;
    r[4] = (uint8_t)((r[4] & 0xC0) | (days > 511 ? 0x80 : 0) | (days >> 8 & 1));
}
static void rtc_sync(GbSys *s) {
    uint64_t n = (s->real_clock - s->rtc_at) / GB_CPU_HZ;
    s->rtc_at += n * GB_CPU_HZ;
    rtc_add(s, n);
}

/* ---------------- memory map ---------------- */
static int wram_at(const GbSys *s, uint16_t a) {
    int bank = s->color ? s->io[0x70] & 7 : 1;
    a &= 0x1FFF;
    return a < 0x1000 ? a : (bank ? bank : 1) * 0x1000 + (a - 0x1000);
}

/* registers that only a Game Boy Color has */
static uint8_t cgb_read(GbSys *s, uint8_t r) {
    if (r == 0x4D && s->cgb) return (uint8_t)(0x7E | s->double_speed << 7 | s->key1_armed);
    if ((r == 0x76 || r == 0x77) && s->cgb) { apu_sync(s); return gb_apu_read(&s->apu, (uint16_t)(0xFF00 | r)); }
    if (!s->color) return 0xFF;
    switch (r) {
    case 0x4F: return (uint8_t)(s->io[r] | 0xFE);
    case 0x55: return (uint8_t)((s->hdma_on ? 0 : 0x80) | ((s->hdma_left - 1) & 0x7F));
    case 0x56: return (uint8_t)((s->io[r] & 0xC1) | 0x3E);     /* infrared: nobody there */
    case 0x68: case 0x6A: return (uint8_t)(s->io[r] | 0x40);
    case 0x69: return s->bg_pal[s->io[0x68] & 63];
    case 0x6B: return s->obj_pal[s->io[0x6A] & 63];
    case 0x6C: return (uint8_t)(s->io[r] | 0xFE);
    case 0x70: return (uint8_t)(s->io[r] | 0xF8);
    case 0x72: case 0x73: case 0x74: return s->io[r];
    case 0x75: return (uint8_t)(s->io[r] | 0x8F);
    }
    return 0xFF;
}

static void cgb_write(GbSys *s, uint8_t r, uint8_t v) {
    if (r == 0x4D && s->cgb) { s->key1_armed = v & 1; return; }
    if (!s->color) return;
    switch (r) {
    case 0x51: s->hdma_from = (uint16_t)((s->hdma_from & 0xFF) | v << 8); return;
    case 0x52: s->hdma_from = (uint16_t)((s->hdma_from & 0xFF00) | (v & 0xF0)); return;
    case 0x53: s->hdma_to = (uint16_t)((s->hdma_to & 0xFF) | v << 8); return;
    case 0x54: s->hdma_to = (uint16_t)((s->hdma_to & 0xFF00) | (v & 0xF0)); return;
    case 0x55: hdma_start(s, v); return;
    case 0x69: case 0x6B: {
        uint8_t *at = &s->io[r - 1];
        gb_video_sync(s);
        (r == 0x69 ? s->bg_pal : s->obj_pal)[*at & 63] = v;
        if (*at & 0x80) *at = (uint8_t)(0x80 | ((*at + 1) & 63));
        return;
    }
    }
    s->io[r] = v;
}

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
    case 0x02: return (uint8_t)(s->io[2] | (s->color ? 0x7C : 0x7E));
    case 0x04: return (uint8_t)(s->div >> 8);
    case 0x05: return s->tima;
    case 0x06: return s->tma;
    case 0x07: return (uint8_t)(s->tac | 0xF8);
    case 0x0F: return (uint8_t)(s->io[0x0F] | 0xE0);
    case 0x41:
        return (uint8_t)(0x80 | (s->io[0x41] & 0x78) | gb_video_status(s));
    case 0x44: return (uint8_t)s->ly;
    case 0x03: case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: return 0xFF;
    }
    if (r >= 0x4C) return cgb_read(s, r);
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
    case 0x05:                                                /* around a reload: cancels it, or is too late */
        if (s->tima_state != 2) { s->tima = v; s->tima_state = 0; }
        return;
    case 0x06:
        s->tma = v;
        if (s->tima_state == 2) s->tima = v;
        return;
    case 0x07: {
        int was = (s->tac & 4) && (s->div & (1u << TIMA_BIT[s->tac & 3]));
        s->tac = v & 7;
        if (was && !((v & 4) && (s->div & (1u << TIMA_BIT[v & 3])))) tima_inc(s);
        return;
    }
    case 0x40: {
        int old = s->io[0x40];
        gb_video_sync(s);
        s->io[0x40] = v;
        if ((old ^ v) & 0x80) gb_video_power(s, v >> 7);
        return;
    }
    case 0x41:
        if (!s->cgb && (s->mode != 3 || s->ly == s->io[0x45])) {       /* a DMG enables all of them for a moment */
            s->io[0x41] = 0x78;
            gb_video_stat(s);
        }
        s->io[0x41] = v;
        gb_video_stat(s);
        return;
    case 0x42: case 0x43: case 0x47: case 0x48: case 0x49: case 0x4A: case 0x4B:
        gb_video_sync(s);
        break;
    case 0x44: return;
    case 0x45: s->io[0x45] = v; gb_video_stat(s); return;
    case 0x46:                                                /* starts after one more cycle */
        s->dma_again = oam_busy(s);
        s->dma_from = (uint16_t)((v >= 0xE0 ? v - 0x20 : v) << 8);
        s->dma_at = GB_DMA_LENGTH + 1;
        s->dma_wait = 1;
        break;
    }
    if (r >= 0x4C) { cgb_write(s, r, v); return; }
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

static uint8_t cart_read(GbSys *s, uint16_t a) {
    if (!s->ram_on) return 0xFF;
    if (s->mbc == 3 && s->ram_bank >= 8) return s->ram_bank <= 12 ? s->rtc_latch[s->ram_bank - 8] : 0xFF;
    if (s->mbc == 2) return (uint8_t)(s->eram[a & 0x1FF] | 0xF0);
    return s->eram[(s->ram_bank % s->ram_banks) * 0x2000 + (a - 0xA000)];
}

static void cart_write(GbSys *s, uint16_t a, uint8_t v) {
    if (!s->ram_on) return;
    s->ram_dirty = 1;
    if (s->mbc == 3 && s->ram_bank >= 8) {
        static const uint8_t BITS[5] = { 0x3F, 0x3F, 0x1F, 0xFF, 0xC1 };
        int k = s->ram_bank - 8;
        if (k > 4) return;
        rtc_sync(s);
        if (k == 0) s->rtc_at = s->real_clock;
        s->rtc[k] = s->rtc_latch[k] = v & BITS[k];
        return;
    }
    if (s->mbc == 2) { s->eram[a & 0x1FF] = v & 15; return; }
    s->eram[(s->ram_bank % s->ram_banks) * 0x2000 + (a - 0xA000)] = v;
}

static uint8_t bus_read(void *user, uint16_t a) {
    GbSys *s = user;
    if (a < 0x8000 && s->seen) note_read(s, a);
    if (a < 0x4000) {
        size_t off = (size_t)s->low_bank * 0x4000 + a;
        return off < s->rom_size ? s->rom[off] : 0xFF;
    }
    if (a < 0x8000) {
        size_t off = (size_t)s->rom_bank * 0x4000 + (a - 0x4000);
        return off < s->rom_size ? s->rom[off] : 0xFF;
    }
    if (a < 0xA000) return s->vram[(s->color ? (s->io[0x4F] & 1) << 13 : 0) | (a - 0x8000)];
    if (a < 0xC000) return cart_read(s, a);
    if (a < 0xFE00) return s->wram[wram_at(s, a)];             /* E000: an echo of it */
    if (a < 0xFEA0) return oam_busy(s) ? 0xFF : s->oam[a - 0xFE00];
    if (a < 0xFF00) return 0xFF;
    if (a < 0xFF80) return io_read(s, a);
    if (a < 0xFFFF) return s->hram[a - 0xFF80];
    return s->ie;
}

/* the cartridge's bank registers */
static void bank_write(GbSys *s, uint16_t a, uint8_t v) {
    int bank;
    if (s->mbc && (s->mbc == 2 ? a < 0x4000 && !(a & 0x100) : a < 0x2000)) {
        s->ram_on = s->ram_always || (v & 15) == 10;
        return;
    }
    switch (s->mbc) {
    case 1:
        if (a >= 0x2000 && a < 0x4000) s->bank_lo = (v & 0x1F) ? v & 0x1F : 1;
        else if (a >= 0x4000 && a < 0x6000) s->bank_hi = v & 3;
        else if (a >= 0x6000) s->mbc1_mode = v & 1;
        else return;
        bank = s->bank_hi << 5 | s->bank_lo;
        s->ram_bank = s->mbc1_mode ? s->bank_hi : 0;
        s->low_bank = s->mbc1_mode && s->banks > 32 ? (s->bank_hi << 5) % s->banks : 0;
        break;
    case 2:
        if (a >= 0x4000 || !(a & 0x100)) return;
        bank = (v & 15) ? v & 15 : 1;
        break;
    case 3:
        if (a >= 0x4000 && a < 0x6000) s->ram_bank = v & 15;
        if (a >= 0x6000) {                                     /* 0, then 1: copy the clock */
            if (v == 1 && !s->bank_hi) { rtc_sync(s); memcpy(s->rtc_latch, s->rtc, 5); }
            s->bank_hi = v != 0;
        }
        if (a < 0x2000 || a >= 0x4000) return;
        bank = s->banks > 128 ? v : v & 0x7F;
        if (!bank) bank = 1;
        break;
    case 5:                                                   /* 9 bits, bank 0 allowed */
        if (a >= 0x2000 && a < 0x3000) s->bank_lo = v;
        else if (a >= 0x3000 && a < 0x4000) s->bank_hi = v & 1;
        else {
            if (a < 0x4000 || a >= 0x6000) return;
            int motor = s->rom[0x147] >= 0x1C;
            s->ram_bank = v & (motor ? 7 : 15);
            s->rumble = motor && (v & 8);
            return;
        }
        s->rom_bank = s->banks ? (s->bank_hi << 8 | s->bank_lo) % s->banks : 0;
        return;
    default:
        if (a < 0x2000 || a >= 0x4000) return;
        bank = s->is_gbs ? v : v & 0x1F;
        if (!bank) bank = 1;
    }
    s->rom_bank = s->banks ? bank % s->banks : 1;
    if (!s->mbc && s->rom_bank == 0 && s->banks > 1) s->rom_bank = 1;
}

static void bus_write(void *user, uint16_t a, uint8_t v) {
    GbSys *s = user;
    if (a < 0x8000) { bank_write(s, a, v); return; }
    if (a < 0xA000) { gb_video_sync(s); s->vram[(s->color ? (s->io[0x4F] & 1) << 13 : 0) | (a - 0x8000)] = v; return; }
    if (a < 0xC000) { cart_write(s, a, v); return; }
    if (a < 0xFE00) { s->wram[wram_at(s, a)] = v; return; }
    if (a < 0xFEA0) { if (!oam_busy(s)) s->oam[a - 0xFE00] = v; return; }
    if (a < 0xFF00) return;
    if (a < 0xFF80) { io_write(s, a, v); return; }
    if (a < 0xFFFF) { s->hram[a - 0xFF80] = v; return; }
    s->ie = v;
}

/* ---------------- reset / loading ---------------- */
static void choose_machine(GbSys *s) {
    int flag = !s->is_gbs && s->rom_size > 0x143 ? s->rom[0x143] & 0x80 : 0;
    s->cgb = s->is_gbs ? s->cgb_pref > 0 || (s->gbs.tac & 0x80) : s->cgb_pref ? s->cgb_pref > 0 : flag != 0;
    s->color = s->cgb && (s->is_gbs || flag);
    s->gba = s->cgb && !s->is_gbs && s->cgb_pref == 2;
    gb_apu_set_model(&s->apu, s->cgb ? GB_MODEL_CGB : GB_MODEL_DMG);
}

/* the registers as the boot ROM leaves them */
static void boot_state(GbSys *s) {
    static const uint8_t DMG[8] = { 0x01, 0xB0, 0x00, 0x13, 0x00, 0xD8, 0x01, 0x4D },
                         CGB[8] = { 0x11, 0x80, 0x00, 0x00, 0xFF, 0x56, 0x00, 0x0D };
    const uint8_t *r = s->cgb && !s->is_gbs ? CGB : DMG;
    GbCpu *c = &s->cpu;
    c->a = r[0]; c->f = r[1]; c->b = r[2]; c->c = r[3]; c->d = r[4]; c->e = r[5]; c->h = r[6]; c->l = r[7];
    if (s->gba) { c->b = 0x01; c->f = 0x00; }                 /* the GBA's boot ROM ends with INC B */
}

static void reset(GbSys *s, int sample_rate) {
    uint8_t *rom = s->rom;
    size_t size = s->rom_size;
    int16_t *pcm = s->pcm;
    int cap = s->pcm_cap, is_gbs = s->is_gbs, cgb_pref = s->cgb_pref;
    GbsInfo info = s->gbs;
    uint8_t *seen = s->seen;
    uint16_t *screen = s->screen, colors[3][4];
    static const uint16_t GRAY[4] = { 0x7FFF, 0x56B5, 0x294A, 0x0000 };
    memcpy(colors, s->dmg_colors, sizeof colors);
    if (!(colors[0][0] | colors[0][1] | colors[0][2] | colors[0][3]))
        for (int i = 0; i < 12; i++) colors[i / 4][i % 4] = GRAY[i % 4];
    memset(s, 0, sizeof *s);
    s->screen = screen;
    memcpy(s->dmg_colors, colors, sizeof colors);
    s->seen = seen;
    s->rom = rom; s->rom_size = size; s->pcm = pcm; s->pcm_cap = cap;
    s->is_gbs = is_gbs; s->gbs = info; s->cgb_pref = cgb_pref;
    s->banks = (int)((size + 0x3FFF) / 0x4000);
    s->rom_bank = s->bank_lo = 1;
    int type = !is_gbs && size > 0x147 ? rom[0x147] : 0;
    s->mbc = type >= 0x19 && type <= 0x1E ? 5 : type >= 0x0F && type <= 0x13 ? 3 :
             type == 5 || type == 6 ? 2 : type >= 1 && type <= 3 ? 1 : 0;
    static const uint8_t RAM_BANKS[6] = { 0, 1, 1, 4, 16, 8 };
    int ram = !is_gbs && size > 0x149 && rom[0x149] < 6 ? RAM_BANKS[rom[0x149]] : 0;
    s->ram_always = !s->mbc || (!ram && s->mbc != 2);          /* none declared: be generous */
    s->ram_on = s->ram_always;
    s->ram_banks = ram ? ram : 4;
    s->sample_rate = sample_rate;
    gb_cpu_init(&s->cpu, s, bus_read, bus_write, tick);
    s->cpu.stop = stop;
    gb_apu_init(&s->apu, sample_rate);
    choose_machine(s);
    boot_state(s);
    memset(s->bg_pal, 0xFF, sizeof s->bg_pal);
    memset(s->obj_pal, 0xFF, sizeof s->obj_pal);
    s->io[0x47] = 0xFC; s->io[0x48] = s->io[0x49] = 0xFF;
    s->io[0x40] = 0x91;                                       /* LCD on, as after boot */
    s->io[0x0F] = 0xE1;
    s->div = 0xABCC;
    gb_video_place(s);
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
    gb_video_place(s);
    s->pcm_len = 0;
}

void gb_sys_set_cgb(GbSys *s, int on) {
    s->cgb_pref = on > 1 ? 2 : on > 0 ? 1 : on < 0 ? -1 : 0;
    if (s->ripped) {                                           /* the sound only: the music comes from a running game */
        s->cgb = s->color || on > 0;
        gb_apu_set_model(&s->apu, s->cgb ? GB_MODEL_CGB : GB_MODEL_DMG);
        return;
    }
    choose_machine(s);
    if (!s->real_clock) boot_state(s);
}

void gb_sys_set_keys(GbSys *s, int keys) {
    int fresh = keys & ~s->keys;
    if (((fresh & 15) && !(s->io[0] & 0x10)) || ((fresh >> 4) && !(s->io[0] & 0x20))) s->io[0x0F] |= 0x10;
    s->keys = (uint8_t)keys;
}

int gb_sys_supported(const GbSys *s) {
    int type = s->is_gbs || s->rom_size < 0x148 ? 0 : s->rom[0x147];
    return s->mbc || type == 0 || type == 8 || type == 9;
}

void gb_sys_restart(GbSys *s) {
    if (!s->rom || s->is_gbs || s->ripped) return;
    uint8_t *ram = malloc(sizeof s->eram), rtc[5];
    rtc_sync(s);
    memcpy(rtc, s->rtc, 5);
    if (ram) memcpy(ram, s->eram, sizeof s->eram);
    else return;
    int dirty = s->ram_dirty;
    reset(s, s->sample_rate);
    memcpy(s->eram, ram, sizeof s->eram);
    memcpy(s->rtc, rtc, 5);
    s->ram_dirty = dirty;
    free(ram);
}

/* ---------------- battery saves ---------------- */
static void put_le(uint8_t *p, uint64_t v, int n) { for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> 8 * i); }
static uint64_t get_le(const uint8_t *p, int n) { uint64_t v = 0; while (n--) v = v << 8 | p[n]; return v; }

static size_t save_ram(const GbSys *s) {
    static const uint8_t BATTERY[] = { 0x03, 0x06, 0x09, 0x0F, 0x10, 0x13, 0x1B, 0x1E };
    if (!s->rom || s->is_gbs || s->rom_size < 0x150) return 0;
    int type = s->rom[0x147];
    for (size_t i = 0; i < sizeof BATTERY; i++)
        if (type == BATTERY[i]) return type == 6 ? 512 : s->rom[0x149] == 1 ? 0x800 :
                                       s->rom[0x149] ? (size_t)s->ram_banks * 0x2000 : 0;
    return 0;
}
static int has_clock(const GbSys *s) { return s->rom && !s->is_gbs && s->rom_size >= 0x150 && (s->rom[0x147] == 0x0F || s->rom[0x147] == 0x10); }

size_t gb_sys_save(GbSys *s, uint8_t *out, int64_t now) {
    size_t n = save_ram(s), clock = has_clock(s) ? 48 : 0;
    if (!out) return n + clock;
    memcpy(out, s->eram, n);
    if (clock) {
        rtc_sync(s);
        for (int i = 0; i < 5; i++) { put_le(out + n + i * 4, s->rtc[i], 4); put_le(out + n + 20 + i * 4, s->rtc_latch[i], 4); }
        put_le(out + n + 40, (uint64_t)now, 8);
    }
    return n + clock;
}

void gb_sys_load_save(GbSys *s, const uint8_t *data, size_t size, int64_t now) {
    size_t n = save_ram(s);
    memcpy(s->eram, data, size < n ? size : n);
    if (!has_clock(s) || size < n + 44) return;
    for (int i = 0; i < 5; i++) { s->rtc[i] = data[n + i * 4]; s->rtc_latch[i] = data[n + 20 + i * 4]; }
    int64_t then = (int64_t)get_le(data + n + 40, size >= n + 48 ? 8 : 4);
    s->rtc_at = s->real_clock;
    if (then > 0 && now > then) rtc_add(s, (uint64_t)(now - then));    /* the time away */
}

static int take_sound(GbSys *s, int16_t *out, int frames) {
    if (out) memcpy(out, s->pcm, (size_t)frames * 4);
    s->pcm_len -= frames;
    memmove(s->pcm, s->pcm + 2 * frames, (size_t)s->pcm_len * 4);
    return frames;
}

int gb_sys_run_frame(GbSys *s, int16_t *out, int max) {
    uint64_t picture = s->video_frames, end = s->real_clock + GB_FRAME_CLOCKS + GB_LINE_CLOCKS;
    while (s->video_frames == picture && s->real_clock < end) {
        if (s->rip_step) s->rip_step(s);
        else gb_cpu_step(&s->cpu);
    }
    apu_sync(s);
    if (!s->pcm_len) return 0;
    int n = s->pcm_len;
    if (out && n > max) { take_sound(s, out, max); n = max; s->pcm_len = 0; return n; }
    return take_sound(s, out, n);
}

void gb_sys_run(GbSys *s, int16_t *out, int frames) {
    apu_sync(s);
    while (s->pcm_len < frames) {
        if (s->rip_step) s->rip_step(s);
        else gb_cpu_step(&s->cpu);
        apu_sync(s);
    }
    take_sound(s, out, frames);
}

void gb_sys_free(GbSys *s) {
    free(s->rom); free(s->pcm); free(s->seen); free(s->ripped);
    s->ripped = NULL; s->rip_start = NULL; s->rip_step = NULL;
    s->rom = NULL; s->rom_size = 0; s->seen = NULL;
    s->pcm = NULL; s->pcm_len = s->pcm_cap = 0;   /* the GbSys can be loaded again */
}
