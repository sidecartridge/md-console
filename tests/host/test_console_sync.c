// units: rp/src/console_sync.c rp/src/console_cache.c rp/src/console_content.c rp/src/console_bundle.c rp/src/console_inflate.c rp/src/console_count.c rp/src/crc32.c
/* The cache on the card (console_sync.c, unchanged) against a host that
 * publishes, corrects and moves games, and a card that runs short of space.
 * The card is a folder of the computer (FatFs's calls stand in below), the
 * network a fetch that takes a pass. What it guards: once the cache has
 * caught up, every file it has is the one the host publishes; a nearly full
 * card never fetches and removes the same files over and over; the player's
 * disk copies are never touched. Each case runs in a process of its own, as
 * after a power-on. */
#define DIR HOST_DIR /* the computer's; FatFs has a DIR of its own */
#include <dirent.h>
#undef DIR
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "aconfig.h"
#include "console_bundle.h"
#include "console_content.h"
#include "console_net.h"
#include "console_sound.h"
#include "console_sync.h"
#include "crc32.h"
#include "ff.h"
#include "test.h"

#define CARD "build/sync_card"
#define MB (1024u * 1024u)

/* ---- The card ---- */

static uint64_t card_free;
static const char *bad_file; /* reading past its first 1 KB fails */
static FILE *bad_open, *bad_directory;
static const char *lost_open; /* opening it fails: the card */
static const char *lost_directory; /* reading past its header fails */
static const char *held_file; /* someone has it open: FatFs does not delete it */
static const char *lost_name; /* nothing can be renamed to it */

static void host_path(const char *path, char *out) { snprintf(out, 300, "%s%s", CARD, path); }

FRESULT f_open(FIL *fp, const char *path, BYTE mode) {
  char p[300];
  host_path(path, p);
  if (lost_open && strstr(path, lost_open)) return FR_DISK_ERR;
  fp->host = fopen(p, mode & FA_CREATE_ALWAYS ? "wb" : mode & FA_WRITE ? "rb+" : "rb");
  if (bad_file && strstr(path, bad_file)) bad_open = fp->host;
  if (lost_directory && strstr(path, lost_directory)) bad_directory = fp->host;
  return fp->host ? FR_OK : FR_NO_FILE;
}
FRESULT f_read(FIL *fp, void *buff, UINT btr, UINT *br) {
  if (fp->host == bad_open && ftell(fp->host) >= 1024) return FR_DISK_ERR;
  if (fp->host == bad_directory && ftell(fp->host) >= 16) return FR_DISK_ERR;
  *br = (UINT)fread(buff, 1, btr, fp->host);
  return FR_OK;
}
FRESULT f_write(FIL *fp, const void *buff, UINT btw, UINT *bw) {
  *bw = (UINT)fwrite(buff, 1, btw, fp->host);
  return FR_OK;
}
FRESULT f_lseek(FIL *fp, FSIZE_t ofs) {
  return fseek(fp->host, (long)ofs, SEEK_SET) == 0 ? FR_OK : FR_DISK_ERR;
}
FRESULT f_close(FIL *fp) {
  if (fp->host == bad_open) bad_open = NULL;
  if (fp->host == bad_directory) bad_directory = NULL;
  fclose(fp->host);
  return FR_OK;
}
FRESULT f_stat(const char *path, FILINFO *fno) {
  char p[300];
  struct stat st;
  host_path(path, p);
  if (stat(p, &st) != 0) return FR_NO_FILE;
  fno->fsize = (FSIZE_t)st.st_size;
  return FR_OK;
}
FRESULT f_unlink(const char *path) {
  if (held_file && strstr(path, held_file)) return FR_LOCKED;
  char p[300];
  struct stat st;
  host_path(path, p);
  if (stat(p, &st) != 0) return FR_NO_FILE;
  if (unlink(p) != 0) return FR_DISK_ERR;
  card_free += (uint64_t)st.st_size;
  return FR_OK;
}
FRESULT f_rename(const char *from, const char *to) {
  char a[300], b[300];
  host_path(from, a);
  host_path(to, b);
  if (lost_name && strstr(to, lost_name)) return FR_DISK_ERR;
  if (access(b, F_OK) == 0) return FR_EXIST;
  return rename(a, b) == 0 ? FR_OK : FR_NO_FILE;
}
FRESULT f_opendir(DIR *dp, const char *path) {
  char p[300];
  host_path(path, p);
  dp->host = opendir(p);
  return dp->host ? FR_OK : FR_NO_PATH;
}
FRESULT f_readdir(DIR *dp, FILINFO *fno) {
  struct dirent *e;
  do e = readdir(dp->host);
  while (e && e->d_name[0] == '.');
  snprintf(fno->fname, sizeof fno->fname, "%s", e ? e->d_name : "");
  return FR_OK;
}
FRESULT f_closedir(DIR *dp) {
  closedir(dp->host);
  return FR_OK;
}
FRESULT f_getfree(const char *path, DWORD *nclst, FATFS **fatfs) {
  static FATFS fs = {.csize = 1};
  (void)path;
  *nclst = (DWORD)(card_free / 512u);
  *fatfs = &fs;
  return FR_OK;
}

static void put_file(const char *root, const char *path, const void *data, unsigned len) {
  char p[300];
  snprintf(p, sizeof p, "%s%s", root, path);
  for (char *c = p + 1; *c; c++) {
    if (*c != '/') continue;
    *c = '\0';
    mkdir(p, 0777);
    *c = '/';
  }
  FILE *f = fopen(p, "wb");
  fwrite(data, 1, len, f);
  fclose(f);
}

/* ---- The host's files, by path under console/ ---- */

typedef struct {
  char path[40];
  uint8_t *data;
  unsigned len;
  unsigned fetches;
} hosted_t;
static hosted_t hosted[600];
static int n_hosted;

static hosted_t *on_host(const char *path) {
  for (int i = 0; i < n_hosted; i++) {
    if (strcmp(hosted[i].path, path) == 0) return &hosted[i];
  }
  return NULL;
}

static uint32_t publish(const char *path, const void *data, unsigned len) {
  hosted_t *h = on_host(path);
  if (!h) h = &hosted[n_hosted++];
  snprintf(h->path, sizeof h->path, "%s", path);
  h->data = realloc(h->data, len);
  h->len = len;
  memcpy(h->data, data, len);
  return crc32_update(0, data, len);
}

/* ---- The network: a file whole a pass after it was asked for ---- */

volatile console_net_times_t consoleNetTimes;
typedef struct { hosted_t *file; char dest[CONSOLE_PATH_MAX]; console_fetch_t state; } fetch_t;
/* A whole file waits apart for console_net_complete() when the next fetch of
 * its slot starts first, as console_net.c keeps it. */
static fetch_t slot[2], waiting[2];

static unsigned new_asked; /* times NEW.IDX was asked for, there or not */

console_net_state_t console_net_state(void) { return CONSOLE_NET_UP; }
bool console_net_fetch_on(int s, const char *path, const char *dest, uint32_t size, uint32_t crc) {
  hosted_t *h = on_host(path + strlen("console/"));
  if (strstr(path, "NEW.IDX")) new_asked++;
  bool good = h && (size == 0 || (h->len == size && crc32_update(0, h->data, h->len) == crc));
  if (slot[s].state == CONSOLE_FETCH_READY) waiting[s] = slot[s];
  slot[s].file = h;
  snprintf(slot[s].dest, sizeof slot[s].dest, "%s", dest);
  slot[s].state = good ? CONSOLE_FETCH_READY : CONSOLE_FETCH_FAILED;
  if (h) h->fetches++;
  return true;
}
bool console_net_fetch(const char *path, const char *dest, uint32_t size, uint32_t crc) {
  return console_net_fetch_on(0, path, dest, size, crc);
}
console_fetch_t console_net_fetch_result_on(int s) {
  console_fetch_t r = slot[s].state;
  if (r == CONSOLE_FETCH_FAILED) slot[s].state = CONSOLE_FETCH_IDLE;
  return r;
}
console_fetch_t console_net_fetch_result(void) { return console_net_fetch_result_on(0); }
console_fetch_t console_net_complete_on(int s) {
  fetch_t *f = waiting[s].state == CONSOLE_FETCH_READY ? &waiting[s] : &slot[s];
  if (f->state != CONSOLE_FETCH_READY) return f->state;
  f->state = CONSOLE_FETCH_IDLE;
  put_file(CARD, f->dest, f->file->data, f->file->len);
  card_free -= f->file->len < card_free ? f->file->len : card_free;
  console_sync_wrote(f->file->len);
  return CONSOLE_FETCH_DONE;
}
console_fetch_t console_net_complete(void) { return console_net_complete_on(0); }
void console_net_cancel_on(int s) {
  if (slot[s].state == CONSOLE_FETCH_READY) slot[s].state = CONSOLE_FETCH_FAILED;
}
void console_net_cancel(void) { console_net_cancel_on(0); }

/* ---- The rest of the firmware ---- */

unsigned int __rom_in_ram_start__[0x4000];
uint32_t time_us_32(void) { return 0; }
void console_sound_tunes_changed(void) {}
SettingsContext *aconfig_getContext(void) { return NULL; }
int settings_put_bool(SettingsContext *ctx, const char *key, bool value) {
  (void)ctx; (void)key; (void)value;
  return 0;
}
int settings_save(SettingsContext *ctx, bool disable_interrupts) {
  (void)ctx; (void)disable_interrupts;
  return 0;
}
SettingsConfigEntry *settings_find_entry(SettingsContext *ctx, const char *key) {
  static SettingsConfigEntry margin = {.value = "64"};
  (void)ctx;
  return strcmp(key, ACONFIG_PARAM_CACHE_FREE) == 0 ? &margin : NULL;
}

/* ---- What the host publishes ---- */

typedef struct {
  uint32_t id;
  char letter;
  unsigned version;     /* of its picture and texts: another, other contents */
  unsigned set_version; /* of its .SET */
  unsigned big;         /* its picture's size, 0 for a small one */
} game_t;

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v & 0xFFFF); put16(p + 2, v >> 16); }

static uint32_t publish_item(const char *top, uint32_t id, const char *ext, unsigned version,
                             unsigned len) {
  char path[40];
  uint8_t *data = calloc(1, len);
  snprintf(path, sizeof path, "%s/%02X/%08X.%s", top, id >> 24, id, ext);
  int n = snprintf((char *)data, len, "%s v%u", path, version);
  (void)n;
  uint32_t crc = publish(path, data, len);
  free(data);
  return crc;
}

static void publish_all(uint32_t serial, const game_t *g, int n, unsigned tune_version) {
  uint8_t cat[384] = {0};
  memcpy(cat, "MDCC", 4);
  put16(cat + 4, CONSOLE_LAYOUT_VERSION);
  put16(cat + 6, CONSOLE_LETTERS_MAX);
  put32(cat + 8, serial);
  for (int l = 0; l < CONSOLE_LETTERS_MAX; l++) {
    char letter = l == 0 ? '0' : (char)('A' + l - 1), path[40];
    static uint8_t idx[16 + 128 * 64];
    int count = 0;
    memset(idx, 0, sizeof idx);
    for (int i = 0; i < n; i++) {
      if (g[i].letter != letter) continue;
      uint8_t *r = idx + 16 + 128 * count++;
      put32(r, g[i].id);
      snprintf((char *)r + 4, 40, "Game %08X", g[i].id);
      put32(r + 92, g[i].id ^ 0x11111111u);
      put32(r + 100, g[i].id ^ 0x22222222u);
      put32(r + 104, publish_item("GAME", g[i].id, "PIC", g[i].version, g[i].big ? g[i].big : 64));
      put32(r + 108, publish_item("GAME", g[i].id, "PLY", g[i].version, 64));
      put32(r + 116, publish_item("GAME", g[i].id, "TXT", g[i].version, 64));
      put32(r + 120, publish_item("MENU", g[i].id ^ 0x11111111u, "MNU", g[i].version, 64));
      put32(r + 124, publish_item("DISK", g[i].id ^ 0x22222222u, "SET", g[i].set_version, 64));
    }
    for (int page = 0; page * 8 < count; page++) { /* a page: its games' ids and versions */
      char tiles[400] = "";
      for (int k = page * 8; k < count && k < page * 8 + 8; k++) {
        uint32_t id = 0;
        memcpy(&id, idx + 16 + 128 * k, 4);
        for (int i = 0; i < n; i++) {
          if (g[i].id != id) continue;
          snprintf(tiles + strlen(tiles), sizeof tiles - strlen(tiles), "%08X v%u,", id,
                   g[i].version);
        }
      }
      snprintf(path, sizeof path, "TILE/%c/%02d.TIL", letter, page);
      uint32_t crc = publish(path, tiles, sizeof tiles);
      for (int k = page * 8; k < count && k < page * 8 + 8; k++) put32(idx + 16 + 128 * k + 112, crc);
    }
    memcpy(idx, "MDCI", 4);
    put16(idx + 4, 1);
    put16(idx + 6, (unsigned)count);
    put16(idx + 8, 128);
    snprintf(path, sizeof path, "INDEX/%c.IDX", letter);
    unsigned len = 16u + 128u * (unsigned)count;
    put16(cat + 16 + 12 * l, (unsigned)count);
    put16(cat + 18 + 12 * l, 128);
    put32(cat + 20 + 12 * l, len);
    put32(cat + 24 + 12 * l, publish(path, idx, len));
  }
  uint8_t tunes[16 + 80 * 2] = "MDCU";
  put16(tunes + 4, 1);
  put16(tunes + 6, 2);
  put16(tunes + 8, 80);
  for (unsigned t = 1; t <= 2; t++) { /* tune 1 changes, tune 2 never */
    uint8_t ymr[80] = "MDCY", *e = tunes + 16 + 80 * (t - 1);
    char path[40];
    put16(ymr + 6, 50);
    ymr[16] = (uint8_t)('0' + (t == 1 ? tune_version : 0));
    snprintf(path, sizeof path, "MUSIC/%02u.YMR", t);
    e[0] = (uint8_t)t;
    put32(e + 4, sizeof ymr);
    put32(e + 8, publish(path, ymr, sizeof ymr));
  }
  put16(cat + 340, 2);
  put16(cat + 342, 80);
  put32(cat + 344, sizeof tunes);
  put32(cat + 348, publish("MUSIC/TUNES.IDX", tunes, sizeof tunes));
  publish("CATALOG.BIN", cat, sizeof cat);
}

/* ---- The menu: wants every game's files, as browsing them all would ---- */

static uint32_t now_ms;

static bool here(const char *path) {
  char p[300];
  snprintf(p, sizeof p, "%s/console/%s", CARD, path);
  return access(p, F_OK) == 0;
}

static void passes(int n) {
  console_arrival_t a;
  for (int i = 0; i < n; i++, now_ms += 20) console_sync_poll(now_ms, &a);
}

static void want_paths(const char *const *path, int n, int polls) {
  console_want_t w[CONSOLE_WANTS_MAX] = {0};
  for (int i = 0; i < n; i++) {
    hosted_t *h = on_host(path[i]);
    snprintf(w[i].path, sizeof w[i].path, "%s", path[i]);
    w[i].size = h->len;
    w[i].crc = crc32_update(0, h->data, h->len);
  }
  console_sync_wants(w, n);
  passes(polls);
  console_sync_wants(w, 0);
}

static void want_everything(void) {
  for (int i = 0; i < n_hosted; i++) {
    const char *p = hosted[i].path;
    if (strncmp(p, "INDEX", 5) != 0 && strcmp(p, "CATALOG.BIN") != 0 && !strstr(p, ".IDX")) {
      want_paths(&p, 1, 4);
    }
  }
}

/* Every file on the card under a name the host publishes is the host's. */
static int stale_files(void) {
  int stale = 0;
  for (int i = 0; i < n_hosted; i++) {
    char p[300];
    snprintf(p, sizeof p, "%s/console/%s", CARD, hosted[i].path);
    FILE *f = fopen(p, "rb");
    if (!f) continue;
    uint8_t *got = malloc(hosted[i].len + 1);
    size_t len = fread(got, 1, hosted[i].len + 1, f);
    if (len != hosted[i].len || memcmp(got, hosted[i].data, len) != 0) {
      fprintf(stderr, "stale on the card: %s\n", hosted[i].path);
      stale++;
    }
    free(got);
    fclose(f);
  }
  return stale;
}

static unsigned total_fetches(void) {
  unsigned n = 0;
  for (int i = 0; i < n_hosted; i++) n += hosted[i].fetches;
  return n;
}

static void power_on(uint64_t free_bytes) {
  card_free = free_bytes;
  console_sync_init(true);
  passes(200);
  CHECK(!console_sync_busy());
  CHECK(here("CATALOG.BIN") && here("INDEX/A.IDX") && here("MUSIC/TUNES.IDX"));
}

/* ---- The cases ---- */

#define A_GAMES 12
static int catalogue(game_t *g) {
  int n = 0;
  for (; n < A_GAMES; n++) g[n] = (game_t){0x10000001u + 0x01000000u * (unsigned)n, 'A', 1, 1, 0};
  g[n++] = (game_t){0x40000001u, 'B', 1, 1, 0};
  g[n++] = (game_t){0x41000001u, 'B', 1, 1, 0};
  return n;
}

static int case_fill(void) {
  game_t g[32];
  publish_all(1, g, catalogue(g), 1);
  power_on(1000ull * MB);
  want_everything();
  for (int i = 0; i < n_hosted; i++) {
    if (!strstr(hosted[i].path, ".IDX")) CHECK(here(hosted[i].path));
  }
  CHECK_EQ(stale_files(), 0);
  put_file(CARD, "/console/PLAY/32000001/D01.rw", "saves", 5);
  TEST_END();
}

/* After case_fill, on its card: the host corrects, moves and replaces. */
static int case_update(void) {
  game_t g[32];
  int n = catalogue(g);
  g[0].version = 2;                          /* the same game, another picture */
  g[1].set_version = 2;                      /* another .SET under its id */
  g[12].letter = 'A';                        /* a corrected title: B to A, */
  g[12].version = 2;                         /* with another picture */
  for (int i = 8; i < A_GAMES; i++) g[i].id += 0x20000000u; /* the last page's games replaced */
  publish_all(2, g, n, 2);                   /* and tune 1 */
  power_on(1000ull * MB);
  CHECK(here("GAME/12/12000001.PIC"));       /* what did not change stayed */
  CHECK(here("MUSIC/02.YMR"));
  want_everything();
  CHECK_EQ(stale_files(), 0);
  CHECK(here("GAME/40/40000001.PIC"));
  CHECK(here("TILE/A/01.TIL"));
  CHECK(here("MUSIC/01.YMR"));
  CHECK(here("PLAY/32000001/D01.rw"));
  TEST_END();
}

/* Under the margin and nothing old to remove: the menu says so, and stops. */
static int case_full(void) {
  game_t g[32];
  publish_all(1, g, catalogue(g), 1);
  power_on(20ull * MB);
  const char *page[] = {"GAME/10/10000001.PIC", "GAME/10/10000001.PLY", "GAME/10/10000001.TXT",
                        "MENU/01/01111110.MNU", "DISK/32/32222223.SET"};
  want_paths(page, 5, 10000); /* 200 s on one game's page */
  CHECK(console_sync_card_full());
  CHECK(console_sync_status() != NULL);
  for (int i = 0; i < 5; i++) CHECK(on_host(page[i])->fetches <= 1);
  unsigned before = total_fetches();
  const char *more[] = {"GAME/11/11000001.PIC", "GAME/12/12000001.PIC", "GAME/13/13000001.PIC"};
  want_paths(more, 3, 10000);
  CHECK_EQ(total_fetches(), before); /* no room: not even asked for */
  CHECK(!here("GAME/11/11000001.PIC"));
  TEST_END();
}

/* A full card gets out of it once other games have been looked at: what kept
 * it full is old by then, and goes for what is wanted now. */
static int case_recovers(void) {
  game_t g[32];
  publish_all(1, g, catalogue(g), 1);
  power_on(100ull * MB);
  const char *old = "GAME/10/10000001.PIC", *next = "GAME/11/11000001.PIC";
  want_paths(&old, 1, 4);
  console_sync_wrote(80u * MB); /* something else took the room */
  passes(400);                  /* the folders walked */
  want_paths(&next, 1, 400);
  CHECK(console_sync_card_full());
  CHECK(here(old) && !here(next));
  for (uint32_t id = 1; id <= 8; id++) console_sync_seen(id, false);
  want_paths(&next, 1, 4000);
  CHECK(!here(old) && here(next));
  CHECK_EQ(on_host(next)->fetches, 1);
  TEST_END();
}

/* Old files to remove: they go, what is on the screen stays, once. */
static int case_short(void) {
  game_t g[32];
  int n = catalogue(g);
  for (int i = 0; i < n; i++) g[i].big = MB;
  publish_all(1, g, n, 1);
  power_on(76ull * MB); /* 12 MB over the margin, 14 MB of pictures wanted */
  put_file(CARD, "/console/PLAY/32000001/D01.rw", "saves", 5);
  const char *played = "DISK/32/32222223.SET"; /* the first game's, played */
  want_paths(&played, 1, 4);
  console_sync_played(0x32222223u);
  char last[40] = "";
  for (int i = 0; i < n; i++) {
    const char *p = last;
    snprintf(last, sizeof last, "GAME/%02X/%08X.PIC", g[i].id >> 24, g[i].id);
    want_paths(&p, 1, 400);
    CHECK(here(last)); /* the one looked at is there, and stays */
    CHECK_EQ(on_host(last)->fetches, 1);
  }
  CHECK(!here("GAME/10/10000001.PIC")); /* the oldest went */
  CHECK(here(played)); /* as old, but kept */
  CHECK(!console_sync_card_full());
  CHECK(card_free >= 63ull * MB);
  CHECK(here("PLAY/32000001/D01.rw"));
  TEST_END();
}

/* A game opened, and one played, while the folders are walked for old files:
 * theirs stay. */
static int case_opened_meanwhile(void) {
  game_t g[32];
  int n = catalogue(g);
  publish_all(1, g, n, 1);
  power_on(1000ull * MB);
  want_everything();
  for (uint32_t id = 1; id <= 8; id++) console_sync_seen(id, false); /* all are old */
  console_sync_wrote(940u * MB); /* the card runs short: the walk starts */
  passes(100); /* half of it: GAME's folders seen */
  console_sync_seen(0x10000001u, false);
  console_sync_played(0x32222223u);
  for (uint32_t id = 11; id <= 16; id++) console_sync_seen(id, false); /* six after them */
  passes(100);
  CHECK(!here("GAME/11/11000001.PIC")); /* old files did go */
  CHECK(here("GAME/10/10000001.PIC"));
  CHECK(here("DISK/32/32222223.SET"));
  CHECK(!console_sync_card_full());
  TEST_END();
}

/* The card fails while the new list is compared: the update is not done, and
 * is once the card reads again. On case_fill's card. */
static int case_card_error(void) {
  game_t g[32];
  int n = catalogue(g);
  for (int i = 0; i < A_GAMES; i++) g[i].version = 2;
  publish_all(2, g, n, 1);
  bad_file = "INDEX/A.NEW";
  card_free = 1000ull * MB;
  console_sync_init(true);
  passes(400);
  CHECK(here("CATALOG.BIN") && on_host("CATALOG.BIN")->fetches == 1);
  CHECK(!console_sync_busy()); /* waiting to try again */
  CHECK(console_sync_new_pending()); /* the update is not over */
  bad_file = NULL;
  passes(4000); /* past the retry */
  want_everything();
  CHECK_EQ(stale_files(), 0);
  CHECK(here("GAME/1B/1B000001.PIC"));
  TEST_END();
}

/* A list, then the catalogue itself, open elsewhere when they are replaced:
 * neither passes for updated, and both are once they are let go. On
 * case_fill's card. */
static int case_held_file(void) {
  game_t g[32];
  int n = catalogue(g);
  for (int i = 0; i < A_GAMES; i++) g[i].version = 2;
  publish_all(2, g, n, 2);
  held_file = "INDEX/A.IDX";
  card_free = 1000ull * MB;
  console_sync_init(true);
  passes(400);
  CHECK_EQ(on_host("CATALOG.BIN")->fetches, 1);
  uint32_t serial = 0;
  CHECK(console_catalog_serial(&serial) && serial == 1); /* still the old one */
  held_file = NULL;
  lost_name = "INDEX/A.IDX";
  passes(2000);
  CHECK(console_catalog_serial(&serial) && serial == 1);
  lost_name = NULL;
  held_file = "MUSIC/TUNES.IDX";
  passes(2000);
  CHECK(console_catalog_serial(&serial) && serial == 1);
  held_file = "CATALOG.BIN";
  passes(2000);
  CHECK(console_catalog_serial(&serial) && serial == 1);
  held_file = NULL;
  passes(4000);
  CHECK(console_catalog_serial(&serial) && serial == 2);
  want_everything();
  CHECK_EQ(stale_files(), 0);
  TEST_END();
}

/* The newest homebrew's list, of one game, for the catalogue `serial`. */
static void publish_new(uint32_t serial) {
  uint8_t d[32 + 12] = "MDCN";
  put16(d + 4, 1);
  put16(d + 6, 1);
  put16(d + 8, 12);
  put32(d + 12, serial);
  put32(d + 32, 0x40000001u);
  put32(d + 36, 1765152000u);
  d[40] = 'B';
  put32(d + 16, crc32_update(0, d + 32, 12));
  publish("NEW.IDX", d, sizeof d);
}

/* How many times the list is said to arrive in `n` passes. */
static int new_arrivals(int n) {
  console_arrival_t a;
  int arrived = 0;
  for (int i = 0; i < n; i++, now_ms += 20) {
    if (console_sync_poll(now_ms, &a) && a.letter < 0 && strcmp(a.path, "NEW.IDX") == 0) arrived++;
  }
  return arrived;
}

/* A host without the list: asked for three times and no more, and the rest
 * is fetched as ever. */
static int case_no_new(void) {
  game_t g[32];
  publish_all(1, g, catalogue(g), 1);
  power_on(1000ull * MB);
  CHECK(console_sync_new_pending());
  CHECK_EQ(new_arrivals(10000), 1); /* said once: there is none */
  CHECK(!console_sync_new_pending());
  CHECK_EQ(new_asked, 3);
  CHECK(!console_new_valid());
  want_everything();
  CHECK_EQ(stale_files(), 0);
  TEST_END();
}

/* The list published with the next catalogue: fetched once, after it. */
static int case_new(void) {
  game_t g[32];
  publish_all(2, g, catalogue(g), 1);
  publish_new(2);
  card_free = 1000ull * MB;
  console_sync_init(true);
  CHECK_EQ(new_arrivals(10000), 1);
  CHECK_EQ(new_asked, 1);
  CHECK(console_new_valid());
  TEST_END();
}

/* Started again with the same catalogue: the card's is its own, not asked. */
static int case_new_kept(void) {
  game_t g[32];
  publish_all(2, g, catalogue(g), 1);
  publish_new(2);
  card_free = 1000ull * MB;
  console_sync_init(true);
  CHECK_EQ(new_arrivals(5000), 0);
  CHECK_EQ(new_asked, 0);
  CHECK(console_new_valid());
  TEST_END();
}

/* A list left behind by its catalogue is not shown, and right once the host
 * has the new one. */
static int case_new_behind(void) {
  game_t g[32];
  publish_all(3, g, catalogue(g), 1);
  publish_new(2);
  card_free = 1000ull * MB;
  console_sync_init(true);
  CHECK_EQ(new_arrivals(500), 0);
  CHECK_EQ(new_asked, 1);
  CHECK(!console_new_valid());
  publish_new(3);
  CHECK_EQ(new_arrivals(5000), 1);
  CHECK_EQ(new_asked, 2);
  CHECK(console_new_valid());
  TEST_END();
}

/* A bundle of one id's files, on the host and in its place in the list. */
static console_want_t one_bundle(uint8_t *list, int place, const char *dir, uint32_t id,
                                 const char *const *ext, unsigned n) {
  uint8_t b[16 + 3 * (20 + 64)] = "MDCB";
  put16(b + 4, 1);
  put16(b + 6, n);
  for (unsigned i = 0; i < n; i++) {
    char path[40];
    snprintf(path, sizeof path, "%s/%02X/%08X.%s", dir, id >> 24, id, ext[i]);
    hosted_t *h = on_host(path);
    uint8_t *e = b + 16 + 20 * i;
    put32(e, id);
    put32(e + 4, 16 + n * 20 + 64 * i);
    put16(e + 8, 64);
    put16(e + 10, 64);
    put32(e + 12, crc32_update(0, h->data, h->len));
    e[16] = (uint8_t)(strcmp(ext[i], "MNU") == 0 ? 3 : strcmp(ext[i], "SET") == 0 ? 4 : i);
    memcpy(b + 16 + n * 20 + 64 * i, h->data, 64);
  }
  unsigned len = 16 + n * (20 + 64);
  console_want_t w = {.size = len, .crc = crc32_update(0, b, len)};
  char path[40];
  unsigned first = place < 256 ? (unsigned)place : place < 320 ? (unsigned)(place - 256) * 4 : 0;
  snprintf(w.path, sizeof w.path, "%s/%02X/BUNDLE.BND", dir, first);
  console_bundle_host_path(w.path, w.crc, path);
  publish(path, b, len);
  uint8_t *e = list + 32 + 12 * place;
  put32(e, w.size);
  put32(e + 4, w.crc);
  put16(e + 8, n);
  return w;
}

/* The bundles of one game's files: its own, its menu's and its disk set's. */
static void publish_bundles(const game_t *g, uint32_t serial, console_want_t w[3]) {
  static const char *const k_game[] = {"PIC", "PLY", "TXT"}, *const k_menu[] = {"MNU"},
                    *const k_set[] = {"SET"};
  uint8_t d[32 + 321 * 12] = "MDCX";
  uint32_t menu = g->id ^ 0x11111111u, set = g->id ^ 0x22222222u;
  w[0] = one_bundle(d, (int)(g->id >> 24), "GAME", g->id, k_game, 3);
  w[1] = one_bundle(d, 256 + (int)(menu >> 26), "MENU", menu, k_menu, 1);
  w[2] = one_bundle(d, 320, "DISK", set, k_set, 1);
  put16(d + 4, 1);
  put16(d + 6, 321);
  put16(d + 8, 12);
  put32(d + 12, serial);
  put32(d + 16, crc32_update(0, d + 32, 321 * 12));
  publish("BUNDLES.IDX", d, sizeof d);
}

static bool have_in(const char *dir, uint32_t id, const char *ext) {
  console_want_t w = {0};
  snprintf(w.path, sizeof w.path, "%s/%02X/%08X.%s", dir, id >> 24, id, ext);
  return console_sync_have(&w, true);
}
static bool have(uint32_t id, const char *ext) { return have_in("GAME", id, ext); }
/* A game's menu and disk set. */
static bool have_rest(uint32_t id) {
  return have_in("MENU", id ^ 0x11111111u, "MNU") && have_in("DISK", id ^ 0x22222222u, "SET");
}

/* A bundle fetched from its place on the host to its place on the card: its
 * files are there, and none is fetched on its own. */
static int case_bundle(void) {
  game_t g[32];
  publish_all(1, g, catalogue(g), 1);
  console_want_t w[3];
  publish_bundles(&g[3], 1, w);
  card_free = 1000ull * MB;
  console_sync_init(true);
  CHECK_EQ(console_sync_bundles(), -1);
  passes(200);
  CHECK_EQ(console_sync_bundles(), 1);
  CHECK(!have(g[3].id, "PIC"));
  console_sync_wants(w, 3);
  passes(12);
  CHECK(here("GAME/13/BUNDLE.BND"));
  CHECK(have_rest(g[3].id) && !have_rest(g[4].id));
  CHECK(have(g[3].id, "PIC") && have(g[3].id, "PLY") && have(g[3].id, "TXT"));
  CHECK(!have(g[4].id, "PIC"));
  want_everything();
  CHECK_EQ(on_host("GAME/13/13000001.PIC")->fetches, 0);
  CHECK_EQ(on_host("GAME/14/14000001.PIC")->fetches, 1);
  CHECK_EQ(on_host("BUNDLES.IDX")->fetches, 1);
  CHECK_EQ(stale_files(), 0);
  TEST_END();
}

/* On case_bundle's card, a newer catalogue corrects the picture and the play
 * screen of the game in the bundle, and the host has no bundles for it. The
 * files that changed are gone from the bundle and come on their own. */
static int case_bundle_update(void) {
  game_t g[32];
  int n = catalogue(g);
  g[3].version = 2;
  g[3].set_version = 2;
  publish_all(2, g, n, 1);
  card_free = 1000ull * MB;
  console_sync_init(true);
  passes(200);
  CHECK_EQ(console_sync_bundles(), 0);
  CHECK(here("GAME/13/BUNDLE.BND"));
  CHECK(!have(g[3].id, "PIC") && !have(g[3].id, "PLY") && !have(g[3].id, "TXT"));
  CHECK(!have_in("MENU", g[3].id ^ 0x11111111u, "MNU"));
  CHECK(!have_in("DISK", g[3].id ^ 0x22222222u, "SET"));
  want_everything();
  CHECK_EQ(on_host("GAME/13/13000001.PIC")->fetches, 1);
  CHECK_EQ(stale_files(), 0);
  TEST_END();
}

/* On case_bundle's card, the bundle can never be read (or not even opened)
 * when an update has old files to drop from it: it is deleted, and its files
 * come again. While it cannot be deleted either, the update waits. */
static int bundle_error(const char **fails) {
  game_t g[32];
  int n = catalogue(g);
  g[3].version = 2;
  publish_all(2, g, n, 1);
  *fails = held_file = "GAME/13/BUNDLE.BND";
  card_free = 1000ull * MB;
  console_sync_init(true);
  passes(400);
  CHECK(!console_sync_current());
  held_file = NULL;
  passes(4000); /* past the retry */
  CHECK(console_sync_current());
  CHECK(!here("GAME/13/BUNDLE.BND"));
  *fails = NULL;
  CHECK(!have(g[3].id, "PIC"));
  want_everything();
  CHECK_EQ(on_host("GAME/13/13000001.PIC")->fetches, 1);
  CHECK_EQ(stale_files(), 0);
  TEST_END();
}
static int case_bundle_no_open(void) { return bundle_error(&lost_open); }
static int case_bundle_no_read(void) { return bundle_error(&lost_directory); }
/* A game new to its letter (moved from another): its file in the bundle is the
 * one listed, so it stays. On a card of its own. */
static int case_bundle_moved(void) {
  game_t g[32];
  int n = catalogue(g);
  publish_all(1, g, n, 1);
  console_want_t w[3];
  publish_bundles(&g[3], 1, w);
  power_on(1000ull * MB);
  console_sync_wants(w, 3);
  passes(12);
  CHECK(have(g[3].id, "PIC"));
  TEST_END();
}
static int case_bundle_moved_on(void) {
  game_t g[32];
  int n = catalogue(g);
  g[3].letter = 'B';
  publish_all(2, g, n, 1);
  power_on(1000ull * MB);
  CHECK(have(g[3].id, "PIC") && have(g[3].id, "TXT"));
  TEST_END();
}

/* Single files, by the setting: the list is not asked for, until it is
 * changed back. */
static int case_no_bundles(void) {
  game_t g[32];
  publish_all(1, g, catalogue(g), 1);
  console_want_t w[3];
  publish_bundles(&g[3], 1, w);
  card_free = 1000ull * MB;
  console_sync_init(true);
  console_sync_set_bundles(false);
  passes(5000);
  CHECK_EQ(console_sync_bundles(), 0);
  CHECK_EQ(on_host("BUNDLES.IDX")->fetches, 0);
  console_sync_set_bundles(true);
  passes(10);
  CHECK_EQ(console_sync_bundles(), 1);
  TEST_END();
}

static int case_look_ahead(void) {
  game_t g[32];
  publish_all(1, g, catalogue(g), 1);
  power_on(100ull * MB);
  CHECK(!console_sync_low_space());
  console_sync_wrote(32u * MB); /* 68 MB: over the margin, under it and 8 MB */
  CHECK(console_sync_low_space());
  CHECK(!console_sync_card_full());
  TEST_END();
}

static int run(const char *name, int (*test)(void), bool new_card) {
  if (new_card && system("rm -rf " CARD) != 0) return 1;
  printf("%s: ", name);
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    int failed = test();
    fflush(stdout);
    _exit(failed);
  }
  int status = 0;
  waitpid(pid, &status, 0);
  return status != 0;
}

int main(void) {
  int failed = run("an empty card filled", case_fill, true);
  failed |= run("a changed catalogue", case_update, false);
  failed |= run("an empty card filled again", case_fill, true);
  failed |= run("a card error in an update", case_card_error, false);
  failed |= run("an empty card filled once more", case_fill, true);
  failed |= run("a file held open in an update", case_held_file, false);
  failed |= run("a full card", case_full, true);
  failed |= run("a full card recovers", case_recovers, true);
  failed |= run("a card short of space", case_short, true);
  failed |= run("a game opened meanwhile", case_opened_meanwhile, true);
  failed |= run("room for look-ahead", case_look_ahead, true);
  failed |= run("no new homebrew's list", case_no_new, true);
  failed |= run("the new homebrew's list", case_new, false);
  failed |= run("the list kept", case_new_kept, false);
  failed |= run("the list behind its catalogue", case_new_behind, false);
  failed |= run("a bundle", case_bundle, true);
  failed |= run("a bundle's files corrected", case_bundle_update, false);
  failed |= run("a bundle again", case_bundle, true);
  failed |= run("a bundle that cannot be opened in an update", case_bundle_no_open, false);
  failed |= run("a bundle once more", case_bundle, true);
  failed |= run("a bundle that cannot be read in an update", case_bundle_no_read, false);
  failed |= run("a bundle, its game moves", case_bundle_moved, true);
  failed |= run("a bundle, its game moved", case_bundle_moved_on, false);
  failed |= run("bundles off and on", case_no_bundles, true);
  return failed;
}
