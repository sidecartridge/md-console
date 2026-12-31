/**
 * File: console_layout.h
 * Description: Where things go on md-console's browsing screen: the row's
 *              scroll and the tiles it shows, the easing of a scroll, the
 *              position bar's marker, the letter rail's places and a
 *              palette fade's steps. Plain C,
 *              no SDK: tests/host/test_console_layout.c.
 */
#ifndef CONSOLE_LAYOUT_H
#define CONSOLE_LAYOUT_H

#include <stdint.h>

#define CONSOLE_ROW_X 8      /* the first tile's left edge */
#define CONSOLE_TILE_PITCH 72 /* a 64-pixel tile and 8 between */
#define CONSOLE_RAIL_PITCH 11 /* one rail letter every 11 pixels */
#define CONSOLE_LETTERS 27    /* '0' (numbers and symbols), then A..Z */

/* The row's scroll, in pixels, that puts the focus at the second place (the
 * first while the focus is the first game). */
int console_row_scroll(int focus);

/* The games the row shows at a scroll of `scroll` pixels on a screen
 * `screen_w` wide: [*first, *last], clipped to [0, count). Returns how many. */
int console_row_visible(int scroll, int count, int screen_w, int *first,
                        int *last);

/* One frame of an eased scroll from `now` towards `target`: a third of the
 * way, at least a pixel. */
int console_ease(int now, int target);

/* The letters ahead of row `li` on the rail, down (`dir` 1) or up (-1)
 * (-1 is any row before the first letter): up to `n` of the
 * `letters` whose count is above 0, nearest first, none past either end.
 * Returns how many it put in `out`. */
int console_ahead_letters(int li, const int *counts, int letters, int n, int dir, int *out);

/* The position bar's marker for `focus` of `count` in a bar `bar_w` wide:
 * its left edge (from the bar's) and width (a window of 4 games, at least 3
 * pixels). */
void console_bar_marker(int focus, int count, int bar_w, int *x, int *w);

/* The rail's letter for position i (0..26) and its x on a screen `screen_w`
 * wide, the letters centred. The special rows are at -1 and -2, before the
 * first letter; with both (`before` 2) everything stands a place further
 * right, and the whole rail takes the screen's width. */
char console_rail_letter(int i);
int console_rail_x(int i, int before, int screen_w);

/* A day as the count line shows it ("8 Dec 2026"), from seconds since 1970
 * (UTC). */
#define CONSOLE_DATE_TEXT 16
void console_date_text(uint32_t seconds, char out[CONSOLE_DATE_TEXT]);

/* A palette fade's steps (ST words 0RGB, 3 bits a channel; white, entry
 * 15, never fades). Out: every channel down 3. In: every channel up 3,
 * never past the target's, which it ends on exactly (an STE's fourth bit
 * included). Three steps each way. */
#define CONSOLE_FADE_STEPS 3
void console_fade_out(uint16_t pal[16]);
void console_fade_in(uint16_t pal[16], const uint16_t target[16]);

#endif /* CONSOLE_LAYOUT_H */
