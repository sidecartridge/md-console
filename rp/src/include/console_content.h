/**
 * File: console_content.h
 * Description: md-console's content on the card, in the published layout
 *              (docs/content-layout.md, version 1): the catalogue, an index
 *              per letter, pictures, tiles and descriptions per game, disk
 *              sets, tunes. Read with fixed offsets: no index is kept in RAM,
 *              one record or one picture is read when it is needed.
 */
#ifndef CONSOLE_CONTENT_H
#define CONSOLE_CONTENT_H

#include <stdbool.h>
#include <stdint.h>

/* An index record's flags. */
#define CONSOLE_WORKS_ST 0x01u
#define CONSOLE_WORKS_STE 0x02u
#define CONSOLE_PATCHED 0x04u
#define CONSOLE_HAS_TITLE 0x08u
#define CONSOLE_HAS_PLAY 0x10u
#define CONSOLE_HAS_MENU 0x20u
#define CONSOLE_HAS_TEXT 0x40u
#define CONSOLE_HAS_STEPS 0x80u /* the crackers' menu steps, in the .TXT */

/* A verdict on one machine, as the collection's tests gave it. */
#define CONSOLE_VERDICT_UNTESTED 0u
#define CONSOLE_VERDICT_WORKS 1u
#define CONSOLE_VERDICT_PATCHED 2u
#define CONSOLE_VERDICT_FAILS 3u

/* The checksums an index record carries, one per file of the game. */
enum { CONSOLE_CRC_PIC, CONSOLE_CRC_PLY, CONSOLE_CRC_TIL, CONSOLE_CRC_TXT,
       CONSOLE_CRC_MNU, CONSOLE_CRCS };
/* Not a game file of its own, so not in the invalidation set: the disk
 * set's file checksum (record offset 124). */

/* A picture: 320x200 at 4 bits a pixel, the left pixel in the high nibble. */
#define CONSOLE_PIC_W 320
#define CONSOLE_PIC_H 200
#define CONSOLE_PIC_ROW_BYTES (CONSOLE_PIC_W / 2)
/* A tile: 64x40, its colours at 4 bits a pixel, then its ghost at a bit a
 * pixel (dithered on the server: set for the quiet colour, clear for the
 * ground; a row of 8 bytes, the left pixel in bit 7). */
#define CONSOLE_TILE_W 64
#define CONSOLE_TILE_H 40
#define CONSOLE_TILE_BYTES (CONSOLE_TILE_W * CONSOLE_TILE_H / 2)
#define CONSOLE_GHOST_BYTES (CONSOLE_TILE_W * CONSOLE_TILE_H / 8)

/* The menu's two colours over a picture, chosen on the server: the ground
 * (its darkest colour) and the quiet one (the nearest to mid-brightness). */
typedef struct {
  uint8_t ground;
  uint8_t quiet;
} console_roles_t;

typedef struct {
  uint32_t id;
  char title[41];
  char publisher[25];
  char disk[20];      /* the crackers' disk, 19 characters */
  uint8_t game_disk;  /* the set's disk the game is on, 1-based */
  uint16_t year;
  uint8_t disks;
  uint8_t flags;
  uint32_t menu_id;
  uint8_t verdict_st, verdict_ste; /* CONSOLE_VERDICT_* */
  uint8_t min_ram;    /* in 512 KB steps, 0 unknown */
  uint8_t menu_entry; /* 1-based entry on the crackers' menu, 0 unknown */
  uint32_t set_id;    /* DISK/<xx>/<set>.SET */
  uint32_t crc[CONSOLE_CRCS];
  uint32_t set_crc; /* DISK/<xx>/<set>.SET's CRC-32 */
} console_game_t;

/* The layout this firmware reads (docs/content-layout.md), CATALOG.BIN's
 * version. */
#define CONSOLE_LAYOUT_VERSION 5

/* CATALOG.BIN: the publication's serial and what each letter's index and
 * the tunes' list should be. */
#define CONSOLE_LETTERS_MAX 27
typedef struct {
  uint16_t games;
  uint32_t size, crc;
} console_listing_t;
typedef struct {
  uint32_t serial, date;
  console_listing_t letter[CONSOLE_LETTERS_MAX]; /* '0', then 'A'..'Z' */
  console_listing_t tunes;
} console_catalog_t;

/* A disk set: its disks in order (the first in drive A at the start). */
#define CONSOLE_SET_DISKS_MAX 9
typedef struct {
  uint32_t size, crc;
  char label[21];
  bool writes; /* the game writes to it */
} console_disk_t;
typedef struct {
  uint8_t disks;
  console_disk_t disk[CONSOLE_SET_DISKS_MAX];
} console_set_t;

/* A description: up to 3 lines of up to 50 characters, wrapped on the
 * server for the 6x8 font; the crackers' menu steps, up to 4 more. */
#define CONSOLE_TEXT_LINES 3
#define CONSOLE_STEP_LINES 4
#define CONSOLE_TEXT_LINE 50

/* An entry of MUSIC/TUNES.IDX. */
typedef struct {
  uint8_t number; /* MUSIC/<nn>.YMR */
  uint32_t size, crc, frames;
  char name[33], author[33];
} console_tune_entry_t;

/* The folder the content lives in (the app's folder, ACONFIG_PARAM_FOLDER). */
void console_content_init(const char *folder);

/* How many games a letter's index holds ('0' for numbers and symbols,
 * 'A'..'Z'); -1 when the index is not on the card. */
int console_index_count(char letter);

/* Where a letter's index lives on the card. */
#define CONSOLE_PATH_MAX 96
void console_index_path(char letter, char path[CONSOLE_PATH_MAX]);

/* A game's, a menu's or a disk set's file: `dir` "GAME", "MENU" or "DISK",
 * sharded by the id's first two hex digits (GAME/1C/1CCEC09E.PIC). */
void console_item_path(const char *dir, uint32_t id, const char *ext,
                       char path[CONSOLE_PATH_MAX]);

/* A file in the app's folder, by name. */
void console_content_file_path(const char *name, char path[CONSOLE_PATH_MAX]);

/* A letter's game ids and flags, in its index's order, in one pass through
 * the file: at most `max`. Returns how many, or -1 when the index is not on
 * the card. */
int console_index_load(char letter, uint32_t *ids, uint8_t *flags, int max);

/* The same from game `first` on; also 0 past the last one. */
int console_index_part(char letter, int first, uint32_t *ids, uint8_t *flags, int max);

/* The k-th record of a letter's index. */
bool console_index_record(char letter, unsigned k, console_game_t *out);

/* The card's CATALOG.BIN, or a catalogue's 384 bytes as fetched. */
bool console_catalog_read(console_catalog_t *out);
/* The card's CATALOG.BIN's serial alone, from its header: the same checks as
 * console_catalog_read() but the listings, in a fraction of its stack. */
bool console_catalog_serial(uint32_t *serial);
bool console_catalog_parse(const uint8_t *data, unsigned len,
                           console_catalog_t *out);
/* A catalogue's layout version (0: not a catalogue): another than
 * CONSOLE_LAYOUT_VERSION means this firmware cannot read the publication. */
unsigned console_catalog_version(const uint8_t *data, unsigned len);

/* A game's description (GAME/<xx>/<id>.TXT): its lines, NUL-terminated; the
 * number of lines, 0 when there is none. */
int console_description_load(uint32_t id,
                             char lines[CONSOLE_TEXT_LINES][CONSOLE_TEXT_LINE + 1]);

/* The crackers' menu steps from the same file: their lines, NUL-terminated;
 * the number of lines, 0 when there are none. */
int console_steps_load(uint32_t id, char lines[CONSOLE_STEP_LINES][CONSOLE_TEXT_LINE + 1]);

/* A disk set (DISK/<xx>/<set>.SET). */
bool console_set_load(uint32_t set_id, console_set_t *out);

/* The k-th entry of MUSIC/TUNES.IDX; how many there are, or -1 when the
 * list is not on the card. */
int console_tunes_count(void);
bool console_tunes_entry(unsigned k, console_tune_entry_t *out);

/* Rows [first_row, first_row + rows) of a game's picture, packed (160 bytes
 * a row), its 16 palette words and the menu's two colours over it. `kind` is "PIC" (the title screen) or
 * "PLY" (a play screen) under GAME/, "MNU" (a crackers' menu, `id` the
 * menu's) under MENU/. */
bool console_picture_load(uint32_t id, const char *kind, unsigned first_row,
                          unsigned rows, uint8_t *packed,
                          uint16_t palette[16], console_roles_t *roles);

/* Ready to play: the games whose disks are all on the card, by id and
 * letter, in READY.BIN (the most recent last). */
#define CONSOLE_READY_MAX 64
typedef struct {
  uint32_t id;
  char letter;
} console_ready_t;
int console_ready_load(console_ready_t *out, int max);
bool console_ready_save(const console_ready_t *list, int n);

/* The newest homebrew, newest first (NEW.IDX, optional): each game's day
 * (seconds since 1970, UTC) and the letter its index record is in. The same
 * 12 bytes as an entry of the file, whose last three become the game's flags
 * and its place in that letter once it has been looked up. */
#define CONSOLE_NEW_MAX 100
#define CONSOLE_NEW_UNKNOWN (-1) /* not looked up, or its list not on the card */
#define CONSOLE_NEW_GONE (-2)    /* not in its letter's list */
typedef struct {
  uint32_t id, date;
  char letter;
  uint8_t flags;
  int16_t pos;
} console_new_t;
/* True when the card's NEW.IDX is whole and belongs to its CATALOG.BIN. */
bool console_new_valid(void);
/* Its games, at most `max`; 0 when there is none or it is not valid. */
int console_new_load(console_new_t *out, int max);
/* The places and flags of its games not looked up yet: 16 records of a
 * letter's list a call, from *li (0..26) and *k in it, both 0 at the start and
 * after a list has changed; each letter's list read once, and only those that
 * hold a game looked for. One not in its list becomes CONSOLE_NEW_GONE, and one
 * whose list is not on the card stays as it is. False once through. */
bool console_new_scan(console_new_t *list, int n, int *li, int *k);

/* A game's place in its letter's index, -1 when it is not there. */
int console_index_find(char letter, uint32_t id);

/* A game's tile: its colours, packed, and its ghost's mask. */
/* Tiles come in pages of 8, in the order of a letter's index
 * (TILE/<L>/<nn>.TIL): game k's is entry k % 8 of page k / 8. */
#define CONSOLE_TILES_A_PAGE 8u
#define CONSOLE_TILE_ENTRY (4u + CONSOLE_TILE_BYTES + CONSOLE_GHOST_BYTES)
#define CONSOLE_TILE_PAGE_HEADER 16u
void console_tile_page_path(char letter, unsigned page, char path[CONSOLE_PATH_MAX]);
/* Game k's tile (its id checked against the page's), from its page. */
bool console_tile_load(char letter, unsigned k, uint32_t id,
                       uint8_t colours[CONSOLE_TILE_BYTES],
                       uint8_t ghost[CONSOLE_GHOST_BYTES]);

/* A tune (MUSIC/NN.YMR): YM registers, CONSOLE_TUNE_REGS a frame, 50 a
 * second. */
#define CONSOLE_TUNE_REGS 14
typedef struct {
  uint32_t frames;
  char name[33];
  char author[33];
} console_tune_t;

/* How many tunes the card holds: MUSIC/01.YMR, 02, ... up to the first
 * missing one. */
unsigned console_tune_count(void);

/* Open tune n (from 1) for reading, closing the one open: its header into
 * `out`. */
bool console_tune_open(unsigned n, console_tune_t *out);

/* Tune n removed from the card, closed first when it is the one playing (it
 * then ends): the host has another under its number. False when it was not
 * there. */
bool console_tune_drop(unsigned n);

/* The open tune's next frames, at most `max`: how many (0 at its end or on
 * an error). */
unsigned console_tune_read(uint8_t *frames, unsigned max);

#endif /* CONSOLE_CONTENT_H */
