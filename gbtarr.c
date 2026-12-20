/* gbtarr.c - the song as sections (GbtArrangement), to and from the chains
 * and phrases the player plays. Song files of format 2 and the studio both
 * go through here. No libm.
 */
#include "gbtrack.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STEPS     GBT_ROWS
#define MAX_STEPS GBT_SECTION_STEPS

static void rests(GbtStep *st, int n) {
    for (int i = 0; i < n; i++) { st[i].note = 0; st[i].instr = GBT_NONE; st[i].cmd = 0; st[i].param = 0; }
}

void gbt_arr_init(GbtArrangement *a) { memset(a, 0, sizeof *a); }

void gbt_arr_free(GbtArrangement *a) { free(a->sec); gbt_arr_init(a); }

static int reserve(GbtArrangement *a, int n) {
    if (n <= a->cap) return 0;
    int cap = a->cap ? a->cap : 8;
    while (cap < n) cap *= 2;
    GbtSection *s = realloc(a->sec, (size_t)cap * sizeof *s);
    if (!s) return -1;
    a->sec = s;
    a->cap = cap;
    return 0;
}

int gbt_arr_copy(GbtArrangement *to, const GbtArrangement *from) {
    if (to == from) return 0;
    if (reserve(to, from->nsec)) return -1;
    if (from->nsec) memcpy(to->sec, from->sec, (size_t)from->nsec * sizeof *to->sec);
    to->nsec = from->nsec;
    memcpy(to->order, from->order, sizeof to->order);
    to->norder = from->norder;
    return 0;
}

GbtSection *gbt_arr_add(GbtArrangement *a, const char *name) {
    if (reserve(a, a->nsec + 1)) return NULL;
    GbtSection *s = &a->sec[a->nsec++];
    memset(s, 0, sizeof *s);
    snprintf(s->name, sizeof s->name, "%s", name ? name : "");
    s->bars = 1;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) { s->length[ch] = 1; rests(s->step[ch], MAX_STEPS); }
    return s;
}

void gbt_arr_remove(GbtArrangement *a, int i) {
    if (i < 0 || i >= a->nsec) return;
    memmove(&a->sec[i], &a->sec[i + 1], (size_t)(a->nsec - i - 1) * sizeof *a->sec);
    a->nsec--;
    int n = 0;
    for (int k = 0; k < a->norder; k++) {
        int o = a->order[k];
        if (o == i) continue;
        if (n && o < 0 && a->order[n - 1] < 0) continue;       /* no two block ends in a row */
        a->order[n++] = (int16_t)(o > i ? o - 1 : o);
    }
    while (n && a->order[n - 1] < 0) n--;
    if (n && a->order[0] < 0) { memmove(a->order, a->order + 1, (size_t)(n - 1) * sizeof a->order[0]); n--; }
    a->norder = n;
}

/* ================= to chains and phrases ================= */
typedef struct { GbtSong *s; int nphrase, nchain; char *err; int errlen; } Builder;

/* the same bar again, or the same a few semitones up or down? */
static int phrase_for(Builder *b, const GbtStep st[STEPS], int ch, int8_t *transpose) {
    GbtSong *s = b->s;
    *transpose = 0;
    for (int p = 0; p < b->nphrase; p++)
        if (!memcmp(s->phrases[p].row, st, sizeof s->phrases[p].row)) return p;
    int can = ch != GBT_NOI;                                  /* noise isn't transposed, nor are kits */
    for (int i = 0; i < STEPS && ch == GBT_WAV; i++)
        if (st[i].note && (st[i].instr == GBT_NONE || s->instr[st[i].instr].kit != GBT_NONE)) can = 0;
    for (int p = 0; p < b->nphrase && can; p++) {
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
    if (b->nphrase >= GBT_NUM_PHRASES) return -1;
    memcpy(s->phrases[b->nphrase].row, st, sizeof s->phrases[0].row);
    return b->nphrase++;
}

static int chain_for(Builder *b, const GbtStep *st, int bars, int ch, const char *section) {
    GbtChain c;
    memset(c.phrase, GBT_NONE, sizeof c.phrase);
    memset(c.transpose, 0, sizeof c.transpose);
    for (int i = 0; i < bars; i++) {
        int p = phrase_for(b, st + i * STEPS, ch, &c.transpose[i]);
        if (p < 0) {
            if (b->err) snprintf(b->err, (size_t)b->errlen, "%s: too much music, more than %d different bars", section, GBT_NUM_PHRASES);
            return -1;
        }
        c.phrase[i] = (uint8_t)p;
    }
    for (int i = 0; i < b->nchain; i++) if (!memcmp(&b->s->chains[i], &c, sizeof c)) return i;
    if (b->nchain >= GBT_NUM_CHAINS) {
        if (b->err) snprintf(b->err, (size_t)b->errlen, "%s: too much music, more than %d different parts", section, GBT_NUM_CHAINS);
        return -1;
    }
    b->s->chains[b->nchain] = c;
    return b->nchain++;
}

int gbt_arr_to_song(const GbtArrangement *a, GbtSong *s, char *err, int errlen) {
    Builder b = { s, 0, 0, err, errlen };
    int order[GBT_SONG_ROWS], n = 0, ret = 0;
    int (*chain)[GBT_CHANNELS] = malloc((size_t)(a->nsec + 1) * sizeof *chain);
    uint8_t *listed = calloc((size_t)a->nsec + 1, 1);
    if (err && errlen > 0) err[0] = 0;
    if (!chain || !listed) { free(chain); free(listed); if (err) snprintf(err, (size_t)errlen, "out of memory"); return -1; }

    memset(s->song, GBT_NONE, sizeof s->song);
    memset(s->row_name, 0, sizeof s->row_name);
    for (int i = 0; i < GBT_NUM_CHAINS; i++) { memset(s->chains[i].phrase, GBT_NONE, GBT_ROWS); memset(s->chains[i].transpose, 0, GBT_ROWS); }
    for (int i = 0; i < GBT_NUM_PHRASES; i++) rests(s->phrases[i].row, GBT_ROWS);

    for (int i = 0; i < a->norder && n < GBT_SONG_ROWS; i++) {
        int o = a->order[i];
        if (o >= a->nsec) o = -1;
        if (o >= 0) listed[o] = 1;
        order[n++] = o;
    }
    for (int i = 0; i < a->nsec; i++) {                       /* the sections it leaves out: after the end */
        if (listed[i]) continue;
        if (n && order[n - 1] >= 0 && n < GBT_SONG_ROWS) order[n++] = -1;
        if (n >= GBT_SONG_ROWS) { if (err) snprintf(err, (size_t)errlen, "the song is too long (%d sections at most)", GBT_SONG_ROWS); ret = -1; goto done; }
        order[n++] = i;
    }
    for (int i = 0; i < a->nsec; i++)
        for (int ch = 0; ch < GBT_CHANNELS; ch++) chain[i][ch] = -1;

    GbtStep quiet[MAX_STEPS];
    rests(quiet, MAX_STEPS);
    for (int r0 = 0, r1; r0 < n; r0 = r1 + 1) {               /* blocks between empty rows loop by themselves */
        int used[GBT_CHANNELS] = { 0 }, any = 0;
        for (r1 = r0; r1 < n && order[r1] >= 0; r1++)
            for (int ch = 0; ch < GBT_CHANNELS; ch++)
                if (a->sec[order[r1]].part[ch] != GBT_PART_SILENT) used[ch] = any = 1;
        for (int r = r0; r < r1; r++) {
            const GbtSection *sec = &a->sec[order[r]];
            int bars = sec->bars < 1 ? 1 : sec->bars > GBT_ROWS ? GBT_ROWS : sec->bars;
            snprintf(s->row_name[r], GBT_NAME_LEN, "%s", sec->name);
            for (int ch = 0; ch < GBT_CHANNELS; ch++) {
                int c = GBT_NONE, len = sec->length[ch] < 1 ? 1 : sec->length[ch] > GBT_ROWS ? GBT_ROWS : sec->length[ch];
                if (sec->part[ch] == GBT_PART_PLAY) {
                    if (chain[order[r]][ch] < 0) chain[order[r]][ch] = chain_for(&b, sec->step[ch], len, ch, sec->name);
                    c = chain[order[r]][ch];
                } else if (sec->part[ch] == GBT_PART_SILENT && (used[ch] || !any))   /* silent, as long as the rest */
                    c = chain_for(&b, quiet, bars, ch, sec->name);
                if (c == -1) { ret = -1; goto done; }
                s->song[r][ch] = (uint8_t)c;
            }
        }
    }
done:
    free(chain);
    free(listed);
    return ret;
}

/* ================= from chains and phrases ================= */
static const GbtChain *valid_chain(const GbtSong *s, int c) {
    return c < GBT_NUM_CHAINS && s->chains[c].phrase[0] != GBT_NONE ? &s->chains[c] : NULL;
}
static int chain_bars(const GbtChain *c) { int n = 0; while (n < GBT_ROWS && c->phrase[n] != GBT_NONE) n++; return n; }

static int row_empty(const GbtSong *s, int r) {
    for (int c = 0; c < GBT_CHANNELS; c++) if (valid_chain(s, s->song[r][c])) return 0;
    return 1;
}

/* a chain's steps as they sound: transposing done here, as the player does it */
static int flatten(const GbtSong *s, int ch, const GbtChain *c, GbtStep *out) {
    int kit = -1;                                             /* -1: not known yet */
    rests(out, MAX_STEPS);
    for (int b = 0; b < chain_bars(c); b++)
        for (int i = 0; i < STEPS; i++) {
            GbtStep st = s->phrases[c->phrase[b]].row[i];
            if (st.instr >= GBT_NUM_INSTR) st.instr = GBT_NONE;
            if (!st.cmd) st.param = 0;
            if (st.instr != GBT_NONE) kit = s->instr[st.instr].kit;
            if (st.note) {
                int tr = ch == GBT_NOI ? 0 : c->transpose[b], n = st.note + tr;
                if (ch == GBT_WAV && tr) {                    /* kits play as they are: is it one? */
                    if (kit < 0) return -1;
                    if (kit < GBT_NUM_KITS) n = st.note;
                    else if (kit != GBT_NONE) return -1;
                }
                if (n > 127) n = 127;
                if (n < 12) return -1;                        /* below C0: no name for it */
                st.note = (uint8_t)n;
            }
            out[b * STEPS + i] = st;
        }
    return 0;
}

/* letters, digits, - and _ (as format 2 takes them) */
static int good_name(const char *n) {
    static const char *const CH[] = { "pulse1", "pulse2", "wave", "noise" };
    size_t len = strlen(n);
    int other = 0;
    if (!len || len >= GBT_NAME_LEN) return 0;
    for (int i = 0; i < 4; i++) if (!strcmp(n, CH[i])) return 0;
    for (; *n; n++) {
        char c = *n >= 'a' && *n <= 'z' ? (char)(*n - 32) : *n;
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
        if (c != '-') other = 1;
    }
    return other;
}

static int name_used(const GbtArrangement *a, const GbtSong *s, const char *n) {
    for (int i = 0; i < a->nsec; i++) if (!strcmp(a->sec[i].name, n)) return 1;
    for (int r = 0; r < GBT_SONG_ROWS; r++) if (!strcmp(s->row_name[r], n)) return 1;
    return 0;
}

/* A, B ... Z, A2 ... for the song's; spare1, spare2 ... for the rest */
static void make_name(const GbtArrangement *a, const GbtSong *s, int spare, char *buf) {
    for (int i = 0; ; i++) {
        if (spare) snprintf(buf, GBT_NAME_LEN, "spare%d", i + 1);
        else if (i < 26) snprintf(buf, GBT_NAME_LEN, "%c", 'A' + i);
        else snprintf(buf, GBT_NAME_LEN, "%c%d", 'A' + i % 26, i / 26 + 1);
        if (!name_used(a, s, buf)) return;
    }
}

/* the channel a chain was probably meant for */
static int guess_channel(const GbtSong *s, const GbtChain *c) {
    int ch = GBT_PU1;
    for (int b = 0; b < chain_bars(c); b++)
        for (int i = 0; i < STEPS; i++) {
            int in = s->phrases[c->phrase[b]].row[i].instr;
            if (in >= GBT_NUM_INSTR) continue;
            if (s->instr_home[in] >= 1 && s->instr_home[in] <= GBT_CHANNELS) return s->instr_home[in] - 1;
            return s->instr[in].kit < GBT_NUM_KITS || s->instr[in].wave_frames ? GBT_WAV : s->instr[in].noise_7bit ? GBT_NOI : ch;
        }
    return ch;
}

typedef struct { const GbtChain *chain[GBT_CHANNELS]; uint8_t restart[GBT_CHANNELS]; } Cells;

static GbtSection *section_of(GbtArrangement *a, const GbtSong *s, const Cells *cells, int spare) {
    GbtSection *sec = gbt_arr_add(a, "");
    if (!sec) return NULL;
    char name[GBT_NAME_LEN];
    make_name(a, s, spare, name);
    memcpy(sec->name, name, sizeof name);
    sec->bars = 0;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) {
        if (cells->restart[ch]) { sec->part[ch] = GBT_PART_RESTART; continue; }
        if (!cells->chain[ch]) continue;
        sec->part[ch] = GBT_PART_PLAY;
        sec->length[ch] = (uint8_t)chain_bars(cells->chain[ch]);
        if (sec->length[ch] > sec->bars) sec->bars = sec->length[ch];
        if (flatten(s, ch, cells->chain[ch], sec->step[ch])) return NULL;
    }
    if (!sec->bars) sec->bars = 1;
    for (int ch = 0; ch < GBT_CHANNELS; ch++) if (sec->part[ch] != GBT_PART_PLAY) sec->length[ch] = (uint8_t)sec->bars;
    return sec;
}

static int push(GbtArrangement *a, int o) {
    if (a->norder >= GBT_SONG_ROWS) return -1;
    a->order[a->norder++] = (int16_t)o;
    return 0;
}

int gbt_arr_from_song(GbtArrangement *a, const GbtSong *s) {
    Cells *keys = malloc(GBT_SONG_ROWS * sizeof *keys);
    uint8_t phrase_done[GBT_NUM_PHRASES] = { 0 }, chain_done[GBT_NUM_CHAINS] = { 0 };
    int last = -1, ret = 0;
    a->nsec = 0;
    a->norder = 0;
    if (!keys) return -1;
    for (int r = 0; r < GBT_SONG_ROWS; r++) if (!row_empty(s, r)) last = r;
    for (int r = 0; r <= last && !ret; r++) {
        if (row_empty(s, r)) { push(a, -1); continue; }
        Cells cell;
        memset(&cell, 0, sizeof cell);
        for (int ch = 0; ch < GBT_CHANNELS; ch++) cell.chain[ch] = valid_chain(s, s->song[r][ch]);
        /* a channel with nothing here goes back to the start of its block.
           That matters if it plays elsewhere between the nearest empty rows */
        for (int ch = 0; ch < GBT_CHANNELS; ch++)
            for (int dir = -1; dir <= 1 && !cell.chain[ch] && !cell.restart[ch]; dir += 2)
                for (int q = r + dir; q >= 0 && q < GBT_SONG_ROWS && !row_empty(s, q); q += dir)
                    if (valid_chain(s, s->song[q][ch])) { cell.restart[ch] = 1; break; }
        const char *want = good_name(s->row_name[r]) ? s->row_name[r] : "";
        int at = -1, clash = 0;
        for (int i = 0; i < a->nsec && at < 0; i++) {
            int same = !memcmp(&keys[i], &cell, sizeof cell);
            if (same && (!*want || !strcmp(want, a->sec[i].name))) at = i;
            else if (*want && !strcmp(want, a->sec[i].name)) clash = 1;
        }
        if (at < 0) {
            GbtSection *sec = section_of(a, s, &cell, 0);
            if (!sec) { ret = -1; break; }
            if (*want && !clash) snprintf(sec->name, GBT_NAME_LEN, "%s", want);
            at = a->nsec - 1;
            keys[at] = cell;
            for (int ch = 0; ch < GBT_CHANNELS; ch++)
                if (cell.chain[ch]) {
                    chain_done[cell.chain[ch] - s->chains] = 1;
                    for (int b = 0; b < chain_bars(cell.chain[ch]); b++) phrase_done[cell.chain[ch]->phrase[b]] = 1;
                }
        }
        push(a, at);
    }

    /* work the song doesn't play: chains, then loose phrases, each after a block end */
    GbtChain loose;
    GbtStep empty[STEPS];
    int n = 0, channel = 0;
    rests(empty, STEPS);
    memset(&loose, 0, sizeof loose);
    memset(loose.phrase, GBT_NONE, sizeof loose.phrase);
    for (int c = 0; c <= GBT_NUM_CHAINS + GBT_NUM_PHRASES && !ret; c++) {
        const GbtChain *spare = NULL;
        if (c < GBT_NUM_CHAINS) {
            if (chain_done[c] || !valid_chain(s, c)) continue;
            spare = &s->chains[c];
            for (int b = 0; b < chain_bars(spare); b++) phrase_done[spare->phrase[b]] = 1;
        } else {
            int p = c - GBT_NUM_CHAINS, ch = 0;
            if (p < GBT_NUM_PHRASES) {
                GbtChain one = loose;
                if (phrase_done[p] || !memcmp(s->phrases[p].row, empty, sizeof empty)) continue;
                memset(one.phrase, GBT_NONE, sizeof one.phrase);
                one.phrase[0] = (uint8_t)p;
                ch = guess_channel(s, &one);
            }
            if (n && (p == GBT_NUM_PHRASES || n == GBT_ROWS || ch != channel)) spare = &loose;
            else if (p < GBT_NUM_PHRASES) { loose.phrase[n++] = (uint8_t)p; channel = ch; continue; }
            else continue;
        }
        Cells cell;
        memset(&cell, 0, sizeof cell);
        cell.chain[guess_channel(s, spare)] = spare;
        if ((a->norder && push(a, -1)) || !section_of(a, s, &cell, 1) || push(a, a->nsec - 1)) ret = -1;
        if (spare == &loose) {                                /* start the next group with this phrase */
            int p = c - GBT_NUM_CHAINS;
            memset(loose.phrase, GBT_NONE, sizeof loose.phrase);
            n = 0;
            if (p < GBT_NUM_PHRASES) {
                GbtChain one = loose;
                one.phrase[0] = (uint8_t)p;
                loose.phrase[n++] = (uint8_t)p;
                channel = guess_channel(s, &one);
            }
        }
    }
    free(keys);
    return ret;
}
