/**
 * File: console_sync.h
 * Description: md-console's cache in the card's console folder, kept in step
 *              with the host (docs/content-layout.md), and the one owner of
 *              console_net's download. At start, once the network is up, the
 *              catalogue; then, whenever the download is free, the most
 *              wanted missing file: the letter in view's index, what the menu
 *              says it wants this frame (the hero, the visible tiles, a
 *              preview's shots and disks), the other letters' indexes (the
 *              neighbours first), the tunes' list. Every file is checked by
 *              its size and CRC-32 before it takes its name; a changed index
 *              drops the game files whose checksum changed; CATALOG.BIN is
 *              replaced last. RECENT.BIN keeps the order games were seen in,
 *              and below the CACHEFREE setting's megabytes free the oldest
 *              files go, a few shard folders a pass.
 */
#ifndef CONSOLE_SYNC_H
#define CONSOLE_SYNC_H

#include <stdbool.h>
#include <stdint.h>

/* A file the menu wants on the card: its path in the layout, relative to the
 * console folder ("GAME/99/99DF74D3.PIC", "TILE/T/04.TIL"), the same on the
 * host and the card, and what it must arrive as. */
#define CONSOLE_WANT_PATH 23 /* the longest, "GAME/99/99DF74D3.PIC", is 21 */
typedef struct {
  char path[CONSOLE_WANT_PATH];
  bool absent; /* the asker found it missing on the card: not asked again */
  uint32_t size, crc;
} console_want_t;
#define CONSOLE_WANTS_MAX 16

/* What arrived in a pass: a letter whose index was replaced (letter >= 0,
 * 0 '0', 1..26 'A'..'Z'), or a wanted file or the newest homebrew's list,
 * "NEW.IDX" (letter -1, its path), also said once the host turns out to have
 * none for this catalogue: the card's is then not to be shown. */
typedef struct {
  int letter;
  char path[CONSOLE_WANT_PATH];
} console_arrival_t;

/* Loads RECENT.BIN and reads the margin. Call once, after the card;
 * without one (`card` false) it fetches nothing: there is nowhere to put it. */
void console_sync_init(bool card);

/* True while the card has less than the margin free and nothing is left to
 * remove: what the menu wants is not fetched, and the screen says the card
 * is full. */
bool console_sync_card_full(void);

/* True when the file at `path` failed lately and waits for its retry. */
bool console_sync_failed(const char *path, uint32_t now_ms);

/* True when the wanted file is known to be on the card; with `ask_card`,
 * the card is asked when it is not known yet (one f_stat). */
bool console_sync_have(const console_want_t *w, bool ask_card);

/* True when the background walk found every game's files of the card's
 * catalogue on the card and nothing was evicted since (WALKED.BIN); the
 * walk then marks it, once, with console_sync_mark_walked(). */
bool console_sync_walked(void);
void console_sync_mark_walked(void);

/* Where the walk had got to for this catalogue (WALK.BIN), a letter and a
 * game in it, so a new start goes on from there; saved at each new letter
 * and tile page. */
bool console_sync_walk_letter(int *letter, int *game);
void console_sync_save_walk(int letter, int game);

/* The letter in view (0..26): its index comes first, then the nearest. */
void console_sync_focus(int letter);

/* This frame's wants, most wanted first (copied). */
void console_sync_wants(const console_want_t *wants, int n);

/* One pass: the next download when the slot is free, a removal step when
 * the card runs short, RECENT.BIN written when due. True with *out filled
 * when something arrived. */
bool console_sync_poll(uint32_t now_ms, console_arrival_t *out);

/* The path of the wanted file on its way ("" when none), for a progress
 * bar that counts it as it arrives. */
const char *console_sync_fetching(void);
/* The same for each of the two files that may be on their way at once
 * (slot 0 is console_sync_fetching()'s). */
const char *console_sync_fetching_on(int slot);

/* A line for the screen when the cache cannot follow the host (it publishes
 * a newer layout), NULL otherwise. */
const char *console_sync_status(void);

/* True while the catalogue is being brought up to date. */
bool console_sync_busy(void);

/* The lists are being replaced (busy also covers asking for the catalogue). */
bool console_sync_lists_changing(void);
/* The host publishes a layout this firmware does not read. */
bool console_sync_outdated(void);

/* True once every list on the card is the host's catalogue's. */
bool console_sync_current(void);

/* How many letters' lists are still to be fetched for the host's catalogue;
 * -1 while it has not been compared with the card's. */
int console_sync_lists_left(void);

/* Downloads in bundles (docs/content-layout.md) or in single files only: the
 * app's BUNDLES setting, read at the start; the change is saved. */
bool console_sync_bundles_on(void);
void console_sync_set_bundles(bool on);
/* 1: the bundles' list is here for this catalogue; 0: single files (the
 * setting, or a host without bundles); -1: not known yet. */
int console_sync_bundles(void);
/* A bundle on the card deleted, for a newer one to come. */
bool console_sync_remove_bundle(const char *path);

/* The card's free space, in megabytes; false until it is known. */
bool console_sync_free_mb(uint32_t *mb);

/* True while the newest homebrew's list may still come: a new catalogue is
 * not in place yet (also while a failure waits for its retry), or the card's
 * list is not the catalogue's and the host has not been asked the last time. */
bool console_sync_new_pending(void);

/* True while the card has less than the margin and a little more free:
 * look-ahead waits, so the cache never removes what it just fetched. */
bool console_sync_low_space(void);

/* True while the card has more than twice the margin free: the background
 * fill stops below that, so it never makes the cache evict to refill. */
bool console_sync_room_to_fill(void);

/* Drops a download on its way when its path starts with `prefix` (a
 * preview left: "DISK/"), so the slot is free for what comes next. */
void console_sync_drop(const char *prefix);

/* A game seen (its hero shown, its preview opened); `save` writes
 * RECENT.BIN now rather than at the next due time. */
void console_sync_seen(uint32_t id, bool save);

/* A game played: its disks (its set's id) are never removed. */
void console_sync_played(uint32_t id);

/* RECENT.BIN written now: before a launch restarts the RP. */
void console_sync_save_now(void);

/* Bytes written to the card by a download, for the free-space count. */
void console_sync_wrote(uint32_t bytes);

/* Debug builds: a test download (NETTEST.TXT) once nothing else is wanted. */
bool console_sync_extra(const char *host_path, const char *dest);

#endif /* CONSOLE_SYNC_H */
