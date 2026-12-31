/**
 * File: console_count.h
 * Description: How much of the catalogue is on the card, for the information
 *              screen: the games whose files are all there, the bytes, the
 *              tunes. Counted from the letters' lists and the folders' own
 *              listings (a file under its final name is whole and current),
 *              a small step a call, in memory lent while the screen is open;
 *              files that come and go meanwhile are followed. The disks are
 *              left out: they are fetched only when a game is opened.
 */
#ifndef CONSOLE_COUNT_H
#define CONSOLE_COUNT_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
  uint32_t games, games_here; /* here: every file of it but its disks */
  uint32_t bytes, bytes_here; /* of the games' files, shared ones once */
  uint32_t tunes, tunes_here, tune_bytes, tune_bytes_here;
} console_count_t;

/* Starts counting. `mem` (4-byte aligned) is the counter's until
 * console_count_close(): a list's records (4 KB), then 4 bytes a game, a
 * crackers' menu and a disk set. */
void console_count_open(void *mem, uint32_t size);
void console_count_close(void);

/* Starts over: the letters' lists changed. */
void console_count_again(void);

/* The next step: a folder listed, 32 records read or a tune looked for. */
void console_count_step(uint32_t now_ms);

/* The figures; NULL while the games are being counted (their percentage
 * then), and for good when the memory is too small for the catalogue
 * (console_count_too_big()). */
const console_count_t *console_count(void);
int console_count_percent(void);
bool console_count_too_big(void);

/* The tunes' figures, ready long before the games'. */
bool console_count_tunes_ready(void);
const console_count_t *console_count_tunes(void);

/* A file that arrived ("GAME/99/99DF74D3.PIC"). */
void console_count_arrived(const char *path);

/* One the cache deleted for room ("GAME", "99DF74D3.PIC"). */
void console_count_gone(const char *top, const char *name);

/* The letter and the place in its list of a game, once the lists are read. */
bool console_count_find(uint32_t id, char *letter, int *pos);

#endif /* CONSOLE_COUNT_H */
