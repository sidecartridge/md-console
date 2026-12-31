// units: rp/src/console_layout.c
/* Where things go on the browsing screen: the row's scroll and the tiles it
 * shows at its start, middle and end, the easing of a scroll, the position
 * bar's marker, the rail with and without its special rows, a day's text,
 * the fade, the letters ahead. */
#include "console_layout.h"

#include <stdbool.h>
#include <string.h>

#include "test.h"

static void row(void) {
  int first, last;
  CHECK_EQ(console_row_scroll(0), 0);
  CHECK_EQ(console_row_scroll(1), 0);
  CHECK_EQ(console_row_scroll(5), 4 * CONSOLE_TILE_PITCH);
  /* At rest at the start: tiles 0..4, the fifth half off the right edge. */
  CHECK_EQ(console_row_visible(0, 148, 320, &first, &last), 5);
  CHECK_EQ(first, 0);
  CHECK_EQ(last, 4);
  /* Focus 10: tile 9 at the first place, the focus at the second. */
  CHECK_EQ(console_row_visible(console_row_scroll(10), 148, 320, &first, &last), 5);
  CHECK_EQ(first, 9);
  CHECK_EQ(last, 13);
  /* Half way through a scroll: tile 8 shows on the left, 13 not yet on the
   * right. */
  CHECK_EQ(console_row_visible(console_row_scroll(10) - 36, 148, 320, &first, &last), 5);
  CHECK_EQ(first, 8);
  CHECK_EQ(last, 12);
  /* The end of a short letter: only what exists. */
  CHECK_EQ(console_row_visible(console_row_scroll(3), 4, 320, &first, &last), 2);
  CHECK_EQ(first, 2);
  CHECK_EQ(last, 3);
  CHECK_EQ(console_row_visible(0, 0, 320, &first, &last), 0);
}

static void ease(void) {
  CHECK_EQ(console_ease(0, 0), 0);
  CHECK_EQ(console_ease(0, 72), 24);
  CHECK_EQ(console_ease(70, 72), 71); /* at least a pixel */
  CHECK_EQ(console_ease(72, 0), 48);
  int v = 0, frames = 0;
  while (v != 288 && frames < 100) {
    v = console_ease(v, 288);
    frames++;
  }
  CHECK_EQ(v, 288);
  CHECK(frames < 20); /* under 0.4 s at 50 Hz */
}

static void bar(void) {
  int x, w;
  console_bar_marker(0, 148, 200, &x, &w);
  CHECK_EQ(x, 0);
  CHECK_EQ(w, 5); /* 200 * 4 / 148 */
  console_bar_marker(147, 148, 200, &x, &w);
  CHECK_EQ(x + w, 200);
  console_bar_marker(0, 4, 200, &x, &w);
  CHECK_EQ(w, 200);
  console_bar_marker(0, 400, 200, &x, &w);
  CHECK_EQ(w, 3);
  console_bar_marker(0, 1, 200, &x, &w);
  CHECK_EQ(x, 0);
}

static void rail(void) {
  CHECK_EQ(console_rail_letter(0), '0');
  CHECK_EQ(console_rail_letter(1), 'A');
  CHECK_EQ(console_rail_letter(26), 'Z');
  for (int before = 0; before <= 2; before++) { /* the focused one's box is 2 wider each side */
    CHECK(console_rail_x(-before, before, 320) >= 2);
    CHECK(console_rail_x(26, before, 320) - 2 + 11 <= 320);
    CHECK_EQ(console_rail_x(1, before, 320) - console_rail_x(0, before, 320), CONSOLE_RAIL_PITCH);
  }
  CHECK_EQ(console_rail_x(0, 1, 320), console_rail_x(0, 0, 320)); /* one row moves nothing */
}

static bool day(uint32_t seconds, const char *text) {
  char out[CONSOLE_DATE_TEXT];
  console_date_text(seconds, out);
  return strcmp(out, text) == 0;
}

static void dates(void) {
  CHECK(day(0, "1 Jan 1970"));
  CHECK(day(951782400, "29 Feb 2000"));
  CHECK(day(951868800, "1 Mar 2000"));
  CHECK(day(1709164800, "29 Feb 2024"));
  CHECK(day(1765152000 + 86399, "8 Dec 2025"));
  CHECK(day(1798675200, "31 Dec 2026"));
  CHECK(day(1798761600, "1 Jan 2027"));
  CHECK(day(4107542400u, "1 Mar 2100")); /* no 29 February */
  CHECK(day(0xFFFFFFFFu, "7 Feb 2106"));
}

static void fade(void) {
  uint16_t target[16], pal[16];
  for (int k = 0; k < 16; k++) target[k] = (uint16_t)(k * 0x111 & 0x777);
  target[3] = 0xF8A; /* an STE word: fourth bits set */
  target[15] = 0x777;
  for (int k = 0; k < 16; k++) pal[k] = target[k];
  for (int i = 0; i < CONSOLE_FADE_STEPS; i++) console_fade_out(pal);
  for (int k = 0; k < 15; k++) CHECK_EQ(pal[k], 0);
  CHECK_EQ(pal[15], 0x777); /* white never fades */
  console_fade_in(pal, target);
  CHECK_EQ(pal[7], 0x333);
  CHECK_EQ(pal[2], 0x222); /* never past the target */
  for (int i = 1; i < CONSOLE_FADE_STEPS; i++) console_fade_in(pal, target);
  for (int k = 0; k < 16; k++) CHECK_EQ(pal[k], target[k]);
}

/* The letters ahead: on E (index 5) with 3, F, G and H; empty letters
 * skipped; none after Z; the ready row (-1) starts at the first letter;
 * and up the rail. */
static void ahead(void) {
  int counts[27], out[6];
  for (int i = 0; i < 27; i++) counts[i] = 10;
  CHECK_EQ(console_ahead_letters(5, counts, 27, 3, 1, out), 3);
  CHECK_EQ(out[0], 6);
  CHECK_EQ(out[1], 7);
  CHECK_EQ(out[2], 8);
  counts[7] = 0;  /* G holds no game */
  counts[8] = -1; /* H's index is not on the card */
  CHECK_EQ(console_ahead_letters(5, counts, 27, 3, 1, out), 3);
  CHECK_EQ(out[1], 9);
  CHECK_EQ(out[2], 10);
  CHECK_EQ(console_ahead_letters(25, counts, 27, 3, 1, out), 1); /* Y: only Z */
  CHECK_EQ(out[0], 26);
  CHECK_EQ(console_ahead_letters(26, counts, 27, 3, 1, out), 0); /* Z */
  CHECK_EQ(console_ahead_letters(-1, counts, 27, 2, 1, out), 2);
  CHECK_EQ(out[0], 0);
  CHECK_EQ(out[1], 1);
  CHECK_EQ(console_ahead_letters(5, counts, 27, 0, 1, out), 0); /* off */
  /* Up the rail: from J (10) with 3, I and F (H and G are empty or
   * missing); from A (1), only 0; from 0, none (the ready row is no
   * letter); from the ready row, none. */
  CHECK_EQ(console_ahead_letters(10, counts, 27, 3, -1, out), 3);
  CHECK_EQ(out[0], 9);
  CHECK_EQ(out[1], 6);
  CHECK_EQ(out[2], 5);
  CHECK_EQ(console_ahead_letters(1, counts, 27, 3, -1, out), 1);
  CHECK_EQ(out[0], 0);
  CHECK_EQ(console_ahead_letters(0, counts, 27, 3, -1, out), 0);
  CHECK_EQ(console_ahead_letters(-1, counts, 27, 3, -1, out), 0);
}

int main(void) {
  row();
  ease();
  bar();
  rail();
  dates();
  fade();
  ahead();
  TEST_END();
}
