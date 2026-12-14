/* gbcpu.h - Game Boy CPU (Sharp SM83) emulator. Pure C99.
 *
 * M-cycle accurate: every memory access and internal delay calls tick()
 * with 4 clocks *before* the access happens, so the system can keep
 * timers and the APU exactly in step with the CPU.
 */
#ifndef GBCPU_H
#define GBCPU_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct GbCpu GbCpu;

struct GbCpu {
    uint8_t a, f, b, c, d, e, h, l;
    uint16_t sp, pc;
    int ime, ime_next;            /* IME, and "EI: enable after next instr" */
    int halted, halt_bug;
    uint64_t clocks;              /* total CPU clocks (4.194304 MHz)       */

    /* bus: plain accesses (the CPU does the ticking) */
    void *user;
    uint8_t (*read)(void *user, uint16_t addr);
    void    (*write)(void *user, uint16_t addr, uint8_t v);
    void    (*tick)(void *user, int clocks);
    void    (*stop)(void *user);          /* optional: STOP (CGB speed switch) */
};

/* Registers as after the DMG boot ROM (A=01, PC=0100...). */
void gb_cpu_init(GbCpu *c, void *user,
                 uint8_t (*read)(void *, uint16_t),
                 void (*write)(void *, uint16_t, uint8_t),
                 void (*tick)(void *, int));
/* Run one instruction (or interrupt dispatch, or one halted M-cycle).
 * Returns the clocks it took. Interrupts: IE at FFFF, IF at FF0F. */
int  gb_cpu_step(GbCpu *c);

#ifdef __cplusplus
}
#endif
#endif
