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
    char ph[1024];
    if (speech_to_phonemes(text, ph, sizeof ph)) { if (err) snprintf(err, (size_t)errlen, "nothing to say"); return -1; }
    int n = speech_render(ph, pitch_hz, 100, pcm, GBT_KIT_SAMPLES, GBT_KIT_RATE, err, errlen);
    if (n < 0) return -1;
    if (gbt_kit_sample(s, kit, slot, pcm, n, GBT_KIT_RATE)) {
        if (err) snprintf(err, (size_t)errlen, "kit %X is full", kit);
        return -1;
    }
    char name[4] = {0};
    for (int i = 0, j = 0; text[i] && j < 3; i++)
        if ((text[i] >= 'A' && text[i] <= 'Z') || (text[i] >= 'a' && text[i] <= 'z')) name[j++] = text[i];
    gbt_kit_name(s, kit, slot, name);
    char *say = s->kits[kit].say[slot];                 /* remember the words, for editing */
    int tl = (int)strlen(text);
    while (tl && (text[tl - 1] == ' ' || text[tl - 1] == '\t')) tl--;
    if (tl > GBT_SAY_LEN - 8) tl = GBT_SAY_LEN - 8;
    if (pitch_hz != 110) snprintf(say, GBT_SAY_LEN, "%.*s @%d", tl, text, pitch_hz);
    else snprintf(say, GBT_SAY_LEN, "%s", text);
    return 0;
}

/* ---------------- English to phonemes ---------------- */
/* Common words, especially irregular ones; everything else goes through
   the spelling rules below. */
static const char *const DICT[][2] = {
    {"a","AH"},{"about","AH B AW T"},{"after","AE F T ER"},{"again","AH G EH N"},{"all","AO L"},
    {"am","AE M"},{"an","AE N"},{"and","AE N D"},{"any","EH N IY"},{"are","AA R"},{"as","AE Z"},
    {"at","AE T"},{"away","AH W EY"},{"baby","B EY B IY"},{"bass","B EY S"},{"be","B IY"},
    {"beat","B IY T"},{"because","B IH K AO Z"},{"been","B IH N"},{"blue","B L UW"},{"boy","B OY"},
    {"but","B AH T"},{"by","B AY"},{"can","K AE N"},{"come","K AH M"},{"dance","D AE N S"},
    {"do","D UW"},{"does","D AH Z"},{"done","D AH N"},{"down","D AW N"},{"dream","D R IY M"},
    {"eight","EY T"},{"every","EH V R IY"},{"eye","AY"},{"five","F AY V"},{"for","F AO R"},
    {"four","F AO R"},{"from","F R AH M"},{"fun","F AH N"},{"game","G EY M"},{"get","G EH T"},
    {"give","G IH V"},{"go","G OW"},{"good","G UH D"},{"great","G R EY T"},{"have","HH AE V"},
    {"he","HH IY"},{"hello","HH AH L OW"},{"her","HH ER"},{"here","HH IY R"},{"hey","HH EY"},
    {"his","HH IH Z"},{"how","HH AW"},{"i","AY"},{"is","IH Z"},{"it","IH T"},{"just","JH AH S T"},
    {"know","N OW"},{"level","L EH V AH L"},{"life","L AY F"},{"light","L AY T"},{"like","L AY K"},
    {"live","L IH V"},{"love","L AH V"},{"me","M IY"},{"more","M AO R"},{"music","M Y UW Z IH K"},
    {"my","M AY"},{"night","N AY T"},{"nine","N AY N"},{"no","N OW"},{"not","N AA T"},
    {"now","N AW"},{"ok","OW K EY"},{"okay","OW K EY"},{"of","AH V"},{"oh","OW"},{"on","AA N"},{"one","W AH N"},{"only","OW N L IY"},
    {"or","AO R"},{"over","OW V ER"},{"people","P IY P AH L"},{"play","P L EY"},{"player","P L EY ER"},
    {"power","P AW ER"},{"put","P UH T"},{"ready","R EH D IY"},{"said","S EH D"},{"say","S EY"},
    {"see","S IY"},{"seven","S EH V AH N"},{"she","SH IY"},{"six","S IH K S"},{"so","S OW"},
    {"some","S AH M"},{"sound","S AW N D"},{"start","S T AA R T"},{"stop","S T AA P"},
    {"ten","T EH N"},{"that","DH AE T"},{"the","DH AH"},{"their","DH EH R"},{"them","DH EH M"},
    {"then","DH EH N"},{"there","DH EH R"},{"these","DH IY Z"},{"they","DH EY"},{"this","DH IH S"},
    {"those","DH OW Z"},{"three","TH R IY"},{"time","T AY M"},{"to","T UW"},{"today","T AH D EY"},
    {"two","T UW"},{"up","AH P"},{"us","AH S"},{"want","W AA N T"},{"was","W AA Z"},{"we","W IY"},
    {"were","W ER"},{"what","W AH T"},{"when","W EH N"},{"where","W EH R"},{"who","HH UW"},
    {"why","W AY"},{"will","W IH L"},{"win","W IH N"},{"with","W IH DH"},{"word","W ER D"},
    {"work","W ER K"},{"world","W ER L D"},{"yeah","Y EH"},{"yes","Y EH S"},{"you","Y UW"},
    {"your","Y AO R"},{"zero","Z IH R OW"},
};

static int is_vowel(char c) { return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u'; }

static void add(char *out, size_t size, const char *ph) {
    size_t n = strlen(out);
    if (n && n + 1 < size) { out[n++] = ' '; out[n] = 0; }
    snprintf(out + n, size - n, "%s", ph);
}

/* letter-to-sound rules for one lower-case word */
static void rules(const char *w, char *out, size_t size) {
    int n = (int)strlen(w);
    /* silent final e: "make" -> long a; "the", "be" are in the dictionary */
    int magic = n >= 3 && w[n - 1] == 'e' && !is_vowel(w[n - 2]) && is_vowel(w[n - 3]) &&
                !(n >= 4 && is_vowel(w[n - 4]));
    int end = (n >= 3 && w[n - 1] == 'e' && !is_vowel(w[n - 2])) ? n - 1 : n;
    for (int i = 0; i < end; ) {
        const char *p = w + i;
        int left = end - i;
        char c = p[0], nx = p[1];                     /* nx may be the silent e */
        #define M(s) (left >= (int)strlen(s) && !strncmp(p, s, strlen(s)))
        #define T(s, ph) if (M(s)) { add(out, size, ph); i += (int)strlen(s); continue; }
        /* multi-letter groups, longest first */
        T("tch", "CH"); T("igh", "AY"); T("eigh", "EY"); T("ough", "AO"); T("augh", "AO");
        if (i == 0) { T("kn", "N"); T("wr", "R"); T("rh", "R"); }
        if (i == n - 3 && !strcmp(p, "are")) { add(out, size, "EH R"); break; }   /* care, snare */
        if (i == n - 3 && !strcmp(p, "ire")) { add(out, size, "AY ER"); break; }  /* fire */
        if (i == n - 3 && !strcmp(p, "ore")) { add(out, size, "AO R"); break; }   /* more */
        T("sh", "SH"); T("ch", "CH"); T("th", "TH"); T("ph", "F"); T("wh", "W"); T("ck", "K");
        T("ng", "NG"); T("qu", "K W"); T("gh", "G");
        T("ee", "IY"); T("ea", "IY"); T("oo", "UW"); T("oa", "OW"); T("oi", "OY"); T("oy", "OY");
        T("ai", "EY"); T("ay", "EY"); T("au", "AO"); T("aw", "AO"); T("ei", "EY"); T("ey", "EY");
        T("ew", "UW"); T("ue", "UW"); T("ie", "IY");
        if (M("ow")) { add(out, size, i + 2 >= end ? "OW" : "AW"); i += 2; continue; }
        T("ou", "AW");
        T("ar", "AA R"); T("or", "AO R"); T("er", "ER"); T("ir", "ER"); T("ur", "ER");
        if (!is_vowel(c) && nx == c) { i++; continue; }          /* doubled consonant: once */
        if (is_vowel(c)) {
            int lng = magic && i == n - 3;                       /* vowel before C + silent e */
            static const char *SHORT[5] = { "AE", "EH", "IH", "AA", "AH" };
            static const char *LONG[5] = { "EY", "IY", "AY", "OW", "UW" };
            int v = c == 'a' ? 0 : c == 'e' ? 1 : c == 'i' ? 2 : c == 'o' ? 3 : 4;
            add(out, size, lng ? LONG[v] : SHORT[v]);
            i++;
            continue;
        }
        switch (c) {
        case 'b': add(out, size, "B"); break;
        case 'c': add(out, size, (nx == 'e' || nx == 'i' || nx == 'y') ? "S" : "K"); break;
        case 'd': add(out, size, "D"); break;
        case 'f': add(out, size, "F"); break;
        case 'g': add(out, size, (nx == 'e' || nx == 'i' || nx == 'y') && i > 0 ? "JH" : "G"); break;
        case 'h': add(out, size, "HH"); break;
        case 'j': add(out, size, "JH"); break;
        case 'k': add(out, size, "K"); break;
        case 'l': add(out, size, "L"); break;
        case 'm': add(out, size, "M"); break;
        case 'n': add(out, size, "N"); break;
        case 'p': add(out, size, "P"); break;
        case 'q': add(out, size, "K"); break;
        case 'r': add(out, size, "R"); break;
        case 's': add(out, size, i > 0 && i == end - 1 && !is_vowel(w[i - 1]) && w[i - 1] != 's' && w[i - 1] != 't' &&
                                 w[i - 1] != 'k' && w[i - 1] != 'p' && w[i - 1] != 'f' ? "Z" : "S"); break;
        case 't': add(out, size, "T"); break;
        case 'v': add(out, size, "V"); break;
        case 'w': add(out, size, "W"); break;
        case 'x': add(out, size, i == 0 ? "Z" : "K S"); break;
        case 'y': add(out, size, i == 0 ? "Y" : (i == end - 1 ? (end <= 3 ? "AY" : "IY") : "IH")); break;
        case 'z': add(out, size, "Z"); break;
        }
        i++;
        #undef T
        #undef M
    }
}

int speech_english(const char *text, char *out, int size) {
    out[0] = 0;
    char w[48];
    for (const char *p = text; ; ) {
        while (*p && !((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '\'')) {
            if ((*p == ',' || *p == '.' || *p == '!' || *p == '?') && out[0]) add(out, (size_t)size, "_");
            p++;
        }
        if (!*p) break;
        int n = 0;
        while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '\'') {
            char c = *p++;
            if (c == '\'') continue;
            if (n < 47) w[n++] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
        }
        w[n] = 0;
        const char *hit = NULL;
        for (size_t i = 0; i < sizeof DICT / sizeof DICT[0]; i++) if (!strcmp(DICT[i][0], w)) { hit = DICT[i][1]; break; }
        if (hit) add(out, (size_t)size, hit);
        else rules(w, out, (size_t)size);
    }
    /* no trailing pause */
    size_t len = strlen(out);
    while (len >= 2 && out[len - 1] == '_' && out[len - 2] == ' ') { out[len - 2] = 0; len -= 2; }
    return out[0] ? 0 : -1;
}

/* phonemes if there are capitals and every word is a phoneme, else English */
int speech_to_phonemes(const char *text, char *out, int size) {
    int caps = 0, all = 1, any = 0;
    char tok[16];
    for (const char *p = text; *p; ) {
        while (*p == ' ' || *p == '\t' || *p == ',' || *p == '-') p++;
        if (!*p) break;
        int k = 0;
        while (*p && *p != ' ' && *p != '\t' && *p != ',' && *p != '-' && k < 15) {
            if (*p >= 'A' && *p <= 'Z') caps = 1;
            tok[k++] = *p++;
        }
        tok[k] = 0;
        any = 1;
        if (lookup(tok) < 0) all = 0;
    }
    if (any && caps && all) { snprintf(out, (size_t)size, "%s", text); return 0; }
    return speech_english(text, out, size);
}
