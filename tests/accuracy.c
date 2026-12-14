/* tests/accuracy.c - Game Boy sound hardware accuracy tests.
 *
 * Ports of the cases in blargg's dmg_sound test ROMs (01-08, 11), from
 * their published source (github.com/retrio/gb-test-roms, dmg_sound/).
 * The ROMs need a CPU, so each case is re-expressed in C against the APU:
 * same register writes, same expected outcome. Timing is exact: the APU
 * renders at 1048576 Hz, i.e. 4 CPU clocks per output frame.
 *
 * Plus a few checks of documented behaviour the ROMs don't isolate:
 * duty patterns, LFSR periods, wave sample buffer, envelope.
 */
#include "../gbapu.h"
#include <stdio.h>
#include <string.h>

static int failures, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

enum { NR10 = 0xFF10, NR11, NR12, NR13, NR14, NR21 = 0xFF16, NR22, NR23, NR24,
       NR30 = 0xFF1A, NR31, NR32, NR33, NR34, NR41 = 0xFF20, NR42, NR43, NR44,
       NR50 = 0xFF24, NR51, NR52, WAVE = 0xFF30 };

#define RATE_T 1048576                 /* 4 clocks per frame */
static GbApu A;
static int16_t junk[2 * 8192];

static void clocks(long n) {           /* advance n CPU clocks (multiple of 4) */
    for (long f = n / 4; f > 0; ) {
        int k = f > 8192 ? 8192 : (int)f;
        gb_apu_render(&A, junk, k);
        f -= k;
    }
}
static void delay_apu(int n) { clocks(16384L * n); }          /* n length clocks */
static void wr(int addr, int v) { gb_apu_write(&A, (uint16_t)addr, (uint8_t)v); }
static int  rd(int addr) { return gb_apu_read(&A, (uint16_t)addr); }
static int  status(int mask) { return rd(NR52) & mask; }

static void boot(int model) {
    gb_apu_init(&A, RATE_T);
    gb_apu_set_model(&A, model);
}

/* sync to just after a length clock (as blargg's sync_apu, uses square 2) */
static void sync_apu(void) {
    wr(NR24, 0x00); wr(NR21, 0x3E); wr(NR22, 0x08); wr(NR24, 0xC0);
    for (int i = 0; status(2) && i < 100000; i++) clocks(4);
}
/* sync to just after a sweep clock (as blargg's sync_sweep, uses square 1) */
static void sync_sweep(void) {
    wr(NR10, 0x11); wr(NR12, 0x08); wr(NR13, 0xFF); wr(NR14, 0x83);
    for (int i = 0; status(1) && i < 100000; i++) clocks(4);
}
/* clocks until the channel(s) in mask turn off (or -1) */
static long time_to_off(int mask, long max) {
    long t = 0;
    while (status(mask)) { if (t >= max) return -1; clocks(4); t += 4; }
    return t;
}
/* blargg's get_len_a: count length periods until the channel turns off */
static int get_len(int mask) {
    int n = 0;
    while (status(mask) && n < 300) { clocks(16384); n++; }
    return n;
}

/* per-channel register access, like blargg's "wchn n,value" */
static int ch_cur;
static const int MAXLEN[4] = { 64, 64, 256, 64 };
static void wchn(int reg, int v) { wr(NR10 + ch_cur * 5 + reg, v & 0xFF); }
static int  chan_on(void) { return status(1 << ch_cur); }
static void dac_on(void) { wchn(0, 0x80); wchn(2, 0x08); }

/* ===================== 01-registers ===================== */
static const uint8_t MASKS[0x30] = {
    0x80,0x3F,0x00,0xFF,0xBF, 0xFF,0x3F,0x00,0xFF,0xBF, 0x7F,0xFF,0x9F,0xFF,0xBF,
    0xFF,0xFF,0x00,0x00,0xBF, 0x00,0x00,0x70, 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0 };

static int regs_clear(void) {
    for (int a = NR10; a < NR52; a++) if (rd(a) != MASKS[a - NR10]) return 0;
    return 1;
}
static void fill_regs(int v) { for (int a = NR10; a < NR52; a++) wr(a, v); }

static void test_01_registers(void) {
    boot(GB_MODEL_DMG);
    int bad = -1;
    for (int d = 0; d < 256 && bad < 0; d++)
        for (int a = NR10; a < WAVE + 16; a++) {
            if (a == NR52) continue;
            wr(a, d);
            if (rd(a) != (MASKS[a - NR10] | d)) { bad = a; break; }
            wr(NR51, 0); wr(NR30, 0);
        }
    CHECK(bad < 0, "01-2 register read-back (first bad addr %04X)", bad);

    wr(NR52, 0x00);
    CHECK(rd(NR52) == 0x70, "01-3 NR52 off reads 70, got %02X", rd(NR52));
    wr(NR52, 0xFF);
    CHECK(rd(NR52) == 0xF0, "01-3 NR52 on reads F0, got %02X", rd(NR52));

    for (int i = 0; i < 16; i++) wr(WAVE + i, 0x37);
    wr(NR52, 0x00);
    int ok = 1;
    for (int i = 0; i < 16; i++) ok &= rd(WAVE + i) == 0x37;
    CHECK(ok, "01-4 power off leaves wave RAM alone");
    wr(NR52, 0x80);

    fill_regs(0xFF); wr(NR52, 0x00); wr(NR52, 0x80);
    CHECK(regs_clear(), "01-5 power off clears registers");
    wr(NR52, 0x00); fill_regs(0xFF); wr(NR52, 0x80);
    CHECK(regs_clear(), "01-6 writes ignored while off");
    wr(NR52, 0x00);
    CHECK(regs_clear(), "01-7 reads work while off");
}

/* ===================== 02-len ctr ===================== */
static void len_begin(void) {
    sync_apu();
    clocks(2048 * 4);
    wchn(4, 0x40);
    wchn(1, -4);
    wchn(4, 0xC0);
}
static int almost_off(void) {          /* on now, off after one more length clock */
    int was = chan_on();
    delay_apu(1);
    return was && !chan_on();
}

static void test_02_len_ctr(void) {
    for (ch_cur = 0; ch_cur < 4; ch_cur++) {
        boot(GB_MODEL_DMG);
        dac_on();
        int m = MAXLEN[ch_cur];
        len_begin(); delay_apu(3);
        CHECK(almost_off(), "02-2 ch%d length reaching 0 clears status", ch_cur + 1);
        len_begin(); wchn(1, -10); delay_apu(9);
        CHECK(almost_off(), "02-3 ch%d length reloadable any time", ch_cur + 1);
        len_begin(); wchn(1, 0); clocks(16384L * (m - 1));
        CHECK(almost_off(), "02-4 ch%d loading 0 means maximum", ch_cur + 1);
        len_begin(); delay_apu(1); wchn(4, 0xC0); delay_apu(2);
        CHECK(almost_off(), "02-5 ch%d trigger doesn't affect length", ch_cur + 1);
        len_begin(); delay_apu(4); wchn(4, 0xC0); clocks(16384L * (m - 1));
        CHECK(almost_off(), "02-6 ch%d trigger treats 0 length as maximum", ch_cur + 1);
        len_begin(); delay_apu(4); wchn(4, 0x00); wchn(4, 0x80); wchn(4, 0x40); clocks(16384L * (m - 1));
        CHECK(almost_off(), "02-7 ch%d trigger with length disabled converts 0 to max", ch_cur + 1);
        len_begin(); delay_apu(4);
        int off1 = !chan_on();
        wchn(4, 0);
        CHECK(off1 && !chan_on(), "02-8 ch%d disabling length doesn't re-enable", ch_cur + 1);
        len_begin(); wchn(4, 0); delay_apu(4); wchn(4, 0x40); delay_apu(3);
        CHECK(almost_off(), "02-9 ch%d disabling length stops clocking", ch_cur + 1);
        len_begin(); delay_apu(4); off1 = !chan_on(); wchn(1, -2);
        CHECK(off1 && !chan_on(), "02-10 ch%d reloading doesn't re-enable", ch_cur + 1);
        len_begin(); delay_apu(4); wchn(1, -8); delay_apu(4); wchn(4, 0xC0); delay_apu(3);
        CHECK(almost_off(), "02-11 ch%d disabled channel still clocks length", ch_cur + 1);
        len_begin(); delay_apu(4); wchn(1, 0); delay_apu(32); wchn(4, 0xC0); clocks(16384L * (m - 33));
        CHECK(almost_off(), "02-12 ch%d disabled channel converts 0 load to max", ch_cur + 1);
        len_begin(); delay_apu(2);
        int was = chan_on();
        wchn(0, 0x00); wchn(2, 0x07);
        CHECK(was && !chan_on(), "02-13 ch%d DAC off disables at once", ch_cur + 1);
        len_begin(); wchn(0, 0x00); wchn(2, 0x07); wchn(4, 0x80);
        CHECK(!chan_on(), "02-14 ch%d DAC off prevents enable on trigger", ch_cur + 1);
        wchn(0, 0x80); wchn(2, 0x10);
        len_begin(); delay_apu(2);
        was = chan_on();
        wchn(0, 0x00); wchn(2, 0x00);
        int off2 = !chan_on();
        wchn(0, 0x80); wchn(2, 0x10);
        CHECK(was && off2 && !chan_on(), "02-15 ch%d DAC on doesn't re-enable", ch_cur + 1);
        wchn(2, 0x11);
        len_begin(); wchn(1, -20); delay_apu(19);
        CHECK(almost_off(), "02-16 ch%d volume reaching 0 doesn't disable", ch_cur + 1);
    }
}

/* ===================== 03-trigger ===================== */
static void trig_begin(void) { sync_apu(); wchn(1, -60); wchn(4, 0x80); }
static int  trig_len(int delay) {      /* blargg's end / end_nodelay */
    if (delay) clocks(8192 + 1024);
    wchn(4, 0xC0);
    return get_len(1 << ch_cur);
}

static void test_03_trigger(void) {
    for (ch_cur = 0; ch_cur < 4; ch_cur++) {
        boot(GB_MODEL_DMG);
        dac_on();
        int m = MAXLEN[ch_cur], n;
        trig_begin(); wchn(1, -2); clocks(8256); wchn(4, 0x40);
        n = trig_len(0); CHECK(n == 2, "03-2 ch%d enable in 2nd half doesn't clock (len %d)", ch_cur + 1, n);
        trig_begin(); wchn(1, -2); clocks(7900); wchn(4, 0x40);
        n = trig_len(0); CHECK(n == 1, "03-3 ch%d enable in 1st half clocks (len %d)", ch_cur + 1, n);
        trig_begin(); wchn(4, 0x40); wchn(1, -2); wchn(4, 0x40); wchn(4, 0x00); wchn(4, 0x00);
        n = trig_len(1); CHECK(n == 2, "03-4 ch%d only enabling clocks (len %d)", ch_cur + 1, n);
        trig_begin(); wchn(1, -1); wchn(4, 0x40);
        CHECK(!chan_on(), "03-5 ch%d clock to zero disables", ch_cur + 1);
        trig_begin(); wchn(1, -1); wchn(4, 0x40); wchn(4, 0); wchn(4, 0x40); wchn(4, 0); wchn(4, 0x40);
        n = trig_len(1); CHECK(n == m, "03-6 ch%d zero length isn't clocked (len %d)", ch_cur + 1, n);
        trig_begin(); wchn(1, -1); wchn(4, 0x40); wchn(4, 0x00); wchn(4, 0x80); clocks(8192);
        wchn(4, 0x40); delay_apu(2);
        n = trig_len(0); CHECK(n == m - 2, "03-7 ch%d trigger un-freezes length (len %d)", ch_cur + 1, n);
        trig_begin(); wchn(1, -1); wchn(4, 0x40); wchn(4, 0x00); wchn(4, 0xC0);
        n = trig_len(0); CHECK(n == m - 1, "03-8 ch%d un-freezing trigger clocks (len %d)", ch_cur + 1, n);
        trig_begin(); wchn(1, -1); wchn(4, 0x40); wchn(4, 0xC0);
        n = trig_len(0); CHECK(n == m - 1, "03-8b ch%d un-freezing trigger clocks (len %d)", ch_cur + 1, n);
        trig_begin(); wchn(1, -1); wchn(4, 0xC0);
        n = trig_len(0); CHECK(n == m - 1, "03-9 ch%d trigger on length 1 clocks twice (len %d)", ch_cur + 1, n);
        trig_begin(); wchn(1, 0); clocks(8192); wchn(4, 0x80);
        n = trig_len(0); CHECK(n == m, "03-10 ch%d trigger leaves length (len %d)", ch_cur + 1, n);
        trig_begin(); wchn(1, 0); wchn(4, 0x80);
        n = trig_len(1); CHECK(n == m, "03-10b ch%d (len %d)", ch_cur + 1, n);
        trig_begin(); wchn(1, -2); wchn(4, 0x80);
        n = trig_len(1); CHECK(n == 2, "03-10c ch%d (len %d)", ch_cur + 1, n);
        trig_begin(); wchn(0, 0x00); wchn(2, 0x07); wchn(1, -1); wchn(4, 0xC0);
        wchn(0, 0x80); wchn(2, 0x08); wchn(4, 0x80);
        n = trig_len(1); CHECK(n == m - 1, "03-11 ch%d DAC off doesn't stop trigger effects (len %d)", ch_cur + 1, n);
        sync_apu();
        wchn(0, 0); wchn(4, 0); wchn(1, -1); wchn(4, 0x40); wchn(4, 0); wchn(4, 0x40);
        wchn(4, 0x80); wchn(4, 0x40); wchn(4, 0); wchn(4, 0x40);
        wchn(0, 0x80); wchn(4, 0xC0);
        clocks(16384L * (m - 3));
        CHECK(almost_off(), "03-12 ch%d trigger effects while disabled", ch_cur + 1);
        dac_on();
    }
}

/* ===================== 04-sweep ===================== */
static void sw_begin(void) { sync_sweep(); wr(NR14, 0x40); wr(NR11, -0x21); wr(NR12, 0x08); }
static int  sw_almost_off(void) { int was = status(1); delay_apu(1); return was && !status(1); }

static void test_04_sweep(void) {
    boot(GB_MODEL_DMG);
    sw_begin(); wr(NR10, 0x01); wr(NR13, 0xFF); wr(NR14, 0xC7);
    int a = !status(1);
    sw_begin(); wr(NR10, 0x11); wr(NR13, 0xFF); wr(NR14, 0xC7);
    CHECK(a && !status(1), "04-2 shift>0 calculates on trigger");
    sw_begin(); wr(NR10, 0x10); wr(NR13, 0xFF); wr(NR14, 0xC7); delay_apu(1);
    CHECK(sw_almost_off(), "04-3 shift=0 doesn't calculate on trigger");
    sw_begin(); wr(NR10, 0x00); wr(NR13, 0xFF); wr(NR14, 0xC7); delay_apu(0x20);
    CHECK(sw_almost_off(), "04-4 period=0 doesn't calculate");
    sw_begin(); wr(NR10, 0x11); wr(NR13, 0x00); wr(NR14, 0xC5); delay_apu(1);
    CHECK(sw_almost_off(), "04-5 calculates again after updating");
    sw_begin(); wr(NR10, 0x02); wr(NR13, 0x67); wr(NR14, 0xC6);
    CHECK(!status(1), "04-6 calculation > 7FF disables");
    sw_begin(); wr(NR10, 0x01); wr(NR13, 0x55); wr(NR14, 0xC5); delay_apu(0x20);
    CHECK(sw_almost_off(), "04-7 calculation <= 7FF doesn't disable");
    sw_begin(); wr(NR10, 0x10); wr(NR13, 0xFF); wr(NR14, 0xC3); delay_apu(2); wr(NR10, 0x11); delay_apu(1);
    CHECK(sw_almost_off(), "04-8 shift=0 period>0: trigger enables");
    sw_begin(); wr(NR10, 0x01); wr(NR13, 0xFF); wr(NR14, 0xC3); delay_apu(15); wr(NR10, 0x11);
    CHECK(sw_almost_off(), "04-9 shift>0 period=0: trigger enables");
    sw_begin(); wr(NR10, 0x08); wr(NR13, 0xFF); wr(NR14, 0xC3); wr(NR10, 0x11); delay_apu(0x20);
    CHECK(sw_almost_off(), "04-10 shift=0 period=0: trigger disables sweep");
    sw_begin(); wr(NR10, 0x10); wr(NR13, 0xFF); wr(NR14, 0xC3); delay_apu(0x20);
    CHECK(sw_almost_off(), "04-11 shift=0 doesn't update");
    sw_begin(); wr(NR10, 0x01); wr(NR13, 0x00); wr(NR14, 0xC5); delay_apu(0x20);
    CHECK(sw_almost_off(), "04-12 period=0 doesn't update");
}

/* ===================== 05-sweep details ===================== */
static void swd_begin(void) { sync_sweep(); wr(NR14, 0x40); wr(NR11, -0x20); wr(NR12, 0x08); }

static void test_05_sweep_details(void) {
    boot(GB_MODEL_DMG);
    swd_begin(); wr(NR10, 0x11); wr(NR13, 0x00); wr(NR14, 0xC2); delay_apu(1);
    wr(NR10, 0x01); delay_apu(3); wr(NR10, 0x11); delay_apu(0x11);
    CHECK(sw_almost_off(), "05-2 timer treats period 0 as 8");
    swd_begin(); wr(NR10, 0x12); wr(NR13, 0x04); wr(NR14, 0x80); wr(NR13, 0x00); delay_apu(0x39);
    CHECK(sw_almost_off(), "05-3 private copy of frequency on trigger");
    swd_begin(); wr(NR10, 0x09); wr(NR13, 0x00); wr(NR14, 0xC0); delay_apu(2); wr(NR10, 0x10);
    CHECK(!status(1), "05-4 leaving negate after calculation disables");
    swd_begin(); wr(NR10, 0x10); wr(NR13, 0x00); wr(NR14, 0xC0); delay_apu(2);
    wr(NR10, 0x18); delay_apu(2); wr(NR10, 0x10);
    CHECK(!status(1), "05-5 leaving negate after it maybe changed freq disables");
    swd_begin(); wr(NR10, 0x1F); wr(NR14, 0xC0); delay_apu(2);
    wr(NR10, 0x18); wr(NR13, 0x00); wr(NR14, 0xC0); delay_apu(1);
    wr(NR10, 0x10); delay_apu(1); wr(NR10, 0x0F); delay_apu(2); wr(NR10, 0x10); delay_apu(2);
    wr(NR10, 0x1F); delay_apu(18); wr(NR10, 0x79); delay_apu(5);
    CHECK(sw_almost_off(), "05-6 leaving negate any other way doesn't disable");
    swd_begin(); clocks(2048 * 4); wr(NR10, 0x1C); wr(NR13, 0xB0); wr(NR14, 0x85); delay_apu(2);
    wr(NR10, 0x01); wr(NR14, 0xC5); delay_apu(0x1F);
    CHECK(sw_almost_off(), "05-7 subtract uses two's complement");
    swd_begin(); wr(NR10, 0x1C); wr(NR13, 0xB1); wr(NR14, 0x85); delay_apu(2);
    wr(NR10, 0x01); wr(NR14, 0xC5);
    CHECK(!status(1), "05-8 subtract two's complement, upper bound");
    swd_begin(); wr(NR10, 0x74); wr(NR13, 0x06); wr(NR14, 0x85); delay_apu(14);
    wr(NR13, 0x06); delay_apu(13); wr(NR10, 0x11); wr(NR14, 0x85);
    CHECK(sw_almost_off(), "05-9 frequency updates only when period reloads");
}

/* ===================== 06-overflow on trigger ===================== */
static void test_06_overflow(void) {
    static const int HIGHEST[7] = { 0x555, 0x666, 0x71C, 0x787, 0x7C1, 0x7E0, 0x7F0 };
    boot(GB_MODEL_DMG);
    wr(NR12, 8);
    for (int shift = 1; shift <= 7; shift++) {
        wr(NR10, shift);
        int f;
        for (f = 0x7FF; f >= 0; f--) {
            wr(NR13, f & 0xFF); wr(NR14, 0x80 | f >> 8);
            clocks(160);
            if (status(1)) break;
        }
        CHECK(f == HIGHEST[shift - 1], "06 shift %d: highest freq not overflowing %03X, want %03X",
              shift, f, HIGHEST[shift - 1]);
    }
}

/* ===================== 07-len sweep period sync ===================== */
static void test_07_periods(void) {
    long t;
    boot(GB_MODEL_DMG);
    sync_apu(); wr(NR14, 0x40); wr(NR11, 0x3F); wr(NR12, 0x08); wr(NR14, 0xC0);
    t = time_to_off(1, 40000);
    CHECK(t >= 16384 - 64 && t <= 16384, "07-2 length period = 16384 clocks (%ld)", t);
    sync_sweep(); wr(NR10, 0x10); wr(NR12, 0x08); wr(NR13, 0xFF); wr(NR14, 0x87);
    t = time_to_off(1, 80000);
    CHECK(t >= 32768 - 64 && t <= 32768, "07-3 sweep period = 32768 clocks (%ld)", t);
    sync_sweep(); wr(NR14, 0x40); wr(NR11, 0x3F); wr(NR12, 0x08); wr(NR14, 0xC0);
    t = time_to_off(1, 40000);
    CHECK(t >= 16384 - 64 && t <= 16384, "07-4 sweep clock synced with length (%ld)", t);

    /* power-on resets the step counter, not the 8192-clock divider phase */
    struct { int off, pre, mid; long want; const char *what; } P[] = {
        { 0, 0, 0, 16384, "no power cycle" },
        { 1, 0, 0, 8192,  "power cycle right after a length clock" },
        { 0, 1, 0, 8192,  "no cycle, half period later" },
        { 1, 1, 0, 8192,  "power cycle half period later" },
        { 1, 0, 1, 8192,  "off for half a period" },
    };
    for (size_t i = 0; i < sizeof P / sizeof P[0]; i++) {
        sync_apu();
        if (P[i].pre) clocks(8192);
        if (P[i].off) wr(NR52, 0x00);
        if (P[i].mid) clocks(8192);
        wr(NR52, 0x80); wr(NR14, 0x40); wr(NR11, -1); wr(NR12, 8); wr(NR14, 0xC0);
        t = time_to_off(1, 40000);
        CHECK(t >= P[i].want - 64 && t <= P[i].want, "07-5 %s: next length clock in %ld, want ~%ld",
              P[i].what, t, P[i].want);
    }
    /* finer than blargg's ROM can measure: the phase survives a power cycle */
    sync_apu(); clocks(4000); wr(NR52, 0x00); wr(NR52, 0x80);
    wr(NR14, 0x40); wr(NR11, -1); wr(NR12, 8); wr(NR14, 0xC0);
    t = time_to_off(1, 40000);
    CHECK(t >= 8192 - 4000 - 64 && t <= 8192 - 4000, "07-5b power-on keeps the 8192-clock phase (%ld)", t);
    for (int i = 0; i < 2; i++) {
        sync_sweep();
        if (i) delay_apu(1);
        wr(NR52, 0x00); wr(NR52, 0x80);
        wr(NR10, 0x11); wr(NR12, 8); wr(NR13, 0x00); wr(NR14, 0x84);
        t = time_to_off(1, 80000);
        CHECK(t >= 24576 - 64 && t <= 24576, "07-6 power-up resets sweep divider (%ld)", t);
    }
}

/* ===================== 08-len ctr during power ===================== */
static void test_08_power_lengths(void) {
    static const int LOADED[4] = { 0x11, 0x22, 0x44, 0x33 };
    for (int model = GB_MODEL_DMG; model <= GB_MODEL_CGB; model++) {
        boot(model);
        sync_apu();
        fill_regs(0);
        wr(NR41, -0x33); wr(NR31, -0x44); wr(NR11, -0x11); wr(NR21, -0x22);
        clocks(8192);
        wr(NR22, 8); wr(NR24, 0xC0); wr(NR12, 8); wr(NR14, 0xC0);
        wr(NR30, 0x80); wr(NR34, 0xC0); wr(NR42, 8); wr(NR44, 0xC0);
        wr(NR52, 0x00);
        wr(NR22, 8); wr(NR24, 0xC0); wr(NR12, 8); wr(NR14, 0xC0);
        wr(NR30, 0x80); wr(NR34, 0xC0); wr(NR42, 8); wr(NR44, 0xC0);
        clocks(RATE_T);                                      /* 250 ms */
        wr(NR52, 0x80);
        clocks(2048 * 4);
        int got[4];
        wr(NR22, 8); wr(NR24, 0xC0); got[1] = get_len(2);
        wr(NR12, 8); wr(NR14, 0xC0); got[0] = get_len(1);
        wr(NR30, 0x80); wr(NR34, 0xC0); got[2] = get_len(4);
        wr(NR42, 8); wr(NR44, 0xC0); got[3] = get_len(8);
        for (int c = 0; c < 4; c++) {
            int want = model == GB_MODEL_DMG ? LOADED[c] : MAXLEN[c];
            CHECK(got[c] >= want - 1 && got[c] <= want, "08 %s ch%d length after power cycle %d, want ~%d",
                  model == GB_MODEL_DMG ? "DMG" : "CGB", c + 1, got[c], want);
        }
    }
}

/* ===================== 11-regs after power ===================== */
static void test_11_regs_after_power(void) {
    boot(GB_MODEL_DMG);
    sync_apu();
    fill_regs(0xFF);
    wr(NR52, 0x00); wr(NR41, -0x12); wr(NR12, 0xF0); clocks(RATE_T * 4 / 10);
    wr(NR52, 0x80);
    sync_apu(); wr(NR14, 0x80);
    CHECK(!status(1), "11-2 power off clears NR12");
    sync_apu(); wr(NR10, 0x11); wr(NR12, 0x08); wr(NR14, 0x80); delay_apu(20);
    CHECK(status(1), "11-3 power off clears NR13");
    sync_apu(); clocks(8192); wr(NR42, 0x08); wr(NR44, 0xC0); delay_apu(0x11);
    int on = status(8);
    delay_apu(1);
    CHECK(on && !status(8), "11-4 power off doesn't affect NR41 (written while off)");
}

/* ===================== documented behaviour ===================== */
static void test_duty(void) {
    static const char *PAT[4] = { "00000001", "10000001", "10000111", "01111110" };
    for (int d = 0; d < 4; d++) {
        boot(GB_MODEL_CGB);
        wr(NR12, 0xF0); wr(NR11, d << 6); wr(NR13, 0); wr(NR14, 0x80);   /* freq 0: 8192 clocks/step */
        char got[9];
        clocks(4096);
        for (int s = 0; s < 8; s++) { got[s] = (rd(0xFF76) & 15) ? '1' : '0'; clocks(8192); }
        got[8] = 0;
        CHECK(!strcmp(got, PAT[d]), "duty %d pattern %s, want %s", d, got, PAT[d]);
    }
}

static void test_lfsr(void) {
    for (int w7 = 0; w7 < 2; w7++) {
        boot(GB_MODEL_DMG);
        wr(NR42, 0xF0); wr(NR43, w7 << 3); wr(NR44, 0x80);       /* 8 clocks per LFSR step */
        int period = w7 ? 127 : 32767, mask = w7 ? 0x7F : 0x7FFF;
        clocks(8L * 200);                                        /* settle */
        int s0 = A.ch[3].lfsr & mask;
        clocks(8L * (period - 1));
        int early = (A.ch[3].lfsr & mask) == s0;
        clocks(8);
        CHECK(!early && (A.ch[3].lfsr & mask) == s0, "LFSR %s-bit period %d", w7 ? "7" : "15", period);
    }
    boot(GB_MODEL_DMG);
    wr(NR42, 0xF0); wr(NR43, 0xE0); wr(NR44, 0x80);
    int s = A.ch[3].lfsr;
    clocks(1 << 20);
    CHECK(A.ch[3].lfsr == s, "noise shift 14+ doesn't clock the LFSR");
}

static void test_wave(void) {
    boot(GB_MODEL_CGB);
    wr(WAVE, 0x5A);
    for (int i = 1; i < 16; i++) wr(WAVE + i, 0xFF);
    wr(NR30, 0x80); wr(NR32, 0x20); wr(NR33, 0x00); wr(NR34, 0x80);   /* 4096 clocks/sample */
    CHECK((rd(0xFF77) & 15) == 0, "wave: buffer not refilled on trigger");
    clocks(4096 + 6 + 2);
    CHECK((rd(0xFF77) & 15) == 0xA, "wave: first sample played is sample 1 (got %X)", rd(0xFF77) & 15);
    clocks(4096);
    CHECK((rd(0xFF77) & 15) == 0xF, "wave: then sample 2");
    static const int SHIFTED[4] = { 0, 15, 7, 3 };
    for (int code = 0; code < 4; code++) {
        wr(NR32, code << 5);
        CHECK((rd(0xFF77) & 15) == SHIFTED[code], "wave volume code %d -> %d", code, SHIFTED[code]);
    }
}

static void test_envelope(void) {
    boot(GB_MODEL_DMG);
    sync_apu();
    wr(NR12, 0xF1); wr(NR14, 0x80);              /* vol 15, down, period 1: 64 Hz */
    clocks(65536 * 3);
    CHECK(A.ch[0].vol == 12, "envelope: 3 steps in 3/64 s (vol %d)", A.ch[0].vol);
    clocks(65536L * 20);
    CHECK(A.ch[0].vol == 0, "envelope stops at 0");
    wr(NR12, 0xE9); wr(NR14, 0x80);              /* vol 14, up */
    clocks(65536L * 5);
    CHECK(A.ch[0].vol == 15, "envelope stops at 15");
    wr(NR12, 0x70); wr(NR14, 0x80);              /* period 0: constant */
    clocks(65536L * 5);
    CHECK(A.ch[0].vol == 7, "envelope period 0 is constant");
}

int main(void) {
    test_01_registers();
    test_02_len_ctr();
    test_03_trigger();
    test_04_sweep();
    test_05_sweep_details();
    test_06_overflow();
    test_07_periods();
    test_08_power_lengths();
    test_11_regs_after_power();
    test_duty();
    test_lfsr();
    test_wave();
    test_envelope();
    printf("%d/%d accuracy checks passed\n", checks - failures, checks);
    return failures != 0;
}
