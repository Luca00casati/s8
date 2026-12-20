/* gbtsong2.c - .s8 song format 2: named instruments and sections, notes as
 * lines of steps. docs/FORMAT.md describes it.
 *
 * A section is one row of the song: each channel's part becomes a chain of
 * phrases. Reading numbers them; writing turns any song back into sections
 * (transposed phrases are written as the notes that sound).
 */
#include "gbtsong.h"
#include "speech.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STEPS      GBT_ROWS                 /* in a bar */
#define MAX_BARS   GBT_ROWS                 /* in a section: a chain's rows */
#define MAX_STEPS  (STEPS * MAX_BARS)
#define MAX_SECS   1024

static const char *const CH_WORD[GBT_CHANNELS] = { "pulse1", "pulse2", "wave", "noise" };
static const char *const PAN_WORD[4]   = { "off", "left", "right", "both" };
static const char *const VIB_WORD[4]   = { "hf", "saw", "sine", "square" };
static const char *const LOOP_WORD[3]  = { "once", "forward", "pingpong" };
static const char *const DUTY_WORD[4]  = { "12.5%", "25%", "50%", "75%" };
static const char *const LEVEL_WORD[4] = { "0%", "100%", "50%", "25%" };
static const char *const DRUM_WORD[GBT_KIT_BUILTIN_COUNT] = {
    "kick", "snare", "closed-hat", "open-hat", "clap", "low-tom", "high-tom", "rim" };
static const char *const NOTE_WORD[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };

static int word_index(const char *w, const char *const *list, int n) {
    for (int i = 0; i < n; i++) if (!strcmp(w, list[i])) return i;
    return -1;
}
static int upper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int same_word(const char *a, const char *b) {          /* ignoring case */
    while (*a && upper(*a) == upper(*b)) a++, b++;
    return upper(*a) == upper(*b);
}
static int is_ws(char c) { return c == ' ' || c == '\t' || c == '\r'; }
static int hexd(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = (char)upper(c);
    return c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* letters, digits, - and _, not only dashes, and not a channel's name */
static int good_name(const char *n) {
    size_t len = strlen(n);
    int other = 0;
    if (!len || len >= GBT_NAME_LEN || word_index(n, CH_WORD, GBT_CHANNELS) >= 0) return 0;
    for (; *n; n++) {
        char c = (char)upper(*n);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
        if (c != '-') other = 1;
    }
    return other;
}

static int nibble(const GbtKit *k, int at) { return (k->data[at >> 1] >> ((at & 1) ? 0 : 4)) & 15; }

/* the slot a sample name means, or -1 */
static int slot_named(const GbtKit *k, const char *name) {
    for (int s = 0; s < GBT_KIT_SLOTS; s++) if (k->length[s] && k->name[s][0] && same_word(k->name[s], name)) return s;
    return -1;
}

/* "hello @160": the words and their pitch, as the editor takes them */
static int speak(GbtSong *s, int kit, int slot, const char *words, char *err, int errlen) {
    char text[GBT_SAY_LEN];
    int pitch = 110;
    snprintf(text, sizeof text, "%s", words);
    char *at = strchr(text, '@');
    if (at) { pitch = atoi(at + 1); *at = 0; }
    return gbt_kit_speak(s, kit, slot, text, pitch, err, errlen);
}

static void rests(GbtStep *st, int n) {
    for (int i = 0; i < n; i++) { st[i].note = 0; st[i].instr = GBT_NONE; st[i].cmd = 0; st[i].param = 0; }
}

/* ================= reading ================= */
typedef struct { char *text; int line; } Line;
typedef struct { Line head; Line *body; int nbody; } Block;
typedef struct {                            /* one line of a section */
    int ch, line, n;                        /* n: steps so far */
    char label[40];
    GbtStep st[MAX_STEPS];
} Part;
enum { CH_ABSENT, CH_PART, CH_RESTART };
typedef struct {
    char name[GBT_NAME_LEN];
    int bars, has[GBT_CHANNELS], chain[GBT_CHANNELS], listed;
} Section;

typedef struct {
    GbtSong *s;
    const char *dir;
    char *err; int errlen;
    Section *sec; int nsec;
    int ninstr, nphrase, nchain;
    int row, saw_song;
} Reader;

static int fail(Reader *rd, int line, const char *fmt, ...) {
    if (rd->err && rd->errlen > 0) {
        char msg[200];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(msg, sizeof msg, fmt, ap);
        va_end(ap);
        snprintf(rd->err, (size_t)rd->errlen, "line %d: %s", line, msg);
    }
    return line > 0 ? line : 1;
}

/* the next word, ended with a 0 in the text; NULL at the end */
static char *word(char **p) {
    char *t = *p;
    while (is_ws(*t)) t++;
    if (!*t) { *p = t; return NULL; }
    char *start = t;
    while (*t && !is_ws(*t)) t++;
    if (*t) *t++ = 0;
    *p = t;
    return start;
}
/* the next word of a line of music, copied, where '|' is a word of its own:
   1 = a word, 2 = '|', 0 = the end, -1 = too long */
static int take(char **p, char *out, size_t size) {
    char *t = *p;
    while (is_ws(*t)) t++;
    if (!*t) { *p = t; return 0; }
    if (*t == '|') { *p = t + 1; return 2; }
    size_t n = 0;
    while (t[n] && !is_ws(t[n]) && t[n] != '|') n++;
    *p = t + n;
    if (n >= size) return -1;
    memcpy(out, t, n);
    out[n] = 0;
    return 1;
}

static int number(const char *w, int lo, int hi, int *out) {
    const char *p = w ? w : "";
    int neg = 0, v = 0, n = 0;
    if (*p == '-' || *p == '+') neg = *p++ == '-';
    for (; *p >= '0' && *p <= '9' && n < 7; p++, n++) v = v * 10 + *p - '0';
    if (!n || *p) return -1;
    if (neg) v = -v;
    if (v < lo || v > hi) return -1;
    *out = v;
    return 0;
}

/* "C4", "F#3", "Bb2": the note, with *rest at what follows; or -1 */
static int note_at(const char *w, const char **rest) {
    static const int SEMI[7] = { 9, 11, 0, 2, 4, 5, 7 };      /* A..G */
    int l = upper(*w), acc = 0;
    if (l < 'A' || l > 'G') return -1;
    w++;
    if (*w == '#') { acc = 1; w++; } else if (*w == 'b') { acc = -1; w++; }
    if (*w < '0' || *w > '9') return -1;
    int n = (*w - '0' + 1) * 12 + SEMI[l - 'A'] + acc;
    *rest = w + 1;
    return n >= 12 && n <= 127 ? n : -1;
}
static int note_word(const char *w) {
    const char *rest;
    int n = w ? note_at(w, &rest) : -1;
    return n > 0 && !*rest ? n : -1;
}

static int effect(const char *w, char *cmd, uint8_t *param) {
    int c = upper(w[0]), a, b;
    if (c < 'A' || c > 'Z' || (a = hexd(w[1])) < 0 || (b = hexd(w[2])) < 0 || w[3]) return -1;
    *cmd = (char)c;
    *param = (uint8_t)(a << 4 | b);
    return 0;
}

/* ---- instruments, synths, tables, kits ---- */
static int find_instr(const Reader *rd, const char *name) {
    for (int i = 0; i < rd->ninstr; i++) if (!strcmp(rd->s->instr_name[i], name)) return i;
    return -1;
}

static int read_instrument(Reader *rd, char *p, int line) {
    GbtSong *s = rd->s;
    char *name = word(&p), *home = word(&p), *k;
    if (!name || !good_name(name)) return fail(rd, line, "an instrument needs a name: letters, digits, - and _, up to 15, and not a channel's");
    if (find_instr(rd, name) >= 0) return fail(rd, line, "there are two instruments called %s", name);
    int ch = home ? word_index(home, CH_WORD, GBT_CHANNELS) : -1;
    if (ch < 0) return fail(rd, line, "after %s, say its channel: pulse1, pulse2, wave or noise", name);
    if (rd->ninstr >= GBT_NUM_INSTR) return fail(rd, line, "too many instruments (%d at most)", GBT_NUM_INSTR);
    int id = rd->ninstr++, x;
    GbtInstrument *in = &s->instr[id];
    snprintf(s->instr_name[id], GBT_NAME_LEN, "%s", name);
    s->instr_home[id] = (uint8_t)(ch + 1);

    while ((k = word(&p))) {
        char *eq = strchr(k, '=');
        if (eq) {                                             /* a raw format 1 field */
            *eq = 0;
            const char *bad = s8_instr_field(in, k, eq + 1);
            if (bad) return fail(rd, line, "%s: %s", k, bad);
            continue;
        }
        if (!strcmp(k, "metallic"))  { in->noise_7bit = 1; continue; }
        if (!strcmp(k, "kit_loop"))  { in->kit_loop = 1; continue; }
        if (!strcmp(k, "kit_grit"))  { in->kit_grit = 1; continue; }
        static const char *const KEYS[] = { "volume", "fade", "rise", "duty", "length", "pan", "tune", "vibrato", "table", "table_speed",
                                            "wave", "synth", "frames", "speed", "loop", "kit", "kit2", "kit2_offset", "note" };
        if (word_index(k, KEYS, (int)(sizeof KEYS / sizeof KEYS[0])) < 0) return fail(rd, line, "%s: no such setting", k);
        const char *v = word(&p);
        int bad = !v;
        if (bad) v = "";
        #define NUM(lo, hi) (!bad && (bad = number(v, lo, hi, &x)) == 0)
        #define PICK(list, n) (!bad && (bad = (x = word_index(v, list, n)) < 0) == 0)
        if (!strcmp(k, "volume")) {                           /* 0-15, or a wave's level */
            if (strchr(v, '%')) { if (PICK(LEVEL_WORD, 4)) in->volume = (uint8_t)x; }
            else if (NUM(0, 15)) in->envelope = (uint8_t)(x << 4 | (in->envelope & 15));
        }
        else if (!strcmp(k, "fade"))   { if (NUM(0, 7)) in->envelope = (uint8_t)((in->envelope & 0xF0) | x); }
        else if (!strcmp(k, "rise"))   { if (NUM(0, 7)) in->envelope = (uint8_t)((in->envelope & 0xF0) | 8 | x); }
        else if (!strcmp(k, "duty"))   { if (PICK(DUTY_WORD, 4)) in->duty = (uint8_t)x; }
        else if (!strcmp(k, "length")) { if (NUM(0, 255)) in->length = (uint8_t)x; }
        else if (!strcmp(k, "pan"))    { if (PICK(PAN_WORD, 4)) in->pan = (uint8_t)x; }
        else if (!strcmp(k, "tune"))   { if (NUM(-128, 127)) in->finetune = (int8_t)x; }
        else if (!strcmp(k, "vibrato")) { if (PICK(VIB_WORD, 4)) in->vib_shape = (uint8_t)x; }
        else if (!strcmp(k, "table"))  { if (NUM(0, GBT_NUM_TABLES - 1)) in->table = (uint8_t)x; }
        else if (!strcmp(k, "table_speed")) {
            static const char *const SPEED[2] = { "tick", "step" };
            if (PICK(SPEED, 2)) in->table_step = (uint8_t)x;
        }
        else if (!strcmp(k, "wave"))   { if (NUM(0, GBT_NUM_WAVES - 1)) in->wave = (uint8_t)x; }
        else if (!strcmp(k, "synth"))  {
            if (NUM(0, GBT_NUM_SYNTHS - 1)) { in->wave = (uint8_t)(x * GBT_SYNTH_FRAMES); in->wave_frames = GBT_SYNTH_FRAMES; }
        }
        else if (!strcmp(k, "frames")) { if (NUM(0, 255)) in->wave_frames = (uint8_t)x; }
        else if (!strcmp(k, "speed"))  { if (NUM(0, 255)) in->wave_speed = (uint8_t)x; }
        else if (!strcmp(k, "loop"))   { if (PICK(LOOP_WORD, 3)) in->wave_loop = (uint8_t)x; }
        else if (!strcmp(k, "kit"))    { if (NUM(0, GBT_NUM_KITS - 1)) in->kit = (uint8_t)x; }
        else if (!strcmp(k, "kit2"))   { if (NUM(0, GBT_NUM_KITS - 1)) in->kit2 = (uint8_t)x; }
        else if (!strcmp(k, "kit2_offset")) { if (NUM(-128, 127)) in->kit2_offset = (int8_t)x; }
        else if (!bad) { x = note_word(v); bad = x < 0; if (!bad) s->instr_note[id] = (uint8_t)x; }     /* note */
        #undef NUM
        #undef PICK
        if (bad) return fail(rd, line, *v ? "%s can't be %s" : "%s needs a value", k, v);
    }
    return 0;
}

static int read_synth(Reader *rd, char *p, int line) {
    int id, x;
    char *k, *next = NULL;
    if (number(word(&p), 0, GBT_NUM_SYNTHS - 1, &id)) return fail(rd, line, "a synth needs a number, 0 to 15");
    GbtSynth *y = &rd->s->synths[id];
    while ((k = next ? next : word(&p))) {
        char *val = word(&p);
        next = NULL;
        if (!val) return fail(rd, line, "%s needs a value", k);
        int bad;
        if (!strcmp(k, "shape"))           { bad = (x = word_index(val, GBT_SYNTH_SHAPES, 4)) < 0; if (!bad) y->shape = (uint8_t)x; }
        else if (!strcmp(k, "filter"))     { bad = (x = word_index(val, GBT_SYNTH_FILTERS, 4)) < 0; if (!bad) y->filter = (uint8_t)x; }
        else if (!strcmp(k, "distortion")) { bad = (x = word_index(val, GBT_SYNTH_DISTS, 2)) < 0; if (!bad) y->distortion = (uint8_t)x; }
        else if (!strcmp(k, "resonance"))  { bad = number(val, 0, 15, &x); if (!bad) y->resonance = (uint8_t)x; }
        else {                                                /* N, or N to N */
            uint8_t *a, *b;
            if (!strcmp(k, "volume"))      { a = &y->volume; b = &y->volume_end; }
            else if (!strcmp(k, "cutoff")) { a = &y->cutoff; b = &y->cutoff_end; }
            else if (!strcmp(k, "phase"))  { a = &y->phase;  b = &y->phase_end; }
            else if (!strcmp(k, "shift"))  { a = &y->vshift; b = &y->vshift_end; }
            else return fail(rd, line, "%s: no such synth setting", k);
            bad = number(val, 0, 255, &x);
            if (!bad) {
                *a = *b = (uint8_t)x;
                next = word(&p);
                if (next && !strcmp(next, "to")) {
                    next = NULL;
                    val = word(&p);
                    if (!val) val = "nothing";
                    bad = number(val, 0, 255, &x);
                    if (!bad) *b = (uint8_t)x;
                }
            }
        }
        if (bad) return fail(rd, line, "%s can't be %s", k, val);
    }
    gbt_synth_render(rd->s, id);
    return 0;
}

static int read_table(Reader *rd, Block *b, char *p) {
    int id, row = 0, x;
    if (number(word(&p), 0, GBT_NUM_TABLES - 1, &id)) return fail(rd, b->head.line, "a table needs a number, 0 to 31");
    GbtTable *t = &rd->s->tables[id];
    for (int i = 0; i < b->nbody; i++) {                      /* a row ends at '|' or at the end of the line */
        int ncmd = 0, any = 0, r;
        char w[16];
        p = b->body[i].text;
        do {
            r = take(&p, w, sizeof w);
            if (r < 0) return fail(rd, b->body[i].line, "bad table row");
            if (r != 1) { if (any) row++; any = 0; ncmd = 0; continue; }
            if (row >= GBT_ROWS) return fail(rd, b->body[i].line, "a table has 16 rows at most");
            any = 1;
            if (!strcmp(w, ".")) continue;
            if (!strcmp(w, "---") && ncmd < 2) { ncmd++; continue; }
            if (!strncmp(w, "vol", 3) && !number(w + 3, 0, 15, &x)) { t->vol[row] = (uint8_t)x; continue; }
            if ((w[0] == '+' || w[0] == '-') && !number(w, -128, 127, &x)) { t->transpose[row] = (int8_t)x; continue; }
            if (ncmd < 2 && !effect(w, &t->cmd[ncmd][row], &t->param[ncmd][row])) { ncmd++; continue; }
            return fail(rd, b->body[i].line, "in a table, %s isn't volN, +N, -N or an effect (two at most)", w);
        } while (r);
    }
    return 0;
}

/* a slot's samples from another kit */
static int copy_slot(GbtSong *s, int kit, int slot, const GbtKit *from, int fslot) {
    GbtKit *k = &s->kits[kit];
    int len = from->length[fslot];
    if (!len || k->used + len > GBT_KIT_SAMPLES) return -1;
    for (int i = 0; i < len; i++) {
        int at = k->used + i, v = nibble(from, from->start[fslot] + i);
        uint8_t *b = &k->data[at >> 1];
        *b = (at & 1) ? (uint8_t)((*b & 0xF0) | v) : (uint8_t)((*b & 0x0F) | v << 4);
    }
    k->start[slot] = k->used;
    k->length[slot] = (uint16_t)len;
    k->used = (uint16_t)(k->used + len);
    return 0;
}

static int read_kit(Reader *rd, Block *b, char *p) {
    int id, ret = 0;
    GbtSong *s = rd->s;
    if (number(word(&p), 0, GBT_NUM_KITS - 1, &id)) return fail(rd, b->head.line, "a kit needs a number, 0 to 3");
    GbtKit *K = &s->kits[id];
    GbtSong *drums = NULL;                                    /* the built-in kit, made when needed */
    for (int i = 0; i < b->nbody && !ret; i++) {
        int line = b->body[i].line, x;
        p = b->body[i].text;
        const char *note = word(&p), *name = word(&p), *what = word(&p);
        int slot = what ? note_word(note) - GBT_KIT_NOTE(0) : -1;
        if (slot < 0 || slot >= GBT_KIT_SLOTS) { ret = fail(rd, line, "a kit line is NOTE NAME, then builtin, wav, say or data; notes go from C3 to D4"); break; }
        if (K->length[slot]) { ret = fail(rd, line, "%s is already in this kit", note); break; }
        while (is_ws(*p)) p++;                                /* the rest of the line, spaces and all */
        size_t n = strlen(p);
        while (n && is_ws(p[n - 1])) p[--n] = 0;
        if (!strcmp(what, "builtin")) {
            x = word_index(p, DRUM_WORD, GBT_KIT_BUILTIN_COUNT);
            if (x < 0) ret = fail(rd, line, "no built-in drum '%s': kick, snare, closed-hat, open-hat, clap, low-tom, high-tom or rim", p);
            else {
                if (!drums && (drums = malloc(sizeof *drums))) { gbt_song_init(drums); gbt_kit_builtin(drums, 0); }
                if (!drums) ret = fail(rd, line, "out of memory");
                else if (copy_slot(s, id, slot, &drums->kits[0], x)) ret = fail(rd, line, "kit %d is full", id);
            }
        } else if (!strcmp(what, "say")) {
            char e[100] = "";
            if (n >= GBT_SAY_LEN) ret = fail(rd, line, "too many words (%d letters at most)", GBT_SAY_LEN - 1);
            else if (speak(s, id, slot, p, e, sizeof e)) ret = fail(rd, line, "%s", e[0] ? e : "can't say that");
        } else if (!strcmp(what, "wav")) {
            char path[GBT_LINK_LEN];
            int full = p[0] == '/' || p[0] == '\\' || (p[0] && p[1] == ':');
            if (!rd->dir) ret = fail(rd, line, "this song needs the file %s, which can't be read from here", p);
            else if (snprintf(path, sizeof path, "%s%s", full ? "" : rd->dir, p) >= (int)sizeof path) ret = fail(rd, line, "the path of %s is too long", p);
            else if (gbt_kit_load_wav(s, id, slot, path)) ret = fail(rd, line, "can't load %s (missing, not a .wav, or kit %d is full)", path, id);
            else snprintf(K->link[slot], GBT_LINK_LEN, "%s", path);
        } else if (!strcmp(what, "data")) {
            int at = K->used;
            for (;;) {
                for (; *p && !ret; p++) {
                    if (is_ws(*p) || *p == '|') continue;
                    int d = hexd(*p);
                    if (d < 0 || at >= GBT_KIT_SAMPLES) ret = fail(rd, b->body[i].line, d < 0 ? "bad sample data" : "kit %d is full", id);
                    else {
                        uint8_t *q = &K->data[at >> 1];
                        *q = (at & 1) ? (uint8_t)((*q & 0xF0) | d) : (uint8_t)((*q & 0x0F) | d << 4);
                        at++;
                    }
                }
                if (ret || i + 1 >= b->nbody) break;
                p = b->body[i + 1].text;
                while (is_ws(*p)) p++;
                if (*p != '|') break;                         /* '|' continues the line above */
                i++;
            }
            if (!ret && at == K->used) ret = fail(rd, line, "no sample data");
            else if (!ret) {
                K->start[slot] = K->used;
                K->length[slot] = (uint16_t)(at - K->used);
                K->used = (uint16_t)at;
            }
        } else ret = fail(rd, line, "%s: expected builtin, wav, say or data", what);
        if (!ret) gbt_kit_name(s, id, slot, strcmp(name, "-") ? name : "");
    }
    free(drums);
    return ret;
}

/* ---- sections ---- */
/* the same bar again, or the same a few semitones up or down? */
static int phrase_for(Reader *rd, const GbtStep st[STEPS], int ch, int8_t *transpose) {
    GbtSong *s = rd->s;
    *transpose = 0;
    for (int p = 0; p < rd->nphrase; p++)
        if (!memcmp(s->phrases[p].row, st, sizeof s->phrases[p].row)) return p;
    int can = ch != GBT_NOI;                                  /* noise isn't transposed, nor are kits */
    for (int i = 0; i < STEPS && ch == GBT_WAV; i++)
        if (st[i].note && (st[i].instr == GBT_NONE || s->instr[st[i].instr].kit != GBT_NONE)) can = 0;
    for (int p = 0; p < rd->nphrase && can; p++) {
        const GbtStep *o = s->phrases[p].row;
        int by = 0, seen = 0, ok = 1;
        for (int i = 0; i < STEPS && ok; i++) {
            ok = !o[i].note == !st[i].note && o[i].instr == st[i].instr && o[i].cmd == st[i].cmd && o[i].param == st[i].param;
            if (!ok || !st[i].note) continue;
            int d = st[i].note - o[i].note;
            if (seen && d != by) ok = 0;
            by = d; seen = 1;
        }
        if (ok && seen) { *transpose = (int8_t)by; return p; }
    }
    if (rd->nphrase >= GBT_NUM_PHRASES) return -1;
    memcpy(s->phrases[rd->nphrase].row, st, sizeof s->phrases[0].row);
    return rd->nphrase++;
}

static int chain_for(Reader *rd, const GbtStep *st, int bars, int ch, int line) {
    GbtChain c;
    memset(c.phrase, GBT_NONE, sizeof c.phrase);
    memset(c.transpose, 0, sizeof c.transpose);
    for (int b = 0; b < bars; b++) {
        int p = phrase_for(rd, st + b * STEPS, ch, &c.transpose[b]);
        if (p < 0) { fail(rd, line, "too much music: more than %d different bars", GBT_NUM_PHRASES); return -1; }
        c.phrase[b] = (uint8_t)p;
    }
    for (int i = 0; i < rd->nchain; i++) if (!memcmp(&rd->s->chains[i], &c, sizeof c)) return i;
    if (rd->nchain >= GBT_NUM_CHAINS) { fail(rd, line, "too much music: more than %d different parts", GBT_NUM_CHAINS); return -1; }
    rd->s->chains[rd->nchain] = c;
    return rd->nchain++;
}

static int bad_step(Reader *rd, int line, const Part *pt, const char *w) {
    return fail(rd, line, "%s: %s isn't a step (a note like C4 or F#3, or . x ~ off)", pt->label, w);
}

/* the steps of one line of text, added to a part */
static int read_steps(Reader *rd, Part *pt, char *p, int line, int instr, int xnote) {
    char w[MAX_STEPS + 8];
    int r;
    while ((r = take(&p, w, sizeof w))) {
        if (r < 0) return fail(rd, line, "%s: more than %d bars", pt->label, MAX_BARS);
        if (r == 2) {
            if (pt->n % STEPS) return fail(rd, line, "%s: bar %d has %d steps, not %d", pt->label, pt->n / STEPS + 1, pt->n % STEPS, STEPS);
            continue;
        }
        if (!strcmp(w, "%")) {                                /* the bar before, again */
            if (pt->n % STEPS || !pt->n) return fail(rd, line, "%s: %% repeats the bar before, so it goes where a bar starts", pt->label);
            if (pt->n + STEPS > MAX_STEPS) return fail(rd, line, "%s: more than %d bars", pt->label, MAX_BARS);
            memcpy(pt->st + pt->n, pt->st + pt->n - STEPS, STEPS * sizeof *pt->st);
            pt->n += STEPS;
            continue;
        }
        size_t len = strlen(w), hits = 0;
        while (w[hits] == '.' || upper(w[hits]) == 'X') hits++;
        int packed = hits == len, count = packed ? (int)len : 1;      /* "x...x..." is a step a letter */
        const char *fx = packed ? NULL : strchr(w, ':');
        if (pt->n + count > MAX_STEPS) return fail(rd, line, "%s: more than %d bars", pt->label, MAX_BARS);
        for (int i = 0; i < count; i++) {
            GbtStep *st = &pt->st[pt->n];
            const char *t = w + i;
            int one = packed || fx == w + 1;                  /* a one-letter step, maybe with an effect */
            rests(st, 1);
            if (*t == '.' && one) { /* nothing new */ }
            else if (upper(*t) == 'X' && one) {
                if (!xnote) return fail(rd, line, "%s: an x needs a note: add one to the instrument, like \"note C4\"", pt->label);
                st->note = (uint8_t)xnote; st->instr = (uint8_t)instr;
            }
            else if (*t == '~' && (!w[1] || fx == w + 1)) {
                if (instr == GBT_NONE) return fail(rd, line, "%s: ~ needs an instrument", pt->label);
                st->instr = (uint8_t)instr;
            }
            else if (!strcmp(w, "off")) { st->cmd = 'K'; st->param = 0; }
            else if (fx != w) {
                const char *rest;
                int n = note_at(w, &rest);
                if (n < 0) return bad_step(rd, line, pt, w);
                st->note = (uint8_t)n; st->instr = (uint8_t)instr;
                if (!strncmp(rest, "maj", 3) || !strncmp(rest, "min", 3)) {
                    st->cmd = 'C'; st->param = rest[1] == 'a' ? 0x47 : 0x37;
                    if (rest[3]) return bad_step(rd, line, pt, w);
                }
                else if (*rest && rest != fx) return bad_step(rd, line, pt, w);
            }
            if (fx && effect(fx + 1, &st->cmd, &st->param))
                return fail(rd, line, "%s: %s isn't an effect: a letter and two hex digits, like V42", pt->label, fx + 1);
            pt->n++;
        }
    }
    return 0;
}

static int read_section(Reader *rd, Block *b, char *p) {
    GbtSong *s = rd->s;
    int line = b->head.line, bars = 0, is_free = 0, ret = 0, nparts = 0, longest = 0;
    char *w = word(&p);
    if (!w || !good_name(w)) return fail(rd, line, "a section needs a name: letters, digits, - and _, up to 15");
    for (int i = 0; i < rd->nsec; i++) if (!strcmp(rd->sec[i].name, w)) return fail(rd, line, "there are two sections called %s", w);
    if (rd->nsec >= MAX_SECS) return fail(rd, line, "too many sections");
    Section *sec = &rd->sec[rd->nsec];
    memset(sec, 0, sizeof *sec);
    snprintf(sec->name, sizeof sec->name, "%s", w);
    while ((w = word(&p))) {
        if (!strcmp(w, "free")) is_free = 1;
        else if (!strcmp(w, "bars")) { if (number(word(&p), 1, MAX_BARS, &bars)) return fail(rd, line, "bars goes from 1 to %d", MAX_BARS); }
        else return fail(rd, line, "after a section's name: bars N, or free (not %s)", w);
    }

    Part *parts = b->nbody ? malloc((size_t)b->nbody * sizeof *parts) : NULL, *pt = NULL;
    GbtStep *all = malloc(GBT_CHANNELS * MAX_STEPS * sizeof *all);
    int instr = GBT_NONE, xnote = 0, len[GBT_CHANNELS] = { 0 };
    if (!all || (b->nbody && !parts)) { ret = fail(rd, line, "out of memory"); goto done; }
    for (int i = 0; i < b->nbody; i++) {
        int ln = b->body[i].line;
        p = b->body[i].text;
        while (is_ws(*p)) p++;
        if (*p != '|') {                                      /* a new part: NAME[.SAMPLE][@CHANNEL] */
            char label[40];
            if (take(&p, label, sizeof label) != 1) { ret = fail(rd, ln, "expected an instrument's name"); goto done; }
            int ch = word_index(label, CH_WORD, GBT_CHANNELS);
            instr = GBT_NONE; xnote = 0;
            if (ch < 0) {
                char name[40];
                snprintf(name, sizeof name, "%s", label);
                char *at = strchr(name, '@'), *dot;
                if (at) *at++ = 0;
                if ((dot = strchr(name, '.'))) *dot++ = 0;
                instr = find_instr(rd, name);
                if (instr < 0) { ret = fail(rd, ln, "there is no instrument called %s", name); goto done; }
                ch = s->instr_home[instr] - 1;
                if (at && (ch = word_index(at, CH_WORD, GBT_CHANNELS)) < 0) { ret = fail(rd, ln, "there is no channel called %s", at); goto done; }
                xnote = s->instr_note[instr];
                if (dot) {
                    int kit = s->instr[instr].kit, slot = kit < GBT_NUM_KITS ? slot_named(&s->kits[kit], dot) : -1;
                    if (slot < 0) { ret = fail(rd, ln, "%s has no sample called %s", name, dot); goto done; }
                    xnote = GBT_KIT_NOTE(slot);
                }
            } else {
                char *q = p, r[16];
                if (take(&q, r, sizeof r) == 1 && !strcmp(r, "restart") && take(&q, r, sizeof r) == 0) {
                    if (sec->has[ch]) { ret = fail(rd, ln, "%s plays in this section, so it can't restart", label); goto done; }
                    sec->has[ch] = CH_RESTART;
                    pt = NULL;
                    continue;
                }
            }
            for (int k = 0; k < nparts; k++)
                if (!strcmp(parts[k].label, label)) { ret = fail(rd, ln, "%s is already in this section: start its next line with |", label); goto done; }
            pt = &parts[nparts++];
            pt->ch = ch; pt->line = ln; pt->n = 0;
            snprintf(pt->label, sizeof pt->label, "%s", label);
        } else if (!pt) { ret = fail(rd, ln, "| continues a part, but there is none above"); goto done; }
        if ((ret = read_steps(rd, pt, p, ln, instr, xnote))) goto done;
    }

    for (int k = 0; k < nparts; k++) {
        pt = &parts[k];
        if (!pt->n || pt->n % STEPS) { ret = fail(rd, pt->line, "%s: bar %d has %d steps, not %d", pt->label, pt->n / STEPS + 1, pt->n % STEPS, STEPS); goto done; }
        if (sec->has[pt->ch] == CH_RESTART) { ret = fail(rd, pt->line, "%s: its channel restarts, so it can't play here", pt->label); goto done; }
        sec->has[pt->ch] = CH_PART;
        if (pt->n / STEPS > longest) longest = pt->n / STEPS;
    }
    if (bars && longest > bars) { ret = fail(rd, line, "%s has %d bars, not %d", sec->name, longest, bars); goto done; }
    sec->bars = bars ? bars : longest ? longest : 1;

    rests(all, GBT_CHANNELS * MAX_STEPS);
    for (int k = 0; k < nparts; k++) {
        pt = &parts[k];
        int n = pt->n / STEPS, total = is_free ? n : sec->bars;
        if (total % n) { ret = fail(rd, pt->line, "%s has %d bars, which don't repeat evenly in the section's %d", pt->label, n, total); goto done; }
        if (total > len[pt->ch]) len[pt->ch] = total;
        for (int i = 0; i < total * STEPS; i++) {
            const GbtStep *st = &pt->st[i % pt->n];
            GbtStep *to = &all[pt->ch * MAX_STEPS + i];
            if (!st->note && st->instr == GBT_NONE && !st->cmd) continue;
            if (to->note || to->instr != GBT_NONE || to->cmd) {
                ret = fail(rd, pt->line, "bar %d, step %d: %s plays when something else on %s does (a channel plays one thing at a time)",
                           i / STEPS + 1, i % STEPS + 1, pt->label, CH_WORD[pt->ch]);
                goto done;
            }
            *to = *st;
        }
    }
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        if (sec->has[ch] != CH_PART) continue;
        sec->chain[ch] = chain_for(rd, all + ch * MAX_STEPS, len[ch], ch, line);
        if (sec->chain[ch] < 0) { ret = line; goto done; }
    }
    rd->nsec++;
done:
    free(all);
    free(parts);
    return ret;
}

/* ---- the song: which section on which row ---- */
static int read_order(Reader *rd, int *order, char *p, int line) {
    char *w;
    while ((w = word(&p))) {
        int at = -1;
        if (strcmp(w, "-")) {
            for (int i = 0; i < rd->nsec && at < 0; i++) if (!strcmp(rd->sec[i].name, w)) at = i;
            if (at < 0) return fail(rd, line, "there is no section called %s", w);
            rd->sec[at].listed = 1;
        }
        if (rd->row >= GBT_SONG_ROWS) return fail(rd, line, "the song is too long (%d sections at most)", GBT_SONG_ROWS);
        order[rd->row++] = at;
    }
    return 0;
}

static int arrange(Reader *rd, int *order) {
    GbtSong *s = rd->s;
    for (int i = 0; i < rd->nsec; i++) {                      /* no song line: every section in turn; */
        if (rd->sec[i].listed) continue;                      /* else those left out go after the end */
        if (rd->saw_song && rd->row && order[rd->row - 1] >= 0 && rd->row < GBT_SONG_ROWS) order[rd->row++] = -1;
        if (rd->row < GBT_SONG_ROWS) { order[rd->row++] = i; if (rd->saw_song && rd->row < GBT_SONG_ROWS) order[rd->row++] = -1; }
        else if (!rd->saw_song) return fail(rd, 1, "the song is too long (%d sections at most)", GBT_SONG_ROWS);
    }
    GbtStep quiet[MAX_STEPS];
    rests(quiet, MAX_STEPS);
    for (int a = 0, b; a < rd->row; a = b + 1) {              /* blocks between empty rows loop by themselves */
        int used[GBT_CHANNELS] = { 0 }, any = 0;
        for (b = a; b < rd->row && order[b] >= 0; b++)
            for (int ch = 0; ch < GBT_CHANNELS; ch++)
                if (rd->sec[order[b]].has[ch]) used[ch] = any = 1;
        for (int r = a; r < b; r++) {
            const Section *sec = &rd->sec[order[r]];
            snprintf(s->row_name[r], GBT_NAME_LEN, "%s", sec->name);
            for (int ch = 0; ch < GBT_CHANNELS; ch++) {
                int c = GBT_NONE;
                if (sec->has[ch] == CH_PART) c = sec->chain[ch];
                else if (sec->has[ch] == CH_ABSENT && (used[ch] || !any)) {     /* silent, but as long as the rest */
                    c = chain_for(rd, quiet, sec->bars, ch, 1);
                    if (c < 0) return 1;
                }
                s->song[r][ch] = (uint8_t)c;
            }
        }
    }
    return 0;
}

static int read_block(Reader *rd, Block *b, int pass, int *order) {
    GbtSong *s = rd->s;
    char *p = b->head.text;
    int line = b->head.line, x;
    size_t kl = 0;                                            /* the keyword, still in the text: */
    while (p[kl] && !is_ws(p[kl])) kl++;                      /* each block is read in one pass */
    #define IS(w) (kl == sizeof w - 1 && !strncmp(p, w, kl))
    int body = IS("table") || IS("kit") || IS("section") || IS("song") || IS("song:");
    int when = IS("section") || IS("wave") ? 1 : IS("song") || IS("song:") ? 2 : 0;
    if (when != pass) return 0;
    if (b->nbody && !body) return fail(rd, b->body[0].line, "this line shouldn't be indented");
    char *rest = p + kl;
    if (IS("s8song")) return 0;
    if (IS("tempo")) {
        if (number(word(&rest), 20, 999, &x)) return fail(rd, line, "tempo goes from 20 to 999");
        s->tempo = x;
        return 0;
    }
    if (IS("instrument")) return read_instrument(rd, rest, line);
    if (IS("synth"))      return read_synth(rd, rest, line);
    if (IS("table"))      return read_table(rd, b, rest);
    if (IS("kit"))        return read_kit(rd, b, rest);
    if (IS("section"))    return read_section(rd, b, rest);
    if (IS("groove")) {
        uint8_t ticks[GBT_ROWS];
        int id, n = 0;
        char *w;
        if (number(word(&rest), 0, GBT_NUM_GROOVES - 1, &id)) return fail(rd, line, "a groove needs a number, 0 to 31");
        while ((w = word(&rest))) {
            if (n >= GBT_ROWS || number(w, 0, 255, &x)) return fail(rd, line, "a groove is up to 16 numbers: how many ticks each step lasts");
            ticks[n++] = (uint8_t)x;
        }
        if (!n) return fail(rd, line, "a groove needs the ticks of its steps, like 8 4");
        gbt_groove(s, id, ticks, n);
        return 0;
    }
    if (IS("wave")) {
        int id, n = 0;
        char *w = word(&rest);
        if (number(w, 0, GBT_NUM_WAVES - 1, &id)) return fail(rd, line, "a wave needs a number, 0 to 255");
        for (; *rest; rest++) {
            if (is_ws(*rest)) continue;
            int d = hexd(*rest);
            if (d < 0 || n >= 32) { n = -1; break; }
            uint8_t *q = &s->waves[id][n >> 1];
            *q = (n & 1) ? (uint8_t)((*q & 0xF0) | d) : (uint8_t)((*q & 0x0F) | d << 4);
            n++;
        }
        return n == 32 ? 0 : fail(rd, line, "a wave is 32 hex digits");
    }
    if (IS("song") || IS("song:")) {
        rd->saw_song = 1;
        int r = read_order(rd, order, rest, line);
        for (int i = 0; i < b->nbody && !r; i++) r = read_order(rd, order, b->body[i].text, b->body[i].line);
        return r;
    }
    #undef IS
    return fail(rd, line, "%.*s: expected tempo, instrument, synth, wave, table, groove, kit, section or song", (int)(kl < 30 ? kl : 30), p);
}

int s8_song_parse2(GbtSong *s, const char *src, const char *dir, char *err, int errlen) {
    Reader rd;
    memset(&rd, 0, sizeof rd);
    rd.s = s; rd.dir = dir; rd.err = err; rd.errlen = errlen;
    if (err && errlen > 0) err[0] = 0;
    gbt_song_init(s);
    s->format = 2;
    size_t len = strlen(src);
    int nlines = 1, nblocks = 0, ret = 0, kept = 0;
    for (size_t i = 0; i < len; i++) if (src[i] == '\n') nlines++;
    char *buf = malloc(len + 1);
    Line *lines = malloc((size_t)nlines * sizeof *lines);
    Block *blocks = malloc((size_t)nlines * sizeof *blocks);
    int *order = malloc(GBT_SONG_ROWS * sizeof *order);
    rd.sec = malloc(MAX_SECS * sizeof *rd.sec);
    if (!buf || !lines || !blocks || !order || !rd.sec) { ret = fail(&rd, 1, "out of memory"); goto done; }
    memcpy(buf, src, len + 1);

    char *p = buf;
    for (int i = 0; i < nlines && !ret; i++) {
        char *t = p, *nl = strchr(p, '\n');
        if (nl) { *nl = 0; p = nl + 1; } else p += strlen(p);
        for (char *h = t; *h; h++)                            /* '#' starts a comment, but C#4 is a note */
            if (*h == '#' && (h == t || is_ws(h[-1]))) { *h = 0; break; }
        char *first = t;
        while (is_ws(*first)) first++;
        if (!*first) continue;
        lines[kept].text = t;
        lines[kept].line = i + 1;
        if (first == t) { blocks[nblocks].head = lines[kept]; blocks[nblocks].body = &lines[kept + 1]; blocks[nblocks++].nbody = 0; }
        else if (nblocks) blocks[nblocks - 1].nbody++;
        else ret = fail(&rd, i + 1, "indented line outside a block");
        kept++;
    }
    for (int pass = 0; pass < 3 && !ret; pass++)              /* things can be used above where they are made */
        for (int i = 0; i < nblocks && !ret; i++) ret = read_block(&rd, &blocks[i], pass, order);
    if (!ret) ret = arrange(&rd, order);
done:
    free(rd.sec);
    free(order);
    free(blocks);
    free(lines);
    free(buf);
    return ret;
}

/* ================= writing ================= */
typedef struct { char *p; size_t n, cap; int bad; } Out;

static void out(Out *o, const char *fmt, ...) {
    char tmp[400];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0 || n >= (int)sizeof tmp) { o->bad = 1; return; }
    if (o->n + (size_t)n + 1 > o->cap) {
        size_t cap = (o->cap + (size_t)n + 1) * 2;
        char *p = realloc(o->p, cap);
        if (!p) { o->bad = 1; return; }
        o->p = p; o->cap = cap;
    }
    memcpy(o->p + o->n, tmp, (size_t)n + 1);
    o->n += (size_t)n;
}
static void pad(Out *o, int n) { while (n-- > 0) out(o, " "); }

typedef struct { int instr, slot; } Key;    /* instr GBT_NONE: the channel's own line; slot -1: none */
typedef struct { char label[40]; int ch, bars, xnote; Key key; GbtStep st[MAX_STEPS]; } WLine;
typedef struct { const GbtChain *chain; int restart; } Cell;

typedef struct {
    const GbtSong *s;
    Out o;
    int used[GBT_NUM_INSTR], home[GBT_NUM_INSTR], xnote[GBT_NUM_INSTR];
    char name[GBT_NUM_INSTR][GBT_NAME_LEN];
    char (*taken)[GBT_NAME_LEN]; int ntaken;                  /* section names */
    uint8_t phrase_done[GBT_NUM_PHRASES], chain_done[GBT_NUM_CHAINS];
    WLine *lines; int nlines, cap;
} Writer;

static const GbtChain *valid_chain(const GbtSong *s, int c) {
    return c < GBT_NUM_CHAINS && s->chains[c].phrase[0] != GBT_NONE ? &s->chains[c] : NULL;
}
static int chain_bars(const GbtChain *c) { int n = 0; while (n < GBT_ROWS && c->phrase[n] != GBT_NONE) n++; return n; }

static void note_text(int note, char *buf, size_t size) { snprintf(buf, size, "%s%d", NOTE_WORD[note % 12], note / 12 - 1); }

/* where each instrument plays, what `x` is for it, and its name */
static int survey(Writer *w, const GbtSong *def) {
    const GbtSong *s = w->s;
    int (*on)[GBT_CHANNELS] = calloc(GBT_NUM_INSTR, sizeof *on), (*notes)[128] = calloc(GBT_NUM_INSTR, sizeof *notes);
    if (!on || !notes) { free(on); free(notes); return -1; }
    for (int r = 0; r < GBT_SONG_ROWS; r++)
        for (int ch = 0; ch < GBT_CHANNELS; ch++) {
            const GbtChain *c = valid_chain(s, s->song[r][ch]);
            for (int b = 0; c && b < chain_bars(c); b++)
                for (int i = 0; i < STEPS; i++) {
                    const GbtStep *st = &s->phrases[c->phrase[b]].row[i];
                    if (st->instr >= GBT_NUM_INSTR) continue;
                    on[st->instr][ch]++;
                    if (st->note < 128) notes[st->instr][st->note]++;
                }
        }
    for (int p = 0; p < GBT_NUM_PHRASES; p++)                 /* also in phrases the song doesn't reach */
        for (int i = 0; i < STEPS; i++)
            if (s->phrases[p].row[i].instr < GBT_NUM_INSTR) w->used[s->phrases[p].row[i].instr] = 1;
    for (int i = 0; i < GBT_NUM_INSTR; i++) {
        const GbtInstrument *in = &s->instr[i];
        if (memcmp(in, &def->instr[i], sizeof *in) || s->instr_name[i][0]) w->used[i] = 1;
        int home = in->kit < GBT_NUM_KITS || in->wave_frames ? GBT_WAV : in->noise_7bit ? GBT_NOI : GBT_PU1, best = 0;
        for (int ch = 0; ch < GBT_CHANNELS; ch++) if (on[i][ch] > best) { best = on[i][ch]; home = ch; }
        if (s->instr_home[i] >= 1 && s->instr_home[i] <= GBT_CHANNELS) home = s->instr_home[i] - 1;
        w->home[i] = home;
        best = 0;
        for (int n = 12; n < 128 && home == GBT_NOI; n++) if (notes[i][n] > best) { best = notes[i][n]; w->xnote[i] = n; }
        if (s->instr_note[i] >= 12 && s->instr_note[i] < 128) w->xnote[i] = s->instr_note[i];
        if (w->used[i] && good_name(s->instr_name[i])) {      /* keep the names given, once each */
            int dup = 0;
            for (int k = 0; k < i; k++) if (!strcmp(w->name[k], s->instr_name[i])) dup = 1;
            if (!dup) snprintf(w->name[i], GBT_NAME_LEN, "%s", s->instr_name[i]);
        }
    }
    for (int i = 0; i < GBT_NUM_INSTR; i++) {
        if (!w->used[i] || w->name[i][0]) continue;
        int n = w->xnote[i], home = w->home[i];
        const char *base = home == GBT_PU1 ? "lead" : home == GBT_PU2 ? "harmony" :
                           home == GBT_WAV ? (s->instr[i].kit < GBT_NUM_KITS ? "drums" : "bass") :
                           !n ? "noise-a" : n < 60 ? "kick" : n >= 96 ? "hat" : "snare";
        for (int k = 1; ; k++) {
            int dup = 0;
            char name[GBT_NAME_LEN];
            if (k == 1) snprintf(name, sizeof name, "%s", base); else snprintf(name, sizeof name, "%s%d", base, k);
            for (int j = 0; j < GBT_NUM_INSTR; j++) if (!strcmp(w->name[j], name)) dup = 1;
            if (!dup) { memcpy(w->name[i], name, sizeof name); break; }
        }
    }
    free(on);
    free(notes);
    return 0;
}

static void write_instrument(Writer *w, int i, const GbtInstrument *d) {
    const GbtInstrument *in = &w->s->instr[i];
    Out *o = &w->o;
    out(o, "instrument %s %s", w->name[i], CH_WORD[w->home[i]]);
    #define RAW(field, key) out(o, " " key "=%02X", (uint8_t)in->field)
    if (in->envelope != d->envelope) {
        int period = in->envelope & 7, up = in->envelope & 8;
        if (up && !period) RAW(envelope, "envelope");
        else {
            out(o, " volume %d", in->envelope >> 4);
            if (period) out(o, up ? " rise %d" : " fade %d", period);
        }
    }
    if (in->volume != d->volume) { if (in->volume < 4) out(o, " volume %s", LEVEL_WORD[in->volume]); else RAW(volume, "volume"); }
    if (in->duty != d->duty) { if (in->duty < 4) out(o, " duty %s", DUTY_WORD[in->duty]); else RAW(duty, "duty"); }
    if (in->length != d->length) out(o, " length %d", in->length);
    if (in->sweep != d->sweep) RAW(sweep, "sweep");
    if (in->pan != d->pan) { if (in->pan < 4) out(o, " pan %s", PAN_WORD[in->pan]); else RAW(pan, "pan"); }
    if (in->finetune != d->finetune) out(o, " tune %d", in->finetune);
    if (in->vib_shape != d->vib_shape) { if (in->vib_shape < 4) out(o, " vibrato %s", VIB_WORD[in->vib_shape]); else RAW(vib_shape, "vib"); }
    if (in->table != d->table) { if (in->table < GBT_NUM_TABLES) out(o, " table %d", in->table); else RAW(table, "table"); }
    if (in->table_step != d->table_step) { if (in->table_step == 1) out(o, " table_speed step"); else RAW(table_step, "table_step"); }
    if (in->wave_frames == GBT_SYNTH_FRAMES && in->wave % GBT_SYNTH_FRAMES == 0) out(o, " synth %d", in->wave / GBT_SYNTH_FRAMES);
    else {
        if (in->wave != d->wave) out(o, " wave %d", in->wave);
        if (in->wave_frames != d->wave_frames) out(o, " frames %d", in->wave_frames);
    }
    if (in->wave_speed != d->wave_speed) out(o, " speed %d", in->wave_speed);
    if (in->wave_loop != d->wave_loop) { if (in->wave_loop < 3) out(o, " loop %s", LOOP_WORD[in->wave_loop]); else RAW(wave_loop, "wave_loop"); }
    if (in->noise_7bit != d->noise_7bit) { if (in->noise_7bit == 1) out(o, " metallic"); else RAW(noise_7bit, "noise_7bit"); }
    if (in->kit != d->kit) { if (in->kit < GBT_NUM_KITS) out(o, " kit %d", in->kit); else RAW(kit, "kit"); }
    if (in->kit_loop != d->kit_loop) { if (in->kit_loop == 1) out(o, " kit_loop"); else RAW(kit_loop, "kit_loop"); }
    if (in->kit2 != d->kit2) { if (in->kit2 < GBT_NUM_KITS) out(o, " kit2 %d", in->kit2); else RAW(kit2, "kit2"); }
    if (in->kit2_offset != d->kit2_offset) out(o, " kit2_offset %d", in->kit2_offset);
    if (in->kit_grit != d->kit_grit) { if (in->kit_grit == 1) out(o, " kit_grit"); else RAW(kit_grit, "kit_grit"); }
    #undef RAW
    if (w->xnote[i]) { char n[8]; note_text(w->xnote[i], n, sizeof n); out(o, " note %s", n); }
    out(o, "\n");
}

/* synth settings, then the waves they don't already make */
static void write_waves(Writer *w, GbtSong *tmp) {
    const GbtSong *s = w->s;
    Out *o = &w->o;
    GbtSynth d;
    gbt_synth_default(&d);
    int first = 1;
    for (int i = 0; i < GBT_NUM_SYNTHS; i++) {
        const GbtSynth *y = &s->synths[i];
        int at = i * GBT_SYNTH_FRAMES, set = memcmp(y, &d, sizeof d) != 0;
        size_t size = GBT_SYNTH_FRAMES * sizeof s->waves[0];
        if (!set && !memcmp(tmp->waves[at], s->waves[at], size)) continue;      /* as new */
        uint8_t was[GBT_SYNTH_FRAMES][16];
        memcpy(was, tmp->waves[at], size);
        tmp->synths[i] = *y;
        gbt_synth_render(tmp, i);
        if (!set && memcmp(tmp->waves[at], s->waves[at], size)) { memcpy(tmp->waves[at], was, size); continue; }
        out(o, "%ssynth %d shape %s", first ? "\n" : "", i, GBT_SYNTH_SHAPES[y->shape & 3]);
        first = 0;
        if (y->filter != d.filter) out(o, " filter %s", GBT_SYNTH_FILTERS[y->filter & 3]);
        if (y->resonance) out(o, " resonance %d", y->resonance & 15);
        if (y->distortion) out(o, " distortion %s", GBT_SYNTH_DISTS[y->distortion & 1]);
        #define MOVE(field, key) \
            if (y->field != y->field##_end) out(o, " " key " %d to %d", y->field, y->field##_end); \
            else if (y->field != d.field) out(o, " " key " %d", y->field)
        MOVE(volume, "volume"); MOVE(cutoff, "cutoff"); MOVE(phase, "phase"); MOVE(vshift, "shift");
        #undef MOVE
        out(o, "\n");
    }
    first = 1;
    for (int i = 0; i < GBT_NUM_WAVES; i++) {
        if (!memcmp(s->waves[i], tmp->waves[i], 16)) continue;
        out(o, "%swave %d ", first ? "\n" : "", i);
        first = 0;
        for (int k = 0; k < 16; k++) out(o, "%02X", s->waves[i][k]);
        out(o, "\n");
    }
}

static void write_tables(Writer *w, const GbtSong *def) {
    Out *o = &w->o;
    for (int i = 0; i < GBT_NUM_TABLES; i++) {
        const GbtTable *t = &w->s->tables[i];
        int last = -1;
        #define PLAIN(r) (t->vol[r] == GBT_NONE && !t->transpose[r] && !t->cmd[0][r] && !t->cmd[1][r])
        for (int r = 0; r < GBT_ROWS; r++) if (!PLAIN(r)) last = r;
        if (last < 0) continue;
        out(o, "\ntable %d\n", i);
        for (int r = 0; r <= last; r++) {
            out(o, r % 8 ? " | " : r ? "\n  " : "  ");
            if (PLAIN(r)) { out(o, "."); continue; }
            const char *sp = "";
            if (t->vol[r] != GBT_NONE) { out(o, "vol%d", t->vol[r] & 15); sp = " "; }
            if (t->transpose[r]) { out(o, "%s%s%d", sp, t->transpose[r] > 0 ? "+" : "", t->transpose[r]); sp = " "; }
            if (t->cmd[0][r]) { out(o, "%s%c%02X", sp, t->cmd[0][r], t->param[0][r]); sp = " "; }
            if (t->cmd[1][r]) out(o, "%s%s%c%02X", sp, t->cmd[0][r] ? "" : "--- ", t->cmd[1][r], t->param[1][r]);
        }
        #undef PLAIN
        out(o, "\n");
    }
    int first = 1;
    for (int i = 0; i < GBT_NUM_GROOVES; i++) {
        const GbtGroove *g = &w->s->grooves[i];
        if (!memcmp(g, &def->grooves[i], sizeof *g)) continue;
        out(o, "%sgroove %d", first ? "\n" : "", i);
        first = 0;
        for (int k = 0; k < GBT_ROWS && (g->ticks[k] || !k); k++) out(o, " %d", g->ticks[k]);
        out(o, "\n");
    }
}

static int same_slot(const GbtKit *a, int sa, const GbtKit *b, int sb) {
    if (a->length[sa] != b->length[sb]) return 0;
    for (int i = 0; i < a->length[sa]; i++) if (nibble(a, a->start[sa] + i) != nibble(b, b->start[sb] + i)) return 0;
    return 1;
}

/* can this text be the rest of a line, and come back the same? */
static int plain_text(const char *t) {
    size_t n = strlen(t);
    if (!n || is_ws(t[0]) || is_ws(t[n - 1]) || t[0] == '#') return 0;
    for (size_t i = 0; i < n; i++) if ((unsigned char)t[i] < ' ' || (t[i] == '#' && is_ws(t[i - 1]))) return 0;
    return 1;
}

/* Samples are written as what made them, if that still makes the same ones. */
static void write_kits(Writer *w, GbtSong *tmp, const char *dir) {
    Out *o = &w->o;
    int drums = 0;
    for (int k = 0; k < GBT_NUM_KITS; k++) {
        const GbtKit *K = &w->s->kits[k];
        int any = 0;
        for (int sl = 0; sl < GBT_KIT_SLOTS; sl++) {
            if (!K->length[sl]) continue;
            if (!any) out(o, "\nkit %d\n", k);
            any = 1;
            if (!drums) { gbt_kit_clear(tmp, 0); gbt_kit_builtin(tmp, 0); drums = 1; }   /* tmp: kit 0 the drums, kit 1 to try in */
            char note[8];
            const char *name = K->name[sl][0] && !strchr(K->name[sl], '|') ? K->name[sl] : "-";
            note_text(GBT_KIT_NOTE(sl), note, sizeof note);
            out(o, "  %s ", note);
            pad(o, 3 - (int)strlen(note));
            out(o, "%s", name);
            pad(o, 3 - (int)strlen(name));

            int d = 0;
            while (d < GBT_KIT_BUILTIN_COUNT && !same_slot(K, sl, &tmp->kits[0], d)) d++;
            if (d < GBT_KIT_BUILTIN_COUNT) { out(o, " builtin %s\n", DRUM_WORD[d]); continue; }
            char e[80];
            if (K->say[sl][0] && plain_text(K->say[sl])) {
                gbt_kit_clear(tmp, 1);
                if (!speak(tmp, 1, 0, K->say[sl], e, sizeof e) && same_slot(K, sl, &tmp->kits[1], 0)) { out(o, " say %s\n", K->say[sl]); continue; }
            }
            if (dir && K->link[sl][0]) {
                const char *link = K->link[sl];
                size_t dl = strlen(dir);
                int full = link[0] == '/' || link[0] == '\\' || link[1] == ':', under = dl && !strncmp(link, dir, dl);
                gbt_kit_clear(tmp, 1);
                if ((full || under || !dl) && plain_text(link + (under ? dl : 0)) &&
                    !gbt_kit_load_wav(tmp, 1, 0, link) && same_slot(K, sl, &tmp->kits[1], 0)) { out(o, " wav %s\n", link + (under ? dl : 0)); continue; }
            }
            out(o, " data");
            for (int i = 0; i < K->length[sl]; i++) {
                if (i % 100 == 0) out(o, "\n    | ");
                out(o, "%X", nibble(K, K->start[sl] + i));
            }
            out(o, "\n");
        }
    }
}

/* ---- sections ---- */
static WLine *line_for(Writer *w, int ch, Key key, int bars) {
    for (int i = 0; i < w->nlines; i++)
        if (w->lines[i].ch == ch && w->lines[i].key.instr == key.instr && w->lines[i].key.slot == key.slot) return &w->lines[i];
    if (w->nlines == w->cap) {
        int cap = w->cap ? w->cap * 2 : 16;
        WLine *l = realloc(w->lines, (size_t)cap * sizeof *l);
        if (!l) { w->o.bad = 1; return NULL; }
        w->lines = l; w->cap = cap;
    }
    WLine *l = &w->lines[w->nlines++];
    l->ch = ch; l->bars = bars; l->key = key; l->xnote = 0;
    rests(l->st, MAX_STEPS);
    if (key.instr == GBT_NONE) snprintf(l->label, sizeof l->label, "%s", CH_WORD[ch]);
    else {
        int other = w->home[key.instr] != ch;
        const char *sample = key.slot >= 0 ? w->s->kits[w->s->instr[key.instr].kit].name[key.slot] : NULL;
        snprintf(l->label, sizeof l->label, "%s%s%s%s%s", w->name[key.instr], sample ? "." : "", sample ? sample : "",
                 other ? "@" : "", other ? CH_WORD[ch] : "");
        l->xnote = sample ? GBT_KIT_NOTE(key.slot) : w->xnote[key.instr];
    }
    return l;
}

/* a sample that can have a line of its own ("drums.KIK"), or -1 */
static int slot_line(const GbtSong *s, int kit, int note) {
    int slot = note - GBT_KIT_NOTE(0);
    if (kit >= GBT_NUM_KITS || slot < 0 || slot >= GBT_KIT_SLOTS) return -1;
    const GbtKit *k = &s->kits[kit];
    return k->length[slot] && good_name(k->name[slot]) && slot_named(k, k->name[slot]) == slot ? slot : -1;
}

/* one channel's steps, sorted into lines by instrument */
static void spread(Writer *w, int ch, const GbtChain *c, int keep_empty) {
    const GbtSong *s = w->s;
    int bars = chain_bars(c), kit = -1, before = w->nlines;   /* kit: -1 = not known yet */
    Key none = { GBT_NONE, -1 }, now = none;
    for (int b = 0; b < bars; b++)
        for (int i = 0; i < STEPS; i++) {
            GbtStep st = s->phrases[c->phrase[b]].row[i];
            if (st.instr >= GBT_NUM_INSTR) st.instr = GBT_NONE;
            if (!st.cmd) st.param = 0;
            if (!st.note && st.instr == GBT_NONE && !st.cmd) continue;
            Key key = st.note || st.instr != GBT_NONE ? none : now;
            if (st.instr != GBT_NONE) { key.instr = st.instr; kit = s->instr[st.instr].kit; }
            if (st.note) {
                int tr = ch == GBT_NOI ? 0 : c->transpose[b], n = st.note + tr;
                if (ch == GBT_WAV && tr) {                    /* kits play as they are: is it one? */
                    if (kit < 0) { w->o.bad = 1; return; }
                    if (kit < GBT_NUM_KITS) n = st.note;
                    else if (kit != GBT_NONE) { w->o.bad = 1; return; }
                }
                if (n > 127) n = 127;
                if (n < 12) { w->o.bad = 1; return; }         /* below C0: can't be written */
                st.note = (uint8_t)n;
                if (ch == GBT_WAV && st.instr != GBT_NONE) key.slot = slot_line(s, s->instr[st.instr].kit, n);
            }
            WLine *l = line_for(w, ch, key, bars);
            if (!l) return;
            l->st[b * STEPS + i] = st;
            now = key;
        }
    if (w->nlines == before && keep_empty) line_for(w, ch, none, bars);
}

static void step_text(const GbtStep *st, int xnote, char *buf, size_t size) {
    char fx[8] = "", base[12] = "";
    if (st->cmd) snprintf(fx, sizeof fx, ":%c%02X", st->cmd, st->param);
    if (st->note && st->note == xnote) snprintf(base, sizeof base, "x");
    else if (st->note) {
        note_text(st->note, base, sizeof base);
        if (st->cmd == 'C' && (st->param == 0x47 || st->param == 0x37)) snprintf(fx, sizeof fx, "%s", st->param == 0x47 ? "maj" : "min");
    }
    else if (st->instr != GBT_NONE) snprintf(base, sizeof base, "~");
    else if (st->cmd == 'K' && !st->param) { snprintf(buf, size, "off"); return; }
    else if (!st->cmd) snprintf(base, sizeof base, ".");
    snprintf(buf, size, "%s%s", base, fx);
}

static int only_hits(const GbtStep *bar, int xnote) {
    for (int i = 0; i < STEPS; i++)
        if (bar[i].cmd || (bar[i].note ? bar[i].note != xnote : bar[i].instr != GBT_NONE)) return 0;
    return 1;
}

static void write_part(Writer *w, const WLine *l, int label_w) {
    Out *o = &w->o;
    char t[16];
    int width = 1;
    for (int b = 0; b < l->bars; b++)
        for (int i = 0; i < STEPS && !only_hits(l->st + b * STEPS, l->xnote); i++) {
            step_text(&l->st[b * STEPS + i], l->xnote, t, sizeof t);
            const char *colon = strchr(t, ':');
            int n = colon ? (int)(colon - t) : (int)strlen(t);                     /* effects stick out, rather than widen every column */
            if (n > width) width = n;
        }
    out(o, "  %s", l->label);
    pad(o, label_w - (int)strlen(l->label));
    for (int b = 0; b < l->bars; b++) {
        const GbtStep *bar = l->st + b * STEPS;
        if (b && !memcmp(bar, bar - STEPS, STEPS * sizeof *bar)) { out(o, " | %%"); continue; }
        if (b) { out(o, "\n  "); pad(o, label_w); out(o, " | "); } else out(o, "   ");
        int hits = only_hits(bar, l->xnote);
        for (int i = 0; i < STEPS; i++) {
            step_text(&bar[i], l->xnote, t, sizeof t);
            if (i) out(o, hits ? (i % 4 ? "" : " ") : " ");
            out(o, "%s", t);
            if (!hits && i < STEPS - 1) pad(o, width - (int)strlen(t) + (i % 4 == 3));
        }
    }
    out(o, "\n");
}

static void write_section(Writer *w, const char *name, const Cell cell[GBT_CHANNELS]) {
    Out *o = &w->o;
    int bars = 0, is_free = 0, printed = 0, label_w = 0;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        if (!cell[ch].chain) continue;
        int n = chain_bars(cell[ch].chain);
        if (bars && n != bars) is_free = 1;
        if (n > bars) bars = n;
    }
    w->nlines = 0;
    for (int ch = 0; ch < GBT_CHANNELS; ch++)
        if (cell[ch].chain) spread(w, ch, cell[ch].chain, chain_bars(cell[ch].chain) != bars);
    if (o->bad) return;
    for (int i = 0; i < w->nlines; i++) {
        WLine *l = &w->lines[i];
        if ((int)strlen(l->label) > label_w) label_w = (int)strlen(l->label);
        for (int n = 1; n < l->bars && !is_free; n++) {       /* a part that repeats is written once */
            if (l->bars % n || memcmp(l->st, l->st + n * STEPS, (size_t)((l->bars - n) * STEPS) * sizeof *l->st)) continue;
            l->bars = n;
        }
        if (l->bars > printed) printed = l->bars;
    }
    out(o, "\nsection %s", name);
    if (is_free) out(o, " free");
    else if (printed < bars) out(o, " bars %d", bars);
    out(o, "\n");
    for (int i = 0; i < w->nlines; i++) write_part(w, &w->lines[i], label_w);
    for (int ch = 0; ch < GBT_CHANNELS; ch++) if (cell[ch].restart) out(o, "  %s restart\n", CH_WORD[ch]);
}

static int name_taken(const Writer *w, const char *n) {
    for (int i = 0; i < w->ntaken; i++) if (!strcmp(w->taken[i], n)) return 1;
    for (int r = 0; r < GBT_SONG_ROWS; r++) if (!strcmp(w->s->row_name[r], n)) return 1;
    return 0;
}

/* A, B ... Z, A2, B2 ... or spare1, spare2 ... */
static void new_name(Writer *w, int spare, char *buf) {
    for (int i = 0; ; i++) {
        if (spare) snprintf(buf, GBT_NAME_LEN, "spare%d", i + 1);
        else if (i < 26) snprintf(buf, GBT_NAME_LEN, "%c", 'A' + i);
        else snprintf(buf, GBT_NAME_LEN, "%c%d", 'A' + i % 26, i / 26 + 1);
        if (!name_taken(w, buf)) return;
    }
}

static void mark(Writer *w, const GbtChain *c) {
    for (int b = 0; b < chain_bars(c); b++) w->phrase_done[c->phrase[b]] = 1;
    if (c >= w->s->chains && c < w->s->chains + GBT_NUM_CHAINS) w->chain_done[c - w->s->chains] = 1;
}

/* the channel a chain was probably meant for */
static int guess_channel(const Writer *w, const GbtChain *c) {
    for (int b = 0; b < chain_bars(c); b++)
        for (int i = 0; i < STEPS; i++) {
            int in = w->s->phrases[c->phrase[b]].row[i].instr;
            if (in < GBT_NUM_INSTR) return w->home[in];
        }
    return GBT_PU1;
}

static void write_spare(Writer *w, const GbtChain *c) {
    Cell cell[GBT_CHANNELS];
    char name[GBT_NAME_LEN];
    memset(cell, 0, sizeof cell);
    cell[guess_channel(w, c)].chain = c;
    if (w->ntaken >= MAX_SECS) { w->o.bad = 1; return; }
    new_name(w, 1, name);
    memcpy(w->taken[w->ntaken++], name, GBT_NAME_LEN);
    write_section(w, name, cell);
    mark(w, c);
}

static int row_empty(const GbtSong *s, int r) {
    for (int c = 0; c < GBT_CHANNELS; c++) if (valid_chain(s, s->song[r][c])) return 0;
    return 1;
}

static void write_sections(Writer *w) {
    const GbtSong *s = w->s;
    typedef struct { char name[GBT_NAME_LEN]; Cell cell[GBT_CHANNELS]; } Sec;
    Sec *secs = calloc(GBT_SONG_ROWS, sizeof *secs);
    int row_sec[GBT_SONG_ROWS], nsecs = 0, last = -1;
    if (!secs) { w->o.bad = 1; return; }
    for (int r = 0; r < GBT_SONG_ROWS; r++) {
        Cell cell[GBT_CHANNELS];
        memset(cell, 0, sizeof cell);
        row_sec[r] = -1;
        if (row_empty(s, r)) continue;
        last = r;
        for (int ch = 0; ch < GBT_CHANNELS; ch++) cell[ch].chain = valid_chain(s, s->song[r][ch]);
        /* a channel with nothing here goes back to the start of its block. That
           matters if it plays elsewhere between the nearest empty rows */
        for (int ch = 0; ch < GBT_CHANNELS; ch++)
            for (int dir = -1; dir <= 1 && !cell[ch].chain && !cell[ch].restart; dir += 2)
                for (int q = r + dir; q >= 0 && q < GBT_SONG_ROWS && !row_empty(s, q); q += dir)
                    if (valid_chain(s, s->song[q][ch])) { cell[ch].restart = 1; break; }
        const char *want = good_name(s->row_name[r]) ? s->row_name[r] : "";
        int at = -1, clash = 0;
        for (int i = 0; i < nsecs && at < 0; i++) {
            int same = 1;
            for (int ch = 0; ch < GBT_CHANNELS; ch++)
                if (secs[i].cell[ch].chain != cell[ch].chain || secs[i].cell[ch].restart != cell[ch].restart) same = 0;
            if (same && (!*want || !strcmp(want, secs[i].name))) at = i;
            else if (*want && !strcmp(want, secs[i].name)) clash = 1;
        }
        if (at < 0) {
            at = nsecs++;
            memcpy(secs[at].cell, cell, sizeof cell);
            if (*want && !clash) snprintf(secs[at].name, GBT_NAME_LEN, "%s", want);
            else new_name(w, 0, secs[at].name);
            memcpy(w->taken[w->ntaken++], secs[at].name, GBT_NAME_LEN);
        }
        row_sec[r] = at;
    }
    for (int i = 0; i < nsecs; i++) {
        write_section(w, secs[i].name, secs[i].cell);
        for (int ch = 0; ch < GBT_CHANNELS; ch++) if (secs[i].cell[ch].chain) mark(w, secs[i].cell[ch].chain);
    }

    /* work the song doesn't play: chains, then loose phrases */
    int listed = w->ntaken;
    for (int c = 0; c < GBT_NUM_CHAINS; c++) if (!w->chain_done[c] && valid_chain(s, c)) write_spare(w, &s->chains[c]);
    GbtChain loose;
    GbtStep empty[STEPS];
    int n = 0, channel = 0;
    rests(empty, STEPS);
    memset(&loose, 0, sizeof loose);
    memset(loose.phrase, GBT_NONE, sizeof loose.phrase);
    for (int p = 0; p <= GBT_NUM_PHRASES; p++) {
        int ch = 0;
        if (p < GBT_NUM_PHRASES) {
            GbtChain one = loose;
            if (w->phrase_done[p] || !memcmp(s->phrases[p].row, empty, sizeof empty)) continue;
            memset(one.phrase, GBT_NONE, sizeof one.phrase);
            one.phrase[0] = (uint8_t)p;
            ch = guess_channel(w, &one);
        }
        if (n && (p == GBT_NUM_PHRASES || n == GBT_ROWS || ch != channel)) {
            write_spare(w, &loose);
            memset(loose.phrase, GBT_NONE, sizeof loose.phrase);
            n = 0;
        }
        if (p < GBT_NUM_PHRASES) { loose.phrase[n++] = (uint8_t)p; channel = ch; }
    }

    if (last >= 0 || w->ntaken > listed) {
        out(&w->o, "\nsong");
        if (last < 0) out(&w->o, " -");
        for (int r = 0; r <= last; r++) out(&w->o, "%s%s", r && r % 8 == 0 ? "\n  " : " ", row_sec[r] < 0 ? "-" : secs[row_sec[r]].name);
        out(&w->o, "\n");
    }
    free(secs);
}

char *s8_song_text2(const GbtSong *s, const char *dir) {
    Writer *w = calloc(1, sizeof *w);
    GbtSong *def = malloc(sizeof *def), *tmp = malloc(sizeof *tmp);
    char *text = NULL;
    if (w) { w->s = s; w->taken = calloc(MAX_SECS + GBT_SONG_ROWS, sizeof *w->taken); }
    if (w && def && tmp && w->taken) {
        gbt_song_init(def);
        *tmp = *def;
        if (survey(w, def)) w->o.bad = 1;
        out(&w->o, "s8song 2\ntempo %d\n\n", s->tempo);
        for (int i = 0; i < GBT_NUM_INSTR; i++) if (w->used[i]) write_instrument(w, i, &def->instr[i]);
        write_waves(w, tmp);
        write_tables(w, def);
        write_kits(w, tmp, dir);
        write_sections(w);
        /* does it load? A song can be too big once its parts are written out */
        if (!w->o.bad && !s8_song_parse2(tmp, w->o.p, dir, NULL, 0)) { text = w->o.p; w->o.p = NULL; }
    }
    if (w) { free(w->o.p); free(w->lines); free(w->taken); }
    free(w);
    free(def);
    free(tmp);
    return text;
}
