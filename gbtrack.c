/* gbtrack.c - LSDJ-style tracker / sound driver. No libm. */
#include "gbtrack.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 131072 / Hz for C-1 .. C-2 (MIDI 24..36), 16.16 fixed point */
static const int32_t PERIOD[13] = {
    262663462, 247921295, 234006542, 220872764, 208476128, 196775262,
    185731115, 175306829, 165467612, 156180629, 147414884, 139141122, 131331731 };
static const int8_t SINV[32] = {
    0, 25, 49, 71, 90, 106, 117, 125, 127, 125, 117, 106, 90, 71, 49, 25,
    0, -25, -49, -71, -90, -106, -117, -125, -127, -125, -117, -106, -90, -71, -49, -25 };
static const uint8_t SIN32[32] = {
    8, 9, 10, 12, 13, 14, 14, 15, 15, 15, 14, 14, 13, 12, 10, 9,
    8, 6, 5, 3, 2, 1, 1, 0, 0, 0, 1, 1, 2, 3, 5, 6 };
static const int NOISE_DIV[8] = {8, 16, 32, 48, 64, 80, 96, 112};
/* register block per channel: NRx0 address (NRx1 = +1, ... NRx4 = +4) */
static const uint16_t BASE[4] = {0xFF10, 0xFF15, 0xFF1A, 0xFF1F};

/* pitch at which the wave channel plays 32 samples per cycle at GBT_KIT_RATE
   (frequency register 1865) */
#define KIT_PITCH 16752

static int clampi(int x, int lo, int hi) { return x < lo ? lo : x > hi ? hi : x; }

const char *gbt_version(void) { return S8_VERSION; }

/* ================= pitch ================= */
/* pitch = MIDI note * 256 + fine. Returns 131072/Hz in 16.16. */
static int64_t period16(int pitch) {
    int p = pitch - 24 * 256, oct = 0;
    while (p < 0) { p += 12 * 256; oct--; }
    oct += p / (12 * 256);
    p %= 12 * 256;
    int semi = p >> 8, fine = p & 255;
    int64_t P = PERIOD[semi] + (((int64_t)(PERIOD[semi + 1] - PERIOD[semi]) * fine) >> 8);
    return oct >= 0 ? P >> oct : P << -oct;
}

/* 11-bit frequency register for pulse (131072/Hz) or wave (65536/Hz) */
static int freq_reg(int pitch, int wave) {
    int64_t P = period16(pitch);
    if (wave) P >>= 1;
    int64_t f = 2048 - ((P + 0x8000) >> 16);
    return f < 0 ? 0 : f > 2047 ? 2047 : (int)f;
}

/* note -> NR43: LFSR clock = 64 * note frequency, nearest on a log scale */
static void build_noise_map(GbtPlayer *p) {
    for (int m = 0; m < 128; m++) {
        double target = (double)period16(m * 256) / 65536.0 / 2.0;   /* CPU clocks */
        double best = 1e30;
        for (int s = 0; s < 14; s++)
            for (int r = 0; r < 8; r++) {
                double q = (double)(NOISE_DIV[r] << s);
                double ratio = q > target ? q / target : target / q;
                if (ratio < best) { best = ratio; p->noise_map[m] = (uint8_t)(s << 4 | r); }
            }
    }
}

/* ================= song building ================= */
void gbt_song_init(GbtSong *s) {
    memset(s, 0, sizeof *s);
    memset(s->song, GBT_NONE, sizeof s->song);
    for (int i = 0; i < GBT_NUM_CHAINS; i++) memset(s->chains[i].phrase, GBT_NONE, GBT_ROWS);
    for (int i = 0; i < GBT_NUM_PHRASES; i++)
        for (int r = 0; r < GBT_ROWS; r++) s->phrases[i].row[r].instr = GBT_NONE;
    for (int i = 0; i < GBT_NUM_TABLES; i++) memset(s->tables[i].vol, GBT_NONE, GBT_ROWS);
    for (int i = 0; i < GBT_NUM_GROOVES; i++) s->grooves[i].ticks[0] = 6;
    for (int i = 0; i < GBT_NUM_INSTR; i++) {
        GbtInstrument *in = &s->instr[i];
        in->envelope = 0xF0; in->volume = 1; in->duty = 2; in->pan = GBT_PAN_LR;
        in->table = GBT_NONE; in->wave_speed = 1; in->kit = GBT_NONE; in->kit2 = GBT_NONE;
    }
    uint8_t tri[32];
    gbt_wave_shape(tri, GBT_WAVE_TRIANGLE, 0);
    for (int i = 0; i < GBT_NUM_WAVES; i++) gbt_wave_set(s, i, tri);
    for (int i = 0; i < GBT_NUM_SYNTHS; i++) gbt_synth_default(&s->synths[i]);
    s->tempo = 128;
    s->format = 1;
}

/* --- tiny tokenizer --- */
static int is_sep(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '|' || c == ','; }
static int next_tok(const char **t, char *buf) {
    while (**t && is_sep(**t)) (*t)++;
    int n = 0;
    while (**t && !is_sep(**t)) { if (n < 7) buf[n++] = **t; (*t)++; }
    buf[n] = 0;
    return n;
}
static int hexd(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
#define HEX_EMPTY (-2)
static int hex2(const char *t) {           /* "--" -> HEX_EMPTY, error -> -1 */
    if (t[0] == '-' && t[1] == '-' && !t[2]) return HEX_EMPTY;
    int a = hexd(t[0]), b = a < 0 ? -1 : hexd(t[1]);
    return (b < 0 || t[2]) ? -1 : a * 16 + b;
}
static int parse_note(const char *t) {     /* "C-4" "C#4" "---" */
    static const int SEMI[7] = {9, 11, 0, 2, 4, 5, 7};  /* A..G */
    if (!strcmp(t, "---")) return 0;
    char l = t[0];
    if (l >= 'a' && l <= 'g') l = (char)(l - 32);
    if (l < 'A' || l > 'G' || (t[1] != '-' && t[1] != '#') || t[2] < '0' || t[2] > '9' || t[3]) return -1;
    int n = (t[2] - '0' + 1) * 12 + SEMI[l - 'A'] + (t[1] == '#');
    return n >= 1 && n <= 127 ? n : -1;
}
static int parse_cmd(const char *t, char *cmd, uint8_t *param) {
    if (!strcmp(t, "---")) { *cmd = 0; *param = 0; return 0; }
    char c = t[0];
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    int v = hex2(t + 1);
    if (c < 'A' || c > 'Z' || v < 0) return -1;
    *cmd = c; *param = (uint8_t)v;
    return 0;
}

int gbt_phrase(GbtSong *s, int id, const char *text) {
    if (id < 0 || id >= GBT_NUM_PHRASES) return 1;
    GbtPhrase *ph = &s->phrases[id];
    memset(ph, 0, sizeof *ph);
    for (int r = 0; r < GBT_ROWS; r++) ph->row[r].instr = GBT_NONE;
    char a[8], b[8], c[8];
    for (int r = 0; r <= GBT_ROWS; r++) {
        if (!next_tok(&text, a)) return 0;
        if (r == GBT_ROWS || !next_tok(&text, b) || !next_tok(&text, c)) return r + 1;
        GbtStep *st = &ph->row[r];
        int note = parse_note(a), ins = hex2(b);
        if (ins == HEX_EMPTY) ins = GBT_NONE;
        if (note < 0 || ins < 0 || (ins != GBT_NONE && ins >= GBT_NUM_INSTR) ||
            parse_cmd(c, &st->cmd, &st->param)) return r + 1;
        st->note = (uint8_t)note; st->instr = (uint8_t)ins;
    }
    return 0;
}

int gbt_chain(GbtSong *s, int id, const char *text) {
    if (id < 0 || id >= GBT_NUM_CHAINS) return 1;
    GbtChain *c = &s->chains[id];
    memset(c->phrase, GBT_NONE, GBT_ROWS);
    memset(c->transpose, 0, GBT_ROWS);
    char a[8], b[8];
    for (int r = 0; r <= GBT_ROWS; r++) {
        if (!next_tok(&text, a)) return 0;
        if (r == GBT_ROWS || !next_tok(&text, b)) return r + 1;
        int ph = hex2(a), tr = hex2(b);
        if (ph == HEX_EMPTY) ph = GBT_NONE;
        if (ph < 0 || tr < 0) return r + 1;
        c->phrase[r] = (uint8_t)ph;
        c->transpose[r] = (int8_t)(uint8_t)tr;
    }
    return 0;
}

int gbt_song_rows(GbtSong *s, int first, const char *text) {
    char t[8];
    for (int r = first; ; r++) {
        for (int ch = 0; ch < GBT_CHANNELS; ch++) {
            if (!next_tok(&text, t)) return ch ? r - first + 1 : 0;
            int c = hex2(t);
            if (c == HEX_EMPTY) c = GBT_NONE;
            if (r >= GBT_SONG_ROWS || c < 0 || (c != GBT_NONE && c >= GBT_NUM_CHAINS))
                return r - first + 1;
            s->song[r][ch] = (uint8_t)c;
        }
    }
}

void gbt_table_row(GbtSong *s, int table, int row, int vol, int transpose,
                   char cmd1, int param1, char cmd2, int param2) {
    GbtTable *t = &s->tables[table & 31];
    row &= 15;
    t->vol[row] = (uint8_t)(vol == GBT_NONE ? GBT_NONE : clampi(vol, 0, 15));
    t->transpose[row] = (int8_t)transpose;
    t->cmd[0][row] = cmd1; t->param[0][row] = (uint8_t)param1;
    t->cmd[1][row] = cmd2; t->param[1][row] = (uint8_t)param2;
}

void gbt_groove(GbtSong *s, int groove, const uint8_t *ticks, int n) {
    GbtGroove *g = &s->grooves[groove & 31];
    memset(g, 0, sizeof *g);
    for (int i = 0; i < n && i < GBT_ROWS; i++) g->ticks[i] = ticks[i];
}

/* ================= waves ================= */
void gbt_wave_set(GbtSong *s, int wave, const uint8_t smp[32]) {
    for (int i = 0; i < 16; i++)
        s->waves[wave & 255][i] = (uint8_t)((smp[2 * i] & 15) << 4 | (smp[2 * i + 1] & 15));
}

void gbt_wave_shape(uint8_t out[32], int shape, int param) {
    int width = param > 0 && param < 32 ? param : 16;
    for (int i = 0; i < 32; i++) {
        switch (shape) {
        case GBT_WAVE_SINE:     out[i] = SIN32[i]; break;
        case GBT_WAVE_TRIANGLE: out[i] = (uint8_t)(i < 16 ? i : 31 - i); break;
        case GBT_WAVE_SAW:      out[i] = (uint8_t)(i >> 1); break;
        default:                out[i] = i < width ? 15 : 0; break;
        }
    }
}

void gbt_wave_morph(GbtSong *s, int first, int frames, const uint8_t a[32], const uint8_t b[32]) {
    uint8_t w[32];
    for (int f = 0; f < frames; f++) {
        int t = frames > 1 ? f * 256 / (frames - 1) : 0;
        for (int i = 0; i < 32; i++) w[i] = (uint8_t)((a[i] * (256 - t) + b[i] * t + 128) >> 8);
        gbt_wave_set(s, first + f, w);
    }
}

/* ================= kits ================= */
void gbt_kit_clear(GbtSong *s, int kit) {
    if (kit >= 0 && kit < GBT_NUM_KITS) memset(&s->kits[kit], 0, sizeof s->kits[kit]);
}

static int kit_nibble(const GbtKit *k, int i) {
    return (k->data[i >> 1] >> ((i & 1) ? 0 : 4)) & 15;
}

/* source value at output sample i: linear interpolation when upsampling,
   box average (cheap anti-alias) when downsampling */
static double resample_at(const int16_t *x, int n, double step, int i) {
    double t = i * step;
    int j = (int)t;
    if (j >= n) j = n - 1;
    if (step <= 1.0) {
        double f = t - j, a = x[j], b = x[j + 1 < n ? j + 1 : n - 1];
        return a + (b - a) * f;
    }
    int j1 = (int)(t + step);
    if (j1 > n) j1 = n;
    if (j1 <= j) j1 = j + 1;
    double sum = 0;
    for (int k = j; k < j1; k++) sum += x[k];
    return sum / (j1 - j);
}

void gbt_kit_compact(GbtSong *s, int kit) {
    if (kit < 0 || kit >= GBT_NUM_KITS) return;
    GbtKit *k = &s->kits[kit];
    static uint8_t tmp[GBT_KIT_SAMPLES / 2];
    int used = 0;
    memset(tmp, 0, sizeof tmp);
    for (int sl = 0; sl < GBT_KIT_SLOTS; sl++) {
        if (!k->length[sl]) { k->start[sl] = 0; continue; }
        for (int i = 0; i < k->length[sl]; i++) {
            int v = kit_nibble(k, k->start[sl] + i), at = used + i;
            tmp[at >> 1] |= (uint8_t)((at & 1) ? v : v << 4);
        }
        k->start[sl] = (uint16_t)used;
        used += k->length[sl];
    }
    memcpy(k->data, tmp, sizeof tmp);
    k->used = (uint16_t)used;
}

void gbt_kit_remove(GbtSong *s, int kit, int slot) {
    if (kit < 0 || kit >= GBT_NUM_KITS || slot < 0 || slot >= GBT_KIT_SLOTS) return;
    s->kits[kit].length[slot] = 0;
    s->kits[kit].start[slot] = 0;
    memset(s->kits[kit].name[slot], 0, 4);
    memset(s->kits[kit].say[slot], 0, GBT_SAY_LEN);
    memset(s->kits[kit].link[slot], 0, GBT_LINK_LEN);
    gbt_kit_compact(s, kit);
}

void gbt_kit_name(GbtSong *s, int kit, int slot, const char *name) {
    if (kit < 0 || kit >= GBT_NUM_KITS || slot < 0 || slot >= GBT_KIT_SLOTS) return;
    char *n = s->kits[kit].name[slot];
    memset(n, 0, 4);
    for (int i = 0, j = 0; name && name[i] && j < 3; i++) {
        char c = name[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (c > ' ' && c < 127 && c != '#') n[j++] = c;
    }
}

int gbt_kit_copy(GbtSong *s, int kit, int slot, const GbtKit *from, int from_slot) {
    if (kit < 0 || kit >= GBT_NUM_KITS || slot < 0 || slot >= GBT_KIT_SLOTS ||
        from_slot < 0 || from_slot >= GBT_KIT_SLOTS || from == &s->kits[kit]) return -1;
    GbtKit *k = &s->kits[kit];
    int n = from->length[from_slot];
    gbt_kit_remove(s, kit, slot);                 /* reclaim the old sample */
    if (k->used + n > GBT_KIT_SAMPLES) return -1;
    for (int i = 0; i < n; i++) {
        int v = kit_nibble(from, from->start[from_slot] + i), at = k->used + i;
        uint8_t *b = &k->data[at >> 1];
        *b = (at & 1) ? (uint8_t)((*b & 0xF0) | v) : (uint8_t)((*b & 0x0F) | v << 4);
    }
    k->start[slot] = n ? k->used : 0;
    k->length[slot] = (uint16_t)n;
    k->used = (uint16_t)(k->used + n);
    memcpy(k->name[slot], from->name[from_slot], sizeof k->name[slot]);
    memcpy(k->say[slot], from->say[from_slot], GBT_SAY_LEN);
    memcpy(k->link[slot], from->link[from_slot], GBT_LINK_LEN);
    return 0;
}

int gbt_kit_sample(GbtSong *s, int kit, int slot, const int16_t *pcm, int len, int rate) {
    if (kit < 0 || kit >= GBT_NUM_KITS || slot < 0 || slot >= GBT_KIT_SLOTS ||
        !pcm || len <= 0 || rate <= 0) return -1;
    GbtKit *k = &s->kits[kit];
    if (k->length[slot]) {                        /* replacing: reclaim old space */
        k->length[slot] = 0;
        gbt_kit_compact(s, kit);
    }
    memset(k->say[slot], 0, GBT_SAY_LEN);         /* new sample: no longer those words */
    memset(k->link[slot], 0, GBT_LINK_LEN);
    double step = (double)rate / GBT_KIT_RATE;
    int n = (int)(len / step);
    if (n < 1) n = 1;
    if (k->used + n > GBT_KIT_SAMPLES) return -1;
    double peak = 1;
    for (int i = 0; i < n; i++) {
        double v = resample_at(pcm, len, step, i);
        if (v < 0) v = -v;
        if (v > peak) peak = v;
    }
    for (int i = 0; i < n; i++) {
        int q = clampi((int)(resample_at(pcm, len, step, i) / peak * 7.5 + 8.0), 0, 15);
        int at = k->used + i;
        uint8_t *b = &k->data[at >> 1];
        *b = (at & 1) ? (uint8_t)((*b & 0xF0) | q) : (uint8_t)((*b & 0x0F) | q << 4);
    }
    k->start[slot] = k->used;
    k->length[slot] = (uint16_t)n;
    k->used = (uint16_t)(k->used + n);
    return 0;
}

static uint32_t rd_le(const uint8_t *p, int n) {
    uint32_t v = 0;
    for (int i = n - 1; i >= 0; i--) v = v << 8 | p[i];
    return v;
}

/* one sample of a PCM or float .wav as int16 */
static int16_t wav_sample(const uint8_t *p, int bits, int is_float) {
    if (is_float) {                               /* IEEE 754 single, little-endian */
        union { uint32_t u; float f; } v = { rd_le(p, 4) };
        float x = v.f * 32768.0f;
        return (int16_t)(x != x ? 0 : x >= 32767.0f ? 32767 : x <= -32768.0f ? -32768 : (int)x);
    }
    switch (bits) {
    case 8:  return (int16_t)((p[0] - 128) * 256);
    case 16: return (int16_t)rd_le(p, 2);
    case 24: return (int16_t)rd_le(p + 1, 2);
    default: return (int16_t)rd_le(p + 2, 2);     /* 32 */
    }
}

int gbt_read_wav(const char *path, int16_t **pcm, int *rate) {
    *pcm = NULL;
    *rate = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = size > 12 ? malloc((size_t)size) : NULL;
    int ok = buf && fread(buf, 1, (size_t)size, f) == (size_t)size;
    fclose(f);
    if (!ok || memcmp(buf, "RIFF", 4) || memcmp(buf + 8, "WAVE", 4)) { free(buf); return -1; }

    int fmt = 0, chans = 0, srate = 0, bits = 0, ret = -1;
    for (long pos = 12; pos + 8 <= size; ) {
        uint32_t csize = rd_le(buf + pos + 4, 4);
        const uint8_t *d = buf + pos + 8;
        if (csize > (uint32_t)(size - pos - 8)) csize = (uint32_t)(size - pos - 8);   /* long is 32 bits on Windows */
        if (!memcmp(buf + pos, "fmt ", 4) && csize >= 16) {
            fmt = (int)rd_le(d, 2); chans = (int)rd_le(d + 2, 2);
            srate = (int)rd_le(d + 4, 4); bits = (int)rd_le(d + 14, 2);
            if (fmt == 0xFFFE && csize >= 26) fmt = (int)rd_le(d + 24, 2);   /* EXTENSIBLE */
        } else if (!memcmp(buf + pos, "data", 4)) {
            int is_float = fmt == 3 && bits == 32;
            if (!((fmt == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) || is_float) ||
                chans <= 0 || srate <= 0) break;
            int bps = bits / 8, frames = (int)(csize / (uint32_t)(bps * chans));
            int16_t *out = frames > 0 ? malloc((size_t)frames * 2 * sizeof *out) : NULL;
            if (out) {                            /* channels 1 and 2 (mono: both) */
                for (int i = 0; i < frames; i++) {
                    const uint8_t *fr = d + (size_t)i * chans * bps;
                    out[2 * i]     = wav_sample(fr, bits, is_float);
                    out[2 * i + 1] = chans > 1 ? wav_sample(fr + bps, bits, is_float) : out[2 * i];
                }
                *pcm = out;
                *rate = srate;
                ret = frames;
            }
            break;
        }
        pos += 8 + (long)csize + (csize & 1);
    }
    free(buf);
    return ret;
}

int gbt_kit_load_wav(GbtSong *s, int kit, int slot, const char *path) {
    int16_t *pcm;
    int rate, frames = gbt_read_wav(path, &pcm, &rate);
    if (frames <= 0) { free(pcm); return -1; }
    for (int i = 0; i < frames; i++)              /* mono, in place */
        pcm[i] = (int16_t)((pcm[2 * i] + pcm[2 * i + 1]) / 2);
    int ret = gbt_kit_sample(s, kit, slot, pcm, frames, rate);
    free(pcm);
    if (!ret) {                                   /* name after the file */
        const char *base = strrchr(path, '/');
        char nm[4] = {0};
        int j = 0;
        for (const char *q = base ? base + 1 : path; *q && *q != '.' && j < 3; q++)
            if ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9'))
                nm[j++] = *q;
        gbt_kit_name(s, kit, slot, nm);
    }
    return ret;
}

/* --- built-in drum synthesis (no libm) --- */
static double psin(double ph) {                 /* parabolic sine, ph in cycles */
    double x = ph - (double)(long long)ph;
    if (x < 0) x += 1;
    double t = x * 2;
    return t < 1 ? 4 * t * (1 - t) : -4 * (t - 1) * (2 - t);
}
static uint32_t drum_rng = 0x12345678u;
static double rnoise(void) {
    drum_rng = drum_rng * 1664525u + 1013904223u;
    return (double)((drum_rng >> 8) & 0xFFFF) / 32768.0 - 1.0;
}
static double decay(double tau) { return 1.0 - 1.0 / (tau * GBT_KIT_RATE); }

static int synth_drum(int16_t *out, int kind) {
    const double R = GBT_KIT_RATE;
    static const double LEN[GBT_KIT_BUILTIN_COUNT] = {.35, .25, .07, .35, .25, .30, .30, .05};
    int n = (int)(LEN[kind] * R);
    double ph = 0, env = 1, env2 = 1, sweep = 1, prev = 0, lp = 0;
    for (int i = 0; i < n; i++) {
        double v = 0, t = i / R, nz = rnoise(), hp = nz - prev;
        prev = nz;
        switch (kind) {
        case GBT_KIT_KICK:
            ph += (45 + 110 * sweep) / R; sweep *= decay(.035);
            v = psin(ph) * env + (i < 20 ? nz * .4 : 0); env *= decay(.16);
            break;
        case GBT_KIT_SNARE:
            ph += 185 / R;
            v = psin(ph) * env * .6 + hp * env2 * .5; env *= decay(.05); env2 *= decay(.09);
            break;
        case GBT_KIT_CLHAT: v = hp * env; env *= decay(.015); break;
        case GBT_KIT_OPHAT: v = hp * env; env *= decay(.12);  break;
        case GBT_KIT_CLAP: {
            lp += (hp - lp) * .5;                               /* band-ish noise */
            double e = t < .03 ? (t - (int)(t / .01) * .01 < .004 ? 1 : .2)
                               : env2;
            if (t >= .03) env2 *= decay(.07);
            v = lp * e * 1.5;
            break;
        }
        case GBT_KIT_TOMLO: case GBT_KIT_TOMHI: {
            double lo = kind == GBT_KIT_TOMLO ? 90 : 150;
            ph += (lo + lo * .55 * sweep) / R; sweep *= decay(.08);
            v = psin(ph) * env; env *= decay(.14);
            break;
        }
        case GBT_KIT_RIM:
            ph += 820 / R;
            v = (psin(ph) * .7 + hp * .4) * env; env *= decay(.008);
            break;
        }
        int q = (int)(v * 26000);
        out[i] = (int16_t)clampi(q, -32768, 32767);
    }
    return n;
}

void gbt_kit_builtin(GbtSong *s, int kit) {
    static int16_t tmp[GBT_KIT_RATE / 2];
    drum_rng = 0x12345678u;                 /* same drums on every call */
    static const char *const NAMES[GBT_KIT_BUILTIN_COUNT] = {
        "KIK", "SNR", "CHH", "OHH", "CLP", "TML", "TMH", "RIM" };
    for (int d = 0; d < GBT_KIT_BUILTIN_COUNT; d++) {
        int n = synth_drum(tmp, d);
        if (!gbt_kit_sample(s, kit, d, tmp, n, GBT_KIT_RATE)) gbt_kit_name(s, kit, d, NAMES[d]);
    }
}

/* ================= playback ================= */
static void wr(GbtPlayer *p, uint16_t addr, int v) { gb_apu_write(&p->apu, addr, (uint8_t)v); }

static int valid_chain(const GbtSong *s, int c) {
    return c < GBT_NUM_CHAINS && s->chains[c].phrase[0] != GBT_NONE;
}

static void update_pan(GbtPlayer *p) {
    int nr51 = 0;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        if (p->v[ch].muted) continue;
        if (p->v[ch].pan & GBT_PAN_L) nr51 |= 0x10 << ch;
        if (p->v[ch].pan & GBT_PAN_R) nr51 |= 0x01 << ch;
    }
    if (nr51 != p->nr51) { p->nr51 = nr51; wr(p, 0xFF25, nr51); }
}

/* Wave RAM is written directly, like the kit streamer does: on a DMG the
   CPU can't reach wave RAM while channel 3 plays (a real driver would
   stop the channel, which clicks). */
static void load_wave(GbtPlayer *p, int idx) {
    for (int i = 0; i < 16; i++) gb_apu_poke_wave(&p->apu, i, p->song->waves[idx & 255][i]);
}

static void load_instr(GbtPlayer *p, int ch, int i) {
    const GbtInstrument *in = &p->song->instr[i];
    GbtVoice *v = &p->v[ch];
    v->instr = i;
    v->env = in->envelope; v->wave_vol = in->volume & 3; v->duty = in->duty & 3;
    v->sweep = in->sweep; v->finetune = in->finetune; v->vib_shape = in->vib_shape;
    v->width7 = in->noise_7bit & 1; v->length = in->length; v->wave = in->wave;
    v->kit = in->kit < GBT_NUM_KITS ? in->kit : GBT_NONE; v->kit_loop = in->kit_loop;
    v->kit2 = in->kit2 < GBT_NUM_KITS ? in->kit2 : GBT_NONE;
    v->kit2_offset = in->kit2_offset; v->kit_grit = in->kit_grit;
    if (v->pan != in->pan) { v->pan = in->pan & 3; update_pan(p); }
}

static int length_bits(const GbtVoice *v, int ch) {   /* NRx1 value for length */
    if (!v->length) return 0;
    return ch == GBT_WAV ? 256 - clampi(v->length, 1, 255) : (64 - clampi(v->length, 1, 64)) & 63;
}

static int vib_value(const GbtVoice *v) {
    if (!v->vib_depth) return 0;
    int ph = v->vib_phase & 255, s;
    switch (v->vib_shape) {
    case GBT_VIB_SAW:    s = ph - 128; break;
    case GBT_VIB_SINE:   s = SINV[ph >> 3]; break;
    default:             s = ph < 128 ? 127 : -127; break;   /* HF + square */
    }
    return s * v->vib_depth / 8;                         /* depth F ~ 1 semitone */
}

/* everything that bends pitch, relative to the note (1/256 semitones) */
static int pitch_offset(const GbtVoice *v) {
    return (v->table_tr + (v->chord_len ? v->chord[v->chord_pos] : 0)) * 256 +
           v->finetune + v->bend + v->slide + vib_value(v);
}

static int voice_pitch(const GbtVoice *v) {
    int base = v->kit_on ? KIT_PITCH : v->note * 256;    /* kits: note = slot */
    return clampi(base + pitch_offset(v), 0, 127 * 256);
}

/* write frequency (and trigger if asked) */
static void write_pitch(GbtPlayer *p, int ch, int trig) {
    GbtVoice *v = &p->v[ch];
    uint16_t b = BASE[ch];
    int pitch = voice_pitch(v), lenen = v->length ? 0x40 : 0;
    if (ch == GBT_NOI) {
        int nr43 = p->noise_map[pitch >> 8] | (v->width7 ? 8 : 0);
        if (trig || nr43 != v->last_reg) wr(p, b + 3, nr43);
        if (trig) wr(p, b + 4, 0x80 | lenen);
        v->last_reg = nr43;
        return;
    }
    int f = freq_reg(pitch, ch == GBT_WAV);
    if (trig || f != v->last_reg) {
        wr(p, b + 3, f & 0xFF);
        wr(p, b + 4, (trig ? 0x80 : 0) | lenen | (f >> 8));
    }
    v->last_reg = f;
}

/* Wave hook: runs exactly when the wave channel wraps; streams the next 32
   kit samples into wave RAM. Two layered kits are averaged. After the
   samples end it ramps to 0 (= the channel's idle level) so the end of a
   hit does not click. */
static int kit_next(const GbtKit *k, int *pos, int start, int end, int loop) {
    if (*pos >= end) return -1;
    int s = kit_nibble(k, (*pos)++);
    if (*pos == end && loop) *pos = start;
    return s;
}

static void kit_stream(void *user, GbApu *apu) {
    GbtPlayer *p = user;
    GbtVoice *v = &p->v[GBT_WAV];
    if (!v->kit_on) return;
    if (v->kit >= GBT_NUM_KITS) { v->kit_on = 0; return; }   /* an instrument with no kit took over mid-hit */
    if (v->kit2 >= GBT_NUM_KITS) v->kit2_on = 0;
    v->kit_fills++;                              /* 1 = the start of a hit */
    const GbtKit *k1 = &p->song->kits[v->kit];
    const GbtKit *k2 = v->kit2_on ? &p->song->kits[v->kit2] : NULL;
    for (int i = 0; i < 32; i++) {
        int a = kit_next(k1, &v->kit_pos, v->kit_start, v->kit_end, v->kit_loop);
        int b = k2 ? kit_next(k2, &v->kit2_pos, v->kit2_start, v->kit2_end, v->kit_loop) : -1;
        int smp;
        if (a >= 0 || b >= 0) {
            if (!k2) smp = a;
            else smp = ((a < 0 ? 8 : a) + (b < 0 ? 8 : b) + 1) >> 1;
            v->kit_last = smp;
        } else {
            if (v->kit_last > 0 && (++v->kit_ramp & 3) == 0) v->kit_last--;
            smp = v->kit_last;
            if (!smp) v->kit_done = 1;
        }
        uint8_t *bp = &apu->wave[i >> 1];
        *bp = (i & 1) ? (uint8_t)((*bp & 0xF0) | smp) : (uint8_t)((*bp & 0x0F) | smp << 4);
    }
    if (apu->write_hook)                         /* report the new wave to a logger */
        for (int i = 0; i < 16; i++) apu->write_hook(apu->write_user, apu->clock, (uint16_t)(0xFF30 + i), apu->wave[i]);
    if (v->kit_grit && !v->kit_done) {
        /* what a DMG driver does: DAC off, rewrite, DAC on, retrigger. The
           retrigger replays the stale sample instead of sample 0 and adds
           a few clocks of delay -> a periodic glitch at ~358 Hz. */
        gb_apu_write(apu, 0xFF1A, 0x00);
        gb_apu_write(apu, 0xFF1A, 0x80);
        gb_apu_write(apu, 0xFF1E, (uint8_t)(0x80 | (v->length ? 0x40 : 0) | (apu->ch[2].freq >> 8)));
    }
}

/* start a kit hit: note picks the slot (+ layered slot); prefill 32 samples */
static int kit_start(GbtPlayer *p, GbtVoice *v) {
    const GbtKit *k = &p->song->kits[v->kit];
    int slot = v->note - GBT_KIT_NOTE(0);
    int ok1 = slot >= 0 && slot < GBT_KIT_SLOTS && k->length[slot];
    v->kit_start = v->kit_pos = ok1 ? k->start[slot] : 0;
    v->kit_end = ok1 ? k->start[slot] + k->length[slot] : 0;
    v->kit2_on = 0;
    if (v->kit2 != GBT_NONE) {
        const GbtKit *k2 = &p->song->kits[v->kit2];
        int s2 = slot + v->kit2_offset;
        if (s2 >= 0 && s2 < GBT_KIT_SLOTS && k2->length[s2]) {
            v->kit2_on = 1;
            v->kit2_start = v->kit2_pos = k2->start[s2];
            v->kit2_end = k2->start[s2] + k2->length[s2];
        }
    }
    if (!ok1 && !v->kit2_on) { v->kit_on = 0; return 0; }
    v->kit_last = 8; v->kit_ramp = 0; v->kit_done = 0; v->kit_on = 1; v->kit_fills = 0;
    kit_stream(p, &p->apu);
    return 1;
}

static void kill_note(GbtPlayer *p, int ch);

/* NRx2 value to write. A constant (period 0) envelope is written in "up"
   mode: it sounds the same, keeps the DAC on even at volume 0, and lets
   zombie-mode writes of 0x08 raise the volume one step each. */
static int hw_env(const GbtVoice *v) {
    return (v->env & 7) ? v->env : v->env | 0x08;
}

/* full register setup + trigger */
static void sound_on(GbtPlayer *p, int ch) {
    GbtVoice *v = &p->v[ch];
    uint16_t b = BASE[ch];
    if (ch == GBT_WAV && v->kit != GBT_NONE && !kit_start(p, v)) { kill_note(p, ch); return; }
    switch (ch) {
    case GBT_PU1: wr(p, b, v->sweep); /* fallthrough */
    case GBT_PU2: wr(p, b + 1, v->duty << 6 | length_bits(v, ch)); wr(p, b + 2, hw_env(v)); break;
    case GBT_WAV: wr(p, b, 0x80); wr(p, b + 1, length_bits(v, ch)); wr(p, b + 2, v->wave_vol << 5); break;
    case GBT_NOI: wr(p, b + 1, length_bits(v, ch)); wr(p, b + 2, hw_env(v)); break;
    }
    write_pitch(p, ch, 1);
}

/* silence without turning the DAC off -> no click */
static void kill_note(GbtPlayer *p, int ch) {
    GbtVoice *v = &p->v[ch];
    v->playing = 0; v->trig = 0; v->kill = -1; v->retrig_every = 0;
    if (ch == GBT_WAV) { v->kit_on = 0; wr(p, 0xFF1C, 0); return; }
    wr(p, BASE[ch] + 2, 0x08);
    wr(p, BASE[ch] + 4, 0x80);
}

static void set_volume(GbtPlayer *p, int ch, int vol) {
    GbtVoice *v = &p->v[ch];
    if (ch == GBT_WAV) {
        v->wave_vol = vol == 0 ? 0 : vol >= 10 ? 1 : vol >= 5 ? 2 : 3;
        wr(p, 0xFF1C, v->wave_vol << 5);
    } else if (v->playing && !v->trig && (v->env & 7) == 0) {
        /* zombie mode: each NRx2 write of 0x08 adds 1 (mod 16), no retrigger */
        for (int n = (vol - (v->env >> 4)) & 15; n > 0; n--) wr(p, BASE[ch] + 2, 0x08);
        v->env = (vol & 15) << 4 | (v->env & 0x0F);
    } else {
        v->env = (vol & 15) << 4 | (v->env & 0x0F);
        if (v->playing) v->trig = 1;          /* envelope shape needs a retrigger */
    }
}

static void note_on(GbtPlayer *p, int ch, int note) {
    GbtVoice *v = &p->v[ch];
    const GbtInstrument *in = v->instr < GBT_NUM_INSTR ? &p->song->instr[v->instr] : NULL;
    v->note = note; v->playing = 1; v->trig = 1;
    v->chord_len = 0; v->slide = 0; v->bend = 0; v->bend_speed = 0;
    v->vib_depth = 0; v->vib_phase = 0; v->kill = -1; v->retrig_every = 0;
    v->table_tr = 0; v->table_row = 0; v->table_go = 1;
    v->table = in ? in->table : GBT_NONE;
    v->table_step = in ? in->table_step : 0;
    if (ch == GBT_WAV) {
        v->kit_on = 0;                          /* kit_start() runs on trigger */
        v->wave_frame = 0; v->wave_tick = 0; v->wave_dir = 1;
        if (v->kit == GBT_NONE) load_wave(p, v->wave);
    }
}

static uint32_t rnd(GbtPlayer *p) {           /* xorshift32 */
    uint32_t x = p->rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return p->rng = x;
}

static void apply_cmd(GbtPlayer *p, int ch, char cmd, int param, int from_table) {
    GbtVoice *v = &p->v[ch];
    if (cmd == 'Z') {                              /* randomised repeat */
        if (!v->last_cmd) return;
        int x = param >> 4, y = param & 15;
        int hi = v->last_param >> 4, lo = v->last_param & 15;
        if (x) hi = (hi + (int)(rnd(p) % (uint32_t)(x + 1))) & 15;
        if (y) lo = (lo + (int)(rnd(p) % (uint32_t)(y + 1))) & 15;
        cmd = v->last_cmd;
        param = hi << 4 | lo;
    } else if (cmd) {
        v->last_cmd = cmd; v->last_param = param;
    }
    switch (cmd) {
    case 'A': v->table = param < GBT_NUM_TABLES ? param : GBT_NONE; v->table_row = 0; v->table_go = 1; break;
    case 'C':
        v->chord[0] = 0; v->chord[1] = param >> 4; v->chord[2] = param & 15;
        v->chord_len = !param ? 0 : (param & 15) ? 3 : 2;
        v->chord_pos = 0;
        break;
    case 'E':
        if (ch == GBT_WAV) { v->wave_vol = param & 3; wr(p, 0xFF1C, v->wave_vol << 5); }
        else { v->env = param; if (v->playing) v->trig = 1; }
        break;
    case 'F': v->finetune = (int8_t)param; break;
    case 'G': if (param < GBT_NUM_GROOVES) { v->groove = param; v->groove_pos = 0; } break;
    case 'H':
        if (from_table) v->table_row = param & 15;
        else v->hop = (param & 15) + 1;
        break;
    case 'K': v->kill = param; break;
    case 'M': gbt_master(p, param); break;
    case 'O': v->pan = param & 3; update_pan(p); break;
    case 'P': v->bend_speed = (int8_t)param * 4; break;
    case 'R': v->retrig_every = param & 15; v->retrig_vol = param >> 4; v->retrig_count = 0; break;
    case 'S':
        if (ch == GBT_PU1) { v->sweep = param; if (v->playing) v->trig = 1; }
        else if (ch == GBT_NOI) v->width7 = param & 1;
        break;
    case 'T': if (param >= 20) p->tempo = param; break;
    case 'V': v->vib_speed = param >> 4; v->vib_depth = param & 15; break;
    case 'W':
        if (ch == GBT_WAV) { v->wave = param; v->wave_frame = 0; load_wave(p, param); }
        else if (ch != GBT_NOI) { v->duty = param & 3; wr(p, BASE[ch] + 1, v->duty << 6 | length_bits(v, ch)); }
        break;
    }
}

static void apply_row(GbtPlayer *p, int ch, const GbtStep *st) {
    GbtVoice *v = &p->v[ch];
    char cmd = st->cmd;
    int setup = cmd == 'E' || cmd == 'F' || cmd == 'O' || cmd == 'S' || cmd == 'W';
    if (st->instr < GBT_NUM_INSTR) load_instr(p, ch, st->instr);
    if (!st->note) { if (cmd) apply_cmd(p, ch, cmd, st->param, 0); return; }

    int kit = ch == GBT_WAV && v->kit != GBT_NONE;      /* kits: no transpose */
    int note = clampi(st->note + (kit ? 0 : v->transpose), 1, 127);
    if (cmd == 'L' && v->playing && !kit) {                 /* slide: no retrigger */
        v->slide += (v->note - note) * 256;
        v->note = note;
        int t = st->param ? st->param : 1;
        v->slide_step = -v->slide / t;
        if (!v->slide_step && v->slide) v->slide_step = v->slide > 0 ? -1 : 1;
        return;
    }
    if (setup) apply_cmd(p, ch, cmd, st->param, 0);  /* shapes the new note */
    note_on(p, ch, note);
    if (!setup && cmd) apply_cmd(p, ch, cmd, st->param, 0);
}

static int next_groove(GbtPlayer *p, GbtVoice *v) {
    const GbtGroove *g = &p->song->grooves[v->groove];
    if (v->groove_pos >= GBT_ROWS || !g->ticks[v->groove_pos]) v->groove_pos = 0;
    int t = g->ticks[v->groove_pos++];
    return t ? t : 6;
}

static int voice_chain(const GbtPlayer *p, const GbtVoice *v, int ch) {
    return v->solo == GBT_SOLO_CHAIN ? v->solo_id : p->song->song[v->song_row][ch];
}

static void next_chain_row(GbtPlayer *p, int ch) {
    const GbtSong *s = p->song;
    GbtVoice *v = &p->v[ch];
    if (v->solo == GBT_SOLO_PHRASE) { v->loops++; return; }     /* loop the phrase */
    const GbtChain *c = &s->chains[voice_chain(p, v, ch)];
    if (++v->chain_row < GBT_ROWS && c->phrase[v->chain_row] != GBT_NONE) return;
    v->chain_row = 0;
    if (v->solo == GBT_SOLO_CHAIN) { v->loops++; return; }      /* loop the chain */
    if (p->live) {                                  /* loop row or switch */
        if (v->queued == GBT_LIVE_STOP) v->active = 0;
        else if (v->queued >= 0) {
            v->song_row = v->queued;
            v->active = valid_chain(s, s->song[v->song_row][ch]);
        } else v->loops++;
        v->queued = GBT_LIVE_NONE;
        return;
    }
    int r = v->song_row + 1;
    if (r >= GBT_SONG_ROWS || !valid_chain(s, s->song[r][ch])) {   /* loop block */
        r = v->song_row;
        while (r > 0 && valid_chain(s, s->song[r - 1][ch])) r--;
        v->loops++;
    }
    v->song_row = r;
}

static void do_step(GbtPlayer *p, int ch) {
    const GbtSong *s = p->song;
    GbtVoice *v = &p->v[ch];
    int chain = voice_chain(p, v, ch);
    const GbtChain *c = &s->chains[chain < GBT_NUM_CHAINS ? chain : 0];
    int ph = v->solo == GBT_SOLO_PHRASE ? v->solo_id : c->phrase[v->chain_row];
    v->pos_song_row = v->song_row; v->pos_chain_row = v->chain_row;
    v->pos_phrase_row = v->phrase_row; v->pos_valid = 1;
    v->pos_chain = v->solo == GBT_SOLO_PHRASE ? GBT_NONE : chain;
    v->pos_phrase = ph;
    v->transpose = (ch == GBT_NOI || v->solo == GBT_SOLO_PHRASE) ? 0 : c->transpose[v->chain_row];
    v->hop = 0;
    if (v->table_step) v->table_go = 1;
    if (ph < GBT_NUM_PHRASES) {
        const GbtStep *st = &s->phrases[ph].row[v->phrase_row];
        if (st->cmd == 'D' && st->param) {
            v->delayed = *st; v->delayed.cmd = 0; v->delay = st->param;
        } else apply_row(p, ch, st);
    }
    if (v->hop) { v->phrase_row = v->hop - 1; next_chain_row(p, ch); }
    else if (++v->phrase_row >= GBT_ROWS) { v->phrase_row = 0; next_chain_row(p, ch); }
}

static void run_table(GbtPlayer *p, int ch) {
    GbtVoice *v = &p->v[ch];
    if (v->table >= GBT_NUM_TABLES || !v->table_go) return;
    if (v->table_step) v->table_go = 0;
    const GbtTable *t = &p->song->tables[v->table];
    int r = v->table_row;
    v->table_row = (r + 1) & 15;                 /* H overrides below */
    if (t->vol[r] != GBT_NONE) set_volume(p, ch, t->vol[r]);
    v->table_tr = t->transpose[r];
    for (int k = 0; k < 2; k++)
        if (t->cmd[k][r]) apply_cmd(p, ch, t->cmd[k][r], t->param[k][r], 1);
}

static void wave_synth(GbtPlayer *p, GbtVoice *v) {
    if (v->instr >= GBT_NUM_INSTR) return;
    const GbtInstrument *in = &p->song->instr[v->instr];
    int n = in->wave_frames;
    if (n < 2 || ++v->wave_tick < (in->wave_speed ? in->wave_speed : 1)) return;
    v->wave_tick = 0;
    switch (in->wave_loop) {
    case GBT_LOOP_ONCE:    if (v->wave_frame < n - 1) v->wave_frame++; else return; break;
    case GBT_LOOP_FORWARD: v->wave_frame = (v->wave_frame + 1) % n; break;
    default:
        v->wave_frame += v->wave_dir;
        if (v->wave_frame >= n - 1) { v->wave_frame = n - 1; v->wave_dir = -1; }
        if (v->wave_frame <= 0)     { v->wave_frame = 0;     v->wave_dir = 1; }
        break;
    }
    load_wave(p, v->wave + v->wave_frame);
}

static void voice_update(GbtPlayer *p, int ch);

static void tick_channel(GbtPlayer *p, int ch) {
    GbtVoice *v = &p->v[ch];
    if (p->playing && v->active) {
        if (v->ticks_left <= 0) { do_step(p, ch); v->ticks_left = next_groove(p, v); }
        v->ticks_left--;
    }
    if (v->delay > 0 && --v->delay == 0) apply_row(p, ch, &v->delayed);
    voice_update(p, ch);
}

/* per-tick sound processing of a sounding voice: table, effects, registers */
static void voice_update(GbtPlayer *p, int ch) {
    GbtVoice *v = &p->v[ch];
    if (!v->playing) return;
    run_table(p, ch);
    if (v->kill == 0 || (v->kit_on && v->kit_done)) { kill_note(p, ch); return; }
    if (v->kill > 0) v->kill--;
    if (v->slide) {
        v->slide += v->slide_step;
        if ((v->slide_step > 0 && v->slide > 0) || (v->slide_step < 0 && v->slide < 0)) v->slide = 0;
    }
    v->bend += v->bend_speed;
    if (v->retrig_every && ++v->retrig_count >= v->retrig_every) {
        v->retrig_count = 0;
        if (ch != GBT_WAV) v->env = clampi((v->env >> 4) - v->retrig_vol, 0, 15) << 4 | (v->env & 15);
        v->trig = 1;
    }
    if (ch == GBT_WAV && !v->kit_on) wave_synth(p, v);

    if (v->trig) sound_on(p, ch); else write_pitch(p, ch, 0);
    v->trig = 0;
    if (v->chord_len) v->chord_pos = (v->chord_pos + 1) % v->chord_len;
    v->vib_phase += v->vib_shape == GBT_VIB_HF ? 128 : (v->vib_speed + 1) * 8;
}

/* ================= public API ================= */
void gbt_init(GbtPlayer *p, const GbtSong *song, int sample_rate) {
    gbt_init_logged(p, song, sample_rate, NULL, NULL);
}

void gbt_init_logged(GbtPlayer *p, const GbtSong *song, int sample_rate,
                     void (*hook)(void *, uint64_t, uint16_t, uint8_t), void *user) {
    memset(p, 0, sizeof *p);
    p->song = song;
    p->tempo = song->tempo;
    p->nr51 = -1;
    gb_apu_init(&p->apu, sample_rate);
    if (hook) {                                  /* log from a known state: replay power-on */
        p->apu.write_hook = hook;
        p->apu.write_user = user;
        wr(p, 0xFF26, 0x80); wr(p, 0xFF24, 0x77); wr(p, 0xFF25, 0xFF);
    }
    p->apu.wave_hook = kit_stream;
    p->apu.hook_user = p;
    build_noise_map(p);
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        GbtVoice *v = &p->v[ch];
        v->instr = GBT_NONE; v->table = GBT_NONE; v->kill = -1; v->kit = GBT_NONE;
        v->pan = GBT_PAN_LR; v->last_reg = -1; v->queued = GBT_LIVE_NONE;
        v->kit2 = GBT_NONE;
    }
    p->rng = 0x9E3779B9u;
    update_pan(p);
    /* Park every DAC "on but silent" so the first notes don't click,
       then let the DC-blocking filter settle. */
    wr(p, 0xFF12, 0x08); wr(p, 0xFF14, 0x80);
    wr(p, 0xFF17, 0x08); wr(p, 0xFF19, 0x80);
    wr(p, 0xFF1A, 0x80); wr(p, 0xFF1C, 0x00); wr(p, 0xFF1E, 0x80);
    wr(p, 0xFF21, 0x08); wr(p, 0xFF23, 0x80);
    int16_t tmp[2 * 512];
    for (int i = 0; i < 8; i++) gb_apu_render(&p->apu, tmp, 512);
}

void gbt_master(GbtPlayer *p, int nr50) {
    nr50 &= 0x77;
    if (p->apu.regs[0x14] != nr50) gb_apu_set_master(&p->apu, (uint8_t)nr50);
}

void gbt_play(GbtPlayer *p, int row) {
    gbt_master(p, 0x77);                /* an M command lasts until the song is over */
    row = clampi(row, 0, GBT_SONG_ROWS - 1);
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        GbtVoice *v = &p->v[ch];
        v->active = valid_chain(p->song, p->song->song[row][ch]);
        v->song_row = row; v->chain_row = 0; v->phrase_row = 0;
        v->ticks_left = 0; v->groove = 0; v->groove_pos = 0;
        v->loops = 0; v->hop = 0; v->delay = 0; v->queued = GBT_LIVE_NONE; v->pos_valid = 0;
        v->solo = GBT_SOLO_NONE;
    }
    p->tempo = p->song->tempo;
    p->tick_samples_left = 0;
    p->playing = 1;
}

void gbt_set_model(GbtPlayer *p, int model) { gb_apu_set_model(&p->apu, model); }

void gbt_seed(GbtPlayer *p, uint32_t seed) { p->rng = seed ? seed : 1; }

void gbt_live(GbtPlayer *p, int on) {
    if (on && !p->playing) {                /* start silent, wait for queues */
        for (int ch = 0; ch < GBT_CHANNELS; ch++) {
            p->v[ch].active = 0; p->v[ch].queued = GBT_LIVE_NONE;
        }
        gbt_master(p, 0x77);
        p->tempo = p->song->tempo;
        p->tick_samples_left = 0;
        p->playing = 1;
    }
    p->live = on != 0;
}

void gbt_live_queue(GbtPlayer *p, int ch, int row) {
    if (ch < 0 || ch >= GBT_CHANNELS) return;
    if (p->live && !p->playing) gbt_live(p, 1);   /* stopped: start, silent */
    p->v[ch].queued = row == GBT_LIVE_STOP ? GBT_LIVE_STOP
                    : clampi(row, 0, GBT_SONG_ROWS - 1);
}

static void play_solo(GbtPlayer *p, int ch, int kind, int id) {
    gbt_play(p, 0);
    p->live = 0;
    for (int c = 0; c < GBT_CHANNELS; c++) p->v[c].active = 0;
    if (ch < 0 || ch >= GBT_CHANNELS) return;
    GbtVoice *v = &p->v[ch];
    v->solo = kind; v->solo_id = id;
    v->active = kind == GBT_SOLO_CHAIN ? id < GBT_NUM_CHAINS && p->song->chains[id].phrase[0] != GBT_NONE
                                       : id < GBT_NUM_PHRASES;
}
void gbt_play_chain(GbtPlayer *p, int ch, int chain)   { play_solo(p, ch, GBT_SOLO_CHAIN, chain); }
void gbt_play_phrase(GbtPlayer *p, int ch, int phrase) { play_solo(p, ch, GBT_SOLO_PHRASE, phrase); }

void gbt_stop(GbtPlayer *p) {
    p->playing = 0;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) { p->v[ch].delay = 0; kill_note(p, ch); }
}

void gbt_mute(GbtPlayer *p, int ch, int muted) {
    p->v[ch & 3].muted = muted;
    update_pan(p);
}

void gbt_note(GbtPlayer *p, int ch, int note, int instr) {
    ch &= 3;
    if (!p->playing) gbt_master(p, 0x77);
    if (instr >= 0 && instr < GBT_NUM_INSTR) load_instr(p, ch, instr);
    note_on(p, ch, clampi(note, 1, 127));
    voice_update(p, ch);                /* sound now, not at the next tick */
}

int gbt_loops(const GbtPlayer *p) {
    int n = -1;
    for (int ch = 0; ch < GBT_CHANNELS; ch++)
        if (p->v[ch].active && (n < 0 || p->v[ch].loops < n)) n = p->v[ch].loops;
    return n < 0 ? 0 : n;
}

/* live mode: start queued rows on stopped channels, in sync with the
   phrase grid of running channels */
static void live_starts(GbtPlayer *p) {
    if (!p->live || !p->playing) return;
    int any = 0, boundary = 0;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        const GbtVoice *v = &p->v[ch];
        if (!v->active) continue;
        any = 1;
        if (v->ticks_left <= 0 && v->phrase_row == 0) boundary = 1;
    }
    if (any && !boundary) return;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        GbtVoice *v = &p->v[ch];
        if (v->active || v->queued < 0) continue;
        v->song_row = v->queued; v->queued = GBT_LIVE_NONE;
        v->chain_row = 0; v->phrase_row = 0; v->ticks_left = 0; v->groove_pos = 0;
        v->hop = 0;
        v->active = valid_chain(p->song, p->song->song[v->song_row][ch]);
    }
}

int gbt_render_song(const GbtSong *s, int rate, int model, int loops,
                    unsigned mask, int16_t **pcm) {
    *pcm = NULL;
    if (rate <= 0 || loops < 1) return -1;
    GbtPlayer *p = malloc(sizeof *p);
    if (!p) return -1;
    gbt_init(p, s, rate);
    gbt_set_model(p, model);
    for (int ch = 0; ch < GBT_CHANNELS; ch++) if (!(mask >> ch & 1)) gbt_mute(p, ch, 1);
    const int chunk = 1024, max = rate * 600;
    int cap = rate * 8, n = 0, tail = -1;
    int16_t *buf = malloc((size_t)cap * 4);
    /* muting and the model change the DC level: let the output filter
       settle before the song starts, so stems start clean and sum to the mix */
    for (int i = 0; buf && i < rate / chunk / 4 + 1; i++) gbt_render(p, buf, chunk);
    gbt_play(p, 0);
    p->stop_after = loops;
    while (buf) {
        if (tail < 0 && (p->stopped_at || n >= max)) { gbt_stop(p); tail = rate; }
        if (tail == 0) break;
        int len = tail > 0 && tail < chunk ? tail : chunk;
        if (n + len > cap) {
            cap *= 2;
            int16_t *nb = realloc(buf, (size_t)cap * 4);
            if (!nb) { free(buf); buf = NULL; break; }
            buf = nb;
        }
        gbt_render(p, buf + 2 * n, len);
        n += len;
        if (tail > 0) tail -= len;
    }
    free(p);
    if (!buf) return -1;
    *pcm = buf;
    return n;
}

int gbt_write_wav(const char *path, const int16_t *pcm, int frames, int rate) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    uint8_t h[44];
    uint32_t data = (uint32_t)frames * 4;
    #define LE32(o, v) do { uint32_t v_ = (v); h[o] = (uint8_t)v_; h[o+1] = (uint8_t)(v_ >> 8); \
                            h[o+2] = (uint8_t)(v_ >> 16); h[o+3] = (uint8_t)(v_ >> 24); } while (0)
    #define LE16(o, v) do { h[o] = (uint8_t)(v); h[o+1] = (uint8_t)((v) >> 8); } while (0)
    memcpy(h, "RIFF", 4); LE32(4, 36 + data); memcpy(h + 8, "WAVEfmt ", 8);
    LE32(16, 16); LE16(20, 1); LE16(22, 2); LE32(24, (uint32_t)rate); LE32(28, (uint32_t)rate * 4);
    LE16(32, 4); LE16(34, 16); memcpy(h + 36, "data", 4); LE32(40, data);
    #undef LE32
    #undef LE16
    int ok = fwrite(h, 1, 44, f) == 44;
    for (int i = 0; ok && i < frames * 2; i++) {          /* little-endian samples */
        uint16_t u = (uint16_t)pcm[i];
        uint8_t b[2] = { (uint8_t)u, (uint8_t)(u >> 8) };
        ok = fwrite(b, 1, 2, f) == 2;
    }
    if (fclose(f)) ok = 0;
    return ok ? 0 : -1;
}

static void tick_all(GbtPlayer *p) {
    if (p->stop_armed && p->stop_ticks-- <= 0) {     /* the last row of the last pass is over */
        p->stop_armed = p->stop_after = 0;
        p->stopped_at = p->apu.clock;
        gbt_stop(p);
    }
    int before[GBT_CHANNELS];
    for (int ch = 0; ch < GBT_CHANNELS; ch++) before[ch] = p->v[ch].loops;
    live_starts(p);
    for (int ch = 0; ch < GBT_CHANNELS; ch++) tick_channel(p, ch);
    /* a channel counts a loop when its last row starts: let that row play */
    if (p->playing && p->stop_after && !p->stop_armed && gbt_loops(p) >= p->stop_after) {
        p->stop_armed = 1; p->stop_ticks = 0;
        for (int ch = 0; ch < GBT_CHANNELS; ch++)
            if (p->v[ch].active && p->v[ch].loops != before[ch] && p->v[ch].ticks_left > p->stop_ticks)
                p->stop_ticks = p->v[ch].ticks_left;
    }
}

void gbt_clock_sync(GbtPlayer *p, int on) { p->clock_sync = on != 0; p->clock_pending = 0; }
void gbt_clock(GbtPlayer *p) { if (p->clock_sync && p->clock_pending < 96) p->clock_pending++; }
void gbt_note_off(GbtPlayer *p, int ch) { if (ch >= 0 && ch < GBT_CHANNELS && p->v[ch].playing) kill_note(p, ch); }

void gbt_render(GbtPlayer *p, int16_t *out, int frames) {
    if (p->clock_sync) {                     /* external clock: one tick per pulse */
        while (p->clock_pending > 0) { p->clock_pending--; tick_all(p); }
        gb_apu_render(&p->apu, out, frames);
        return;
    }
    while (frames > 0) {
        if (p->tick_samples_left <= 0) {
            tick_all(p);
            /* samples per tick = rate * 60 / (tempo * 24), remainder carried */
            uint32_t div = (uint32_t)p->tempo * 2;
            p->tick_acc += (uint32_t)p->apu.sample_rate * 5;
            p->tick_samples_left = (int)(p->tick_acc / div);
            p->tick_acc %= div;
        }
        int n = frames < p->tick_samples_left ? frames : p->tick_samples_left;
        gb_apu_render(&p->apu, out, n);
        out += 2 * n; frames -= n; p->tick_samples_left -= n;
    }
}
