/* gbcpu.c - Game Boy CPU (Sharp SM83) emulator. */
#include "gbcpu.h"

enum { FZ = 0x80, FN = 0x40, FH = 0x20, FC = 0x10 };

#define HL ((uint16_t)(c->h << 8 | c->l))
#define BC ((uint16_t)(c->b << 8 | c->c))
#define DE ((uint16_t)(c->d << 8 | c->e))

/* ---------------- bus with timing ---------------- */
static void idle(GbCpu *c) { c->clocks += 4; c->tick(c->user, 4); }
static uint8_t rd(GbCpu *c, uint16_t a) { idle(c); return c->read(c->user, a); }
static void wr(GbCpu *c, uint16_t a, uint8_t v) { idle(c); c->write(c->user, a, v); }

static uint8_t fetch(GbCpu *c) {
    uint8_t v = rd(c, c->pc);
    if (c->halt_bug) c->halt_bug = 0;      /* HALT bug: PC fails to advance once */
    else c->pc++;
    return v;
}
static uint16_t fetch16(GbCpu *c) { uint8_t lo = fetch(c); return (uint16_t)(lo | fetch(c) << 8); }

static void push(GbCpu *c, uint16_t v) {
    idle(c);
    wr(c, --c->sp, (uint8_t)(v >> 8));
    wr(c, --c->sp, (uint8_t)v);
}
static uint16_t pop(GbCpu *c) {
    uint8_t lo = rd(c, c->sp++);
    return (uint16_t)(lo | rd(c, c->sp++) << 8);
}

static void set_hl(GbCpu *c, uint16_t v) { c->h = (uint8_t)(v >> 8); c->l = (uint8_t)v; }
static void set_bc(GbCpu *c, uint16_t v) { c->b = (uint8_t)(v >> 8); c->c = (uint8_t)v; }
static void set_de(GbCpu *c, uint16_t v) { c->d = (uint8_t)(v >> 8); c->e = (uint8_t)v; }

/* r index: 0 B 1 C 2 D 3 E 4 H 5 L 6 (HL) 7 A */
static uint8_t get_r(GbCpu *c, int i) {
    switch (i) {
    case 0: return c->b; case 1: return c->c; case 2: return c->d; case 3: return c->e;
    case 4: return c->h; case 5: return c->l; case 6: return rd(c, HL); default: return c->a;
    }
}
static void set_r(GbCpu *c, int i, uint8_t v) {
    switch (i) {
    case 0: c->b = v; break; case 1: c->c = v; break; case 2: c->d = v; break; case 3: c->e = v; break;
    case 4: c->h = v; break; case 5: c->l = v; break; case 6: wr(c, HL, v); break; default: c->a = v;
    }
}
/* rr index for 16-bit ops: 0 BC 1 DE 2 HL 3 SP */
static uint16_t get_rr(GbCpu *c, int i) {
    return i == 0 ? BC : i == 1 ? DE : i == 2 ? HL : c->sp;
}
static void set_rr(GbCpu *c, int i, uint16_t v) {
    if (i == 0) set_bc(c, v); else if (i == 1) set_de(c, v); else if (i == 2) set_hl(c, v); else c->sp = v;
}
static int cond(GbCpu *c, int cc) {        /* NZ Z NC C */
    switch (cc) {
    case 0: return !(c->f & FZ); case 1: return (c->f & FZ) != 0;
    case 2: return !(c->f & FC); default: return (c->f & FC) != 0;
    }
}

/* ---------------- ALU ---------------- */
static void alu(GbCpu *c, int op, uint8_t v) {
    int a = c->a, cy = (c->f & FC) ? 1 : 0, r;
    switch (op) {
    case 0: case 1:                                   /* ADD ADC */
        if (op == 0) cy = 0;
        r = a + v + cy;
        c->f = (uint8_t)(((r & 0xFF) ? 0 : FZ) | (((a & 15) + (v & 15) + cy) > 15 ? FH : 0) | (r > 255 ? FC : 0));
        c->a = (uint8_t)r;
        break;
    case 2: case 3: case 7:                           /* SUB SBC CP */
        if (op != 3) cy = 0;
        r = a - v - cy;
        c->f = (uint8_t)(((r & 0xFF) ? 0 : FZ) | FN | ((a & 15) < (v & 15) + cy ? FH : 0) | (r < 0 ? FC : 0));
        if (op != 7) c->a = (uint8_t)r;
        break;
    case 4: c->a &= v; c->f = (uint8_t)((c->a ? 0 : FZ) | FH); break;
    case 5: c->a ^= v; c->f = c->a ? 0 : FZ; break;
    case 6: c->a |= v; c->f = c->a ? 0 : FZ; break;
    }
}

static uint8_t inc8(GbCpu *c, uint8_t v) {
    uint8_t r = (uint8_t)(v + 1);
    c->f = (uint8_t)((c->f & FC) | (r ? 0 : FZ) | ((v & 15) == 15 ? FH : 0));
    return r;
}
static uint8_t dec8(GbCpu *c, uint8_t v) {
    uint8_t r = (uint8_t)(v - 1);
    c->f = (uint8_t)((c->f & FC) | (r ? 0 : FZ) | FN | ((v & 15) == 0 ? FH : 0));
    return r;
}
static void add_hl(GbCpu *c, uint16_t v) {
    unsigned hl = HL, r = hl + v;
    c->f = (uint8_t)((c->f & FZ) | (((hl & 0xFFF) + (v & 0xFFF)) > 0xFFF ? FH : 0) | (r > 0xFFFF ? FC : 0));
    set_hl(c, (uint16_t)r);
    idle(c);
}
/* SP + signed e: flags from the low byte, Z and N cleared */
static uint16_t sp_plus(GbCpu *c, uint8_t e) {
    uint16_t sp = c->sp;
    c->f = (uint8_t)((((sp & 15) + (e & 15)) > 15 ? FH : 0) | (((sp & 0xFF) + e) > 0xFF ? FC : 0));
    return (uint16_t)(sp + (int8_t)e);
}

static void daa(GbCpu *c) {
    int a = c->a, corr = 0, carry = 0;
    if ((c->f & FH) || (!(c->f & FN) && (a & 15) > 9)) corr |= 0x06;
    if ((c->f & FC) || (!(c->f & FN) && a > 0x99)) { corr |= 0x60; carry = 1; }
    a = (c->f & FN) ? a - corr : a + corr;
    c->a = (uint8_t)a;
    c->f = (uint8_t)((c->a ? 0 : FZ) | (c->f & FN) | (carry ? FC : 0));
}

/* rotates/shifts (CB 00-3F, and the A forms) */
static uint8_t shift_op(GbCpu *c, int op, uint8_t v) {
    int cy = (c->f & FC) ? 1 : 0, out = 0;
    uint8_t r = 0;
    switch (op) {
    case 0: out = v >> 7; r = (uint8_t)(v << 1 | out); break;            /* RLC  */
    case 1: out = v & 1;  r = (uint8_t)(v >> 1 | out << 7); break;       /* RRC  */
    case 2: out = v >> 7; r = (uint8_t)(v << 1 | cy); break;             /* RL   */
    case 3: out = v & 1;  r = (uint8_t)(v >> 1 | cy << 7); break;        /* RR   */
    case 4: out = v >> 7; r = (uint8_t)(v << 1); break;                  /* SLA  */
    case 5: out = v & 1;  r = (uint8_t)((v >> 1) | (v & 0x80)); break;   /* SRA  */
    case 6: out = 0;      r = (uint8_t)(v << 4 | v >> 4); break;         /* SWAP */
    case 7: out = v & 1;  r = (uint8_t)(v >> 1); break;                  /* SRL  */
    }
    c->f = (uint8_t)((r ? 0 : FZ) | (out ? FC : 0));
    return r;
}

static void cb_op(GbCpu *c) {
    uint8_t op = fetch(c);
    int r = op & 7, b = (op >> 3) & 7;
    uint8_t v = get_r(c, r);
    switch (op >> 6) {
    case 0: set_r(c, r, shift_op(c, b, v)); break;
    case 1: c->f = (uint8_t)((c->f & FC) | FH | ((v >> b) & 1 ? 0 : FZ)); break;   /* BIT */
    case 2: set_r(c, r, (uint8_t)(v & ~(1 << b))); break;                          /* RES */
    case 3: set_r(c, r, (uint8_t)(v | 1 << b)); break;                             /* SET */
    }
}

/* ---------------- interrupts ---------------- */
static int pending(GbCpu *c) {
    return c->read(c->user, 0xFFFF) & c->read(c->user, 0xFF0F) & 0x1F;
}

static void dispatch(GbCpu *c) {
    c->ime = 0;
    idle(c); idle(c);
    idle(c);
    wr(c, --c->sp, (uint8_t)(c->pc >> 8));
    int p = pending(c);                       /* IE may change during the push */
    wr(c, --c->sp, (uint8_t)c->pc);
    if (!p) { c->pc = 0; return; }            /* cancelled: jumps to 0000 */
    int bit = 0;
    while (!(p >> bit & 1)) bit++;
    c->write(c->user, 0xFF0F, (uint8_t)(c->read(c->user, 0xFF0F) & ~(1 << bit)));
    c->pc = (uint16_t)(0x40 + bit * 8);
}

/* ---------------- step ---------------- */
int gb_cpu_step(GbCpu *c) {
    uint64_t start = c->clocks;
    if (c->halted) {
        if (!pending(c)) { idle(c); return 4; }
        c->halted = 0;
    }
    if (c->ime && pending(c)) { dispatch(c); return (int)(c->clocks - start); }
    int enable = c->ime_next;                  /* EI takes effect after the next instruction */
    c->ime_next = 0;

    uint8_t op = fetch(c);
    switch (op) {
    case 0x00: break;                                                    /* NOP */
    case 0x10: fetch(c); if (c->stop) c->stop(c->user); break;         /* STOP */
    case 0x76:                                                           /* HALT */
        if (!c->ime && pending(c)) {
            if (enable) c->pc--;             /* EI; HALT: the interrupt returns to the HALT */
            else c->halt_bug = 1;
        }
        else c->halted = 1;
        break;
    case 0xF3: c->ime = 0; enable = 0; break;                            /* DI */
    case 0xFB: c->ime_next = 1; break;                                   /* EI */
    case 0xCB: cb_op(c); break;

    /* 8-bit loads */
    case 0x02: wr(c, BC, c->a); break;
    case 0x12: wr(c, DE, c->a); break;
    case 0x22: wr(c, HL, c->a); set_hl(c, (uint16_t)(HL + 1)); break;
    case 0x32: wr(c, HL, c->a); set_hl(c, (uint16_t)(HL - 1)); break;
    case 0x0A: c->a = rd(c, BC); break;
    case 0x1A: c->a = rd(c, DE); break;
    case 0x2A: c->a = rd(c, HL); set_hl(c, (uint16_t)(HL + 1)); break;
    case 0x3A: c->a = rd(c, HL); set_hl(c, (uint16_t)(HL - 1)); break;
    case 0x06: case 0x0E: case 0x16: case 0x1E: case 0x26: case 0x2E: case 0x36: case 0x3E:
        set_r(c, op >> 3, fetch(c)); break;                              /* LD r,n */
    case 0xE0: wr(c, (uint16_t)(0xFF00 | fetch(c)), c->a); break;
    case 0xF0: c->a = rd(c, (uint16_t)(0xFF00 | fetch(c))); break;
    case 0xE2: wr(c, (uint16_t)(0xFF00 | c->c), c->a); break;
    case 0xF2: c->a = rd(c, (uint16_t)(0xFF00 | c->c)); break;
    case 0xEA: wr(c, fetch16(c), c->a); break;
    case 0xFA: c->a = rd(c, fetch16(c)); break;

    /* 16-bit loads */
    case 0x01: case 0x11: case 0x21: case 0x31: set_rr(c, op >> 4, fetch16(c)); break;
    case 0x08: { uint16_t a = fetch16(c); wr(c, a, (uint8_t)c->sp); wr(c, (uint16_t)(a + 1), (uint8_t)(c->sp >> 8)); break; }
    case 0xF9: c->sp = HL; idle(c); break;
    case 0xF8: { uint16_t v = sp_plus(c, fetch(c)); set_hl(c, v); idle(c); break; }
    case 0xC5: push(c, BC); break;
    case 0xD5: push(c, DE); break;
    case 0xE5: push(c, HL); break;
    case 0xF5: push(c, (uint16_t)(c->a << 8 | c->f)); break;
    case 0xC1: set_bc(c, pop(c)); break;
    case 0xD1: set_de(c, pop(c)); break;
    case 0xE1: set_hl(c, pop(c)); break;
    case 0xF1: { uint16_t v = pop(c); c->a = (uint8_t)(v >> 8); c->f = (uint8_t)(v & 0xF0); break; }

    /* 8-bit arithmetic */
    case 0x04: case 0x0C: case 0x14: case 0x1C: case 0x24: case 0x2C: case 0x34: case 0x3C:
        set_r(c, op >> 3, inc8(c, get_r(c, op >> 3))); break;
    case 0x05: case 0x0D: case 0x15: case 0x1D: case 0x25: case 0x2D: case 0x35: case 0x3D:
        set_r(c, op >> 3, dec8(c, get_r(c, op >> 3))); break;
    case 0xC6: case 0xCE: case 0xD6: case 0xDE: case 0xE6: case 0xEE: case 0xF6: case 0xFE:
        alu(c, (op >> 3) & 7, fetch(c)); break;
    case 0x27: daa(c); break;
    case 0x2F: c->a = (uint8_t)~c->a; c->f |= FN | FH; break;
    case 0x37: c->f = (uint8_t)((c->f & FZ) | FC); break;
    case 0x3F: c->f = (uint8_t)((c->f & (FZ | FC)) ^ FC); break;
    case 0x07: c->a = shift_op(c, 0, c->a); c->f &= FC; break;           /* RLCA: Z cleared */
    case 0x0F: c->a = shift_op(c, 1, c->a); c->f &= FC; break;
    case 0x17: c->a = shift_op(c, 2, c->a); c->f &= FC; break;
    case 0x1F: c->a = shift_op(c, 3, c->a); c->f &= FC; break;

    /* 16-bit arithmetic */
    case 0x03: case 0x13: case 0x23: case 0x33: set_rr(c, op >> 4, (uint16_t)(get_rr(c, op >> 4) + 1)); idle(c); break;
    case 0x0B: case 0x1B: case 0x2B: case 0x3B: set_rr(c, op >> 4, (uint16_t)(get_rr(c, op >> 4) - 1)); idle(c); break;
    case 0x09: case 0x19: case 0x29: case 0x39: add_hl(c, get_rr(c, op >> 4)); break;
    case 0xE8: c->sp = sp_plus(c, fetch(c)); idle(c); idle(c); break;

    /* jumps and calls */
    case 0xC3: c->pc = fetch16(c); idle(c); break;
    case 0xE9: c->pc = HL; break;
    case 0xC2: case 0xCA: case 0xD2: case 0xDA: {
        uint16_t a = fetch16(c);
        if (cond(c, (op >> 3) & 3)) { c->pc = a; idle(c); }
        break;
    }
    case 0x18: { int8_t e = (int8_t)fetch(c); c->pc = (uint16_t)(c->pc + e); idle(c); break; }
    case 0x20: case 0x28: case 0x30: case 0x38: {
        int8_t e = (int8_t)fetch(c);
        if (cond(c, (op >> 3) & 3)) { c->pc = (uint16_t)(c->pc + e); idle(c); }
        break;
    }
    case 0xCD: { uint16_t a = fetch16(c); push(c, c->pc); c->pc = a; break; }
    case 0xC4: case 0xCC: case 0xD4: case 0xDC: {
        uint16_t a = fetch16(c);
        if (cond(c, (op >> 3) & 3)) { push(c, c->pc); c->pc = a; }
        break;
    }
    case 0xC9: c->pc = pop(c); idle(c); break;
    case 0xD9: c->pc = pop(c); idle(c); c->ime = 1; break;               /* RETI */
    case 0xC0: case 0xC8: case 0xD0: case 0xD8:
        idle(c);
        if (cond(c, (op >> 3) & 3)) { c->pc = pop(c); idle(c); }
        break;
    case 0xC7: case 0xCF: case 0xD7: case 0xDF: case 0xE7: case 0xEF: case 0xF7: case 0xFF:
        push(c, c->pc); c->pc = (uint16_t)(op & 0x38); break;

    default:
        if (op >= 0x40 && op < 0x80) set_r(c, (op >> 3) & 7, get_r(c, op & 7));   /* LD r,r' */
        else if (op >= 0x80 && op < 0xC0) alu(c, (op >> 3) & 7, get_r(c, op & 7));
        /* D3 DB DD E3 E4 EB EC ED F4 FC FD: illegal, the real CPU locks up */
        else { c->halted = 1; c->ime = 0; }
        break;
    }
    if (enable) c->ime = 1;
    return (int)(c->clocks - start);
}

void gb_cpu_init(GbCpu *c, void *user, uint8_t (*read)(void *, uint16_t),
                 void (*write)(void *, uint16_t, uint8_t), void (*tick)(void *, int)) {
    GbCpu z = {0};
    *c = z;
    c->user = user; c->read = read; c->write = write; c->tick = tick;
    c->a = 0x01; c->f = 0xB0; c->b = 0x00; c->c = 0x13;     /* DMG after the boot ROM */
    c->d = 0x00; c->e = 0xD8; c->h = 0x01; c->l = 0x4D;
    c->sp = 0xFFFE; c->pc = 0x0100;
}
