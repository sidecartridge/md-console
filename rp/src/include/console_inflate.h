/**
 * File: console_inflate.h
 * Description: Raw deflate (RFC 1951) with a 1 KB window, unpacked piece by
 *              piece: what the content's bundles are packed with
 *              (docs/content-layout.md). Plain C, no allocation.
 */
#ifndef CONSOLE_INFLATE_H
#define CONSOLE_INFLATE_H

#include <stdbool.h>
#include <stdint.h>

#define CONSOLE_INFLATE_WINDOW 1024u
#define CONSOLE_INFLATE_INPUT 512u
#define CONSOLE_INFLATE_LIT_BITS 9
#define CONSOLE_INFLATE_DIST_BITS 7

/* Its memory, the caller's: 3,840 bytes, of any contents. */
typedef struct {
  uint8_t window[CONSOLE_INFLATE_WINDOW];
  uint8_t input[CONSOLE_INFLATE_INPUT];
  uint16_t lit_fast[1u << CONSOLE_INFLATE_LIT_BITS]; /* symbol << 4 | length, 0: a longer code */
  uint16_t lit_symbol[288], lit_count[16];
  uint16_t dist_fast[1u << CONSOLE_INFLATE_DIST_BITS];
  uint16_t dist_symbol[32], dist_count[16];
  uint8_t lengths[320];
} console_inflate_t;

/* The next packed bytes, at most `max`: how many, 0 at the end or on an error. */
typedef unsigned (*console_inflate_in_t)(void *ctx, uint8_t *buf, unsigned max);
/* The next unpacked bytes, in order; false: enough, stop here. */
typedef bool (*console_inflate_out_t)(void *ctx, const uint8_t *data, unsigned n);

/* Unpacks `size` bytes. True when they all came out, or `out` had enough;
 * false for anything that is not such a stream (nothing past `size` is ever
 * handed out, and nothing is written outside `m`). */
bool console_inflate(console_inflate_t *m, console_inflate_in_t in, console_inflate_out_t out,
                     void *ctx, uint32_t size);

#endif /* CONSOLE_INFLATE_H */
