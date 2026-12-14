/* m3u.h - NEZplug-style extended .m3u playlists for .gbs files.
 *
 *   file.gbs::GBS,track,title,time,loop,fade[,loop count]
 *
 * track is "$hex" or decimal, 0-based (as in the file); times are
 * "h:mm:ss", "m:ss" or seconds (optionally ".fff"); "\," escapes a comma.
 * Lines starting with '#' are comments. Pure C99.
 */
#ifndef M3U_H
#define M3U_H
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char file[256];      /* as written, relative to the playlist        */
    int  track;          /* 0-based                                     */
    char title[160];
    int  time_ms;        /* play length, -1 if not given                */
    int  fade_ms;        /* fade-out length, -1 if not given            */
} M3uEntry;

/* Parse playlist text; fills up to `max` entries and returns the number of
 * entries (non-GBS and malformed lines are skipped). */
int m3u_parse(const char *text, M3uEntry *out, int max);
/* "1:02:03.5" / "2:30" / "45" -> milliseconds, or -1 if empty/invalid. */
int m3u_time_ms(const char *s);

#ifdef __cplusplus
}
#endif
#endif
