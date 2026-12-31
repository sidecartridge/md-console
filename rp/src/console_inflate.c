/**
 * File: console_inflate.c
 * Description: Raw deflate, unpacked piece by piece (console_inflate.h).
 */
#include "console_inflate.h"

#include <string.h>

#define WINDOW_MASK (CONSOLE_INFLATE_WINDOW - 1u)
#define BAD 0xFFFFu
#define INPUT_PAST_END 8u /* zeros handed out after the last byte: a cut stream */

typedef struct {
  console_inflate_t *m;
  console_inflate_in_t in;
  console_inflate_out_t out;
  void *ctx;
  uint32_t bits;
  unsigned nbits;
  const uint8_t *next, *end; /* in m->input */
  unsigned past;
  uint32_t done, size;       /* bytes out so far, and to come out in all */
  bool enough;
} stream_t;

/* A code: its table for the short codes, its canonical lists for the others. */
typedef struct {
  const uint16_t *fast, *symbol, *count;
  unsigned bits;
} code_t;

static void __attribute__((noinline)) refill(stream_t *s) {
  unsigned n = s->past ? 0 : s->in(s->ctx, s->m->input, CONSOLE_INFLATE_INPUT);
  s->next = s->m->input;
  if (n == 0) { /* a few zeros: the last code may be looked for past the end */
    s->m->input[0] = 0;
    s->past++;
    n = 1;
  }
  s->end = s->next + n;
}

/* At least n bits (24 at most) in s->bits. */
static inline void need(stream_t *s, unsigned n) {
  while (s->nbits < n) {
    if (s->next == s->end) refill(s);
    s->bits |= (uint32_t)*s->next++ << s->nbits;
    s->nbits += 8;
  }
}

static inline uint32_t take(stream_t *s, unsigned n) {
  need(s, n);
  uint32_t v = s->bits & ((1u << n) - 1u);
  s->bits >>= n;
  s->nbits -= n;
  return v;
}

/* A canonical code from its lengths; false when they are no code. An
 * incomplete one passes: its missing codes are BAD when met. */
static bool build(const uint8_t *lengths, unsigned n, uint16_t *fast, unsigned bits,
                  uint16_t *symbol, uint16_t *count) {
  uint16_t at[16], code[16];
  memset(count, 0, 16 * sizeof *count);
  memset(fast, 0, sizeof *fast << bits);
  for (unsigned i = 0; i < n; i++) count[lengths[i]]++;
  count[0] = 0;
  int left = 1;
  at[1] = code[1] = 0;
  for (unsigned l = 1; l < 16; l++) {
    left = 2 * left - count[l];
    if (left < 0) return false;
    if (l == 15) break;
    at[l + 1] = (uint16_t)(at[l] + count[l]);
    code[l + 1] = (uint16_t)((code[l] + count[l]) << 1);
  }
  for (unsigned i = 0; i < n; i++) {
    unsigned l = lengths[i];
    if (l == 0) continue;
    symbol[at[l]++] = (uint16_t)i;
    unsigned c = code[l]++, r = 0;
    if (l > bits) continue;
    for (unsigned b = 0; b < l; b++) r |= (c >> b & 1u) << (l - 1u - b); /* sent from its top bit */
    for (; r < 1u << bits; r += 1u << l) fast[r] = (uint16_t)(i << 4 | l);
  }
  return true;
}

static unsigned __attribute__((noinline)) long_symbol(stream_t *s, const code_t *c) {
  int code = 0, first = 0, index = 0;
  uint32_t bits = s->bits;
  for (unsigned l = 1; l < 16; l++, bits >>= 1) {
    code |= (int)(bits & 1u);
    int n = c->count[l];
    if (code - n < first) {
      s->bits >>= l;
      s->nbits -= l;
      return c->symbol[index + (code - first)];
    }
    index += n;
    first = (first + n) << 1;
    code <<= 1;
  }
  return BAD;
}

static inline unsigned symbol(stream_t *s, const code_t *c) {
  need(s, 15);
  unsigned e = c->fast[s->bits & ((1u << c->bits) - 1u)];
  if (e == 0) return long_symbol(s, c);
  s->bits >>= e & 15u;
  s->nbits -= e & 15u;
  return e >> 4;
}

/* The window's bytes up to s->done handed out; called at each whole window
 * and at the end. */
static bool flush(stream_t *s, unsigned n) {
  if (n && !s->out(s->ctx, s->m->window, n)) s->enough = true;
  return !s->enough;
}

/* One byte out; false when it is one too many, or no more are wanted. */
static inline bool put(stream_t *s, uint8_t b) {
  if (s->done == s->size) return false;
  s->m->window[s->done++ & WINDOW_MASK] = b;
  return (s->done & WINDOW_MASK) != 0 || flush(s, CONSOLE_INFLATE_WINDOW);
}

static bool stored(stream_t *s) {
  take(s, s->nbits & 7u);
  uint32_t n = take(s, 16);
  if ((n ^ take(s, 16)) != 0xFFFFu) return false;
  while (n--) {
    if (!put(s, (uint8_t)take(s, 8))) return false;
    if (s->past > INPUT_PAST_END) return false;
  }
  return true;
}

static bool codes(stream_t *s, unsigned type) {
  static const uint8_t k_order[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                      11, 4,  12, 3, 13, 2, 14, 1, 15};
  console_inflate_t *m = s->m;
  uint8_t *lengths = m->lengths;
  unsigned nlit = 288, ndist = 32;
  if (type == 1) {
    memset(lengths, 8, 144);
    memset(lengths + 144, 9, 112);
    memset(lengths + 256, 7, 24);
    memset(lengths + 280, 8, 8);
    memset(lengths + 288, 5, 32);
  } else {
    nlit = 257u + take(s, 5);
    ndist = 1u + take(s, 5);
    unsigned n = 4u + take(s, 4), i = 0;
    if (nlit > 286 || ndist > 30) return false;
    memset(lengths, 0, 19);
    for (unsigned k = 0; k < n; k++) lengths[k_order[k]] = (uint8_t)take(s, 3);
    if (!build(lengths, 19, m->lit_fast, CONSOLE_INFLATE_LIT_BITS, m->lit_symbol, m->lit_count)) {
      return false;
    }
    const code_t c = {m->lit_fast, m->lit_symbol, m->lit_count, CONSOLE_INFLATE_LIT_BITS};
    while (i < nlit + ndist) {
      unsigned v = symbol(s, &c), repeat = 1;
      if (v > 18) return false;
      if (v == 16) {
        if (i == 0) return false;
        v = lengths[i - 1];
        repeat = 3u + take(s, 2);
      } else if (v > 16) {
        repeat = v == 17 ? 3u + take(s, 3) : 11u + take(s, 7);
        v = 0;
      }
      if (i + repeat > nlit + ndist) return false;
      while (repeat--) lengths[i++] = (uint8_t)v;
    }
  }
  return build(lengths, nlit, m->lit_fast, CONSOLE_INFLATE_LIT_BITS, m->lit_symbol, m->lit_count) &&
         build(lengths + nlit, ndist, m->dist_fast, CONSOLE_INFLATE_DIST_BITS, m->dist_symbol,
               m->dist_count);
}

static bool block(stream_t *s) {
  static const uint16_t k_length[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
  static const uint8_t k_length_bits[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                            2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
  /* Up to 1 KB back: the window's distances end at code 19. */
  static const uint16_t k_dist[20] = {1,  2,  3,  4,  5,  7,   9,   13,  17,  25,
                                      33, 49, 65, 97, 129, 193, 257, 385, 513, 769};
  const console_inflate_t *m = s->m;
  const code_t lit = {m->lit_fast, m->lit_symbol, m->lit_count, CONSOLE_INFLATE_LIT_BITS};
  const code_t dist = {m->dist_fast, m->dist_symbol, m->dist_count, CONSOLE_INFLATE_DIST_BITS};
  for (;;) {
    unsigned v = symbol(s, &lit);
    if (s->past > INPUT_PAST_END) return false;
    if (v < 256) {
      if (!put(s, (uint8_t)v)) return false;
      continue;
    }
    if (v == 256) return true;
    if (v > 285) return false;
    unsigned n = k_length[v - 257] + take(s, k_length_bits[v - 257]);
    v = symbol(s, &dist);
    if (v >= 20) return false;
    uint32_t back = k_dist[v] + take(s, v < 4 ? 0 : (v >> 1) - 1u);
    if (back > s->done) return false;
    while (n--) {
      if (!put(s, m->window[(s->done - back) & WINDOW_MASK])) return false;
    }
  }
}

bool console_inflate(console_inflate_t *m, console_inflate_in_t in, console_inflate_out_t out,
                     void *ctx, uint32_t size) {
  stream_t s = {.m = m, .in = in, .out = out, .ctx = ctx, .size = size};
  bool last = false, ok = true;
  while (ok && !last) {
    last = take(&s, 1);
    unsigned type = take(&s, 2);
    ok = type == 0 ? stored(&s) : type < 3 && codes(&s, type) && block(&s);
  }
  if (ok) ok = s.done == size && flush(&s, s.done & WINDOW_MASK);
  return ok || s.enough;
}
