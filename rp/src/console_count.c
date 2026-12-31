/**
 * File: console_count.c
 * Description: How much of the catalogue is on the card (console_count.h).
 */
#include "console_count.h"

#include <stdio.h>
#include <string.h>

#include "console_bundle.h"
#include "console_content.h"
#include "ff.h"

#define HEADER 16u
#define RECORD 128u
#define CHUNK 32 /* records a step */
#define PIC_BYTES 32048u /* docs/content-layout.md */
#define TXT_BYTES 358u
#define SET_BYTES 48u /* a set of two disks: they are 16 + 32 a disk */
#define PAGES_A_LETTER 64
#define LAP_MS 20000u /* the games counted again at most this often */

/* A word of the table: 28 bits of an id and what is known of it. A game: which
 * of its own files are here. A crackers' menu or a disk set: which of the two
 * it is, here, listed by a game. (Two ids in 28 bits alike count as one.) */
#define ID_OF(id) ((id) << 4)
#define ID_MASK 0xFFFFFFF0u
#define PIC_HERE 1u
#define PLY_HERE 2u
#define TXT_HERE 4u
#define IS_SET 1u
#define SHARED_HERE 2u
#define LISTED 4u

typedef enum {
  COUNT_OFF,
  COUNT_TILES,  /* TILE/<L>'s pages */
  COUNT_SHARED, /* MENU/<xx>, then DISK/<xx> */
  COUNT_LISTS,  /* every record: the games' ids, what they need */
  COUNT_GAMES,  /* GAME/<xx> */
  COUNT_LAP,    /* every record again: the games that are whole */
  COUNT_READY,
  COUNT_TOO_BIG,
} count_state_t;

static count_state_t s_state;
static uint8_t *s_chunk;                  /* CHUNK records */
static uint8_t (*s_pages)[PAGES_A_LETTER / 8]; /* a bit a tile page here */
static uint32_t *s_table; /* the games from the start, the shared from the end */
static uint32_t s_size, s_games, s_shared;
static uint16_t s_first[CONSOLE_LETTERS_MAX + 1]; /* each letter's first game */
static int s_n;           /* the state's next folder, or letter */
static int s_k;           /* its next record */
static int s_page;        /* the last tile page added, of the letter's */
static uint32_t s_whole, s_here; /* a lap's games and bytes so far */
static bool s_changed;    /* a file came or went since the lap began */
static bool s_gone;       /* one went: the bytes may go down */
static bool s_figures;
static uint32_t s_lap_at;
static console_count_t s_count, s_tunes;
static int s_tune = -1;   /* the next one looked for; -1: all were */
static bool s_tunes_known;

static uint32_t le32(const uint8_t *p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static char letter_of(int i) { return i == 0 ? '0' : (char)('A' + i - 1); }

/* ---- The table ---- */

static uint32_t *shared_find(uint32_t id, uint32_t kind) {
  for (uint32_t i = 1; i <= s_shared; i++) {
    uint32_t *e = &s_table[s_size - i];
    if ((*e & (ID_MASK | IS_SET)) == (ID_OF(id) | kind)) return e;
  }
  return NULL;
}

/* Found or added; NULL when there is no more room. */
static uint32_t *shared_get(uint32_t id, uint32_t kind) {
  uint32_t *e = shared_find(id, kind);
  if (e) return e;
  if (s_games + s_shared >= s_size) return NULL;
  e = &s_table[s_size - ++s_shared];
  *e = ID_OF(id) | kind;
  return e;
}

/* A game's file here; true when it was not known to be. */
static bool game_file(uint32_t id, uint32_t bit) {
  bool fresh = false;
  for (uint32_t i = 0; i < s_games; i++) {
    if ((s_table[i] & ID_MASK) != ID_OF(id) || (s_table[i] & bit)) continue;
    s_table[i] |= bit;
    fresh = true;
  }
  return fresh;
}

/* ---- A file's name ---- */

/* "99DF74D3.PIC": the id, and the extension after it. */
static bool item_name(const char *name, uint32_t *id) {
  uint32_t v = 0;
  for (int i = 0; i < 8; i++) {
    char c = name[i];
    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (d < 0) return false;
    v = v << 4 | (uint32_t)d;
  }
  *id = v;
  return name[8] == '.';
}

/* A file of `top` deleted, by its name: its size when it was counted. */
static uint32_t item_gone(const char *top, const char *name) {
  uint32_t id, bytes = 0;
  if (!item_name(name, &id)) return 0;
  const char *ext = name + 9;
  if (top[0] == 'G') {
    uint32_t bit = strcmp(ext, "PIC") == 0   ? PIC_HERE
                   : strcmp(ext, "PLY") == 0 ? PLY_HERE
                   : strcmp(ext, "TXT") == 0 ? TXT_HERE
                                             : 0;
    for (uint32_t i = 0; i < s_games; i++) {
      if ((s_table[i] & ID_MASK) != ID_OF(id) || !(s_table[i] & bit)) continue;
      s_table[i] &= ~bit;
      bytes = bit == TXT_HERE ? TXT_BYTES : PIC_BYTES;
    }
    return bytes;
  }
  bool set = top[0] == 'D';
  if (strcmp(ext, set ? "SET" : "MNU") != 0) return 0;
  uint32_t *e = shared_find(id, set ? IS_SET : 0);
  if (!e || !(*e & SHARED_HERE)) return 0;
  *e &= ~SHARED_HERE;
  return !(*e & LISTED) ? 0 : set ? SET_BYTES : PIC_BYTES;
}

/* A file of `top` ("GAME", "MENU", "DISK") here: its size when it was not
 * known to be and is one of those counted, 0 otherwise. */
static uint32_t file_here(const char *top, uint32_t id, const char *ext) {
  if (top[0] == 'G') {
    uint32_t bit = strcmp(ext, "PIC") == 0   ? PIC_HERE
                   : strcmp(ext, "PLY") == 0 ? PLY_HERE
                   : strcmp(ext, "TXT") == 0 ? TXT_HERE
                                             : 0;
    if (!bit || !game_file(id, bit)) return 0;
    return bit == TXT_HERE ? TXT_BYTES : PIC_BYTES;
  }
  bool set = top[0] == 'D';
  if (strcmp(ext, set ? "SET" : "MNU") != 0) return 0; /* a disk */
  uint32_t *e = shared_get(id, set ? IS_SET : 0);
  if (!e) {
    s_state = COUNT_TOO_BIG;
    return 0;
  }
  if (*e & SHARED_HERE) return 0;
  *e |= SHARED_HERE;
  return !(*e & LISTED) ? 0 : set ? SET_BYTES : PIC_BYTES;
}

/* The same by its path ("GAME/99/99DF74D3.PIC"); a bundle's files, each. */
static uint32_t item_here(const char *path) {
  uint32_t id, bytes = 0;
  if (console_bundle_is(path)) {
    console_bundle_list_t l;
    const char *ext;
    if (!console_bundle_list(path, &l)) return 0;
    while (console_bundle_next(&l, &id, &ext)) bytes += file_here(path, id, ext);
    return bytes;
  }
  return item_name(path + 8, &id) ? file_here(path, id, path + 17) : 0;
}

static void page_here(int li, const char *name) {
  if (name[0] < '0' || name[0] > '9' || name[1] < '0' || name[1] > '9' ||
      strcmp(name + 2, ".TIL") != 0) {
    return;
  }
  int page = (name[0] - '0') * 10 + name[1] - '0';
  if (page < PAGES_A_LETTER) s_pages[li][page / 8] |= (uint8_t)(1u << (page % 8));
}

/* A folder's files, all of them here. `li` >= 0: a letter's tile pages. */
static void list_folder(const char *folder, int li) {
  char path[CONSOLE_PATH_MAX];
  DIR d;
  FILINFO fi;
  console_content_file_path(folder, path);
  if (f_opendir(&d, path) != FR_OK) return; /* nothing arrived in it yet */
  while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
    if (li >= 0) {
      page_here(li, fi.fname);
    } else {
      char item[24];
      snprintf(item, sizeof item, "%.7s/%.12s", folder, fi.fname);
      item_here(item);
    }
  }
  f_closedir(&d);
}

/* ---- The lists' records ---- */

/* A menu or a set a game needs: true when it is here. */
static bool shared_needed(uint32_t id, uint32_t kind, bool first) {
  uint32_t *e = shared_get(id, kind);
  if (!e) {
    s_state = COUNT_TOO_BIG;
    return false;
  }
  uint32_t size = kind == IS_SET ? SET_BYTES : PIC_BYTES;
  if (first && !(*e & LISTED)) {
    *e |= LISTED;
    s_count.bytes += size;
  }
  return *e & SHARED_HERE;
}

/* One record: the game's place in the table and what it needs the first
 * time; whether it is whole, every time. */
static void one_record(const uint8_t *r, int k, int count, bool first) {
  uint32_t g = s_first[s_n] + (uint32_t)k, flags = r[91], need = 0;
  if ((flags & CONSOLE_HAS_TITLE) && le32(r + 104)) need |= PIC_HERE;
  if ((flags & CONSOLE_HAS_PLAY) && le32(r + 108)) need |= PLY_HERE;
  if ((flags & (CONSOLE_HAS_TEXT | CONSOLE_HAS_STEPS)) && le32(r + 116)) need |= TXT_HERE;
  if (first) {
    if (s_games + s_shared >= s_size) {
      s_state = COUNT_TOO_BIG;
      return;
    }
    s_table[s_games++] = ID_OF(le32(r));
  }
  if (g >= s_games) return; /* a list longer than it was */
  uint32_t here = s_table[g] & need;
  uint32_t own = (need & PIC_HERE ? PIC_BYTES : 0) + (need & PLY_HERE ? PIC_BYTES : 0) +
                 (need & TXT_HERE ? TXT_BYTES : 0);
  uint32_t own_here = (here & PIC_HERE ? PIC_BYTES : 0) + (here & PLY_HERE ? PIC_BYTES : 0) +
                      (here & TXT_HERE ? TXT_BYTES : 0);
  bool whole = here == need;
  if ((flags & CONSOLE_HAS_MENU) && le32(r + 120)) {
    whole &= shared_needed(le32(r + 92), 0, first);
  }
  if (le32(r + 124)) whole &= shared_needed(le32(r + 100), IS_SET, first);
  int page = k / (int)CONSOLE_TILES_A_PAGE;
  if (le32(r + 112) && page < PAGES_A_LETTER) {
    bool page_is_here = s_pages[s_n][page / 8] >> (page % 8) & 1u;
    whole &= page_is_here;
    if (page != s_page) { /* once, with the first of its games that has a tile */
      s_page = page;
      int left = count - page * (int)CONSOLE_TILES_A_PAGE;
      int entries = left < (int)CONSOLE_TILES_A_PAGE ? left : (int)CONSOLE_TILES_A_PAGE;
      uint32_t size = CONSOLE_TILE_PAGE_HEADER + CONSOLE_TILE_ENTRY * (uint32_t)entries;
      own += size;
      if (page_is_here) own_here += size;
    }
  }
  if (first) s_count.bytes += own;
  s_here += own_here;
  s_whole += whole;
}

/* The next records; true once every list has been read. */
static bool lists_step(bool first) {
  if (s_n >= CONSOLE_LETTERS_MAX) return true;
  if (s_k == 0) s_page = -1;
  if (s_k == 0 && first) s_first[s_n] = (uint16_t)s_games;
  char path[CONSOLE_PATH_MAX];
  uint8_t head[HEADER];
  FIL f;
  UINT got = 0;
  int count = 0, n = 0;
  console_index_path(letter_of(s_n), path);
  if (f_open(&f, path, FA_READ) == FR_OK) {
    if (f_read(&f, head, sizeof head, &got) == FR_OK && got == sizeof head &&
        memcmp(head, "MDCI", 4) == 0 && (head[8] | head[9] << 8) == (int)RECORD) {
      count = head[6] | head[7] << 8;
      n = count - s_k < CHUNK ? count - s_k : CHUNK;
      if (n > 0 && (f_lseek(&f, HEADER + (FSIZE_t)s_k * RECORD) != FR_OK ||
                    f_read(&f, s_chunk, (UINT)n * RECORD, &got) != FR_OK)) {
        n = 0;
      } else if (n > 0) {
        n = (int)(got / RECORD);
      }
    }
    f_close(&f);
  }
  for (int i = 0; i < n && s_state != COUNT_TOO_BIG; i++) {
    one_record(s_chunk + (uint32_t)i * RECORD, s_k + i, count, first);
  }
  s_k += n;
  if (n <= 0 || s_k >= count) {
    s_n++;
    s_k = 0;
    if (first) s_first[s_n] = (uint16_t)s_games;
  }
  return s_n >= CONSOLE_LETTERS_MAX;
}

static void start_lap(void) {
  s_n = s_k = 0;
  s_whole = s_here = 0;
  s_changed = false;
}

static void end_lap(uint32_t now) {
  for (uint32_t i = 1; i <= s_shared; i++) {
    uint32_t e = s_table[s_size - i];
    if ((e & LISTED) && (e & SHARED_HERE)) s_here += e & IS_SET ? SET_BYTES : PIC_BYTES;
  }
  s_count.games = s_games;
  s_count.games_here = s_whole;
  /* one that arrived behind the lap is in the last figures already */
  if (!s_figures || s_gone || s_here > s_count.bytes_here) s_count.bytes_here = s_here;
  if (!s_changed) s_gone = false; /* else another lap follows */
  s_figures = true;
  s_lap_at = now;
  s_state = COUNT_READY;
}

/* ---- The tunes ---- */

static void tune_step(void) {
  static console_count_t sum;
  if (s_tune == 0) memset(&sum, 0, sizeof sum);
  console_tune_entry_t e;
  if (s_tune < console_tunes_count() && console_tunes_entry((unsigned)s_tune, &e)) {
    char name[16], path[CONSOLE_PATH_MAX];
    FILINFO fi;
    snprintf(name, sizeof name, "MUSIC/%02u.YMR", e.number);
    console_content_file_path(name, path);
    sum.tunes++;
    sum.tune_bytes += e.size;
    if (f_stat(path, &fi) == FR_OK) {
      sum.tunes_here++;
      sum.tune_bytes_here += e.size;
    }
    s_tune++;
    return;
  }
  s_tunes = sum;
  s_tunes_known = true;
  s_tune = -1;
}

/* ---- The interface ---- */

void console_count_again(void) {
  if (s_state == COUNT_OFF) return;
  memset(s_pages, 0, CONSOLE_LETTERS_MAX * sizeof *s_pages);
  memset(&s_count, 0, sizeof s_count);
  s_games = s_shared = 0;
  s_figures = s_gone = false;
  s_tunes_known = false;
  s_tune = 0;
  start_lap();
  s_state = COUNT_TILES;
}

void console_count_open(void *mem, uint32_t size) {
  s_chunk = mem;
  s_pages = (uint8_t(*)[PAGES_A_LETTER / 8])(s_chunk + CHUNK * RECORD);
  s_table = (uint32_t *)(void *)(s_pages + CONSOLE_LETTERS_MAX);
  s_size = (size - CHUNK * RECORD - CONSOLE_LETTERS_MAX * (uint32_t)sizeof *s_pages) / 4u;
  s_state = COUNT_TILES;
  console_count_again();
}

void console_count_close(void) { s_state = COUNT_OFF; }

void console_count_step(uint32_t now) {
  if (s_state == COUNT_OFF) return;
  if (s_tune >= 0) {
    tune_step();
    return;
  }
  char folder[8];
  switch (s_state) {
    case COUNT_TILES:
      snprintf(folder, sizeof folder, "TILE/%c", letter_of(s_n));
      list_folder(folder, s_n);
      if (++s_n < CONSOLE_LETTERS_MAX) break;
      s_n = 0;
      s_state = COUNT_SHARED;
      break;
    case COUNT_SHARED:
      snprintf(folder, sizeof folder, "%s/%02X", s_n < 256 ? "MENU" : "DISK",
               (unsigned)(uint8_t)s_n);
      list_folder(folder, -1);
      if (s_state == COUNT_TOO_BIG || ++s_n < 512) break;
      start_lap();
      s_state = COUNT_LISTS;
      break;
    case COUNT_LISTS:
      if (!lists_step(true) || s_state == COUNT_TOO_BIG) break;
      s_n = 0;
      s_state = COUNT_GAMES;
      break;
    case COUNT_GAMES:
      snprintf(folder, sizeof folder, "GAME/%02X", (unsigned)s_n);
      list_folder(folder, -1);
      if (++s_n < 256) break;
      start_lap();
      s_state = COUNT_LAP;
      break;
    case COUNT_LAP:
      if (lists_step(false)) end_lap(now);
      break;
    case COUNT_READY:
      if (!s_changed || now - s_lap_at < LAP_MS) break;
      start_lap();
      s_state = COUNT_LAP;
      break;
    default:
      break;
  }
}

const console_count_t *console_count(void) { return s_figures ? &s_count : NULL; }

bool console_count_too_big(void) { return s_state == COUNT_TOO_BIG; }

/* Each state's share of the way, by the card reads it takes. */
int console_count_percent(void) {
  switch (s_state) {
    case COUNT_TILES: return s_n * 3 / CONSOLE_LETTERS_MAX;
    case COUNT_SHARED: return 3 + s_n * 55 / 512;
    case COUNT_LISTS: return 58 + s_n * 7 / CONSOLE_LETTERS_MAX;
    case COUNT_GAMES: return 65 + s_n * 28 / 256;
    case COUNT_LAP: return 93 + s_n * 7 / CONSOLE_LETTERS_MAX;
    default: return 0;
  }
}

bool console_count_tunes_ready(void) { return s_tunes_known; }
const console_count_t *console_count_tunes(void) { return &s_tunes; }

void console_count_arrived(const char *path) {
  if (s_state == COUNT_OFF || s_state == COUNT_TOO_BIG) return;
  if (strncmp(path, "MUSIC/", 6) == 0) {
    s_tune = 0;
    return;
  }
  if (strncmp(path, "TILE/", 5) == 0 && path[5] && path[6] == '/') {
    page_here(path[5] == '0' ? 0 : path[5] - 'A' + 1, path + 7);
  } else if (strlen(path) > 8 && path[4] == '/' && path[7] == '/') {
    s_count.bytes_here += item_here(path);
  }
  s_changed = true;
}

void console_count_gone(const char *top, const char *name) {
  if (s_state == COUNT_OFF || s_state == COUNT_TOO_BIG) return;
  uint32_t bytes = item_gone(top, name);
  if (s_figures) s_count.bytes_here -= bytes < s_count.bytes_here ? bytes : s_count.bytes_here;
  s_changed = s_gone = true;
}

bool console_count_find(uint32_t id, char *letter, int *pos) {
  if (s_state != COUNT_GAMES && s_state != COUNT_LAP && s_state != COUNT_READY) return false;
  for (uint32_t g = 0; g < s_games; g++) {
    if ((s_table[g] & ID_MASK) != ID_OF(id)) continue;
    int li = 0;
    while (li < CONSOLE_LETTERS_MAX - 1 && g >= s_first[li + 1]) li++;
    *letter = letter_of(li);
    *pos = (int)g - s_first[li];
    return true;
  }
  return false;
}
