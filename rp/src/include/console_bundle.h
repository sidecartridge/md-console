/**
 * File: console_bundle.h
 * Description: The content's bundles (docs/content-layout.md): many of the
 *              games' small files in one, each packed on its own. On the card
 *              a bundle is BUNDLE.BND in the first folder of those it covers
 *              (GAME/51/BUNDLE.BND), kept packed; a file in it is unpacked
 *              when it is read. `dir` is "GAME", "MENU" or "DISK" and `ext`
 *              the file's extension, as in console_item_path().
 */
#ifndef CONSOLE_BUNDLE_H
#define CONSOLE_BUNDLE_H

#include <stdbool.h>
#include <stdint.h>

#include "ff.h"

/* BUNDLES.IDX's entries: GAME 00..FF, MENU 00..3F (the id's first 6 bits),
 * then every .SET. */
#define CONSOLE_BUNDLES 321
typedef struct {
  char path[20];  /* on the card, relative to the console folder */
  uint32_t size, crc;
  uint16_t files;
  uint8_t shards; /* the folders it covers, from its own on */
} console_bundle_t;

/* True when the card's BUNDLES.IDX is whole and its CATALOG.BIN's. */
bool console_bundles_valid(void);
/* Its k-th entry; false when there is no such bundle. */
bool console_bundles_entry(int k, console_bundle_t *out);

/* How many files the card's own bundle has, but for those a newer catalogue
 * replaced. They may be files of games that have left the catalogue. */
unsigned console_bundle_files_in(const console_bundle_t *b);
/* True when the card's bundle is the listed one, with all its `files` (the
 * count above): every file the lists name there is in it. */
bool console_bundle_whole(const console_bundle_t *b, unsigned files);
/* It has just arrived whole, with that CRC-32, which its header keeps from
 * now on. Not kept (a power cut): its files are then looked for one by one. */
void console_bundle_arrived(const char *path, uint32_t crc);
/* And how many are files of their own in the k-th folder it covers. */
unsigned console_bundle_files_alone(const console_bundle_t *b, unsigned k);

/* True for the path of a bundle on the card, relative to the console folder. */
bool console_bundle_is(const char *path);
/* The place in the list of the bundle at `path`, or of the one a game's, a
 * menu's or a set's file at `path` would be in; -1 for any other path. */
int console_bundle_index(const char *path);
/* Where the host has it: "BUNDLE/GAME/51/0A1B2C3D.BND". */
void console_bundle_host_path(const char *path, uint32_t crc, char out[32]);
/* True when that bundle is the one a file ("GAME/51/51CC0192.PIC") would be in. */
bool console_bundle_covers(const char *path, const char *file);

/* Pieces of a file, in order: `len` bytes from `at` into `to`. */
typedef struct {
  uint32_t at, len;
  void *to;
} console_piece_t;
/* A file's pieces from the bundle it is in; false when it is in none. */
bool console_bundle_read(const char *dir, uint32_t id, const char *ext,
                         const console_piece_t *piece, int n);
/* True when the card has it in a bundle; for a path, false for any other
 * kind of file. */
bool console_bundle_has(const char *dir, uint32_t id, const char *ext);
bool console_bundle_has_file(const char *path);

/* A newer catalogue lists the file with the checksum `crc`: the bundle's,
 * when it is another, is from now on not there. When the card fails the whole
 * bundle is deleted, since its files can be fetched again. 1 when something
 * was dropped, 0 when there was nothing to drop, -1 when it could not be. */
int console_bundle_drop(const char *dir, uint32_t id, const char *ext, uint32_t crc);

/* The files in a bundle on the card, one by one. False when it is not there;
 * closed by the last console_bundle_next(). */
typedef struct {
  FIL f;
  unsigned left;
} console_bundle_list_t;
bool console_bundle_list(const char *path, console_bundle_list_t *l);
bool console_bundle_next(console_bundle_list_t *l, uint32_t *id, const char **ext);

#endif /* CONSOLE_BUNDLE_H */
