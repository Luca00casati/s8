/* gbtsong.c - .s8 text song format 1: save / load (format 2: gbtsong2.c).
 *
 * Line based; '#' at line start or after a space starts a comment. A header line starts at column 0; the
 * lines under it that start with whitespace are its body. Numbers are hex
 * (LSDJ style), "--" means empty, signed values are two's complement.
 *
 *   s8song 1
 *   tempo 140
 *   instr 00 envelope=C3 duty=02 vib=sine      # only non-default fields
 *   table 00                                    # 16 rows: VOL TRANSPOSE CMD CMD
 *     - 18 --- ---                              # VOL is - or 0-F
 *   groove 00 06 06
 *   wave 10 0123456789ABCDEF0123456789ABCDEF    # 32 4-bit samples
 *   kit 0 00 0B2F KIK                           # kit, slot, sample count, name
 *     8899AABB...                               # 4-bit samples as hex digits
 *   chain 00                                    # rows: PHRASE TRANSPOSE
 *     00 00
 *   phrase 00                                   # rows: NOTE INSTR CMD
 *     E-5 00 ---
 *   song                                        # rows: ROW PU1 PU2 WAV NOI
 *     00 00 01 02 03
 *
 * Anything not mentioned keeps its gbt_song_init() default.
 */
#include "gbtrack.h"
#include "gbtsong.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ================= writing ================= */
static const char *NOTE_NAME[12] = {"C-","C#","D-","D#","E-","F-","F#","G-","G#","A-","A#","B-"};
static const char *PAN_NAME[4]   = {"OFF", "L", "R", "LR"};
static const char *VIB_NAME[4]   = {"hf", "saw", "sine", "square"};
static const char *LOOP_NAME[3]  = {"once", "forward", "pingpong"};

static void put_byte(FILE *f, int v) {
    if ((v & 0xFF) == GBT_NONE) fputs("--", f); else fprintf(f, "%02X", v & 0xFF);
}
static void put_cmd(FILE *f, char cmd, int param) {
    if (cmd) fprintf(f, "%c%02X", cmd, param & 0xFF); else fputs("---", f);
}

static void write_instr(FILE *f, int i, const GbtInstrument *in, const GbtInstrument *d) {
    char buf[512];
    int n = 0;
    #define FIELD(name, fmt, val) \
        do { if (in->name != d->name) n += snprintf(buf + n, sizeof buf - (size_t)n, fmt, val); } while (0)
    #define HEX(name) \
        do { if (in->name != d->name) { \
            if ((uint8_t)in->name == GBT_NONE) n += snprintf(buf + n, sizeof buf - (size_t)n, " " #name "=--"); \
            else n += snprintf(buf + n, sizeof buf - (size_t)n, " " #name "=%02X", (uint8_t)in->name); } } while (0)
    HEX(envelope); HEX(volume); HEX(duty); HEX(length); HEX(sweep);
    FIELD(pan, " pan=%s", PAN_NAME[in->pan & 3]);
    HEX(finetune);
    FIELD(vib_shape, " vib=%s", VIB_NAME[in->vib_shape & 3]);
    HEX(table); HEX(table_step); HEX(wave); HEX(wave_frames); HEX(wave_speed);
    FIELD(wave_loop, " wave_loop=%s", LOOP_NAME[in->wave_loop < 3 ? in->wave_loop : 0]);
    HEX(noise_7bit); HEX(kit); HEX(kit_loop); HEX(kit2); HEX(kit2_offset); HEX(kit_grit);
    #undef FIELD
    #undef HEX
    if (n) fprintf(f, "instr %02X%s\n", i, buf);
}

static void write_synth(FILE *f, int i, const GbtSynth *y) {
    GbtSynth d;
    gbt_synth_default(&d);
    if (!memcmp(y, &d, sizeof d)) return;
    fprintf(f, "synth %X shape=%s filter=%s resonance=%X dist=%s", i, GBT_SYNTH_SHAPES[y->shape & 3],
            GBT_SYNTH_FILTERS[y->filter & 3], y->resonance & 15, GBT_SYNTH_DISTS[y->distortion & 1]);
    fprintf(f, " volume=%02X volume_end=%02X cutoff=%02X cutoff_end=%02X", y->volume, y->volume_end, y->cutoff, y->cutoff_end);
    fprintf(f, " phase=%02X phase_end=%02X vshift=%02X vshift_end=%02X\n", y->phase, y->phase_end, y->vshift, y->vshift_end);
}

static int phrase_empty(const GbtPhrase *p) {
    for (int r = 0; r < GBT_ROWS; r++)
        if (p->row[r].note || p->row[r].instr != GBT_NONE || p->row[r].cmd) return 0;
    return 1;
}

static int write1(const GbtSong *s, FILE *f) {
    GbtSong *d = malloc(sizeof *d);                  /* defaults to diff against */
    if (!d) return -1;
    gbt_song_init(d);

    fprintf(f, "s8song 1\ntempo %d\n", s->tempo);

    fputs("\n# instruments\n", f);
    for (int i = 0; i < GBT_NUM_INSTR; i++) write_instr(f, i, &s->instr[i], &d->instr[i]);
    for (int i = 0; i < GBT_NUM_SYNTHS; i++) write_synth(f, i, &s->synths[i]);

    for (int t = 0; t < GBT_NUM_TABLES; t++) {
        const GbtTable *tb = &s->tables[t];
        if (!memcmp(tb, &d->tables[t], sizeof *tb)) continue;
        fprintf(f, "\ntable %02X\n", t);
        for (int r = 0; r < GBT_ROWS; r++) {
            fputs("  ", f);
            if (tb->vol[r] == GBT_NONE) fputc('-', f); else fprintf(f, "%X", tb->vol[r] & 15);
            fprintf(f, " %02X ", (uint8_t)tb->transpose[r]);
            put_cmd(f, tb->cmd[0][r], tb->param[0][r]);
            fputc(' ', f);
            put_cmd(f, tb->cmd[1][r], tb->param[1][r]);
            fputc('\n', f);
        }
    }

    int first = 1;
    for (int g = 0; g < GBT_NUM_GROOVES; g++) {
        if (!memcmp(&s->grooves[g], &d->grooves[g], sizeof s->grooves[g])) continue;
        if (first) { fputs("\n# grooves\n", f); first = 0; }
        fprintf(f, "groove %02X", g);
        for (int i = 0; i < GBT_ROWS && s->grooves[g].ticks[i]; i++) fprintf(f, " %02X", s->grooves[g].ticks[i]);
        fputc('\n', f);
    }

    first = 1;
    for (int w = 0; w < GBT_NUM_WAVES; w++) {
        if (!memcmp(s->waves[w], d->waves[w], 16)) continue;
        if (first) { fputs("\n# waves\n", f); first = 0; }
        fprintf(f, "wave %02X ", w);
        for (int i = 0; i < 16; i++) fprintf(f, "%02X", s->waves[w][i]);
        fputc('\n', f);
    }

    for (int k = 0; k < GBT_NUM_KITS; k++) {
        const GbtKit *kit = &s->kits[k];
        for (int sl = 0; sl < GBT_KIT_SLOTS; sl++) {
            int len = kit->length[sl];
            if (!len) continue;
            if (kit->say[sl][0]) fprintf(f, "\nsay %X %02X %.*s", k, sl, GBT_SAY_LEN, kit->say[sl]);
            fprintf(f, "\nkit %X %02X %04X", k, sl, len);
            if (kit->name[sl][0]) fprintf(f, " %.3s", kit->name[sl]);
            for (int i = 0; i < len; i++) {
                int at = kit->start[sl] + i;
                if (i % 64 == 0) fputs("\n  ", f);
                fprintf(f, "%X", (kit->data[at >> 1] >> ((at & 1) ? 0 : 4)) & 15);
            }
            fputc('\n', f);
        }
    }

    for (int c = 0; c < GBT_NUM_CHAINS; c++) {
        const GbtChain *ch = &s->chains[c];
        int last = -1;
        for (int r = 0; r < GBT_ROWS; r++)
            if (ch->phrase[r] != GBT_NONE || ch->transpose[r]) last = r;
        if (last < 0) continue;
        fprintf(f, "\nchain %02X\n", c);
        for (int r = 0; r <= last; r++) {
            fputs("  ", f);
            put_byte(f, ch->phrase[r]);
            fprintf(f, " %02X\n", (uint8_t)ch->transpose[r]);
        }
    }

    for (int p = 0; p < GBT_NUM_PHRASES; p++) {
        const GbtPhrase *ph = &s->phrases[p];
        if (phrase_empty(ph)) continue;
        fprintf(f, "\nphrase %02X\n", p);
        for (int r = 0; r < GBT_ROWS; r++) {
            const GbtStep *st = &ph->row[r];
            fputs("  ", f);
            if (st->note >= 12) fprintf(f, "%s%d", NOTE_NAME[st->note % 12], st->note / 12 - 1);
            else fputs("---", f);
            fputc(' ', f);
            put_byte(f, st->instr);
            fputc(' ', f);
            put_cmd(f, st->cmd, st->param);
            fputc('\n', f);
        }
    }

    fputs("\nsong\n", f);
    for (int r = 0; r < GBT_SONG_ROWS; r++) {
        const uint8_t *row = s->song[r];
        if (row[0] == GBT_NONE && row[1] == GBT_NONE && row[2] == GBT_NONE && row[3] == GBT_NONE) continue;
        fprintf(f, "  %02X", r);
        for (int ch = 0; ch < GBT_CHANNELS; ch++) { fputc(' ', f); put_byte(f, row[ch]); }
        fputc('\n', f);
    }
    free(d);
    return ferror(f) ? -1 : 0;
}

static int write_any(const GbtSong *s, FILE *f, const char *dir) {
    char *text = s->format == 2 ? s8_song_text2(s, dir) : NULL;
    if (!text) return write1(s, f);
    int r = fputs(text, f) < 0 ? -1 : 0;
    free(text);
    return r || ferror(f) ? -1 : 0;
}

int gbt_song_write(const GbtSong *s, FILE *f) { return write_any(s, f, NULL); }

/* the folder of a path, with its last separator ("" if it has none) */
static void folder_of(const char *path, char *dir, size_t size) {
    size_t n = strlen(path);
    while (n && path[n - 1] != '/' && path[n - 1] != '\\') n--;
    snprintf(dir, size, "%.*s", (int)n, path);
}

#ifdef _WIN32
__declspec(dllimport) int __stdcall MoveFileExA(const char *from, const char *to, unsigned long flags);
#endif

/* `from` in the place of `to`, in one step: `to` is either as it was or new */
static int replace_file(const char *from, const char *to) {
#ifdef _WIN32
    return MoveFileExA(from, to, 0x1 | 0x8) ? 0 : -1;   /* MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH */
#else
    return rename(from, to) ? -1 : 0;
#endif
}

/* written next to it first: a full disk or a crash while writing leaves the
   file that was there */
int gbt_song_save(const GbtSong *s, const char *path) {
    char dir[512], tmp[1100];
    folder_of(path, dir, sizeof dir);
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return -1;
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    int r = write_any(s, f, dir);
    if (fclose(f)) r = -1;
    if (!r) r = replace_file(tmp, path);
    if (r) remove(tmp);
    return r;
}

/* ================= reading ================= */
typedef struct {
    GbtSong *s;
    char *err; int errlen;
    int line;                     /* current line number, for errors */
} Parser;

static int fail(Parser *ps, int line, const char *msg) {
    if (ps->err && ps->errlen > 0) snprintf(ps->err, (size_t)ps->errlen, "line %d: %s", line, msg);
    return line > 0 ? line : 1;
}

static int is_ws(char c) { return c == ' ' || c == '\t' || c == '\r'; }

static int hexd(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
/* parse a hex number of 1-4 digits; "--" -> HEX_EMPTY; -1 on error */
#define HEX_EMPTY (-2)
static int hexnum(const char *t) {
    if (!strcmp(t, "--")) return HEX_EMPTY;
    int v = 0, n = 0;
    for (; *t; t++, n++) { int d = hexd(*t); if (d < 0 || n >= 4) return -1; v = v * 16 + d; }
    return n ? v : -1;
}

/* split a line into whitespace-separated tokens (modifies the line) */
static int tokenize(char *line, char **tok, int max) {
    int n = 0;
    while (*line) {
        while (is_ws(*line)) line++;
        if (!*line) break;
        if (n < max) tok[n++] = line;
        while (*line && !is_ws(*line)) line++;
        if (*line) *line++ = 0;
    }
    return n;
}

static int name_index(const char *v, const char *const *names, int n) {
    for (int i = 0; i < n; i++) if (!strcmp(v, names[i])) return i;
    return -1;
}

/* synth N key=value...: the parameters only; the waves are saved as waves */
static int parse_synth(Parser *ps, char **tok, int n) {
    int id = n >= 2 ? hexnum(tok[1]) : -1;
    if (id < 0 || id >= GBT_NUM_SYNTHS) return fail(ps, ps->line, "bad synth number");
    GbtSynth *y = &ps->s->synths[id];
    for (int i = 2; i < n; i++) {
        char *eq = strchr(tok[i], '=');
        if (!eq) return fail(ps, ps->line, "expected key=value");
        *eq = 0;
        const char *k = tok[i], *v = eq + 1;
        int x;
        if (!strcmp(k, "shape")) {
            if ((x = name_index(v, GBT_SYNTH_SHAPES, 4)) < 0) return fail(ps, ps->line, "bad shape");
            y->shape = (uint8_t)x; continue;
        }
        if (!strcmp(k, "filter")) {
            if ((x = name_index(v, GBT_SYNTH_FILTERS, 4)) < 0) return fail(ps, ps->line, "bad filter");
            y->filter = (uint8_t)x; continue;
        }
        if (!strcmp(k, "dist")) {
            if ((x = name_index(v, GBT_SYNTH_DISTS, 2)) < 0) return fail(ps, ps->line, "bad dist");
            y->distortion = (uint8_t)x; continue;
        }
        x = hexnum(v);
        if (x < 0 || x > 0xFF) return fail(ps, ps->line, "bad value");
        uint8_t b = (uint8_t)x;
        if      (!strcmp(k, "resonance"))  { if (b > 15) return fail(ps, ps->line, "bad resonance"); y->resonance = b; }
        else if (!strcmp(k, "volume"))      y->volume = b;
        else if (!strcmp(k, "volume_end"))  y->volume_end = b;
        else if (!strcmp(k, "cutoff"))      y->cutoff = b;
        else if (!strcmp(k, "cutoff_end"))  y->cutoff_end = b;
        else if (!strcmp(k, "phase"))       y->phase = b;
        else if (!strcmp(k, "phase_end"))   y->phase_end = b;
        else if (!strcmp(k, "vshift"))      y->vshift = b;
        else if (!strcmp(k, "vshift_end"))  y->vshift_end = b;
        else return fail(ps, ps->line, "unknown synth field");
    }
    return 0;
}

/* one field of an instrument as format 1 writes it: NULL, or what is wrong */
const char *s8_instr_field(GbtInstrument *in, const char *k, const char *v) {
    int x;
    if (!strcmp(k, "pan")) {
        if ((x = name_index(v, PAN_NAME, 4)) < 0) return "bad pan";
        in->pan = (uint8_t)x; return NULL;
    }
    if (!strcmp(k, "vib")) {
        if ((x = name_index(v, VIB_NAME, 4)) < 0) return "bad vib";
        in->vib_shape = (uint8_t)x; return NULL;
    }
    if (!strcmp(k, "wave_loop")) {
        if ((x = name_index(v, LOOP_NAME, 3)) < 0) return "bad wave_loop";
        in->wave_loop = (uint8_t)x; return NULL;
    }
    x = hexnum(v);
    if (x == HEX_EMPTY) x = GBT_NONE;
    if (x < 0 || x > 0xFF) return "bad value";
    uint8_t b = (uint8_t)x;
    if      (!strcmp(k, "envelope"))    in->envelope = b;
    else if (!strcmp(k, "volume"))      in->volume = b;
    else if (!strcmp(k, "duty"))        in->duty = b;
    else if (!strcmp(k, "length"))      in->length = b;
    else if (!strcmp(k, "sweep"))       in->sweep = b;
    else if (!strcmp(k, "finetune"))    in->finetune = (int8_t)b;
    else if (!strcmp(k, "table"))       in->table = b;
    else if (!strcmp(k, "table_step"))  in->table_step = b;
    else if (!strcmp(k, "wave"))        in->wave = b;
    else if (!strcmp(k, "wave_frames")) in->wave_frames = b;
    else if (!strcmp(k, "wave_speed"))  in->wave_speed = b;
    else if (!strcmp(k, "noise_7bit"))  in->noise_7bit = b;
    else if (!strcmp(k, "kit"))         in->kit = b;
    else if (!strcmp(k, "kit_loop"))    in->kit_loop = b;
    else if (!strcmp(k, "kit2"))        in->kit2 = b;
    else if (!strcmp(k, "kit2_offset")) in->kit2_offset = (int8_t)b;
    else if (!strcmp(k, "kit_grit"))    in->kit_grit = b;
    else return "unknown instrument field";
    return NULL;
}

static int parse_instr(Parser *ps, char **tok, int n) {
    int id = n >= 2 ? hexnum(tok[1]) : -1;
    if (id < 0 || id >= GBT_NUM_INSTR) return fail(ps, ps->line, "bad instrument number");
    for (int i = 2; i < n; i++) {
        char *eq = strchr(tok[i], '=');
        if (!eq) return fail(ps, ps->line, "expected key=value");
        *eq = 0;
        const char *bad = s8_instr_field(&ps->s->instr[id], tok[i], eq + 1);
        if (bad) return fail(ps, ps->line, bad);
    }
    return 0;
}

static int parse_cmd_tok(const char *t, char *cmd, uint8_t *param) {
    if (!strcmp(t, "---")) { *cmd = 0; *param = 0; return 0; }
    char c = t[0];
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    int v = hexnum(t + 1);
    if (c < 'A' || c > 'Z' || strlen(t) != 3 || v < 0 || v > 0xFF) return -1;
    *cmd = c; *param = (uint8_t)v;
    return 0;
}

/* a block = header tokens + body lines (each still with its line number) */
typedef struct { char *text; int line; } BodyLine;

static int parse_block(Parser *ps, char **tok, int n, BodyLine *body, int nbody) {
    GbtSong *s = ps->s;
    const char *kw = tok[0];
    int hl = ps->line;

    if (!strcmp(kw, "s8song")) {
        if (n != 2 || strcmp(tok[1], "1")) return fail(ps, hl, "unsupported format version");
        return 0;
    }
    if (!strcmp(kw, "tempo")) {
        int t = n == 2 ? atoi(tok[1]) : 0;
        if (t < 20 || t > 999) return fail(ps, hl, "bad tempo");
        s->tempo = t;
        return 0;
    }
    if (!strcmp(kw, "instr")) return parse_instr(ps, tok, n);
    if (!strcmp(kw, "synth")) return parse_synth(ps, tok, n);
    if (!strcmp(kw, "groove")) {
        int g = n >= 2 ? hexnum(tok[1]) : -1;
        uint8_t ticks[GBT_ROWS];
        if (g < 0 || g >= GBT_NUM_GROOVES || n < 3 || n - 2 > GBT_ROWS) return fail(ps, hl, "bad groove");
        for (int i = 2; i < n; i++) {
            int t = hexnum(tok[i]);
            if (t < 1 || t > 0xFF) return fail(ps, hl, "bad groove ticks");
            ticks[i - 2] = (uint8_t)t;
        }
        gbt_groove(s, g, ticks, n - 2);
        return 0;
    }
    if (!strcmp(kw, "wave")) {
        int w = n == 3 ? hexnum(tok[1]) : -1;
        if (w < 0 || w >= GBT_NUM_WAVES || strlen(tok[2]) != 32) return fail(ps, hl, "bad wave");
        for (int i = 0; i < 16; i++) {
            int a = hexd(tok[2][2 * i]), b = hexd(tok[2][2 * i + 1]);
            if (a < 0 || b < 0) return fail(ps, hl, "bad wave data");
            s->waves[w][i] = (uint8_t)(a << 4 | b);
        }
        return 0;
    }
    if (!strcmp(kw, "kit")) {
        int okn = n == 4 || n == 5;
        int k = okn ? hexnum(tok[1]) : -1, sl = okn ? hexnum(tok[2]) : -1;
        int len = okn ? hexnum(tok[3]) : -1;
        if (k < 0 || k >= GBT_NUM_KITS || sl < 0 || sl >= GBT_KIT_SLOTS || len < 1)
            return fail(ps, hl, "bad kit header");
        GbtKit *kit = &s->kits[k];
        if (kit->used + len > GBT_KIT_SAMPLES) return fail(ps, hl, "kit is full");
        int got = 0;
        for (int b = 0; b < nbody; b++)
            for (const char *c = body[b].text; *c; c++) {
                if (is_ws(*c)) continue;
                int d = hexd(*c);
                if (d < 0 || got >= len) return fail(ps, body[b].line, "bad kit sample data");
                int at = kit->used + got++;
                uint8_t *bp = &kit->data[at >> 1];
                *bp = (at & 1) ? (uint8_t)((*bp & 0xF0) | d) : (uint8_t)((*bp & 0x0F) | d << 4);
            }
        if (got != len) return fail(ps, hl, "kit sample count mismatch");
        kit->start[sl] = kit->used;
        kit->length[sl] = (uint16_t)len;
        kit->used = (uint16_t)(kit->used + len);
        if (n == 5) gbt_kit_name(s, k, sl, tok[4]);
        return 0;
    }
    if (!strcmp(kw, "say")) {                           /* words a kit slot was spoken from */
        int k = n >= 4 ? hexnum(tok[1]) : -1, sl = n >= 4 ? hexnum(tok[2]) : -1;
        if (k < 0 || k >= GBT_NUM_KITS || sl < 0 || sl >= GBT_KIT_SLOTS) return fail(ps, hl, "bad say line");
        char *dst = s->kits[k].say[sl];
        dst[0] = 0;
        for (int i = 3; i < n; i++) {
            size_t l = strlen(dst);
            snprintf(dst + l, GBT_SAY_LEN - l, "%s%s", i > 3 ? " " : "", tok[i]);
        }
        return 0;
    }
    if (!strcmp(kw, "table")) {
        int t = n == 2 ? hexnum(tok[1]) : -1;
        if (t < 0 || t >= GBT_NUM_TABLES) return fail(ps, hl, "bad table number");
        if (nbody > GBT_ROWS) return fail(ps, body[GBT_ROWS].line, "too many table rows");
        for (int r = 0; r < nbody; r++) {
            char *tk[5];
            if (tokenize(body[r].text, tk, 5) != 4) return fail(ps, body[r].line, "expected VOL TRANSPOSE CMD CMD");
            int vol = !strcmp(tk[0], "-") ? GBT_NONE : (strlen(tk[0]) == 1 ? hexd(tk[0][0]) : -1);
            int tr = hexnum(tk[1]);
            char c1, c2; uint8_t p1, p2;
            if (vol < 0 || tr < 0 || tr > 0xFF ||
                parse_cmd_tok(tk[2], &c1, &p1) || parse_cmd_tok(tk[3], &c2, &p2))
                return fail(ps, body[r].line, "bad table row");
            gbt_table_row(s, t, r, vol, (int8_t)tr, c1, p1, c2, p2);
        }
        return 0;
    }
    if (!strcmp(kw, "chain") || !strcmp(kw, "phrase")) {
        int is_chain = kw[0] == 'c', id = n == 2 ? hexnum(tok[1]) : -1;
        if (id < 0 || id >= (is_chain ? GBT_NUM_CHAINS : GBT_NUM_PHRASES))
            return fail(ps, hl, is_chain ? "bad chain number" : "bad phrase number");
        size_t total = 1;
        for (int b = 0; b < nbody; b++) total += strlen(body[b].text) + 1;
        char *text = malloc(total), *w = text;
        if (!text) return fail(ps, hl, "out of memory");
        for (int b = 0; b < nbody; b++) { size_t l = strlen(body[b].text); memcpy(w, body[b].text, l); w += l; *w++ = '\n'; }
        *w = 0;
        int e = is_chain ? gbt_chain(s, id, text) : gbt_phrase(s, id, text);
        free(text);
        if (e) return fail(ps, e - 1 < nbody ? body[e - 1].line : hl, is_chain ? "bad chain row" : "bad phrase row");
        return 0;
    }
    if (!strcmp(kw, "song")) {
        for (int b = 0; b < nbody; b++) {
            char *tk[6];
            int row = tokenize(body[b].text, tk, 6) == 5 ? hexnum(tk[0]) : -1;
            if (row < 0 || row >= GBT_SONG_ROWS) return fail(ps, body[b].line, "expected ROW PU1 PU2 WAV NOI");
            for (int ch = 0; ch < GBT_CHANNELS; ch++) {
                int c = hexnum(tk[ch + 1]);
                if (c == HEX_EMPTY) c = GBT_NONE;
                if (c < 0 || (c != GBT_NONE && c >= GBT_NUM_CHAINS)) return fail(ps, body[b].line, "bad chain number");
                s->song[row][ch] = (uint8_t)c;
            }
        }
        return 0;
    }
    return fail(ps, hl, "unknown keyword");
}

/* does the first line that isn't blank or a comment say "s8song 2"? */
static int is_format2(const char *t) {
    for (;;) {
        while (is_ws(*t) || *t == '\n') t++;
        if (*t != '#') break;
        while (*t && *t != '\n') t++;
    }
    if (strncmp(t, "s8song", 6) || !is_ws(t[6])) return 0;
    t += 6;
    while (is_ws(*t)) t++;
    return *t == '2' && (!t[1] || is_ws(t[1]) || t[1] == '\n');
}

static int parse_any(GbtSong *s, const char *src, const char *dir, char *err, int errlen) {
    if (is_format2(src)) return s8_song_parse2(s, src, dir, err, errlen);
    Parser ps = { s, err, errlen, 0 };
    if (err && errlen > 0) err[0] = 0;
    size_t len = strlen(src);
    char *buf = malloc(len + 1);
    if (!buf) return fail(&ps, 1, "out of memory");
    memcpy(buf, src, len + 1);

    /* split into lines, strip comments */
    int nlines = 1;
    for (size_t i = 0; i < len; i++) if (buf[i] == '\n') nlines++;
    BodyLine *lines = malloc((size_t)nlines * sizeof *lines);
    if (!lines) { free(buf); return fail(&ps, 1, "out of memory"); }
    char *p = buf;
    for (int i = 0; i < nlines; i++) {
        lines[i].text = p; lines[i].line = i + 1;
        char *nl = strchr(p, '\n');
        if (nl) { *nl = 0; p = nl + 1; } else p += strlen(p);
        /* '#' starts a comment at line start or after whitespace ("C#4" is a note) */
        for (char *h = lines[i].text; *h; h++)
            if (*h == '#' && (h == lines[i].text || is_ws(h[-1]))) { *h = 0; break; }
    }

    gbt_song_init(s);
    int ret = 0, seen_header = 0;
    for (int i = 0; i < nlines && !ret; ) {
        char *t = lines[i].text;
        while (is_ws(*t)) t++;
        if (!*t) { i++; continue; }                         /* blank */
        if (t != lines[i].text) { ret = fail(&ps, lines[i].line, "indented line outside a block"); break; }
        int start = ++i;                    /* body = following indented/blank lines */
        while (i < nlines && (!lines[i].text[0] || is_ws(lines[i].text[0]))) i++;
        /* collect non-blank body lines */
        BodyLine *body = lines + start;
        int nbody = 0;
        for (int b = start; b < i; b++) {
            const char *u = lines[b].text;
            while (is_ws(*u)) u++;
            if (*u) body[nbody++] = lines[b];
        }
        char *tok[24];
        ps.line = lines[start - 1].line;
        int n = tokenize(lines[start - 1].text, tok, 24);
        if (!seen_header) {
            if (strcmp(tok[0], "s8song")) { ret = fail(&ps, ps.line, "missing 's8song 1' header"); break; }
            seen_header = 1;
        }
        ret = parse_block(&ps, tok, n, body, nbody);
    }
    if (!ret && !seen_header) ret = fail(&ps, 1, "empty file");
    free(lines);
    free(buf);
    return ret;
}

int gbt_song_parse(GbtSong *s, const char *text, char *err, int errlen) { return parse_any(s, text, NULL, err, errlen); }

int gbt_song_load(GbtSong *s, const char *path, char *err, int errlen) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        if (err && errlen > 0) snprintf(err, (size_t)errlen, "cannot open %s", path);
        return -1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *text = size >= 0 ? malloc((size_t)size + 1) : NULL;
    int ok = text && fread(text, 1, (size_t)size, f) == (size_t)size;
    fclose(f);
    if (!ok) {
        free(text);
        if (err && errlen > 0) snprintf(err, (size_t)errlen, "cannot read %s", path);
        return -1;
    }
    text[size] = 0;
    char dir[512];
    folder_of(path, dir, sizeof dir);
    int r = parse_any(s, text, dir, err, errlen);
    free(text);
    return r;
}
