/* gbtsynth.c - the wave synth: 16 waves that morph from one sound to
 * another, rendered into the wave table (LSDJ-style). Pure C99, no libm.
 *
 * Each wave: one period of a basic shape, squeezed by `phase`, filtered
 * (state-variable filter, oversampled 16x), scaled by `volume`, clipped
 * or folded, shifted vertically with wraparound, then averaged down to 32
 * samples and quantised to 4 bits. Every parameter except the shape,
 * filter type, resonance and distortion moves from its start value
 * (frame 0) to its end value (frame 15).
 */
#include "gbtrack.h"

#define N   512                     /* samples per period, before averaging */
#define PI  3.14159265358979323846

const char *const GBT_SYNTH_SHAPES[4]  = { "sine", "triangle", "saw", "square" };
const char *const GBT_SYNTH_FILTERS[4] = { "lowpass", "highpass", "bandpass", "off" };
const char *const GBT_SYNTH_DISTS[2]   = { "clip", "fold" };

void gbt_synth_default(GbtSynth *y) {
    y->shape = GBT_SYN_SAW; y->filter = GBT_FLT_LOWPASS; y->resonance = 0; y->distortion = GBT_DIST_CLIP;
    y->volume = y->volume_end = 0xFF;
    y->cutoff = y->cutoff_end = 0xFF;
    y->phase = y->phase_end = 0;
    y->vshift = y->vshift_end = 0;
}

static double ssin(double x) {
    const double TAU = 2 * PI;
    long k = (long)(x / TAU);
    x -= (double)k * TAU;
    if (x < 0) x += TAU;
    double sign = 1;
    if (x > PI) { x -= PI; sign = -1; }
    if (x > PI / 2) x = PI - x;
    double x2 = x * x;
    return sign * x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42 * (1 - x2 / 72 * (1 - x2 / 110)))));
}

static double shape_at(int shape, double u) {          /* u in [0,1): one period, -1..1 */
    switch (shape) {
    case GBT_SYN_SINE:     return ssin(2 * PI * u);
    case GBT_SYN_TRIANGLE: return u < 0.25 ? 4 * u : u < 0.75 ? 2 - 4 * u : 4 * u - 4;
    case GBT_SYN_SQUARE:   return u < 0.5 ? 1 : -1;
    default:               return 2 * u - 1;           /* saw */
    }
}

static double lerp(int a, int b, double t) { return (a + (b - a) * t) / 255.0; }

/* one wave: frame t in [0,1] between the start and end values */
static void render_wave(const GbtSynth *y, double t, uint8_t out[32]) {
    double vol = lerp(y->volume, y->volume_end, t), cut = lerp(y->cutoff, y->cutoff_end, t);
    double ph = lerp(y->phase, y->phase_end, t) * 0.94, vs = lerp(y->vshift, y->vshift_end, t);
    double h = 0.5 + 47.5 * cut * cut;                  /* cutoff: 0.5th to 48th harmonic */
    double f = 2 * ssin(PI * h / N);
    double q = 2 * (1 - (y->resonance & 15) / 15.0 * 0.94);   /* damping: 2 (none) .. 0.12 */
    double low = 0, band = 0, wave[N];
    for (int pass = 0; pass < 8; pass++)                /* let the filter settle */
        for (int i = 0; i < N; i++) {
            double u = (double)i / N;
            u = u < 1 - ph ? u / (1 - ph) : 1 - 1e-9;   /* phase: squeeze the period */
            double in = shape_at(y->shape, u), v;
            low += f * band;
            double high = in - low - q * band;
            band += f * high;
            switch (y->filter) {
            case GBT_FLT_LOWPASS:  v = low; break;
            case GBT_FLT_HIGHPASS: v = high; break;
            case GBT_FLT_BANDPASS: v = band; break;
            default:               v = in; break;
            }
            v *= vol;
            if (y->distortion == GBT_DIST_FOLD) {       /* fold back into -1..1 */
                for (int k = 0; k < 8 && (v > 1 || v < -1); k++) v = v > 1 ? 2 - v : -2 - v;
                if (v > 1) v = 1; else if (v < -1) v = -1;
            } else if (v > 1) v = 1;
            else if (v < -1) v = -1;
            v += 2 * vs;                                /* vertical shift, wrapping */
            while (v > 1) v -= 2;
            wave[i] = v;
        }
    for (int s = 0; s < 32; s++) {
        double acc = 0;
        for (int k = 0; k < N / 32; k++) acc += wave[s * (N / 32) + k];
        int q4 = (int)((acc / (N / 32) + 1) * 7.5 + 0.5);
        out[s] = (uint8_t)(q4 < 0 ? 0 : q4 > 15 ? 15 : q4);
    }
}

int gbt_synth_render(GbtSong *s, int n) {
    if (n < 0 || n >= GBT_NUM_SYNTHS) return -1;
    for (int k = 0; k < GBT_SYNTH_FRAMES; k++) {
        uint8_t w[32];
        render_wave(&s->synths[n], k / (double)(GBT_SYNTH_FRAMES - 1), w);
        gbt_wave_set(s, n * GBT_SYNTH_FRAMES + k, w);
    }
    return 0;
}
