/* speech.c - a small formant speech synthesizer (see speech.h). */
#include "speech.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- math without libm ---------------- */
#define PI 3.14159265358979323846
static double s_sin(double x) {
    x -= 2 * PI * (double)(long long)(x / (2 * PI));
    if (x > PI) x -= 2 * PI; else if (x < -PI) x += 2 * PI;
    if (x > PI / 2) x = PI - x; else if (x < -PI / 2) x = -PI - x;
    double x2 = x * x, t = x, s = x;
    for (int n = 1; n < 10; n++) { t *= -x2 / ((2 * n) * (2 * n + 1)); s += t; }
    return s;
}
static double s_cos(double x) { return s_sin(x + PI / 2); }
static double s_exp(double x) {
    int k = 0;
    while (x > 0.5 || x < -0.5) { x *= 0.5; k++; }
    double t = 1, s = 1;
    for (int n = 1; n < 16; n++) { t *= x / n; s += t; }
    while (k--) s *= s;
    return s;
}

/* ---------------- phonemes ---------------- */
enum { VOWEL, DIPH, GLIDE, NASAL, FRIC, VFRIC, STOP, VSTOP, ASPIR, PAUSE };

typedef struct {
    const char *name;
    int type;
    int f1, f2, f3;          /* formant targets, Hz (for consonants: the locus) */
    int g1, g2, g3;          /* diphthong end targets */
    int ms;                  /* duration at normal speed */
    int fric_hz;             /* noise band centre (fricatives, bursts) */
} Phoneme;

/* Typical adult formant values (Peterson & Barney style averages). */
static const Phoneme PH[] = {
    { "AA", VOWEL, 730, 1090, 2440, 0, 0, 0, 150, 0 },
    { "AE", VOWEL, 660, 1720, 2410, 0, 0, 0, 150, 0 },
    { "AH", VOWEL, 620, 1220, 2550, 0, 0, 0, 110, 0 },
    { "AO", VOWEL, 570,  840, 2410, 0, 0, 0, 150, 0 },
    { "EH", VOWEL, 530, 1840, 2480, 0, 0, 0, 120, 0 },
    { "ER", VOWEL, 490, 1350, 1690, 0, 0, 0, 150, 0 },
    { "IH", VOWEL, 390, 1990, 2550, 0, 0, 0, 100, 0 },
    { "IY", VOWEL, 270, 2290, 3010, 0, 0, 0, 140, 0 },
    { "UH", VOWEL, 440, 1020, 2240, 0, 0, 0, 110, 0 },
    { "UW", VOWEL, 300,  870, 2240, 0, 0, 0, 140, 0 },
    { "AY", DIPH,  730, 1090, 2440, 390, 1990, 2550, 200, 0 },
    { "AW", DIPH,  730, 1090, 2440, 440, 1020, 2240, 200, 0 },
    { "OY", DIPH,  570,  840, 2410, 390, 1990, 2550, 210, 0 },
    { "EY", DIPH,  530, 1840, 2480, 390, 1990, 2550, 180, 0 },
    { "OW", DIPH,  570,  840, 2410, 440, 1020, 2240, 180, 0 },
    { "W",  GLIDE, 290,  610, 2150, 0, 0, 0, 70, 0 },
    { "Y",  GLIDE, 260, 2070, 3020, 0, 0, 0, 70, 0 },
    { "L",  GLIDE, 310, 1050, 2880, 0, 0, 0, 80, 0 },
    { "R",  GLIDE, 310, 1060, 1380, 0, 0, 0, 80, 0 },
    { "M",  NASAL, 250, 1100, 2100, 0, 0, 0, 80, 0 },
    { "N",  NASAL, 250, 1500, 2500, 0, 0, 0, 80, 0 },
    { "NG", NASAL, 250, 2000, 2800, 0, 0, 0, 90, 0 },
    { "S",  FRIC,  320, 1400, 2700, 0, 0, 0, 120, 4800 },
    { "SH", FRIC,  320, 1800, 2700, 0, 0, 0, 120, 2700 },
    { "F",  FRIC,  320, 1000, 2300, 0, 0, 0, 110, 4200 },
    { "TH", FRIC,  320, 1400, 2700, 0, 0, 0, 110, 4000 },
    { "Z",  VFRIC, 320, 1400, 2700, 0, 0, 0, 100, 4800 },
    { "ZH", VFRIC, 320, 1800, 2700, 0, 0, 0, 100, 2700 },
    { "V",  VFRIC, 320, 1000, 2300, 0, 0, 0, 90, 4200 },
    { "DH", VFRIC, 320, 1400, 2700, 0, 0, 0, 80, 4000 },
    { "HH", ASPIR,   0,    0,    0, 0, 0, 0, 70, 0 },     /* takes the next vowel's formants */
    { "P",  STOP,  400, 1100, 2150, 0, 0, 0, 90, 1200 },
    { "T",  STOP,  400, 1800, 2700, 0, 0, 0, 90, 3800 },
    { "K",  STOP,  300, 1990, 2850, 0, 0, 0, 100, 2200 },
    { "B",  VSTOP, 400, 1100, 2150, 0, 0, 0, 70, 1200 },
    { "D",  VSTOP, 400, 1800, 2700, 0, 0, 0, 70, 3800 },
    { "G",  VSTOP, 300, 1990, 2850, 0, 0, 0, 80, 2200 },
    { "CH", STOP,  320, 1800, 2700, 0, 0, 0, 140, 2700 },  /* T + SH */
    { "JH", VSTOP, 320, 1800, 2700, 0, 0, 0, 120, 2700 },  /* D + ZH */
    { "_",  PAUSE,   0,    0,    0, 0, 0, 0, 100, 0 },
};
#define NPH ((int)(sizeof PH / sizeof PH[0]))

static int lookup(const char *tok) {
    char t[8];
    int n = 0;
    for (; tok[n] && n < 7; n++) {
        char c = tok[n];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        t[n] = c;
    }
    while (n && t[n - 1] >= '0' && t[n - 1] <= '9') n--;   /* stress marks */
    t[n] = 0;
    if (!strcmp(t, ".")) strcpy(t, "_");
    for (int i = 0; i < NPH; i++) if (!strcmp(PH[i].name, t)) return i;
    return -1;
}

/* ---------------- synthesis ---------------- */
typedef struct { double b, c, a, y1, y2; } Res;     /* 2-pole resonator */

static void res_set(Res *r, double f, double bw, double rate) {
    double e = s_exp(-PI * bw / rate);
    r->c = -e * e;
    r->b = 2 * e * s_cos(2 * PI * f / rate);
    r->a = 1 - r->b - r->c;
}
static double res_run(Res *r, double x) {
    double y = r->a * x + r->b * r->y1 + r->c * r->y2;
    r->y2 = r->y1; r->y1 = y;
    return y;
}

typedef struct {               /* one segment of the utterance */
    int ph, samples;
    double f[3], g[3];         /* formants at start / end (diphthongs glide) */
    double voice, noise, fric, fric_hz, burst;
} Seg;

static int build(const int *ids, int n, Seg *seg, int rate, int speed) {
    int ns = 0;
    for (int i = 0; i < n; i++) {
        const Phoneme *p = &PH[ids[i]];
        Seg s;
        memset(&s, 0, sizeof s);
        s.ph = ids[i];
        s.samples = p->ms * rate / 1000 * 100 / speed;
        const Phoneme *q = p;
        if (p->type == ASPIR) {                       /* HH: formants of what follows */
            for (int j = i + 1; j < n; j++)
                if (PH[ids[j]].type == VOWEL || PH[ids[j]].type == DIPH || PH[ids[j]].type == GLIDE) { q = &PH[ids[j]]; break; }
            if (q == p) q = &PH[2];                   /* AH */
        }
        s.f[0] = q->f1; s.f[1] = q->f2; s.f[2] = q->f3;
        if (p->type == DIPH) { s.g[0] = p->g1; s.g[1] = p->g2; s.g[2] = p->g3; }
        else memcpy(s.g, s.f, sizeof s.g);
        switch (p->type) {
        case VOWEL: case DIPH: s.voice = 1.0; break;
        case GLIDE: s.voice = 0.75; break;
        case NASAL: s.voice = 0.45; break;
        case FRIC:  s.fric = 0.6; s.fric_hz = p->fric_hz; break;
        case VFRIC: s.voice = 0.35; s.fric = 0.35; s.fric_hz = p->fric_hz; break;
        case ASPIR: s.noise = 0.45; break;
        case STOP: case VSTOP: {
            /* closure, then a short burst at the place of articulation */
            Seg c = s;
            c.samples = s.samples * 6 / 10;
            c.voice = p->type == VSTOP ? 0.15 : 0;    /* voice bar */
            seg[ns++] = c;
            s.samples -= c.samples;
            s.burst = 1.0; s.fric_hz = p->fric_hz;
            if (p->type == STOP) s.noise = 0.35;      /* aspiration after voiceless stops */
            else s.voice = 0.5;
            if (!strcmp(p->name, "CH") || !strcmp(p->name, "JH")) { s.fric = 0.6; s.burst = 0.5; }
            break;
        }
        case PAUSE: break;
        }
        seg[ns++] = s;
    }
    return ns;
}

int speech_render(const char *text, int pitch_hz, int speed_pct,
                  int16_t *out, int max, int rate, char *err, int errlen) {
    int ids[256], n = 0;
    char tok[16];
    for (const char *p = text; *p; ) {
        while (*p == ' ' || *p == '\t' || *p == ',' || *p == '-') p++;
        if (!*p) break;
        int k = 0;
        while (*p && *p != ' ' && *p != '\t' && *p != ',' && *p != '-' && k < 15) tok[k++] = *p++;
        tok[k] = 0;
        int id = lookup(tok);
        if (id < 0) { if (err) snprintf(err, (size_t)errlen, "unknown phoneme '%s'", tok); return -1; }
        if (n < 256) ids[n++] = id;
    }
    if (!n) { if (err) snprintf(err, (size_t)errlen, "no phonemes"); return -1; }
    if (pitch_hz < 50) pitch_hz = 50;
    if (pitch_hz > 400) pitch_hz = 400;
    if (speed_pct < 25) speed_pct = 25;

    static Seg seg[512];
    int ns = build(ids, n, seg, rate, speed_pct);

    Res r[3], fr;
    memset(r, 0, sizeof r); memset(&fr, 0, sizeof fr);
    static const double BW[3] = { 80, 100, 140 };
    double cur[3] = { seg[0].f[0], seg[0].f[1], seg[0].f[2] };
    if (!cur[0]) { cur[0] = 500; cur[1] = 1500; cur[2] = 2500; }
    double amp_v = 0, amp_n = 0, amp_f = 0, phase = 0, prev_g = 0, hp = 0, peak = 1e-9;
    float *buf = malloc(sizeof(float) * (size_t)max);
    if (!buf) { if (err) snprintf(err, (size_t)errlen, "out of memory"); return -1; }
    uint32_t rng = 0x2545F491u;
    int total = 0;
    for (int i = 0; i < ns; i++) total += seg[i].samples;
    int pos = 0, o = 0;
    for (int i = 0; i < ns && o < max; i++) {
        const Seg *s = &seg[i];
        double from[3] = { cur[0], cur[1], cur[2] };
        int glide = s->samples < rate / 25 ? s->samples : rate / 25;   /* 40 ms transitions */
        int is_pause = PH[s->ph].type == PAUSE;
        for (int k = 0; k < s->samples && o < max; k++, pos++) {
            if ((k & 31) == 0) {                       /* update the filters every 32 samples */
                double t = glide ? (double)k / glide : 1;
                if (t > 1) t = 1;
                double d = s->samples > 1 ? (double)k / (s->samples - 1) : 1;   /* diphthong glide */
                for (int j = 0; j < 3; j++) {
                    double target = s->f[j] + (s->g[j] - s->f[j]) * d;
                    if (!s->f[j] || is_pause) target = cur[j];
                    double v = from[j] + (target - from[j]) * t;
                    if (k == s->samples - 1 || k + 32 >= s->samples) cur[j] = v;
                    res_set(&r[j], v, BW[j], rate);
                }
                if (s->fric_hz) res_set(&fr, s->fric_hz < rate * 0.45 ? s->fric_hz : rate * 0.45, 900, rate);
            }
            /* amplitudes follow their targets over ~10 ms (no clicks) */
            double kamp = 1.0 / (rate / 100.0);
            amp_v += (s->voice - amp_v) * kamp * 3;
            amp_n += (s->noise - amp_n) * kamp * 3;
            amp_f += (s->fric - amp_f) * kamp * 3;
            /* glottal source: Rosenberg-like pulse, pitch falling ~15% over the word */
            double f0 = pitch_hz * (1.0 - 0.15 * pos / (double)(total ? total : 1));
            phase += f0 / rate;
            if (phase >= 1) phase -= 1;
            double g = phase < 0.4 ? 0.5 * (1 - s_cos(PI * phase / 0.4))
                     : phase < 0.56 ? s_cos(PI * (phase - 0.4) / 0.32) : 0;
            double src = (g - prev_g) * 8;             /* lip radiation: differentiate */
            prev_g = g;
            rng = rng * 1664525u + 1013904223u;
            double noise = (double)(rng >> 9) / (double)(1u << 23) - 1.0;
            double x = src * amp_v + noise * amp_n;
            double y = res_run(&r[2], res_run(&r[1], res_run(&r[0], x)));
            if (s->burst && k < rate / 60) y += res_run(&fr, noise) * s->burst * 1.5 * (1 - k / (rate / 60.0));
            if (amp_f > 0.001) y += res_run(&fr, noise) * amp_f * 1.5;
            hp += (y - hp) * 0.02;                     /* remove DC */
            double v = y - hp;
            if (v > peak) peak = v; else if (-v > peak) peak = -v;
            buf[o++] = (float)v;
        }
    }
    /* Loudness. Speech has a high peak-to-average ratio: normalising to the
       peak left words using only a few of the 4 bits a kit has. Compress:
       a level follower (2 ms attack, 40 ms release) evens out syllables, a
       soft clipper rounds the remaining spikes, then normalise. Gain is
       capped so pauses stay quiet and quiet consonants don't become hiss. */
    double env = 0, emax = 1e-9;
    double att = 1 - s_exp(-1.0 / (0.002 * rate)), rel = 1 - s_exp(-1.0 / (0.040 * rate));
    float *lev = malloc(sizeof(float) * (size_t)(o ? o : 1));
    if (!lev) { free(buf); if (err) snprintf(err, (size_t)errlen, "out of memory"); return -1; }
    for (int i = 0; i < o; i++) {
        double a = buf[i] < 0 ? -buf[i] : buf[i];
        env += (a - env) * (a > env ? att : rel);
        lev[i] = (float)env;
        if (env > emax) emax = env;
    }
    double opk = 1e-9;
    for (int i = 0; i < o; i++) {
        double g = 1.0 / (lev[i] + 0.15 * emax);           /* at most ~6.7x for quiet parts */
        double y = buf[i] * g * 0.9 * emax;                /* syllable peaks around 0.9 */
        y *= 0.6;          /* drive: louder costs vowel accuracy; at 0.6 every vowel's
                              F1/F2 stays within 7% of target (measured by LPC) */
        if (y > 3) y = 3; else if (y < -3) y = -3;
        y = y * (27 + y * y) / (27 + 9 * y * y);           /* tanh-like, |y| < 1 */
        buf[i] = (float)y;
        if (y > opk) opk = y; else if (-y > opk) opk = -y;
    }
    free(lev);
    double scale = 30000 / (opk > peak * 0 ? opk : 1);
    for (int i = 0; i < o; i++) out[i] = (int16_t)(buf[i] * scale);
    free(buf);
    return o;
}

int gbt_kit_speak(GbtSong *s, int kit, int slot, const char *text, int pitch_hz, char *err, int errlen) {
    static int16_t pcm[GBT_KIT_SAMPLES];
    int n = speech_render(text, pitch_hz, 100, pcm, GBT_KIT_SAMPLES, GBT_KIT_RATE, err, errlen);
    if (n < 0) return -1;
    if (gbt_kit_sample(s, kit, slot, pcm, n, GBT_KIT_RATE)) {
        if (err) snprintf(err, (size_t)errlen, "kit %X is full", kit);
        return -1;
    }
    char name[4] = {0};
    for (int i = 0, j = 0; text[i] && j < 3; i++)
        if ((text[i] >= 'A' && text[i] <= 'Z') || (text[i] >= 'a' && text[i] <= 'z')) name[j++] = text[i];
    gbt_kit_name(s, kit, slot, name);
    return 0;
}
