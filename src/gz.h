/* gz.h - reading gzip files as a stream (RFC 1951 inflate, RFC 1952 members)
 *
 * The output goes to a callback in pieces of up to 32 KiB, so a rotated log
 * of any size is read with 64 KiB of window and nothing on disk. A callback
 * that returns non-zero stops the read: enough has been seen.
 */
#ifndef CNC_GZ_H
#define CNC_GZ_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef int (*gz_out_fn)(void *ctx, const char *p, size_t n);

/* every member of the file in turn; returns 0 at the end, 1 when the callback
 * stopped it, -1 with *err on damage (checked against each member's CRC-32 and size) */
int gz_read(FILE *f, gz_out_fn out, void *ctx, char **err);

/* 1 if the file starts with the gzip magic */
int gz_is(const char *path);

uint32_t crc32_update(uint32_t crc, const void *p, size_t n);

/* raw deflate (no gzip header) of a buffer held in memory, appended to *out:
 * LZ77 with hash chains and the fixed Huffman codes, one block. For the log
 * blocks cncd sends and the segments of an analysis session. */
void deflate_raw(const void *in, size_t n, char **out, size_t *out_len);
/* the reverse; -1 with *err when damaged or longer than max */
int inflate_raw(const void *in, size_t n, size_t max, char **out, size_t *out_len, char **err);

#endif
