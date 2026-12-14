/* inflate.h - small DEFLATE / gzip decoder (RFC 1951 / 1952). Pure C99.
 * Enough for .vgz files; no dependency on zlib. */
#ifndef INFLATE_H
#define INFLATE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Is this a gzip stream (1F 8B)? */
int gz_is_gzip(const uint8_t *data, size_t size);
/* Decompress a gzip stream. On success returns 0 and sets *out (malloc'd,
 * free() it) and *out_size; returns -1 on corrupt or truncated input.
 * `max_out` limits the output size (protection against zip bombs). */
int gz_decompress(const uint8_t *data, size_t size, uint8_t **out, size_t *out_size, size_t max_out);
/* Raw DEFLATE data (no header). Same contract. */
int inflate_raw(const uint8_t *data, size_t size, uint8_t **out, size_t *out_size, size_t max_out);

#ifdef __cplusplus
}
#endif
#endif
