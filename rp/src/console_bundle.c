/**
 * File: console_bundle.c
 * Description: The content's bundles (console_bundle.h).
 */
#include "console_bundle.h"

#include <stdio.h>
#include <string.h>

#include "cart_shared.h"
#include "console_content.h"
#include "console_inflate.h"
#include "constants.h"
#include "crc32.h"

#define LIST_HEADER 32u
#define LIST_ENTRY 12u
#define HEADER 16u
#define ENTRY 20u
#define NAME "BUNDLE.BND"
#define STORED 0u
#define DEFLATED 1u
#define DROPPED 255u /* the card's only: a newer catalogue replaced the file */

/* The unpacker's memory is the cartridge window's free arena, RP-only: the
 * menu's, like the rest of it, so nothing is unpacked while a game runs (a
 * .SET, read at a launch, is always stored). */
_Static_assert(sizeof(console_inflate_t) <= CART_INFLATE_SIZE,
               "the unpacker outgrew its place in the window");
#define s_inflate \
  ((console_inflate_t *)(void *)((uint8_t *)__rom_in_ram_start__ + CART_INFLATE_OFFSET))

static const char k_kind[5][4] = {"PIC", "PLY", "TXT", "MNU", "SET"};

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* ---- BUNDLES.IDX ---- */

bool console_bundles_valid(void) {
  char path[CONSOLE_PATH_MAX];
  uint8_t d[96];
  uint32_t serial, crc = 0, len = 0;
  UINT got = 0;
  FIL f;
  if (!console_catalog_serial(&serial)) return false;
  console_content_file_path("BUNDLES.IDX", path);
  if (f_open(&f, path, FA_READ) != FR_OK) return false;
  bool ok = f_read(&f, d, LIST_HEADER, &got) == FR_OK && got == LIST_HEADER &&
            memcmp(d, "MDCX", 4) == 0 && le16(d + 4) == 1 && le16(d + 6) == CONSOLE_BUNDLES &&
            le16(d + 8) == LIST_ENTRY && le32(d + 12) == serial;
  uint32_t want = le32(d + 16);
  while (ok && f_read(&f, d, sizeof d, &got) == FR_OK && got) {
    crc = crc32_update(crc, d, got);
    len += got;
  }
  f_close(&f);
  return ok && crc == want && len == CONSOLE_BUNDLES * LIST_ENTRY;
}

bool console_bundles_entry(int k, console_bundle_t *out) {
  char path[CONSOLE_PATH_MAX];
  uint8_t e[LIST_ENTRY];
  UINT got = 0;
  FIL f;
  console_content_file_path("BUNDLES.IDX", path);
  if (f_open(&f, path, FA_READ) != FR_OK) return false;
  bool ok = f_lseek(&f, LIST_HEADER + (FSIZE_t)k * LIST_ENTRY) == FR_OK &&
            f_read(&f, e, sizeof e, &got) == FR_OK && got == sizeof e;
  f_close(&f);
  if (!ok || le32(e) == 0) return false;
  out->size = le32(e);
  out->crc = le32(e + 4);
  out->files = le16(e + 8);
  out->shards = (uint8_t)(k < 256 ? 1 : k < 320 ? 4 : 0); /* 0: all 256 */
  snprintf(out->path, sizeof out->path, "%s/%02X/" NAME, k < 256 ? "GAME" : k < 320 ? "MENU" : "DISK",
           k < 256 ? (unsigned)k : k < 320 ? (unsigned)(k - 256) * 4u : 0u);
  return true;
}

/* ---- Names ---- */

bool console_bundle_is(const char *path) { return strlen(path) > 8 && strcmp(path + 8, NAME) == 0; }

static unsigned hex2(const char *s) {
  unsigned v = 0;
  for (int i = 0; i < 2; i++) v = v << 4 | (unsigned)(s[i] <= '9' ? s[i] - '0' : s[i] - 'A' + 10);
  return v & 0xFFu;
}

int console_bundle_index(const char *path) {
  if (strlen(path) <= 8) return -1;
  if (strncmp(path, "GAME/", 5) == 0) return (int)hex2(path + 5);
  if (strncmp(path, "MENU/", 5) == 0) return 256 + (int)(hex2(path + 5) / 4u);
  return strncmp(path, "DISK/", 5) == 0 ? CONSOLE_BUNDLES - 1 : -1;
}

void console_bundle_host_path(const char *path, uint32_t crc, char out[32]) {
  unsigned shard = hex2(path + 5);
  if (path[0] == 'D') {
    snprintf(out, 32, "BUNDLE/SET/%08lX.BND", (unsigned long)crc);
  } else {
    snprintf(out, 32, "BUNDLE/%.4s/%02X/%08lX.BND", path, path[0] == 'M' ? shard / 4u : shard,
             (unsigned long)crc);
  }
}

/* The first folder of the bundle a folder's files are in. */
static unsigned first_shard(const char *dir, unsigned shard) {
  return dir[0] == 'G' ? shard : dir[0] == 'M' ? shard & 0xFCu : 0u;
}

bool console_bundle_covers(const char *path, const char *file) {
  return console_bundle_is(path) && strncmp(path, file, 5) == 0 && strlen(file) > 8 &&
         first_shard(file, hex2(file + 5)) == hex2(path + 5);
}

static int kind_of(const char *ext) {
  for (int i = 0; i < 5; i++) {
    if (strcmp(ext, k_kind[i]) == 0) return i;
  }
  return -1;
}

/* ---- A bundle on the card ---- */

/* 1 and open, 0 when there is none (or it is not one), -1 when the card failed. */
static int __attribute__((noinline)) open_bundle(FIL *f, const char *path, BYTE mode, unsigned *files) {
  char full[CONSOLE_PATH_MAX];
  uint8_t h[HEADER];
  UINT got = 0;
  console_content_file_path(path, full);
  FRESULT r = f_open(f, full, mode);
  if (r != FR_OK) return r == FR_NO_FILE || r == FR_NO_PATH ? 0 : -1;
  r = f_read(f, h, sizeof h, &got);
  if (r != FR_OK || got != sizeof h || memcmp(h, "MDCB", 4) != 0 || le16(h + 4) != 1) {
    f_close(f);
    return r == FR_OK ? 0 : -1;
  }
  *files = le16(h + 6);
  return 1;
}

/* An entry of the directory that can be used. A set is read at a launch, when
 * the unpacker's memory is the launch image's: a packed one is not there. */
static bool usable(const uint8_t e[ENTRY]) {
  return e[17] == STORED || (e[17] == DEFLATED && strcmp(k_kind[e[16]], "SET") != 0);
}

/* A file's entry in its bundle, the bundle left open: its place in the
 * directory; closed, NOT_IN when it is not in it, FAILED when the card did. */
#define NOT_IN -1
#define FAILED -2
static int find(FIL *f, BYTE mode, const char *dir, uint32_t id, const char *ext, uint8_t e[ENTRY]) {
  int kind = kind_of(ext);
  char path[24];
  unsigned lo = 0, hi;
  UINT got = 0;
  if (kind < 0) return NOT_IN; /* a disk */
  snprintf(path, sizeof path, "%s/%02X/" NAME, dir, first_shard(dir, (unsigned)(id >> 24)));
  int r = open_bundle(f, path, mode, &hi);
  if (r <= 0) return r < 0 ? FAILED : NOT_IN;
  r = NOT_IN;
  while (lo < hi) { /* sorted by id, then kind */
    unsigned mid = (lo + hi) / 2;
    if (f_lseek(f, HEADER + (FSIZE_t)mid * ENTRY) != FR_OK || f_read(f, e, ENTRY, &got) != FR_OK) {
      r = FAILED;
      break;
    }
    if (got != ENTRY) break;
    uint32_t at = le32(e);
    if (at == id && e[16] == kind) {
      if (!usable(e)) break;
      return (int)mid;
    }
    if (at < id || (at == id && e[16] < kind)) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  f_close(f);
  return r;
}

typedef struct {
  FIL *f;
  uint32_t left; /* packed bytes still to read */
  const console_piece_t *piece;
  int n;
  uint32_t at;   /* unpacked so far */
  uint32_t pos;  /* where in the bundle it reads */
} unpack_t;

static unsigned unpack_in(void *ctx, uint8_t *buf, unsigned max) {
  unpack_t *u = ctx;
  UINT got = 0;
  max -= (unsigned)(u->pos % max); /* up to the end of a sector, then whole ones */
  if (max > u->left) max = (unsigned)u->left;
  if (max == 0 || f_read(u->f, buf, max, &got) != FR_OK) return 0;
  u->left -= got;
  u->pos += got;
  return got;
}

static bool unpack_out(void *ctx, const uint8_t *data, unsigned n) {
  unpack_t *u = ctx;
  uint32_t end = u->at + n;
  while (u->n > 0 && u->piece->at < end) {
    const console_piece_t *p = u->piece;
    uint32_t from = p->at > u->at ? p->at : u->at, to = p->at + p->len < end ? p->at + p->len : end;
    memcpy((uint8_t *)p->to + (from - p->at), data + (from - u->at), to - from);
    if (p->at + p->len > end) break;
    u->piece++;
    u->n--;
  }
  u->at = end;
  return u->n > 0;
}

bool console_bundle_read(const char *dir, uint32_t id, const char *ext,
                         const console_piece_t *piece, int n) {
  uint8_t e[ENTRY];
  FIL f;
  UINT got = 0;
  if (find(&f, FA_READ, dir, id, ext, e) < 0) return false;
  uint32_t at = le32(e + 4), size = le16(e + 10);
  bool ok = n > 0 && piece[n - 1].at + piece[n - 1].len <= size;
  if (e[17] == STORED) {
    for (int i = 0; ok && i < n; i++) {
      ok = f_lseek(&f, at + piece[i].at) == FR_OK &&
           f_read(&f, piece[i].to, piece[i].len, &got) == FR_OK && got == piece[i].len;
    }
  } else {
    unpack_t u = {.f = &f, .left = le16(e + 8), .piece = piece, .n = n, .pos = at};
    ok = ok && e[17] == DEFLATED && f_lseek(&f, at) == FR_OK &&
         console_inflate(s_inflate, unpack_in, unpack_out, &u, size) && u.n == 0;
  }
  f_close(&f);
  return ok;
}

bool console_bundle_has(const char *dir, uint32_t id, const char *ext) {
  uint8_t e[ENTRY];
  FIL f;
  if (find(&f, FA_READ, dir, id, ext, e) < 0) return false;
  f_close(&f);
  return true;
}

bool console_bundle_has_file(const char *path) {
  unsigned long id;
  char dir[5];
  if (strlen(path) != 20 || path[16] != '.' || path[7] != '/' ||
      sscanf(path + 8, "%8lX", &id) != 1) {
    return false;
  }
  snprintf(dir, sizeof dir, "%s", path);
  return console_bundle_has(dir, (uint32_t)id, path + 17);
}

/* The bundle a file would be in, deleted: true when there is none any more. */
static bool remove_of(const char *dir, uint32_t id) {
  char path[24], full[CONSOLE_PATH_MAX];
  snprintf(path, sizeof path, "%s/%02X/" NAME, dir, first_shard(dir, (unsigned)(id >> 24)));
  console_content_file_path(path, full);
  FRESULT r = f_unlink(full);
  return r == FR_OK || r == FR_NO_FILE || r == FR_NO_PATH;
}

int console_bundle_drop(const char *dir, uint32_t id, const char *ext, uint32_t crc) {
  uint8_t e[ENTRY];
  FIL f;
  UINT put = 0;
  int k = find(&f, FA_READ | FA_WRITE, dir, id, ext, e);
  if (k == NOT_IN) return 0;
  if (k == FAILED) return remove_of(dir, id) ? 1 : -1;
  int r = 0;
  if (le32(e + 12) != crc) {
    e[17] = DROPPED;
    r = f_lseek(&f, HEADER + (FSIZE_t)k * ENTRY + 17u) == FR_OK &&
                f_write(&f, e + 17, 1, &put) == FR_OK && put == 1
            ? 1
            : -1;
  }
  if (f_close(&f) != FR_OK) r = -1;
  return r < 0 && remove_of(dir, id) ? 1 : r;
}

bool console_bundle_list(const char *path, console_bundle_list_t *l) {
  return open_bundle(&l->f, path, FA_READ, &l->left) > 0;
}

bool console_bundle_next(console_bundle_list_t *l, uint32_t *id, const char **ext) {
  uint8_t e[ENTRY];
  UINT got = 0;
  while (l->left > 0 && f_read(&l->f, e, sizeof e, &got) == FR_OK && got == sizeof e) {
    l->left--;
    if (e[16] >= 5 || !usable(e)) continue;
    *id = le32(e);
    *ext = k_kind[e[16]];
    return true;
  }
  f_close(&l->f);
  return false;
}

unsigned console_bundle_files_in(const console_bundle_t *b) {
  console_bundle_list_t l;
  uint32_t id;
  const char *ext;
  unsigned n = 0;
  if (!console_bundle_list(b->path, &l)) return 0;
  while (console_bundle_next(&l, &id, &ext)) n++;
  return n;
}

/* The header's last word is 0 in a published bundle; on the card, its own
 * CRC-32 once it has arrived. */
#define ARRIVED_AS 12u

void console_bundle_arrived(const char *path, uint32_t crc) {
  FIL f;
  unsigned files;
  UINT put;
  uint8_t c[4] = {(uint8_t)crc, (uint8_t)(crc >> 8), (uint8_t)(crc >> 16), (uint8_t)(crc >> 24)};
  if (open_bundle(&f, path, FA_READ | FA_WRITE, &files) <= 0) return;
  if (f_lseek(&f, ARRIVED_AS) == FR_OK) f_write(&f, c, sizeof c, &put);
  f_close(&f);
}

bool console_bundle_whole(const console_bundle_t *b, unsigned files) {
  FIL f;
  unsigned n;
  UINT got = 0;
  uint8_t c[4];
  if (files != b->files || open_bundle(&f, b->path, FA_READ, &n) <= 0) return false;
  bool ok = f_lseek(&f, ARRIVED_AS) == FR_OK && f_read(&f, c, sizeof c, &got) == FR_OK &&
            got == sizeof c && le32(c) == b->crc;
  f_close(&f);
  return ok;
}

unsigned console_bundle_files_alone(const console_bundle_t *b, unsigned k) {
  char rel[8], path[CONSOLE_PATH_MAX];
  unsigned n = 0;
  snprintf(rel, sizeof rel, "%.4s/%02X", b->path, hex2(b->path + 5) + k);
  console_content_file_path(rel, path);
  DIR d;
  FILINFO fi;
  if (f_opendir(&d, path) != FR_OK) return n;
  while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
    if (strlen(fi.fname) == 12 && fi.fname[8] == '.' && kind_of(fi.fname + 9) >= 0) n++;
  }
  f_closedir(&d);
  return n;
}
