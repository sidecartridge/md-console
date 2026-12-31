/**
 * File: console_content.c
 * Description: md-console's content on the card (console_content.h).
 */
#include "console_content.h"

#include <stdio.h>
#include <string.h>

#include "console_bundle.h"
#include "crc32.h"
#include "debug.h"
#include "ff.h"

#define INDEX_HEADER 16u
#define INDEX_VERSION 2u
#define RECORD_BYTES 128u
#define CATALOG_BYTES 384u
#define SET_HEADER 16u
#define SET_DISK_BYTES 32u
#define TEXT_BYTES 358u /* an 8-byte header, 3 description and 4 step lines of 50 */
#define TUNES_HEADER 16u
#define TUNES_ENTRY 80u
#define PIC_HEADER 16u
#define TILE_HEADER 16u
#define PIC_VERSION 2u  /* the ground and quiet colours at bytes 11 and 12 */
#define PATH_MAX_LEN CONSOLE_PATH_MAX
#define TUNE_HEADER 80u
#define NEW_HEADER 32u
#define NEW_ENTRY 12u
#define TUNES_MAX 99u

static char s_folder[64] = "/console";

void console_content_init(const char *folder) {
  if (folder && folder[0]) {
    snprintf(s_folder, sizeof s_folder, "%s", folder);
  }
}

static bool read_at(const char *path, uint32_t offset, void *buf,
                    unsigned len) {
  FIL f;
  if (f_open(&f, path, FA_READ) != FR_OK) return false;
  UINT got = 0;
  bool ok = f_lseek(&f, offset) == FR_OK && f_read(&f, buf, len, &got) == FR_OK &&
            got == len;
  f_close(&f);
  return ok;
}

void console_item_path(const char *dir, uint32_t id, const char *ext,
                       char path[CONSOLE_PATH_MAX]) {
  snprintf(path, PATH_MAX_LEN, "%s/%s/%02lX/%08lX.%s", s_folder, dir,
           (unsigned long)(id >> 24), (unsigned long)id, ext);
}

void console_content_file_path(const char *name, char path[CONSOLE_PATH_MAX]) {
  snprintf(path, PATH_MAX_LEN, "%s/%s", s_folder, name);
}

void console_index_path(char letter, char path[CONSOLE_PATH_MAX]) {
  snprintf(path, PATH_MAX_LEN, "%s/INDEX/%c.IDX", s_folder, letter);
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}

int console_index_count(char letter) {
  char path[PATH_MAX_LEN];
  uint8_t head[INDEX_HEADER];
  console_index_path(letter, path);
  if (!read_at(path, 0, head, sizeof head)) return -1;
  if (memcmp(head, "MDCI", 4) != 0 || le16(head + 4) != INDEX_VERSION ||
      le16(head + 8) != RECORD_BYTES) {
    DPRINTF("content: %s is not an index\n", path);
    return -1;
  }
  return le16(head + 6);
}

int console_index_load(char letter, uint32_t *ids, uint8_t *flags, int max) {
  return console_index_part(letter, 0, ids, flags, max);
}

int console_index_part(char letter, int first, uint32_t *ids, uint8_t *flags, int max) {
  char path[PATH_MAX_LEN];
  console_index_path(letter, path);
  FIL f;
  if (f_open(&f, path, FA_READ) != FR_OK) return -1;
  /* Records 3 at a time (384 bytes of core 0's 4 KB stack), one open for
   * the letter. */
  uint8_t buf[3 * RECORD_BYTES];
  UINT got = 0;
  int n = -1;
  if (f_read(&f, buf, INDEX_HEADER, &got) == FR_OK && got == INDEX_HEADER &&
      memcmp(buf, "MDCI", 4) == 0 && le16(buf + 4) == INDEX_VERSION &&
      le16(buf + 8) == RECORD_BYTES) {
    int count = le16(buf + 6) - first;
    if (count > max) count = max;
    n = 0;
    if (first && f_lseek(&f, INDEX_HEADER + (FSIZE_t)first * RECORD_BYTES) != FR_OK) count = 0;
    while (n < count) {
      int batch = count - n < 3 ? count - n : 3;
      if (f_read(&f, buf, (UINT)batch * RECORD_BYTES, &got) != FR_OK ||
          got != (UINT)batch * RECORD_BYTES) {
        break;
      }
      for (int i = 0; i < batch; i++, n++) {
        ids[n] = le32(buf + i * RECORD_BYTES);
        flags[n] = buf[i * RECORD_BYTES + 91];
      }
    }
  }
  f_close(&f);
  return n;
}

/* A fixed-width text field, NUL-terminated. */
static void text_field(char *dst, const uint8_t *src, unsigned n) {
  memcpy(dst, src, n);
  dst[n] = 0;
}

bool console_index_record(char letter, unsigned k, console_game_t *out) {
  char path[PATH_MAX_LEN];
  uint8_t r[RECORD_BYTES];
  console_index_path(letter, path);
  if (!read_at(path, INDEX_HEADER + k * RECORD_BYTES, r, sizeof r)) return false;
  out->id = le32(r);
  text_field(out->title, r + 4, 40);
  text_field(out->publisher, r + 44, 24);
  text_field(out->disk, r + 68, 19);
  out->game_disk = r[87] ? r[87] : 1;
  out->year = le16(r + 88);
  out->disks = r[90];
  out->flags = r[91];
  out->menu_id = le32(r + 92);
  out->verdict_st = r[96];
  out->verdict_ste = r[97];
  out->min_ram = r[98];
  out->menu_entry = r[99];
  out->set_id = le32(r + 100);
  for (int i = 0; i < CONSOLE_CRCS; i++) out->crc[i] = le32(r + 104 + 4 * i);
  out->set_crc = le32(r + 124);
  return true;
}

static void listing(const uint8_t *p, console_listing_t *out) {
  out->games = le16(p);
  out->size = le32(p + 4);
  out->crc = le32(p + 8);
}

bool console_catalog_parse(const uint8_t *d, unsigned len,
                           console_catalog_t *out) {
  if (console_catalog_version(d, len) != CONSOLE_LAYOUT_VERSION ||
      le16(d + 6) != CONSOLE_LETTERS_MAX) {
    return false;
  }
  out->serial = le32(d + 8);
  out->date = le32(d + 12);
  for (int i = 0; i < CONSOLE_LETTERS_MAX; i++) listing(d + 16 + 12 * i, &out->letter[i]);
  listing(d + 16 + 12 * CONSOLE_LETTERS_MAX, &out->tunes);
  return true;
}

unsigned console_catalog_version(const uint8_t *d, unsigned len) {
  return len >= CATALOG_BYTES && memcmp(d, "MDCC", 4) == 0 ? le16(d + 4) : 0;
}

bool console_catalog_read(console_catalog_t *out) {
  char path[PATH_MAX_LEN];
  uint8_t d[CATALOG_BYTES];
  console_content_file_path("CATALOG.BIN", path);
  return read_at(path, 0, d, sizeof d) && console_catalog_parse(d, sizeof d, out);
}

bool console_catalog_serial(uint32_t *serial) {
  char path[PATH_MAX_LEN];
  uint8_t d[16], last;
  FIL f;
  UINT got = 0, end = 0;
  console_content_file_path("CATALOG.BIN", path);
  if (f_open(&f, path, FA_READ) != FR_OK) return false;
  bool ok = f_read(&f, d, sizeof d, &got) == FR_OK && got == sizeof d &&
            f_lseek(&f, CATALOG_BYTES - 1) == FR_OK && f_read(&f, &last, 1, &end) == FR_OK &&
            end == 1; /* the whole catalogue is there */
  f_close(&f);
  if (!ok || memcmp(d, "MDCC", 4) != 0 || le16(d + 4) != CONSOLE_LAYOUT_VERSION ||
      le16(d + 6) != CONSOLE_LETTERS_MAX) {
    return false;
  }
  *serial = le32(d + 8);
  return true;
}

/* Pieces of a file of its own: 1, 0 when they cannot be read, -1 when there is
 * no such file. Its own frame: gone before a bundle is looked into, deep into
 * FatFs on core 0's 4 KB stack. */
static int __attribute__((noinline)) read_alone(const char *dir, uint32_t id, const char *ext,
                                                const console_piece_t *piece, int n) {
  char path[PATH_MAX_LEN];
  FIL f;
  console_item_path(dir, id, ext, path);
  if (f_open(&f, path, FA_READ) != FR_OK) return -1;
  bool ok = true;
  UINT got = 0;
  for (int i = 0; ok && i < n; i++) {
    ok = f_lseek(&f, piece[i].at) == FR_OK &&
         f_read(&f, piece[i].to, piece[i].len, &got) == FR_OK && got == piece[i].len;
  }
  f_close(&f);
  return ok;
}

/* Pieces of a game's, a menu's or a disk set's file: from the file itself,
 * else from the bundle it is in. */
static bool item_read(const char *dir, uint32_t id, const char *ext, const console_piece_t *piece,
                      int n) {
  int alone = read_alone(dir, id, ext, piece, n);
  return alone < 0 ? console_bundle_read(dir, id, ext, piece, n) : alone;
}

/* `first` lines into the file, up to `most`; the count at header byte `at`. */
static int text_load(uint32_t id, unsigned at, unsigned first, unsigned most,
                     char (*lines)[CONSOLE_TEXT_LINE + 1]) {
  uint8_t d[TEXT_BYTES];
  const console_piece_t all = {0, sizeof d, d};
  if (!item_read("GAME", id, "TXT", &all, 1) || memcmp(d, "MDCD", 4) != 0 || le16(d + 4) != 2 ||
      d[6] > CONSOLE_TEXT_LINES || d[7] > CONSOLE_STEP_LINES || d[at] > most) {
    return 0;
  }
  for (unsigned i = 0; i < d[at]; i++) {
    text_field(lines[i], d + 8 + CONSOLE_TEXT_LINE * (first + i), CONSOLE_TEXT_LINE);
  }
  return d[at];
}

int console_description_load(uint32_t id,
                             char lines[CONSOLE_TEXT_LINES][CONSOLE_TEXT_LINE + 1]) {
  return text_load(id, 6, 0, CONSOLE_TEXT_LINES, lines);
}

int console_steps_load(uint32_t id, char lines[CONSOLE_STEP_LINES][CONSOLE_TEXT_LINE + 1]) {
  return text_load(id, 7, CONSOLE_TEXT_LINES, CONSOLE_STEP_LINES, lines);
}

bool console_set_load(uint32_t set_id, console_set_t *out) {
  uint8_t head[SET_HEADER], disk[SET_DISK_BYTES];
  const console_piece_t top = {0, sizeof head, head};
  if (!item_read("DISK", set_id, "SET", &top, 1) || memcmp(head, "MDCS", 4) != 0 ||
      le16(head + 4) != 1 || head[6] < 1 || head[6] > CONSOLE_SET_DISKS_MAX) {
    return false;
  }
  out->disks = head[6];
  for (int i = 0; i < out->disks; i++) {
    const console_piece_t one = {SET_HEADER + (uint32_t)i * SET_DISK_BYTES, sizeof disk, disk};
    if (!item_read("DISK", set_id, "SET", &one, 1)) return false;
    out->disk[i].size = le32(disk);
    out->disk[i].crc = le32(disk + 4);
    text_field(out->disk[i].label, disk + 8, 20);
    out->disk[i].writes = disk[28] != 0;
  }
  return true;
}

int console_tunes_count(void) {
  char path[PATH_MAX_LEN];
  uint8_t head[TUNES_HEADER];
  console_content_file_path("MUSIC/TUNES.IDX", path);
  if (!read_at(path, 0, head, sizeof head) || memcmp(head, "MDCU", 4) != 0 ||
      le16(head + 4) != 1 || le16(head + 8) != TUNES_ENTRY) {
    return -1;
  }
  return le16(head + 6);
}

bool console_tunes_entry(unsigned k, console_tune_entry_t *out) {
  char path[PATH_MAX_LEN];
  uint8_t e[TUNES_ENTRY];
  console_content_file_path("MUSIC/TUNES.IDX", path);
  if (!read_at(path, TUNES_HEADER + k * TUNES_ENTRY, e, sizeof e)) return false;
  out->number = e[0];
  out->size = le32(e + 4);
  out->crc = le32(e + 8);
  out->frames = le32(e + 12);
  text_field(out->name, e + 16, 32);
  text_field(out->author, e + 48, 32);
  return true;
}

bool console_picture_load(uint32_t id, const char *kind, unsigned first_row,
                          unsigned rows, uint8_t *packed,
                          uint16_t palette[16], console_roles_t *roles) {
  uint8_t head[PIC_HEADER + 32];
  const console_piece_t piece[2] = {
      {0, sizeof head, head},
      {PIC_HEADER + 32 + first_row * CONSOLE_PIC_ROW_BYTES, rows * CONSOLE_PIC_ROW_BYTES, packed}};
  if (!item_read(strcmp(kind, "MNU") == 0 ? "MENU" : "GAME", id, kind, piece, 2) ||
      memcmp(head, "MDCP", 4) != 0 || le16(head + 4) != PIC_VERSION || head[11] >= 16 ||
      head[12] >= 16) {
    return false;
  }
  for (int k = 0; k < 16; k++) palette[k] = le16(head + PIC_HEADER + 2 * k);
  roles->ground = head[11];
  roles->quiet = head[12];
  return true;
}

_Static_assert(sizeof(console_new_t) == NEW_ENTRY, "a NEW.IDX entry is read as it is");

/* NEW.IDX open, whole and the card's catalogue's, at its first entry: how
 * many it has, -1 (and closed) when it is not. */
static int new_open(FIL *f) {
  char path[PATH_MAX_LEN];
  uint8_t d[8 * NEW_ENTRY];
  uint32_t serial, crc = 0;
  UINT got = 0;
  if (!console_catalog_serial(&serial)) return -1;
  console_content_file_path("NEW.IDX", path);
  if (f_open(f, path, FA_READ) != FR_OK) return -1;
  if (f_read(f, d, NEW_HEADER, &got) == FR_OK && got == NEW_HEADER &&
      memcmp(d, "MDCN", 4) == 0 && le16(d + 4) == 1 && le16(d + 6) <= CONSOLE_NEW_MAX &&
      le16(d + 8) == NEW_ENTRY && le32(d + 12) == serial) {
    int n = le16(d + 6);
    unsigned len = 0;
    uint32_t want = le32(d + 16);
    while (f_read(f, d, sizeof d, &got) == FR_OK && got) {
      crc = crc32_update(crc, d, got);
      len += got;
    }
    if (crc == want && len == (unsigned)n * NEW_ENTRY && f_lseek(f, NEW_HEADER) == FR_OK) return n;
  }
  f_close(f);
  return -1;
}

bool console_new_valid(void) {
  FIL f;
  if (new_open(&f) < 0) return false;
  f_close(&f);
  return true;
}

int console_new_load(console_new_t *out, int max) {
  FIL f;
  UINT got = 0;
  int count = new_open(&f), n = 0;
  if (count < 0) return 0;
  while (n < max && count-- > 0 && f_read(&f, &out[n], NEW_ENTRY, &got) == FR_OK &&
         got == NEW_ENTRY) {
    out[n].pos = CONSOLE_NEW_UNKNOWN;
    char c = out[n].letter;
    if (c == '0' || (c >= 'A' && c <= 'Z')) n++;
  }
  f_close(&f);
  return n;
}

bool console_new_scan(console_new_t *list, int n, int *li, int *k) {
  uint32_t ids[16];
  uint8_t flags[16];
  for (; *li < CONSOLE_LETTERS_MAX; (*li)++, *k = 0) {
    char c = *li == 0 ? '0' : (char)('A' + *li - 1);
    bool wanted = false;
    for (int i = 0; i < n; i++) wanted |= list[i].letter == c && list[i].pos == CONSOLE_NEW_UNKNOWN;
    int got = wanted ? console_index_part(c, *k, ids, flags, 16) : -1;
    if (got < 0) continue;
    for (int i = 0; i < n; i++) {
      if (list[i].letter != c || list[i].pos != CONSOLE_NEW_UNKNOWN) continue;
      for (int r = 0; r < got; r++) {
        if (ids[r] != list[i].id) continue;
        list[i].pos = (int16_t)(*k + r);
        list[i].flags = flags[r];
      }
      if (got < 16 && list[i].pos == CONSOLE_NEW_UNKNOWN) list[i].pos = CONSOLE_NEW_GONE;
    }
    *k += got;
    if (got < 16) { /* its end */
      (*li)++;
      *k = 0;
    }
    return true;
  }
  return false;
}

int console_ready_load(console_ready_t *out, int max) {
  char path[PATH_MAX_LEN];
  uint8_t e[8];
  console_content_file_path("READY.BIN", path);
  FIL f;
  if (f_open(&f, path, FA_READ) != FR_OK) return 0;
  UINT got = 0;
  int n = 0;
  if (f_read(&f, e, 8, &got) == FR_OK && got == 8 && memcmp(e, "MDCR", 4) == 0 && e[4] == 'Y') {
    while (n < max && f_read(&f, e, 8, &got) == FR_OK && got == 8) {
      out[n].id = le32(e);
      out[n].letter = (char)e[4];
      n++;
    }
  }
  f_close(&f);
  return n;
}

bool console_ready_save(const console_ready_t *list, int n) {
  char path[PATH_MAX_LEN];
  uint8_t e[8] = {'M', 'D', 'C', 'R', 'Y', 1, 0, 0};
  console_content_file_path("READY.BIN", path);
  FIL f;
  if (f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
  UINT put = 0;
  bool ok = f_write(&f, e, 8, &put) == FR_OK;
  for (int i = 0; ok && i < n; i++) {
    memset(e, 0, sizeof e);
    e[0] = (uint8_t)list[i].id;
    e[1] = (uint8_t)(list[i].id >> 8);
    e[2] = (uint8_t)(list[i].id >> 16);
    e[3] = (uint8_t)(list[i].id >> 24);
    e[4] = (uint8_t)list[i].letter;
    ok = f_write(&f, e, 8, &put) == FR_OK;
  }
  f_close(&f);
  return ok;
}

int console_index_find(char letter, uint32_t id) {
  char path[PATH_MAX_LEN];
  console_index_path(letter, path);
  FIL f;
  if (f_open(&f, path, FA_READ) != FR_OK) return -1;
  uint8_t head[INDEX_HEADER], r[4];
  UINT got = 0;
  int found = -1;
  if (f_read(&f, head, sizeof head, &got) == FR_OK && got == sizeof head &&
      memcmp(head, "MDCI", 4) == 0 && le16(head + 8) == RECORD_BYTES) {
    int count = le16(head + 6);
    for (int k = 0; k < count && found < 0; k++) {
      if (f_lseek(&f, INDEX_HEADER + (FSIZE_t)k * RECORD_BYTES) != FR_OK ||
          f_read(&f, r, 4, &got) != FR_OK || got != 4) {
        break;
      }
      if (le32(r) == id) found = k;
    }
  }
  f_close(&f);
  return found;
}

void console_tile_page_path(char letter, unsigned page, char path[CONSOLE_PATH_MAX]) {
  snprintf(path, PATH_MAX_LEN, "%s/TILE/%c/%02u.TIL", s_folder, letter, page);
}

bool console_tile_load(char letter, unsigned k, uint32_t id,
                       uint8_t colours[CONSOLE_TILE_BYTES],
                       uint8_t ghost[CONSOLE_GHOST_BYTES]) {
  char path[PATH_MAX_LEN];
  console_tile_page_path(letter, k / CONSOLE_TILES_A_PAGE, path);
  FIL f;
  if (f_open(&f, path, FA_READ) != FR_OK) return false;
  uint8_t head[TILE_HEADER], entry_id[4];
  UINT got = 0;
  unsigned slot = k % CONSOLE_TILES_A_PAGE;
  bool ok = f_read(&f, head, sizeof head, &got) == FR_OK && got == sizeof head &&
            memcmp(head, "MDCK", 4) == 0 && le16(head + 4) == 1 &&
            slot < le16(head + 8) &&
            f_lseek(&f, TILE_HEADER + slot * CONSOLE_TILE_ENTRY) == FR_OK &&
            f_read(&f, entry_id, 4, &got) == FR_OK && got == 4 && le32(entry_id) == id &&
            f_read(&f, colours, CONSOLE_TILE_BYTES, &got) == FR_OK &&
            got == CONSOLE_TILE_BYTES &&
            f_read(&f, ghost, CONSOLE_GHOST_BYTES, &got) == FR_OK &&
            got == CONSOLE_GHOST_BYTES;
  f_close(&f);
  return ok;
}

/* ---- Tunes ---- */

static FIL s_tune;
static bool s_tune_open;
static unsigned s_tune_number; /* the one open */

static void tune_path(unsigned n, char *path) {
  snprintf(path, PATH_MAX_LEN, "%s/MUSIC/%02u.YMR", s_folder, n);
}

unsigned console_tune_count(void) {
  unsigned n = 0;
  char path[PATH_MAX_LEN];
  FILINFO info;
  while (n < TUNES_MAX) {
    tune_path(n + 1, path);
    if (f_stat(path, &info) != FR_OK) break;
    n++;
  }
  return n;
}

bool console_tune_open(unsigned n, console_tune_t *out) {
  if (s_tune_open) {
    f_close(&s_tune);
    s_tune_open = false;
  }
  char path[PATH_MAX_LEN];
  tune_path(n, path);
  if (f_open(&s_tune, path, FA_READ) != FR_OK) return false;
  s_tune_open = true;
  s_tune_number = n;
  uint8_t head[TUNE_HEADER];
  UINT got = 0;
  if (f_read(&s_tune, head, TUNE_HEADER, &got) != FR_OK || got != TUNE_HEADER ||
      memcmp(head, "MDCY", 4) != 0 || le16(head + 6) != 50) {
    DPRINTF("content: %s is not a tune\n", path);
    f_close(&s_tune);
    s_tune_open = false;
    return false;
  }
  out->frames = le32(head + 8);
  text_field(out->name, head + 16, 32);
  text_field(out->author, head + 48, 32);
  return true;
}

bool console_tune_drop(unsigned n) {
  char path[PATH_MAX_LEN];
  if (s_tune_open && s_tune_number == n) { /* FatFs removes no open file */
    f_close(&s_tune);
    s_tune_open = false;
  }
  tune_path(n, path);
  return f_unlink(path) == FR_OK;
}

unsigned console_tune_read(uint8_t *frames, unsigned max) {
  if (!s_tune_open) return 0;
  UINT got = 0;
  if (f_read(&s_tune, frames, max * CONSOLE_TUNE_REGS, &got) != FR_OK) return 0;
  return got / CONSOLE_TUNE_REGS;
}
