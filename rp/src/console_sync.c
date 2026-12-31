/**
 * File: console_sync.c
 * Description: md-console's cache kept in step with the host, and the one
 *              owner of the download (console_sync.h). The decisions are
 *              console_cache.c's; this does the card's and the network's
 *              part.
 */
#include "console_sync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aconfig.h"
#include "cart_shared.h"
#include "console_bundle.h"
#include "console_cache.h"
#include "console_content.h"
#include "console_count.h"
#include "console_net.h"
#include "console_sound.h"
#include "constants.h"
#include "debug.h"
#include "ff.h"

#define RETRY_MS 30000u        /* a failed update or file is tried again after this */
#define SAVE_EVERY_MS 300000u  /* RECENT.BIN at most this stale */
#define RECORD 128u            /* an index record (the layout's version 2) */
#define INDEX_HEADER 16u
#define SHARDS_A_PASS 4        /* the removal walk's pace */
#define KEEP_NEWEST 8          /* games, menus and sets last seen: never removed */
#define AHEAD_ROOM (8u << 20)  /* look-ahead stops this far above the margin */

typedef enum {
  SYNC_WAIT,    /* for the network, or for the retry time */
  SYNC_CATALOG, /* CATALOG.NEW on its way */
  SYNC_LETTERS, /* the changed letters' indexes, between the wants */
  SYNC_TUNES,   /* MUSIC/TUNES.NEW */
  SYNC_DONE,    /* up to date: the wants only */
  SYNC_OUTDATED, /* the host publishes a layout this firmware cannot read */
} sync_state_t;

/* What the download on its way is. */
typedef enum { GET_NONE, GET_CATALOG, GET_LETTER, GET_TUNES, GET_NEW, GET_BUNDLES, GET_WANT, GET_EXTRA } get_t;

static sync_state_t s_state = SYNC_WAIT;
static get_t s_get = GET_NONE;
static uint32_t s_retry_at;
static console_catalog_t s_fresh;
static uint32_t s_letters; /* still to fetch, bit per letter */
static bool s_tunes;
static int s_letter = -1;  /* the one on its way */
/* NEW.IDX, optional: asked for once the catalogue is current and the card's
 * is not its own, a few times at most (the host may have none). */
#define NEW_TRIES 3
static bool s_new_checked;
static bool s_updating; /* from a new catalogue until it is in place, retries included */
static int s_new_tries;
/* BUNDLES.IDX, optional like it; its first answer says whether the background
 * download waits for bundles or goes on file by file. */
static bool s_bundles_on = true;
static int s_bundles = -1; /* console_sync_bundles() */
static int s_bundles_tries;
static uint32_t s_bundles_at;
static int s_focus = 1;    /* the letter in view */

static console_want_t s_wants[CONSOLE_WANTS_MAX];
static int s_nwants;
static console_want_t s_want; /* the one on its way */
static bool s_dropped;        /* it was dropped: not a failure to remember */
/* The second file at once (console_net's slot 1): a wanted file only, while
 * the first slot fetches one. */
static bool s_get1;
static console_want_t s_want1;
static bool s_dropped1;

/* Files known to be on the card (so the card is not asked every frame),
 * and files that failed lately (so one never starves the rest). */
#define PRESENT_MAX 64
#define FAILED_MAX 16
static char s_present[PRESENT_MAX][CONSOLE_WANT_PATH];
static int s_present_next;
static struct { char path[CONSOLE_WANT_PATH]; uint32_t until; } s_failed[FAILED_MAX];
static int s_failed_next;

/* The recency table lives in the cartridge window's free arena
 * (cart_shared.h), RP-only memory: 3.6 KB the heap keeps. */
_Static_assert(sizeof(console_recency_t) <= CART_RECENCY_SIZE,
               "the recency table outgrew its place in the window");
#define s_recency                                                            \
  (*(console_recency_t *)((uint8_t *)__rom_in_ram_start__ + CART_RECENCY_OFFSET))
static bool s_recency_due;
static uint32_t s_saved_at;

static uint64_t s_free;    /* the card's free bytes, as counted */
static bool s_free_known;
static uint64_t s_margin;
static console_evict_t s_evict;
static bool s_card_full;   /* below the margin with nothing left to remove */
static uint32_t s_full_at;     /* since when, */
static uint16_t s_full_clock;  /* and what had been seen by then */
static uint16_t s_keep;        /* the removal walk's: this stamp or newer stays */
static bool s_no_card;     /* no card: nothing is fetched */
static int s_walk = -1;    /* the removal walk's next shard (0..767), -1 idle */

static void path_of(const char *name, char *path) {
  console_content_file_path(name, path);
}

/* ---- The recency file ---- */

/* RECENT.BIN through a small buffer on the stack, 32 entries a write. */
static void save_recency(uint32_t now) {
  uint8_t buf[8 * 32];
  char path[CONSOLE_PATH_MAX];
  path_of("RECENT.BIN", path);
  FIL f;
  UINT put = 0;
  if (f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK) {
    console_recency_save_header(&s_recency, buf);
    f_write(&f, buf, 8, &put);
    for (int i = 0; i < s_recency.count; i += 32) {
      int n = s_recency.count - i < 32 ? s_recency.count - i : 32;
      for (int k = 0; k < n; k++) console_recency_save_entry(&s_recency, i + k, buf + 8 * k);
      f_write(&f, buf, (UINT)(8 * n), &put);
    }
    f_close(&f);
  }
  s_recency.dirty = false;
  s_recency_due = false;
  s_saved_at = now;
}

void console_sync_seen(uint32_t id, bool save) {
  console_recency_touch(&s_recency, id);
  if (save) s_recency_due = true;
}

void console_sync_played(uint32_t id) {
  console_recency_pin(&s_recency, id);
  s_recency_due = true;
}

void console_sync_save_now(void) {
  if (!s_no_card) save_recency(time_us_32() / 1000u);
}

void console_sync_init(bool card) {
  uint8_t e[8];
  s_no_card = !card;
  if (s_no_card) {
    DPRINTF("sync: no card, nothing to fetch\n");
    return;
  }
  char path[CONSOLE_PATH_MAX];
  path_of("RECENT.BIN", path);
  FIL f;
  UINT got = 0;
  console_recency_init(&s_recency);
  if (f_open(&f, path, FA_READ) == FR_OK) {
    int n = -1;
    if (f_read(&f, e, 8, &got) == FR_OK && got == 8) n = console_recency_load_header(&s_recency, e);
    for (int i = 0; i < n && f_read(&f, e, 8, &got) == FR_OK && got == 8; i++) {
      console_recency_load_entry(&s_recency, i, e);
    }
    f_close(&f);
    if (n < 0) {
      DPRINTF("sync: RECENT.BIN unreadable\n");
    }
  }
  SettingsConfigEntry *m = settings_find_entry(aconfig_getContext(), ACONFIG_PARAM_CACHE_FREE);
  s_margin = (uint64_t)(m ? atoi(m->value) : 64) * 1024u * 1024u;
  m = settings_find_entry(aconfig_getContext(), ACONFIG_PARAM_BUNDLES);
  s_bundles_on = !m || strcmp(m->value, "false") != 0;
  DPRINTF("sync: %u games in RECENT.BIN, keep %lu MB free\n", (unsigned)s_recency.count,
          (unsigned long)(s_margin >> 20));
}

/* ---- What is on the card ---- */

static void mark_present(const char *path) {
  snprintf(s_present[s_present_next], CONSOLE_WANT_PATH, "%s", path);
  s_present_next = (s_present_next + 1) % PRESENT_MAX;
}

static void forget_present(const char *path) {
  for (int i = 0; i < PRESENT_MAX; i++) {
    if (strcmp(s_present[i], path) == 0) s_present[i][0] = '\0';
  }
}

/* The card asked for a file of that name. Its own frame (a FILINFO is 280
 * bytes): gone before a bundle is looked into. */
static bool __attribute__((noinline)) stands_alone(const char *rel) {
  char path[CONSOLE_PATH_MAX];
  FILINFO fi;
  path_of(rel, path);
  return f_stat(path, &fi) == FR_OK;
}

static bool on_card(const console_want_t *w) {
  for (int i = 0; i < PRESENT_MAX; i++) {
    if (strcmp(s_present[i], w->path) == 0) return true;
  }
  uint32_t t0 = time_us_32();
  bool here = stands_alone(w->path) || console_bundle_has_file(w->path);
  consoleNetTimes.checkUs += time_us_32() - t0;
  consoleNetTimes.checks++;
  if (!here) return false;
  mark_present(w->path);
  return true;
}

bool console_sync_have(const console_want_t *w, bool ask_card) {
  if (ask_card) return on_card(w);
  for (int i = 0; i < PRESENT_MAX; i++) {
    if (strcmp(s_present[i], w->path) == 0) return true;
  }
  return false;
}

static bool failed_lately(const console_want_t *w, uint32_t now) {
  for (int i = 0; i < FAILED_MAX; i++) {
    if (strcmp(s_failed[i].path, w->path) == 0 && (int32_t)(now - s_failed[i].until) < 0) {
      return true;
    }
  }
  return false;
}

static void mark_failed(const console_want_t *w, uint32_t now) {
  snprintf(s_failed[s_failed_next].path, CONSOLE_WANT_PATH, "%s", w->path);
  s_failed[s_failed_next].until = now + RETRY_MS;
  s_failed_next = (s_failed_next + 1) % FAILED_MAX;
}

/* A game's, a menu's or a disk set's file in the layout has its id in its
 * name ("GAME/99/99DF74D3.PIC"): 0 for any other (a tile page). */
static uint32_t hex_id(const char *name, char *ext);
static uint32_t path_id(const char *path) {
  const char *name = strrchr(path, '/');
  char ext[4];
  return name ? hex_id(name + 1, ext) : 0;
}

/* ---- Free space and removal ---- */

void console_sync_wrote(uint32_t bytes) {
  s_free = s_free > bytes ? s_free - bytes : 0;
}

static bool below_margin(void) { return s_free_known && s_free < s_margin; }

/* Look-ahead stops before the margin, so what it fetched is never what the
 * cache then removes to be fetched again. */
bool console_sync_low_space(void) { return s_free_known && s_free < s_margin + AHEAD_ROOM; }

bool console_sync_room_to_fill(void) { return s_free_known && s_free > 2u * s_margin; }

static void count_free(void) {
  DWORD clusters = 0;
  FATFS *fs = NULL;
  if (f_getfree("0:", &clusters, &fs) == FR_OK && fs) {
    s_free = (uint64_t)clusters * fs->csize * 512u;
    s_free_known = true;
    DPRINTF("sync: %lu MB free on the card\n", (unsigned long)(s_free >> 20));
  }
}

static uint32_t hex_id(const char *name, char *ext) {
  uint32_t v = 0;
  for (int i = 0; i < 8; i++) {
    char c = name[i];
    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (d < 0) return 0;
    v = v << 4 | (uint32_t)d;
  }
  if (name[8] != '.') return 0;
  snprintf(ext, 4, "%s", name + 9);
  return v;
}

static const char *const k_tops[3] = {"GAME", "MENU", "DISK"};

/* One shard folder's files offered to the batch; a played game's disks
 * (pinned) and what was seen last (on screen, or just arrived) never are. */
static void offer_shard(int n) {
  char path[CONSOLE_PATH_MAX], name[8];
  snprintf(name, sizeof name, "%s/%02X", k_tops[n / 256], (unsigned)(uint8_t)n);
  path_of(name, path);
  DIR d;
  FILINFO fi;
  if (f_opendir(&d, path) != FR_OK) return;
  while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
    char ext[4];
    uint32_t id = hex_id(fi.fname, ext);
    uint16_t stamp = console_recency_stamp(&s_recency, id);
    if (!id || stamp >= s_keep || console_recency_pinned(&s_recency, id)) continue;
    console_evict_offer(&s_evict, id, stamp, ext);
  }
  f_closedir(&d);
}

/* ---- The walk's mark: WALKED.BIN holds the serial of the catalogue whose
 * games' files (all but the disks) the background walk found on the card, so
 * a later boot skips the walk (a card's worth of checks, one a frame, for
 * minutes). A new catalogue has another serial; an eviction deletes it. ---- */


bool console_sync_walked(void) {
  char path[CONSOLE_PATH_MAX];
  uint32_t serial, mark = 0;
  UINT got = 0;
  FIL f;
  if (!console_catalog_serial(&serial)) return false;
  path_of("WALKED.BIN", path);
  if (f_open(&f, path, FA_READ) != FR_OK) return false;
  f_read(&f, &mark, sizeof mark, &got);
  f_close(&f);
  return got == sizeof mark && mark == serial;
}

void console_sync_mark_walked(void) {
  char path[CONSOLE_PATH_MAX];
  uint32_t serial;
  UINT put = 0;
  FIL f;
  /* Only with every list on the card and the catalogue current: a lap that
   * ran while a list was missing (its fetch failed) did not see its games. */
  if (s_state != SYNC_DONE || !console_catalog_serial(&serial)) return;
  path_of("WALKED.BIN", path);
  if (f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return;
  f_write(&f, &serial, sizeof serial, &put);
  f_close(&f);
  DPRINTF("sync: the card holds catalogue %lu whole\n", (unsigned long)serial);
}

/* Where the walk got to: WALK.BIN holds the catalogue's serial, the letter
 * and the game the walk reached, written at each new letter and tile page
 * (8 games), so a new start
 * (a power-on, the way back from a game) goes on from there instead of
 * checking the letters already on the card again from the first. */
bool console_sync_walk_letter(int *letter, int *game) {
  char path[CONSOLE_PATH_MAX];
  uint8_t b[7];
  uint32_t serial, mark;
  UINT got = 0;
  FIL f;
  if (!console_catalog_serial(&serial)) return false;
  path_of("WALK.BIN", path);
  if (f_open(&f, path, FA_READ) != FR_OK) return false;
  f_read(&f, b, sizeof b, &got);
  f_close(&f);
  memcpy(&mark, b, sizeof mark);
  if (got != sizeof b || mark != serial || b[4] >= CONSOLE_LETTERS_MAX) return false;
  *letter = b[4];
  *game = b[5] | b[6] << 8;
  return true;
}

void console_sync_save_walk(int letter, int game) {
  char path[CONSOLE_PATH_MAX];
  uint8_t b[7];
  uint32_t serial;
  UINT put = 0;
  FIL f;
  if (letter < 0 || letter >= CONSOLE_LETTERS_MAX || !console_catalog_serial(&serial)) return;
  memcpy(b, &serial, sizeof serial);
  b[4] = (uint8_t)letter;
  b[5] = (uint8_t)game;
  b[6] = (uint8_t)(game >> 8);
  path_of("WALK.BIN", path);
  if (f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return;
  f_write(&f, b, sizeof b, &put);
  f_close(&f);
}

static void forget_walked(void) {
  char path[CONSOLE_PATH_MAX];
  path_of("WALKED.BIN", path);
  f_unlink(path);
}

/* Below the margin, a few shard folders a pass; after the last, the oldest
 * batch goes. With nothing to remove the card is full: nothing the menu wants
 * is fetched, and the folders are walked again only once other games have
 * been seen, half a minute later at the earliest. */
static void removal_step(uint32_t now) {
  if (s_card_full && s_walk < 0 &&
      (s_recency.clock == s_full_clock || now - s_full_at < RETRY_MS)) {
    return;
  }
  if (s_walk < 0) {
    console_evict_init(&s_evict);
    s_keep = console_recency_newest(&s_recency, KEEP_NEWEST);
    s_walk = 0;
  }
  for (int i = 0; i < SHARDS_A_PASS && s_walk < 3 * 256; i++) offer_shard(s_walk++);
  if (s_walk < 3 * 256) return;
  s_walk = -1;
  /* The walk took seconds: what was opened or played meanwhile stays. */
  s_keep = console_recency_newest(&s_recency, KEEP_NEWEST);
  unsigned removed = 0, spared = 0;
  for (int i = 0; i < s_evict.count; i++) {
    if (console_recency_pinned(&s_recency, s_evict.id[i]) ||
        console_recency_stamp(&s_recency, s_evict.id[i]) >= s_keep) {
      spared++;
      continue;
    }
    const char *top = strcmp(s_evict.kind[i], "MNU") == 0 ? "MENU"
                      : (s_evict.kind[i][0] == 'D' || strcmp(s_evict.kind[i], "SET") == 0) ? "DISK"
                                                                                          : "GAME";
    char path[CONSOLE_PATH_MAX];
    console_item_path(top, s_evict.id[i], s_evict.kind[i], path);
    FILINFO fi;
    if (f_stat(path, &fi) == FR_OK && f_unlink(path) == FR_OK) {
      s_free += fi.fsize;
      removed++;
      if (!console_bundle_has(top, s_evict.id[i], s_evict.kind[i])) {
        console_count_gone(top, strrchr(path, '/') + 1);
      }
    }
  }
  memset(s_present, 0, sizeof s_present); /* some of them are gone */
  if (removed) forget_walked();
  DPRINTF("sync: removed %u old files, %lu MB free\n", removed,
          (unsigned long)(s_free >> 20));
  bool full = removed == 0 && spared == 0; /* nothing left to remove */
  if (full) {
    if (!s_card_full) {
      DPRINTF("sync: the card is full\n");
    }
    s_full_at = now;
    s_full_clock = s_recency.clock;
  }
  s_card_full = full;
}

/* ---- The catalogue's update ---- */

static void fail(uint32_t now, const char *what) {
  (void)what; /* the trace's only */
  DPRINTF("sync: %s failed, again in %u s\n", what, (unsigned)(RETRY_MS / 1000));
  s_state = SYNC_WAIT;
  s_retry_at = now + RETRY_MS;
}

/* A letter's index record by record, for the update's comparison. */
static bool open_index(FIL *f, const char *path, int *count) {
  uint8_t h[INDEX_HEADER];
  UINT got = 0;
  if (f_open(f, path, FA_READ) != FR_OK) return false;
  if (f_read(f, h, sizeof h, &got) != FR_OK || got != sizeof h ||
      memcmp(h, "MDCI", 4) != 0 || (h[8] | h[9] << 8) != RECORD) {
    f_close(f);
    return false;
  }
  *count = h[6] | h[7] << 8;
  return true;
}

static bool next_brief(FIL *f, console_brief_t *b) {
  uint8_t r[RECORD];
  UINT got = 0;
  if (f_read(f, r, sizeof r, &got) != FR_OK || got != sizeof r) return false;
  memcpy(&b->id, r, 4);
  memcpy(&b->menu, r + 92, 4);
  memcpy(&b->set, r + 100, 4);
  memcpy(b->crc, r + 104, sizeof b->crc);
  memcpy(&b->set_crc, r + 124, 4);
  return true;
}

/* The old index's records on the heap; false without the memory for them.
 * None (and true) when it cannot be read: every game is then new to it. */
static bool read_olds(const char *path, console_brief_t **out, int *n) {
  FIL f;
  int count = 0;
  *out = NULL;
  *n = 0;
  if (!open_index(&f, path, &count)) return true;
  *out = malloc((size_t)count * sizeof **out + 1);
  while (*out && *n < count && next_brief(&f, &(*out)[*n])) (*n)++;
  f_close(&f);
  return *out != NULL;
}

static bool s_drop_error; /* the card failed: an old file may still be there */

static int drop_file(const char *path) {
  FRESULT r = f_unlink(path);
  if (r == FR_DISK_ERR || r == FR_NOT_READY) s_drop_error = true;
  return r == FR_OK ? 1 : 0;
}

/* The same for the file in a bundle. */
static int drop_bundled(const char *dir, uint32_t id, const char *ext, uint32_t crc) {
  int r = console_bundle_drop(dir, id, ext, crc);
  if (r < 0) s_drop_error = true;
  return r > 0 ? 1 : 0;
}

static int drop_game_files(const console_brief_t *g, unsigned files) {
  static const char *const kind[CONSOLE_CRCS] = {"PIC", "PLY", "TIL", "TXT", "MNU"};
  char path[CONSOLE_PATH_MAX];
  int dropped = 0;
  for (int c = 0; c < CONSOLE_CRCS; c++) {
    if (!(files & 1u << c)) continue;
    bool menu = c == CONSOLE_CRC_MNU;
    const char *dir = menu ? "MENU" : "GAME";
    uint32_t id = menu ? g->menu : g->id;
    console_item_path(dir, id, kind[c], path);
    dropped += drop_file(path) + drop_bundled(dir, id, kind[c], g->crc[c]);
  }
  if (files & 1u << CONSOLE_DROP_SET) {
    console_item_path("DISK", g->set, "SET", path);
    dropped += drop_file(path) + drop_bundled("DISK", g->set, "SET", g->set_crc);
  }
  return dropped;
}

/* The files a letter's new index invalidates, deleted; nothing to do for a
 * letter's first index. False when they could not all be told or deleted (no
 * memory, a card error): the old index must then stay, or the old files would
 * pass for current ones. */
static bool __attribute__((noinline)) drop_changed(char letter, const char *old_path, const char *new_path) {
  FILINFO fi;
  FRESULT there = f_stat(old_path, &fi);
  if (there == FR_NO_FILE || there == FR_NO_PATH) return true;
  console_brief_t *olds, now;
  int no, nn = 0, dropped = 0;
  uint64_t pages = 0; /* the stale tile pages */
  FIL f;
  if (there != FR_OK || !read_olds(old_path, &olds, &no)) return false;
  if (!open_index(&f, new_path, &nn)) {
    free(olds);
    return false;
  }
  s_drop_error = false;
  int i = 0;
  for (; i < nn && next_brief(&f, &now); i++) {
    const console_brief_t *old = NULL;
    for (int k = 0; k < no && !old; k++) {
      if (olds[k].id == now.id) old = &olds[k];
    }
    dropped += drop_game_files(&now, console_cache_drops(old, &now));
    if (console_cache_tile_stale(olds, no, i, &now)) pages |= 1ull << (i / CONSOLE_TILES_A_PAGE % 64);
  }
  if (i < nn) s_drop_error = true; /* the new index not read whole */
  f_close(&f);
  free(olds);
  for (int p = 0; p * (int)CONSOLE_TILES_A_PAGE < nn; p++) {
    char path[CONSOLE_PATH_MAX];
    if (!(pages & 1ull << (p % 64))) continue;
    console_tile_page_path(letter, (unsigned)p, path);
    dropped += drop_file(path);
  }
  if (dropped) {
    memset(s_present, 0, sizeof s_present);
    DPRINTF("sync: %d changed files dropped\n", dropped);
  }
  return !s_drop_error;
}

/* The same for the tunes: one whose checksum changed under its number. Its own
 * frame, as read_fresh()'s: gone before commit() goes deep into FatFs. */
static void __attribute__((noinline)) drop_changed_tunes(const char *fresh) {
  uint8_t e[80];
  FIL f;
  UINT got = 0;
  int count = console_tunes_count();
  if (count <= 0 || f_open(&f, fresh, FA_READ) != FR_OK) return;
  f_lseek(&f, INDEX_HEADER);
  int dropped = 0;
  while (f_read(&f, e, sizeof e, &got) == FR_OK && got == sizeof e) {
    uint32_t crc;
    memcpy(&crc, e + 8, 4);
    console_tune_entry_t old;
    bool same = false;
    for (int k = 0; k < count && !same; k++) {
      if (!console_tunes_entry((unsigned)k, &old)) break;
      if (old.number == e[0]) {
        same = old.crc == crc;
        break;
      }
    }
    if (!same && console_tune_drop(e[0])) dropped++;
  }
  f_close(&f);
  if (dropped) {
    memset(s_present, 0, sizeof s_present);
    DPRINTF("sync: %d changed tunes dropped\n", dropped);
  }
}

static char letter_char(int i) { return i == 0 ? '0' : (char)('A' + i - 1); }

static bool fetch_letter(int i) {
  char host[32], dest[CONSOLE_PATH_MAX];
  snprintf(host, sizeof host, "console/INDEX/%c.IDX", letter_char(i));
  console_index_path(letter_char(i), dest);
  memcpy(dest + strlen(dest) - 3, "NEW", 3); /* INDEX/<L>.NEW */
  if (!console_net_fetch(host, dest, s_fresh.letter[i].size, s_fresh.letter[i].crc)) return false;
  s_letter = i;
  s_get = GET_LETTER;
  return true;
}

/* The nearest letter still to fetch, the one in view first. */
static int nearest_letter(void) {
  for (int d = 0; d < CONSOLE_LETTERS_MAX; d++) {
    if (s_focus + d < CONSOLE_LETTERS_MAX && (s_letters & 1u << (s_focus + d))) return s_focus + d;
    if (s_focus - d >= 0 && (s_letters & 1u << (s_focus - d))) return s_focus - d;
  }
  return -1;
}

/* `fresh` in the place of `path`; false when the card did not let it (an open
 * file, a card error): nothing may then pass for updated. */
static bool replace_file(const char *fresh, const char *path) {
  FRESULT r = f_unlink(path);
  if (r != FR_OK && r != FR_NO_FILE && r != FR_NO_PATH) return false;
  return f_rename(fresh, path) == FR_OK;
}

/* The letter just fetched: changed game files dropped, its index replaced. */
static int __attribute__((noinline)) finish_letter(uint32_t now) {
  int i = s_letter;
  char path[CONSOLE_PATH_MAX], fresh[CONSOLE_PATH_MAX];
  console_index_path(letter_char(i), path);
  snprintf(fresh, sizeof fresh, "%s", path);
  memcpy(fresh + strlen(fresh) - 3, "NEW", 3);
  if (!drop_changed(letter_char(i), path, fresh)) {
    f_unlink(fresh);
    s_letter = -1;
    fail(now, "a list's comparison");
    return -1;
  }
  if (!replace_file(fresh, path)) {
    f_unlink(fresh);
    s_letter = -1;
    fail(now, "a list's replacement");
    return -1;
  }
  DPRINTF("sync: the list of %c updated, %u games\n", letter_char(i),
          (unsigned)s_fresh.letter[i].games);
  s_letters &= ~(1u << i);
  s_letter = -1;
  return i;
}

/* The catalogue just fetched, into s_fresh; false once it has been dealt
 * with (another layout, or not a catalogue). Its own frame, not inlined:
 * the file's buffer is gone before the old catalogue is read, deep into
 * FatFs on core 0's 4 KB stack. */
static bool __attribute__((noinline)) read_fresh(uint32_t now) {
  char path[CONSOLE_PATH_MAX];
  uint8_t data[384];
  path_of("CATALOG.NEW", path);
  FIL f;
  UINT got = 0;
  bool ok = f_open(&f, path, FA_READ) == FR_OK;
  if (ok) {
    f_read(&f, data, sizeof data, &got);
    f_close(&f);
  }
  unsigned version = ok ? console_catalog_version(data, got) : 0;
  if (version && version != CONSOLE_LAYOUT_VERSION) {
    f_unlink(path); /* the card keeps what it has, readable */
    DPRINTF("sync: the host publishes layout %u, this firmware reads %u\n", version,
            (unsigned)CONSOLE_LAYOUT_VERSION);
    s_state = SYNC_OUTDATED;
    return false;
  }
  if (!ok || !console_catalog_parse(data, got, &s_fresh)) {
    f_unlink(path);
    fail(now, "the catalogue (not one)");
    return false;
  }
  return true;
}

/* The catalogue just fetched: what to fetch, or nothing. */
static void read_catalogue(uint32_t now) {
  if (!read_fresh(now)) return;
  char path[CONSOLE_PATH_MAX];
  path_of("CATALOG.NEW", path);
  console_catalog_t card;
  bool have = console_catalog_read(&card);
  bool current = have && card.serial == s_fresh.serial;
  s_letters = current ? 0 : console_cache_letters(have ? &card : NULL, &s_fresh, &s_tunes);
  if (current) s_tunes = false;
  for (int i = 0; i < CONSOLE_LETTERS_MAX; i++) { /* and every one missing */
    if (s_fresh.letter[i].games && console_index_count(letter_char(i)) < 0) s_letters |= 1u << i;
  }
  if (current && !s_letters) {
    f_unlink(path);
    DPRINTF("sync: the catalogue is current (serial %lu)\n", (unsigned long)card.serial);
    s_state = SYNC_DONE;
    return;
  }
  DPRINTF("sync: catalogue serial %lu, %d lists to fetch%s\n", (unsigned long)s_fresh.serial,
          __builtin_popcount(s_letters), s_tunes ? ", and the tunes" : "");
  s_state = SYNC_LETTERS;
  s_updating = true;
}

/* The update's last step: the tunes' list in place, then the catalogue. */
static void commit(uint32_t now) {
  char path[CONSOLE_PATH_MAX], fresh[CONSOLE_PATH_MAX];
  FILINFO fi;
  path_of("MUSIC/TUNES.NEW", fresh);
  if (s_tunes) {
    if (f_stat(fresh, &fi) != FR_OK) {
      fail(now, "the tunes' list");
      return;
    }
    drop_changed_tunes(fresh);
    path_of("MUSIC/TUNES.IDX", path);
    if (!replace_file(fresh, path)) {
      fail(now, "the tunes' list");
      return;
    }
    console_sound_tunes_changed(); /* the wanted tune's size and CRC again */
  }
  path_of("CATALOG.BIN", path);
  path_of("CATALOG.NEW", fresh);
  if (!replace_file(fresh, path)) {
    fail(now, "the catalogue's replacement");
    return;
  }
  DPRINTF("sync: the catalogue is up to date (serial %lu)\n", (unsigned long)s_fresh.serial);
  s_state = SYNC_DONE;
  s_updating = false;
}

/* ---- The download's owner ---- */

/* A wanted file's path on the host: the card's, but for a bundle. */
static void host_path(const console_want_t *w, char host[48]) {
  char bundle[32];
  if (console_bundle_is(w->path)) console_bundle_host_path(w->path, w->crc, bundle);
  snprintf(host, 48, "console/%s", console_bundle_is(w->path) ? bundle : w->path);
}

static bool fetch_want(const console_want_t *w) {
  char host[48], dest[CONSOLE_PATH_MAX];
  host_path(w, host);
  path_of(w->path, dest);
  if (!console_net_fetch(host, dest, w->size, w->crc)) return false;
  s_want = *w;
  s_get = GET_WANT;
  s_dropped = false;
  return true;
}

/* The most wanted file the menu asked for this frame, not on the card and
 * not failed lately. */
static bool on_its_way(const console_want_t *w, int slot) {
  if (slot == 0) return s_get == GET_WANT && strcmp(s_want.path, w->path) == 0;
  return s_get1 && strcmp(s_want1.path, w->path) == 0;
}

static bool serve_wants(uint32_t now) {
  if (s_card_full) return false; /* no room, and nothing to remove for it */
  for (int i = 0; i < s_nwants; i++) {
    if (on_its_way(&s_wants[i], 1) || console_sync_have(&s_wants[i], !s_wants[i].absent) ||
        failed_lately(&s_wants[i], now)) {
      continue;
    }
    return fetch_want(&s_wants[i]);
  }
  return false;
}

/* The second slot's file: the most wanted one not on its way in the first. */
static void serve_second(uint32_t now) {
  if (s_card_full) return;
  for (int i = 0; i < s_nwants; i++) {
    const console_want_t *w = &s_wants[i];
    if (on_its_way(w, 0) || console_sync_have(w, !w->absent) || failed_lately(w, now)) continue;
    char host[48], dest[CONSOLE_PATH_MAX];
    host_path(w, host);
    path_of(w->path, dest);
    if (console_net_fetch_on(1, host, dest, w->size, w->crc)) {
      s_want1 = *w;
      s_get1 = true;
      s_dropped1 = false;
    }
    return;
  }
}

/* The second slot's file ended: as finished() does for a wanted file. */
static bool finished_second(uint32_t now, console_fetch_t r, console_arrival_t *out) {
  s_get1 = false;
  if (r == CONSOLE_FETCH_DONE) {
    mark_present(s_want1.path);
    uint32_t id = path_id(s_want1.path);
    if (id) console_recency_touch(&s_recency, id);
    out->letter = -1;
    snprintf(out->path, sizeof out->path, "%s", s_want1.path);
    return true;
  }
  if (!s_dropped1) mark_failed(&s_want1, now);
  s_dropped1 = false;
  return false;
}

/* The download that just ended. */
static bool finished(uint32_t now, console_fetch_t r, console_arrival_t *out) {
  get_t got = s_get;
  s_get = GET_NONE;
  if (got == GET_EXTRA) return false;
  if (got == GET_WANT) {
    if (r == CONSOLE_FETCH_DONE) {
      mark_present(s_want.path);
      uint32_t id = path_id(s_want.path);
      if (id) console_recency_touch(&s_recency, id); /* new: not the first to go */
      out->letter = -1;
      snprintf(out->path, sizeof out->path, "%s", s_want.path);
      return true;
    }
    if (!s_dropped) mark_failed(&s_want, now); /* a drop is wanted again at once */
    s_dropped = false;
    return false;
  }
  if (got == GET_NEW) {
    bool valid = r == CONSOLE_FETCH_DONE && console_new_valid();
    if (valid || s_new_tries == 0) {
      s_new_tries = 0;
      DPRINTF("sync: the newest homebrew's list %s\n", valid ? "updated" : "is not there");
      out->letter = -1;
      snprintf(out->path, sizeof out->path, "NEW.IDX");
      return true;
    }
    s_retry_at = now + RETRY_MS;
    return false;
  }
  if (got == GET_BUNDLES) {
    s_bundles = r == CONSOLE_FETCH_DONE && console_bundles_valid();
    if (s_bundles) s_bundles_tries = 0;
    s_bundles_at = now + RETRY_MS;
    DPRINTF("sync: %s\n", s_bundles ? "the bundles' list updated" : "no bundles, single files");
    return false;
  }
  if (r == CONSOLE_FETCH_FAILED) {
    fail(now, got == GET_CATALOG ? "the catalogue" : got == GET_TUNES ? "the tunes' list" : "a list");
    s_letter = -1;
    return false;
  }
  if (got == GET_CATALOG) {
    read_catalogue(now);
  } else if (got == GET_LETTER) {
    int li = finish_letter(now);
    if (li >= 0) {
      out->letter = li;
      out->path[0] = '\0';
      return true;
    }
  } else if (got == GET_TUNES) {
    commit(now);
  }
  return false;
}

/* The slot is free: the next download, the most wanted first. */
static void next_download(uint32_t now) {
  if (console_net_state() != CONSOLE_NET_UP) return;
  if (s_state == SYNC_WAIT) {
    if ((int32_t)(now - s_retry_at) < 0) return;
    if (!s_free_known) count_free();
    char dest[CONSOLE_PATH_MAX];
    path_of("CATALOG.NEW", dest);
    if (console_net_fetch("console/CATALOG.BIN", dest, 0, 0)) {
      s_get = GET_CATALOG;
      s_state = SYNC_CATALOG;
    }
    return;
  }
  if (s_state == SYNC_CATALOG) return; /* its result is on its way */
  if (s_state == SYNC_LETTERS && (s_letters & 1u << s_focus)) {
    fetch_letter(s_focus); /* the letter in view before anything */
    return;
  }
  if (s_new_tries > 0 && s_state == SYNC_DONE && (int32_t)(now - s_retry_at) >= 0) {
    char dest[CONSOLE_PATH_MAX];
    path_of("NEW.IDX", dest);
    if (console_net_fetch("console/NEW.IDX", dest, 0, 0)) {
      s_new_tries--;
      s_get = GET_NEW;
      return;
    }
  }
  if (s_bundles_on && s_bundles_tries > 0 && s_state == SYNC_DONE &&
      (int32_t)(now - s_bundles_at) >= 0) {
    char dest[CONSOLE_PATH_MAX];
    path_of("BUNDLES.IDX", dest);
    if (console_net_fetch("console/BUNDLES.IDX", dest, 0, 0)) {
      s_bundles_tries--;
      s_get = GET_BUNDLES;
      return;
    }
  }
  if (serve_wants(now)) return;
  if (s_state == SYNC_LETTERS) {
    int li = nearest_letter();
    if (li >= 0) {
      fetch_letter(li);
      return;
    }
    s_state = SYNC_TUNES;
    char dest[CONSOLE_PATH_MAX];
    path_of("MUSIC/TUNES.NEW", dest);
    if (s_tunes && console_net_fetch("console/MUSIC/TUNES.IDX", dest, s_fresh.tunes.size,
                                     s_fresh.tunes.crc)) {
      s_get = GET_TUNES;
      return;
    }
    commit(now);
  }
}

/* A wanted file whole and checked in its temporary file: the next download's
 * request goes out first, then the file is renamed into place while the
 * server answers, then its arrival is reported as before. A list is renamed
 * first: its arrival reads it at once. */
static bool finish_ready(uint32_t now, console_arrival_t *out) {
  if (s_get != GET_WANT) return finished(now, console_net_complete(), out);
  get_t got = s_get;
  console_want_t was = s_want;
  bool dropped = s_dropped;
  mark_present(was.path); /* not chosen again while it is renamed */
  s_get = GET_NONE;
  next_download(now);
  get_t next_get = s_get;
  console_want_t next_want = s_want;
  bool next_dropped = s_dropped;
  s_get = got;
  s_want = was;
  s_dropped = dropped;
  console_fetch_t r = console_net_complete();
  if (r != CONSOLE_FETCH_DONE) forget_present(was.path);
  bool arrived = finished(now, r, out);
  s_get = next_get;
  s_want = next_want;
  s_dropped = next_dropped;
  return arrived;
}

bool console_sync_poll(uint32_t now, console_arrival_t *out) {
  bool arrived = false;
  if (s_no_card) return false;
  if (s_get != GET_NONE) {
    console_fetch_t r = console_net_fetch_result();
    if (r == CONSOLE_FETCH_READY) {
      arrived = finish_ready(now, out);
    } else if (r != CONSOLE_FETCH_BUSY && r != CONSOLE_FETCH_IDLE) {
      arrived = finished(now, r, out);
    }
  }
  if (s_state == SYNC_DONE && !s_new_checked) {
    s_new_checked = true;
    s_new_tries = console_new_valid() ? 0 : NEW_TRIES;
    s_retry_at = now;
    s_bundles = console_bundles_valid() ? 1 : -1;
    s_bundles_tries = s_bundles > 0 ? 0 : NEW_TRIES;
    s_bundles_at = now;
  }
  if (s_get == GET_NONE) next_download(now);
  /* The second slot: its file reported when this poll has not reported one
   * already (one arrival a poll); a new one while the first fetches. */
  if (s_get1 && !arrived) {
    console_fetch_t r1 = console_net_fetch_result_on(1);
    if (r1 == CONSOLE_FETCH_READY) r1 = console_net_complete_on(1);
    if (r1 == CONSOLE_FETCH_DONE || r1 == CONSOLE_FETCH_FAILED) {
      arrived = finished_second(now, r1, out);
    }
  }
  if (!s_get1 && s_get == GET_WANT && console_net_state() == CONSOLE_NET_UP) serve_second(now);
  if (below_margin()) removal_step(now);
  if (s_recency_due || (s_recency.dirty && now - s_saved_at >= SAVE_EVERY_MS)) {
    save_recency(now);
  }
  return arrived;
}

void console_sync_focus(int letter) {
  if (letter >= 0 && letter < CONSOLE_LETTERS_MAX) s_focus = letter;
}

void console_sync_wants(const console_want_t *wants, int n) {
  s_nwants = n < CONSOLE_WANTS_MAX ? n : CONSOLE_WANTS_MAX;
  memcpy(s_wants, wants, (size_t)s_nwants * sizeof *wants);
}

bool console_sync_bundles_on(void) { return s_bundles_on; }

void console_sync_set_bundles(bool on) {
  s_bundles_on = on;
  DPRINTF("sync: downloads in %s\n", on ? "bundles" : "single files");
  settings_put_bool(aconfig_getContext(), ACONFIG_PARAM_BUNDLES, on);
  settings_save(aconfig_getContext(), true);
}

int console_sync_bundles(void) { return s_bundles_on ? s_bundles : 0; }

bool console_sync_remove_bundle(const char *path) {
  char full[CONSOLE_PATH_MAX];
  path_of(path, full);
  FRESULT r = f_unlink(full);
  if (r == FR_OK) memset(s_present, 0, sizeof s_present);
  return r == FR_OK || r == FR_NO_FILE || r == FR_NO_PATH;
}

/* A bundle is dropped by its own name only, not with the disks of a preview
 * left ("DISK/"). */
static bool to_drop(const console_want_t *w, const char *prefix) {
  return console_bundle_is(w->path) ? strcmp(w->path, prefix) == 0
                                    : strncmp(w->path, prefix, strlen(prefix)) == 0;
}

void console_sync_drop(const char *prefix) {
  /* Asked once a download: it stops when its answer begins. */
  if (s_get == GET_WANT && !s_dropped && to_drop(&s_want, prefix)) {
    DPRINTF("sync: dropping %s\n", s_want.path);
    s_dropped = true;
    console_net_cancel();
  }
  if (s_get1 && !s_dropped1 && to_drop(&s_want1, prefix)) {
    DPRINTF("sync: dropping %s\n", s_want1.path);
    s_dropped1 = true;
    console_net_cancel_on(1);
  }
}

const char *console_sync_fetching(void) { return console_sync_fetching_on(0); }

const char *console_sync_fetching_on(int slot) {
  if (slot == 0) return s_get == GET_WANT ? s_want.path : "";
  return s_get1 ? s_want1.path : "";
}

bool console_sync_card_full(void) { return s_card_full; }

bool console_sync_failed(const char *path, uint32_t now) {
  console_want_t w;
  snprintf(w.path, sizeof w.path, "%s", path);
  return failed_lately(&w, now);
}

bool console_sync_current(void) { return s_state == SYNC_DONE; }

int console_sync_lists_left(void) {
  if (s_state != SYNC_LETTERS && s_state != SYNC_TUNES && s_state != SYNC_DONE) return -1;
  return __builtin_popcount(s_letters);
}

bool console_sync_free_mb(uint32_t *mb) {
  if (!s_free_known && !s_no_card) count_free(); /* no download has asked yet */
  *mb = (uint32_t)(s_free >> 20);
  return s_free_known;
}

bool console_sync_new_pending(void) {
  return s_updating ||
         (s_state == SYNC_DONE && (!s_new_checked || s_new_tries > 0 || s_get == GET_NEW));
}

bool console_sync_lists_changing(void) {
  return s_state == SYNC_LETTERS || s_state == SYNC_TUNES;
}

bool console_sync_outdated(void) { return s_state == SYNC_OUTDATED; }

bool console_sync_busy(void) {
  return s_state != SYNC_DONE && s_state != SYNC_WAIT && s_state != SYNC_OUTDATED;
}

const char *console_sync_status(void) {
  if (s_no_card) return "No SD card: insert one and restart";
  if (s_card_full) return "The card is full: free some space";
  return s_state == SYNC_OUTDATED ? "Update the firmware for new games" : NULL;
}

bool console_sync_extra(const char *host_path, const char *dest) {
  /* Called after console_sync_poll(): a free slot means no want was missing. */
  if (s_get != GET_NONE || console_sync_busy() || console_net_state() != CONSOLE_NET_UP) {
    return false;
  }
  if (!console_net_fetch(host_path, dest, 0, 0)) return false;
  s_get = GET_EXTRA;
  return true;
}
