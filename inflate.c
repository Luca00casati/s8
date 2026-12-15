/* inflate.c - small DEFLATE / gzip decoder (RFC 1951 / 1952).
 * Errors set a flag that every loop checks (no setjmp: it also builds for
 * WebAssembly without a runtime). */
#include "inflate.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    const uint8_t *in; size_t in_size, in_pos;
    uint32_t bitbuf; int bitcnt;
    uint8_t *out; size_t out_size, out_cap, out_max;
    int err;                                      /* bad or truncated input, or over the limit */
} St;

static int bits(St *s, int need) {               /* LSB-first bit reader */
    uint32_t v = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->in_pos >= s->in_size) { s->err = 1; return 0; }
        v |= (uint32_t)s->in[s->in_pos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = v >> need;
    s->bitcnt -= need;
    return (int)(v & ((1u << need) - 1));
}

static void put(St *s, uint8_t b) {
    if (s->out_size == s->out_cap) {
        size_t cap = s->out_cap ? s->out_cap * 2 : 65536;
        if (cap > s->out_max) cap = s->out_max;
        if (cap <= s->out_size) { s->err = 1; return; }   /* over the limit */
        uint8_t *p = realloc(s->out, cap);
        if (!p) { s->err = 1; return; }
        s->out = p; s->out_cap = cap;
    }
    s->out[s->out_size++] = b;
}

/* canonical Huffman table: count per length, symbols sorted by code */
typedef struct { short count[16], symbol[288]; } Huff;

static int build(Huff *h, const short *lengths, int n) {
    short offs[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[lengths[i]]++;
    if (h->count[0] == n) return 0;               /* no codes: allowed (e.g. no distances) */
    int left = 1;
    for (int len = 1; len < 16; len++) {          /* over-subscribed? */
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return -1;
    }
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = (short)(offs[len] + h->count[len]);
    for (int i = 0; i < n; i++) if (lengths[i]) h->symbol[offs[lengths[i]]++] = (short)i;
    return 0;
}

static int decode(St *s, const Huff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= bits(s, 1);
        if (s->err) return 0;
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    s->err = 1;                                   /* ran out of codes */
    return 0;
}

static const short LEN_BASE[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
static const short LEN_EXTRA[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const short DIST_BASE[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
static const short DIST_EXTRA[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };

static void codes(St *s, const Huff *lit, const Huff *dist) {
    while (!s->err) {
        int sym = decode(s, lit);
        if (s->err) return;
        if (sym < 256) { put(s, (uint8_t)sym); continue; }
        if (sym == 256) return;
        sym -= 257;
        if (sym >= 29) { s->err = 1; return; }
        int len = LEN_BASE[sym] + bits(s, LEN_EXTRA[sym]);
        int d = decode(s, dist);
        if (s->err) return;
        if (d >= 30) { s->err = 1; return; }
        size_t back = (size_t)(DIST_BASE[d] + bits(s, DIST_EXTRA[d]));
        if (s->err) return;
        if (back > s->out_size) { s->err = 1; return; }
        while (len-- && !s->err) put(s, s->out[s->out_size - back]);
    }
}

static void stored(St *s) {
    s->bitbuf = 0; s->bitcnt = 0;                 /* to a byte boundary */
    if (s->in_pos + 4 > s->in_size) { s->err = 1; return; }
    unsigned len = s->in[s->in_pos] | s->in[s->in_pos + 1] << 8;
    unsigned nlen = s->in[s->in_pos + 2] | s->in[s->in_pos + 3] << 8;
    s->in_pos += 4;
    if ((len ^ 0xFFFF) != nlen || s->in_pos + len > s->in_size) { s->err = 1; return; }
    while (len-- && !s->err) put(s, s->in[s->in_pos++]);
}

static void fixed(St *s) {                        /* tables built per block: no shared state */
    Huff lit, dist;
    short l[288];
    int i = 0;
    for (; i < 144; i++) l[i] = 8;
    for (; i < 256; i++) l[i] = 9;
    for (; i < 280; i++) l[i] = 7;
    for (; i < 288; i++) l[i] = 8;
    build(&lit, l, 288);
    for (i = 0; i < 30; i++) l[i] = 5;
    build(&dist, l, 30);
    codes(s, &lit, &dist);
}

static void dynamic(St *s) {
    static const short ORDER[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
    int nlen = bits(s, 5) + 257, ndist = bits(s, 5) + 1, ncode = bits(s, 4) + 4;
    if (s->err || nlen > 286 || ndist > 30) { s->err = 1; return; }
    short lengths[320];
    memset(lengths, 0, sizeof lengths);
    for (int i = 0; i < ncode; i++) lengths[ORDER[i]] = (short)bits(s, 3);
    Huff lencode, lit, dist;
    if (s->err || build(&lencode, lengths, 19)) { s->err = 1; return; }
    for (int i = 0; i < nlen + ndist; ) {
        int sym = decode(s, &lencode), rep, val = 0;
        if (s->err) return;
        if (sym < 16) { lengths[i++] = (short)sym; continue; }
        if (sym == 16) { if (!i) { s->err = 1; return; } val = lengths[i - 1]; rep = 3 + bits(s, 2); }
        else if (sym == 17) rep = 3 + bits(s, 3);
        else rep = 11 + bits(s, 7);
        if (s->err || i + rep > nlen + ndist) { s->err = 1; return; }
        while (rep--) lengths[i++] = (short)val;
    }
    if (!lengths[256]) { s->err = 1; return; }       /* needs an end-of-block code */
    if (build(&lit, lengths, nlen) || build(&dist, lengths + nlen, ndist)) { s->err = 1; return; }
    codes(s, &lit, &dist);
}

static int run(St *s) {
    int last;
    do {
        last = bits(s, 1);
        int type = bits(s, 2);
        if (s->err) return -1;
        if (type == 0) stored(s);
        else if (type == 1) fixed(s);
        else if (type == 2) dynamic(s);
        else return -1;
        if (s->err) return -1;
    } while (!last);
    return 0;
}

int inflate_raw(const uint8_t *data, size_t size, uint8_t **out, size_t *out_size, size_t max_out) {
    St s;
    memset(&s, 0, sizeof s);
    s.in = data; s.in_size = size; s.out_max = max_out ? max_out : (size_t)1 << 30;
    int r = run(&s);
    if (r) { free(s.out); *out = NULL; *out_size = 0; return -1; }
    *out = s.out; *out_size = s.out_size;
    return 0;
}

int gz_is_gzip(const uint8_t *d, size_t n) { return n >= 18 && d[0] == 0x1F && d[1] == 0x8B; }

static uint32_t crc32(const uint8_t *p, size_t n) {          /* bitwise: no tables, no state */
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

int gz_decompress(const uint8_t *d, size_t n, uint8_t **out, size_t *out_size, size_t max_out) {
    *out = NULL; *out_size = 0;
    if (!gz_is_gzip(d, n) || d[2] != 8) return -1;    /* method: deflate */
    int flg = d[3];
    size_t p = 10;
    if (flg & 4) { if (p + 2 > n) return -1; p += 2 + (size_t)(d[p] | d[p + 1] << 8); }   /* FEXTRA */
    if (flg & 8) { while (p < n && d[p]) p++; p++; }                                      /* FNAME */
    if (flg & 16) { while (p < n && d[p]) p++; p++; }                                     /* FCOMMENT */
    if (flg & 2) p += 2;                                                                  /* FHCRC */
    if (p + 8 > n) return -1;
    if (inflate_raw(d + p, n - p - 8, out, out_size, max_out)) return -1;
    uint32_t crc = d[n - 8] | d[n - 7] << 8 | d[n - 6] << 16 | (uint32_t)d[n - 5] << 24;
    uint32_t isize = d[n - 4] | d[n - 3] << 8 | d[n - 2] << 16 | (uint32_t)d[n - 1] << 24;
    if (isize != (uint32_t)*out_size || crc != crc32(*out, *out_size)) {
        free(*out); *out = NULL; *out_size = 0; return -1;
    }
    return 0;
}
