/**
 * File: console_search.h
 * Description: md-console's quick search: the titles of the whole catalogue
 *              in one file on the card, SEARCH.BIN (built in the background
 *              after each catalogue update), scanned a few milliseconds a
 *              frame for the titles holding what the user typed.
 *
 * SEARCH.BIN, in the console folder: "MDCS", u16 version 2, u16 entries,
 * u32 the catalogue's serial, 4 bytes 0; then per game, letter by letter in
 * index order, 48 bytes: u32 its id, u8 its row on the rail (0 '0', 1 'A'...
 * 26 'Z'), 3 bytes 0, title[40] (NUL-padded). The id and not the place in the
 * letter's index: a catalogue's update replaces the indexes one by one while
 * this file is still the old catalogue's, and a place then is another game's.
 */
#ifndef CONSOLE_SEARCH_H
#define CONSOLE_SEARCH_H

#include <stdbool.h>
#include <stdint.h>

#define CONSOLE_SEARCH_QUERY_MAX 24 /* characters typed */
#define CONSOLE_SEARCH_TITLE 35     /* a match's title kept, NUL included */

/* A match: the game, the letter it was in when the file was built, and its
 * title to show. */
typedef struct {
  uint32_t id;
  uint8_t li;
  char title[CONSOLE_SEARCH_TITLE];
} console_hit_t; /* 40 bytes */

/* True when `title` holds `query`, letters compared without case (an empty
 * query holds nothing). */
bool console_title_matches(const char *title, const char *query);

/* The title file kept in step with the catalogue: call every frame once the
 * catalogue is up to date. It checks SEARCH.BIN's serial once a catalogue,
 * and when it is missing or stale rebuilds it from the letter indexes, a few
 * records a frame, as SEARCH.TMP renamed when whole. */
void console_search_keep(uint32_t serial);

/* The file being built given up, its letter's index closed, and built again at
 * the next console_search_keep(): while the catalogue is updated, since FatFs
 * neither deletes nor renames an open file and the index would stay old. */
void console_search_pause(void);

/* True while SEARCH.BIN matches the catalogue. */
bool console_search_ready(void);

/* A new query: the scan starts over from the first title; matches go to
 * `hits` (at most `max`). An empty query clears them. */
void console_search_start(const char *query, console_hit_t *hits, int max);

/* The scan, within `budget_us` this frame. Returns how many matches there
 * are so far; `*done` once the whole file is scanned. */
int console_search_poll(uint32_t budget_us, bool *done);

/* The scan stopped and its file closed (the search window closes). */
void console_search_stop(void);

/* All of the search's files closed, a list being built given up (it is built
 * again): before the RP restarts. */
void console_search_close(void);

#endif /* CONSOLE_SEARCH_H */
