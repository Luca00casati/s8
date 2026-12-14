/* m3u.c - NEZplug-style extended .m3u playlists for .gbs files. */
#include "m3u.h"
#include <stdlib.h>
#include <string.h>

int m3u_time_ms(const char *s) {
    while (*s == ' ') s++;
    if (!*s) return -1;
    long parts[3] = {0}, ms = 0;
    int n = 0;
    for (;;) {
        if (*s < '0' || *s > '9') return -1;
        long v = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (*s++ - '0');
            if (v > 9999999) return -1;               /* implausible: no overflow below */
        }
        if (n == 3) return -1;
        parts[n++] = v;
        if (*s == ':') { s++; continue; }
        if (*s == '.') {                               /* fraction of a second */
            s++;
            int digits = 0;
            while (*s >= '0' && *s <= '9') {
                if (digits < 3) ms = ms * 10 + (*s - '0');
                digits++; s++;
            }
            while (digits++ < 3) ms *= 10;
        }
        break;
    }
    while (*s == ' ') s++;
    if (*s) return -1;
    long long sec = 0;                                /* at most ~9999999 h: fits */
    for (int i = 0; i < n; i++) sec = sec * 60 + parts[i];
    long long total = sec * 1000 + ms;
    return total > 0x7FFFFFFF ? -1 : (int)total;
}

/* copy the next ','-separated field (with "\," escapes) into buf */
static const char *field(const char *p, char *buf, size_t size) {
    size_t n = 0;
    while (*p && *p != ',') {
        char c = *p++;
        if (c == '\\' && *p) c = *p++;
        if (n + 1 < size) buf[n++] = c;
    }
    buf[n] = 0;
    return *p == ',' ? p + 1 : p;
}

int m3u_parse(const char *text, M3uEntry *out, int max) {
    int count = 0;
    while (*text && count < max) {
        const char *end = text;
        while (*end && *end != '\n') end++;
        size_t len = (size_t)(end - text);
        char line[1024];
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, text, len);
        line[len] = 0;
        while (len && (line[len - 1] == '\r' || line[len - 1] == ' ')) line[--len] = 0;
        text = *end ? end + 1 : end;

        const char *p = line;
        if (!strncmp(p, "\xEF\xBB\xBF", 3)) p += 3;      /* UTF-8 BOM */
        if (!*p || *p == '#') continue;
        const char *sep = strstr(p, "::");
        if (!sep) continue;
        M3uEntry e;
        memset(&e, 0, sizeof e);
        size_t fl = (size_t)(sep - p);
        if (fl == 0 || fl >= sizeof e.file) continue;
        memcpy(e.file, p, fl);
        p = sep + 2;

        char f[160];
        p = field(p, f, sizeof f);
        if (strcmp(f, "GBS") && strcmp(f, "gbs")) continue;
        p = field(p, f, sizeof f);
        char *endp;
        e.track = f[0] == '$' ? (int)strtol(f + 1, &endp, 16) : (int)strtol(f, &endp, 10);
        if (!f[0] || *endp || e.track < 0) continue;
        p = field(p, e.title, sizeof e.title);
        p = field(p, f, sizeof f); e.time_ms = m3u_time_ms(f);
        p = field(p, f, sizeof f);                       /* loop: not needed */
        p = field(p, f, sizeof f); e.fade_ms = m3u_time_ms(f);
        out[count++] = e;
    }
    return count;
}
