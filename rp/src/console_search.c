/**
 * File: console_search.c
 * Description: md-console's quick search; see console_search.h.
 */

#include "console_search.h"

#include <stdlib.h>
#include <string.h>

#include "console_content.h"
#include "debug.h"
#include "ff.h"
#include "pico/time.h"

#define SEARCH_MAGIC "MDCS"
#define SEARCH_VERSION 2u
#define SEARCH_HEADER 16u
#define SEARCH_ENTRY 48u
#define SEARCH_TITLE 40u
#define INDEX_HEADER 16u  /* docs/content-layout.md */
#define RECORD_BYTES 128u
#define RECORD_TITLE 4u   /* the title's offset in a record */
#define BUILD_RECORDS 8   /* records a frame while building */
#define SCAN_CHUNK 8      /* entries a read while scanning */

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void put16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static char fold(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c; }

bool console_title_matches(const char *title, const char *query) {
  if (!query[0]) return false;
  for (const char *t = title; *t; t++) {
    const char *a = t, *b = query;
    while (*a && *b && fold(*a) == fold(*b)) {
      a++;
      b++;
    }
    if (!*b) return true;
  }
  return false;
}

/* ---- The title file ---- */

/* The file is written a whole sector at a time, from offset 0: FatFs is
 * tiny (one sector buffer for the volume), and a 48-byte write between two
 * record reads would flush and reload that buffer every record. Whole aligned
 * sectors go to the card around it, so the index's sector stays in it. */
#define OUT_SECTOR 512u

typedef struct {
  FIL in, out;
  bool in_open;
  int li;        /* the letter being read */
  uint16_t entries;
  unsigned held; /* bytes in `sector`, not yet written */
  uint8_t sector[OUT_SECTOR + SEARCH_ENTRY];
} build_t;

static uint32_t s_checked_serial; /* the catalogue last compared with the file */
static bool s_checked;
static bool s_ready;
static build_t *s_build; /* while building, on the heap */
static uint32_t s_build_serial;

static char rail_letter(int li) { return li == 0 ? '0' : (char)('A' + li - 1); }

static bool file_serial(uint32_t *serial) {
  char path[CONSOLE_PATH_MAX];
  console_content_file_path("SEARCH.BIN", path);
  FIL f;
  if (f_open(&f, path, FA_READ) != FR_OK) return false;
  uint8_t h[SEARCH_HEADER];
  UINT got = 0;
  bool ok = f_read(&f, h, sizeof h, &got) == FR_OK && got == sizeof h &&
            memcmp(h, SEARCH_MAGIC, 4) == 0 && le16(h + 4) == SEARCH_VERSION;
  f_close(&f);
  if (ok) *serial = le32(h + 8);
  return ok;
}

static void build_abort(void) {
  if (!s_build) return;
  if (s_build->in_open) f_close(&s_build->in);
  f_close(&s_build->out);
  char path[CONSOLE_PATH_MAX];
  console_content_file_path("SEARCH.TMP", path);
  f_unlink(path);
  free(s_build);
  s_build = NULL;
}

static void build_start(uint32_t serial) {
  s_build = calloc(1, sizeof *s_build);
  if (!s_build) return; /* tried again next frame */
  char path[CONSOLE_PATH_MAX];
  console_content_file_path("SEARCH.TMP", path);
  if (f_open(&s_build->out, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) {
    free(s_build);
    s_build = NULL;
    return;
  }
  uint8_t *h = s_build->sector; /* the header starts the first sector */
  memcpy(h, SEARCH_MAGIC, 4);
  put16(h + 4, SEARCH_VERSION);
  put32(h + 8, serial);
  s_build->held = SEARCH_HEADER;
  s_build_serial = serial;
  DPRINTF("search: building the titles' file (serial %lu)\n", (unsigned long)serial);
}

/* Write `len` held bytes from the start of the sector buffer, keep the rest. */
static bool flush_held(unsigned len) {
  UINT put = 0;
  if (f_write(&s_build->out, s_build->sector, len, &put) != FR_OK || put != len) return false;
  s_build->held -= len;
  memmove(s_build->sector, s_build->sector + len, s_build->held);
  return true;
}

static void build_finish(void) {
  uint8_t n[2];
  put16(n, s_build->entries);
  UINT put = 0;
  bool ok = flush_held(s_build->held) && f_lseek(&s_build->out, 6) == FR_OK &&
            f_write(&s_build->out, n, 2, &put) == FR_OK && put == 2;
  ok = f_close(&s_build->out) == FR_OK && ok;
  char tmp[CONSOLE_PATH_MAX], dst[CONSOLE_PATH_MAX];
  console_content_file_path("SEARCH.TMP", tmp);
  console_content_file_path("SEARCH.BIN", dst);
  if (ok) {
    f_unlink(dst);
    ok = f_rename(tmp, dst) == FR_OK;
  }
  if (!ok) f_unlink(tmp);
  s_ready = ok;
  DPRINTF("search: %u titles%s\n", (unsigned)s_build->entries, ok ? "" : ", not written");
  free(s_build);
  s_build = NULL;
}

/* A few records of the letter indexes into the file. */
static void build_step(void) {
  for (int n = 0; n < BUILD_RECORDS; n++) {
    if (!s_build->in_open) {
      if (s_build->li >= CONSOLE_LETTERS_MAX) {
        build_finish();
        return;
      }
      char path[CONSOLE_PATH_MAX];
      console_index_path(rail_letter(s_build->li), path);
      if (f_open(&s_build->in, path, FA_READ) != FR_OK ||
          f_lseek(&s_build->in, INDEX_HEADER) != FR_OK) {
        s_build->li++; /* a letter without a list: none of its games */
        continue;
      }
      s_build->in_open = true;
    }
    uint8_t r[RECORD_BYTES];
    UINT got = 0;
    if (f_read(&s_build->in, r, sizeof r, &got) != FR_OK || got != sizeof r) {
      f_close(&s_build->in);
      s_build->in_open = false;
      s_build->li++;
      continue;
    }
    uint8_t *e = s_build->sector + s_build->held;
    memset(e, 0, SEARCH_ENTRY);
    memcpy(e, r, 4); /* the game's id */
    e[4] = (uint8_t)s_build->li;
    memcpy(e + 8, r + RECORD_TITLE, SEARCH_TITLE);
    s_build->held += SEARCH_ENTRY;
    s_build->entries++;
    if (s_build->held >= OUT_SECTOR && !flush_held(OUT_SECTOR)) {
      DPRINTF("search: cannot write the titles' file\n");
      build_abort();
      return;
    }
  }
}

void console_search_keep(uint32_t serial) {
  if (s_build) {
    if (serial != s_build_serial) {
      build_abort(); /* another catalogue meanwhile: start over */
      s_checked = false;
      return;
    }
    build_step();
    return;
  }
  if (s_checked && serial == s_checked_serial) return;
  s_checked = true;
  s_checked_serial = serial;
  uint32_t have = 0;
  s_ready = file_serial(&have) && have == serial;
  if (!s_ready) build_start(serial);
}

void console_search_pause(void) {
  if (!s_build) return;
  build_abort();
  s_checked = false; /* built again from the start */
}

bool console_search_ready(void) { return s_ready; }

/* ---- A query's scan ---- */

static struct {
  FIL *f;
  char query[CONSOLE_SEARCH_QUERY_MAX + 1];
  console_hit_t *hits;
  int max, n;
  bool done;
} s_scan;

void console_search_stop(void) {
  if (s_scan.f) {
    f_close(s_scan.f);
    free(s_scan.f);
    s_scan.f = NULL;
  }
}

void console_search_start(const char *query, console_hit_t *hits, int max) {
  console_search_stop();
  memset(s_scan.query, 0, sizeof s_scan.query);
  strncpy(s_scan.query, query, CONSOLE_SEARCH_QUERY_MAX);
  s_scan.hits = hits;
  s_scan.max = max;
  s_scan.n = 0;
  s_scan.done = !query[0] || !s_ready;
  if (s_scan.done) return;
  s_scan.f = malloc(sizeof *s_scan.f);
  char path[CONSOLE_PATH_MAX];
  console_content_file_path("SEARCH.BIN", path);
  if (!s_scan.f || f_open(s_scan.f, path, FA_READ) != FR_OK ||
      f_lseek(s_scan.f, SEARCH_HEADER) != FR_OK) {
    free(s_scan.f);
    s_scan.f = NULL;
    s_scan.done = true;
  }
}

int console_search_poll(uint32_t budget_us, bool *done) {
  uint32_t start = time_us_32();
  while (!s_scan.done && time_us_32() - start < budget_us) {
    uint8_t buf[SCAN_CHUNK * SEARCH_ENTRY];
    UINT got = 0;
    if (f_read(s_scan.f, buf, sizeof buf, &got) != FR_OK || got < SEARCH_ENTRY) {
      s_scan.done = true;
      break;
    }
    for (unsigned at = 0; at + SEARCH_ENTRY <= got; at += SEARCH_ENTRY) {
      const uint8_t *e = buf + at;
      char title[SEARCH_TITLE + 1];
      memcpy(title, e + 8, SEARCH_TITLE);
      title[SEARCH_TITLE] = '\0';
      if (!console_title_matches(title, s_scan.query)) continue;
      if (s_scan.n == s_scan.max) {
        s_scan.done = true; /* as many as the window keeps */
        break;
      }
      console_hit_t *h = &s_scan.hits[s_scan.n++];
      h->id = le32(e);
      h->li = e[4];
      memcpy(h->title, title, CONSOLE_SEARCH_TITLE - 1);
      h->title[CONSOLE_SEARCH_TITLE - 1] = '\0';
    }
  }
  if (s_scan.done) console_search_stop();
  *done = s_scan.done;
  return s_scan.n;
}

void console_search_close(void) {
  console_search_stop();
  build_abort();
}
