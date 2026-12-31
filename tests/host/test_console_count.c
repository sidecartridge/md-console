// units: rp/src/console_count.c rp/src/console_content.c rp/src/console_bundle.c rp/src/console_inflate.c rp/src/crc32.c
/* How much of the catalogue is on the card (console_count.c) against a card of
 * the computer's files, counted here another way: file by file from the
 * games. An empty card, one half filled, files arriving at any moment of the
 * count, shared menus and sets, a whole card, files deleted under it, and a
 * memory too small; every file and folder it opens is closed. */
#define DIR HOST_DIR /* the computer's; FatFs has a DIR of its own */
#include <dirent.h>
#undef DIR
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "console_content.h"
#include "console_count.h"
#include "ff.h"
#include "test.h"

#define CARD "build/count_card"
unsigned int __rom_in_ram_start__[0x4000];

static int s_open; /* files and folders open now */
static void host_path(const char *path, char *out) { snprintf(out, 300, "%s%s", CARD, path); }

FRESULT f_open(FIL *fp, const char *path, BYTE mode) {
  char p[300];
  host_path(path, p);
  fp->host = fopen(p, mode & FA_WRITE ? "wb" : "rb");
  s_open += fp->host != NULL;
  return fp->host ? FR_OK : FR_NO_FILE;
}
FRESULT f_read(FIL *fp, void *buff, UINT btr, UINT *br) {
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
  s_open--;
  fclose(fp->host);
  return FR_OK;
}
FRESULT f_stat(const char *path, FILINFO *fno) {
  (void)fno;
  char p[300];
  host_path(path, p);
  return access(p, F_OK) == 0 ? FR_OK : FR_NO_FILE;
}
FRESULT f_unlink(const char *path) { (void)path; return FR_NO_FILE; }
FRESULT f_rename(const char *from, const char *to) { (void)from; (void)to; return FR_NO_FILE; }
FRESULT f_opendir(DIR *dp, const char *path) {
  char p[300];
  host_path(path, p);
  dp->host = opendir(p);
  s_open += dp->host != NULL;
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
  s_open--;
  closedir(dp->host);
  return FR_OK;
}

/* ---- The catalogue: 100 games in A, 3 in B, 1 in 0 ---- */

#define GAMES 104
typedef struct {
  uint32_t id, menu, set;
  char letter;
  int k, count; /* its place in its letter, and the letter's games */
  uint8_t flags;
} a_game_t;
static a_game_t games[GAMES];

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v & 0xFFFF); put16(p + 2, v >> 16); }

static void put_file(const char *path, const void *data, unsigned len) {
  char p[300];
  snprintf(p, sizeof p, "%s/console/%s", CARD, path);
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

static void make_lists(void) {
  int n = 0;
  for (int l = 0; l < 27; l++) {
    static uint8_t idx[16 + 128 * 100];
    int count = l == 0 ? 1 : l == 1 ? 100 : l == 2 ? 3 : 0;
    char letter = l == 0 ? '0' : (char)('A' + l - 1), path[40];
    memset(idx, 0, sizeof idx);
    memcpy(idx, "MDCI", 4);
    put16(idx + 4, 2);
    put16(idx + 6, (unsigned)count);
    put16(idx + 8, 128);
    for (int k = 0; k < count; k++, n++) {
      a_game_t *g = &games[n];
      g->id = 0x9E3779B1u * (unsigned)(n + 1);
      g->menu = 0x85EBCA77u * (unsigned)(n / 3 + 1); /* three games a menu */
      g->set = 0xC2B2AE3Du * (unsigned)(n / 2 + 1);  /* two a set */
      g->letter = letter;
      g->k = k;
      g->count = count;
      g->flags = (uint8_t)(3 | (n % 10 ? 8 : 0) | (n % 7 ? 0 : 16) | (n % 4 ? 32 : 0) |
                           (n % 5 ? 64 : 0) | (n % 9 ? 0 : 128));
      uint8_t *r = idx + 16 + 128 * k;
      put32(r, g->id);
      snprintf((char *)r + 4, 40, "Game %d", n);
      r[91] = g->flags;
      put32(r + 92, g->menu);
      put32(r + 100, g->set);
      for (int c = 104; c < 128; c += 4) put32(r + c, 1);
      if (n % 10 == 0 || k == 8) put32(r + 112, 0); /* no title screen, no tile */
    }
    snprintf(path, sizeof path, "INDEX/%c.IDX", letter);
    put_file(path, idx, 16u + 128u * (unsigned)count);
  }
}

/* A game's files, but its disks; 0 when it has no such file. */
static bool file_of(const a_game_t *g, int f, char *path, uint32_t *size) {
  uint32_t id = f == 3 ? g->menu : f == 4 ? g->set : g->id;
  static const char *const k_ext[] = {"PIC", "PLY", "TXT", "MNU", "SET"};
  static const uint8_t k_flags[] = {8, 16, 64 | 128, 32, 0xFF};
  if (f == 5) {
    int first = g->k / 8 * 8, entries = g->count - first < 8 ? g->count - first : 8;
    snprintf(path, 40, "TILE/%c/%02d.TIL", g->letter, g->k / 8);
    *size = 16u + 1604u * (unsigned)entries;
    return (g - games) % 10 != 0 && g->k != 8;
  }
  snprintf(path, 40, "%s/%02X/%08X.%s", f == 3 ? "MENU" : f == 4 ? "DISK" : "GAME", id >> 24, id, k_ext[f]);
  *size = f == 2 ? 358 : f == 4 ? 48 : 32048;
  return g->flags & k_flags[f];
}

static char bundled[40][40]; /* files that are in a bundle */
static int n_bundled;

/* A bundle of these games' files `f` (the reader looks at the directory only),
 * the first of them replaced by a newer catalogue. */
static void put_bundle(const char *path, int f, int from, int n) {
  static uint8_t d[16 + 20 * 40];
  memset(d, 0, sizeof d);
  memcpy(d, "MDCB", 4);
  put16(d + 4, 1);
  put16(d + 6, (unsigned)n);
  for (int i = 0; i < n; i++) {
    const a_game_t *g = &games[from + i];
    uint8_t *e = d + 16 + 20 * i;
    put32(e, f == 3 ? g->menu : f == 4 ? g->set : g->id);
    e[16] = (uint8_t)f;
    e[17] = i == 0 ? 255 : 0;
    uint32_t size;
    if (i && file_of(g, f, bundled[n_bundled], &size)) n_bundled++;
  }
  put_file(path, d, 16u + 20u * (unsigned)n);
}

static bool here(const char *path) {
  for (int i = 0; i < n_bundled; i++) {
    if (strcmp(bundled[i], path) == 0) return true;
  }
  char p[300];
  snprintf(p, sizeof p, "%s/console/%s", CARD, path);
  return access(p, F_OK) == 0;
}

/* The same figures the long way: every file looked for, each once. */
static void reference(console_count_t *c) {
  static char seen[GAMES * 6][40];
  int n = 0;
  memset(c, 0, sizeof *c);
  for (int i = 0; i < GAMES; i++) {
    bool whole = true;
    for (int f = 0; f < 6; f++) {
      char path[40];
      uint32_t size;
      if (!file_of(&games[i], f, path, &size)) continue;
      whole &= here(path);
      bool twice = false;
      for (int s = 0; s < n; s++) twice |= strcmp(seen[s], path) == 0;
      if (twice) continue;
      strcpy(seen[n++], path);
      c->bytes += size;
      if (here(path)) c->bytes_here += size;
    }
    c->games++;
    c->games_here += whole;
  }
}

static void arrive(const char *path, bool told) {
  put_file(path, "x", 1);
  if (told) console_count_arrived(path);
}

static uint32_t mem[8000];
static uint32_t now_ms;

static int count_up(void) {
  int steps = 0;
  while (!console_count() && !console_count_too_big() && steps < 5000) {
    console_count_step(now_ms += 20);
    CHECK_EQ(s_open, 0);
    steps++;
  }
  return steps;
}

static void check_figures(int line) {
  console_count_t want;
  const console_count_t *got = console_count();
  reference(&want);
  if (!got || got->games != want.games || got->games_here != want.games_here ||
      got->bytes != want.bytes || got->bytes_here != want.bytes_here) {
    fprintf(stderr, "line %d: %u of %u games, %u of %u bytes, expected %u of %u, %u of %u\n", line,
            got ? got->games_here : 0, got ? got->games : 0, got ? got->bytes_here : 0,
            got ? got->bytes : 0, want.games_here, want.games, want.bytes_here, want.bytes);
    CHECK(false);
  }
}

static void check_bytes(int line) {
  console_count_t want;
  reference(&want);
  if (console_count()->bytes_here != want.bytes_here) {
    fprintf(stderr, "line %d: %u bytes, expected %u\n", line, console_count()->bytes_here,
            want.bytes_here);
    CHECK(false);
  }
}

/* The file `n` of all the games' files, one after another. */
static bool nth(int n, char *path) {
  uint32_t size;
  return file_of(&games[n / 6], n % 6, path, &size);
}

int main(void) {
  char path[40], letter;
  int pos;
  if (system("rm -rf " CARD) != 0) return 1;
  console_content_init("/console");
  make_lists();
  uint8_t tunes[16 + 80 * 3] = "MDCU";
  put16(tunes + 4, 1);
  put16(tunes + 6, 3);
  put16(tunes + 8, 80);
  for (int t = 0; t < 3; t++) {
    tunes[16 + 80 * t] = (uint8_t)(t + 1);
    put32(tunes + 16 + 80 * t + 4, 1000u * (unsigned)(t + 1));
  }
  put_file("MUSIC/TUNES.IDX", tunes, sizeof tunes);
  put_file("MUSIC/02.YMR", "x", 1);

  /* An empty card. */
  console_count_open(mem, sizeof mem);
  CHECK(!console_count());
  count_up();
  check_figures(__LINE__);
  CHECK_EQ(console_count()->games_here, 0);
  CHECK(console_count_tunes_ready());
  CHECK_EQ(console_count_tunes()->tunes, 3);
  CHECK_EQ(console_count_tunes()->tunes_here, 1);
  CHECK_EQ(console_count_tunes()->tune_bytes, 6000);
  CHECK_EQ(console_count_tunes()->tune_bytes_here, 2000);

  /* Files arrive: their bytes at once (a tile page's with the next lap), the
   * games with the next lap. */
  uint32_t before = console_count()->bytes_here;
  file_of(&games[1], 0, path, &before);
  arrive(path, true);
  CHECK_EQ(console_count()->bytes_here, 32048);
  console_count_arrived(path); /* told twice: counted once */
  CHECK_EQ(console_count()->bytes_here, 32048);
  for (int n = 0; n < 150; n++) {
    if (nth(n, path)) arrive(path, true);
  }
  for (int i = 0; i < 1100; i++) console_count_step(now_ms += 20);
  check_figures(__LINE__);
  CHECK(console_count()->games_here > 0 && console_count()->games_here < GAMES);
  arrive("MUSIC/01.YMR", true);
  for (int i = 0; i < 10; i++) console_count_step(now_ms += 20);
  CHECK_EQ(console_count_tunes()->tunes_here, 2);

  /* A game's place, by its id. */
  CHECK(console_count_find(games[50].id, &letter, &pos));
  CHECK(letter == games[50].letter && pos == games[50].k);
  CHECK(console_count_find(games[0].id, &letter, &pos));
  CHECK(letter == '0' && pos == 0);
  CHECK(console_count_find(games[1].id, &letter, &pos));
  CHECK(letter == 'A' && pos == 0);
  CHECK(console_count_find(games[103].id, &letter, &pos));
  CHECK(letter == 'B' && pos == 2);
  CHECK(!console_count_find(0x12345678, &letter, &pos));

  /* Counted again from nothing, a file arriving at each step, in folders not
   * yet listed, being listed and listed before. */
  int next = 150, percent = 0;
  console_count_again();
  CHECK(!console_count());
  for (int steps = 0; steps < 5000 && !console_count(); steps++) {
    console_count_step(now_ms += 20);
    int p = console_count_percent();
    if (!console_count()) CHECK(p >= percent && p <= 100);
    percent = p;
    if (steps % 2 == 0 && next < 550 && nth(next++, path)) arrive(path, true);
  }
  CHECK_EQ(next, 550);
  for (int i = 0; i < 1100; i++) console_count_step(now_ms += 20);
  check_figures(__LINE__);

  /* Files no game lists (left by an older catalogue), and disks, add nothing. */
  arrive("GAME/12/12345678.PIC", true);
  arrive("MENU/12/12345678.MNU", true);
  arrive("DISK/12/12345678.D01", true);
  check_figures(__LINE__);
  console_count_again();
  count_up();
  check_figures(__LINE__);

  /* The whole card; then as the walk's mark says it, with no folder listed. */
  for (int n = 0; n < GAMES * 6; n++) {
    if (nth(n, path)) arrive(path, true);
  }
  for (int i = 0; i < 1100; i++) console_count_step(now_ms += 20);
  check_figures(__LINE__);
  CHECK_EQ(console_count()->games_here, GAMES);
  CHECK_EQ(console_count()->bytes_here, console_count()->bytes);
  file_of(&games[20], 5, path, &before); /* a tile page gone: its games are not whole */
  char gone[300];
  snprintf(gone, sizeof gone, "%s/console/%s", CARD, path);
  CHECK(unlink(gone) == 0);
  console_count_again();
  count_up();
  check_figures(__LINE__);
  CHECK(console_count()->games_here < GAMES);
  arrive(path, true);
  console_count_again();
  count_up();
  check_figures(__LINE__);

  /* Files the cache deletes for room, at any moment of a count and after it. */
  for (int round = 0; round < 2; round++) {
    if (round) console_count_again();
    for (int n = round * 40; n < round * 40 + 40; n++) {
      if (n % 6 == 5 || !nth(n, path) || !here(path)) continue;
      snprintf(gone, sizeof gone, "%s/console/%s", CARD, path);
      CHECK(unlink(gone) == 0);
      char top[5] = {path[0], path[1], path[2], path[3]};
      console_count_gone(top, path + 8);
      console_count_gone(top, path + 8); /* told twice: once */
      if (!round) check_bytes(__LINE__);
      for (int i = 0; round && i < 20; i++) console_count_step(now_ms += 20);
    }
    for (int i = 0; i < 2300; i++) console_count_step(now_ms += 20);
    check_figures(__LINE__);
  }

  /* Files deleted, then back, a few steps apart, so some come behind a lap that
   * is running: the bytes end right, and arrivals never take them back. */
  for (int n = 80; n < GAMES * 6; n++) {
    if (n % 6 == 5 || !nth(n, path) || !here(path)) continue;
    snprintf(gone, sizeof gone, "%s/console/%s", CARD, path);
    CHECK(unlink(gone) == 0);
    char top[5] = {path[0], path[1], path[2], path[3]};
    console_count_gone(top, path + 8);
    for (int i = 0; i < 7; i++) console_count_step(now_ms += 20);
  }
  for (int i = 0; i < 2300; i++) console_count_step(now_ms += 20);
  check_figures(__LINE__);
  uint32_t was = console_count()->bytes_here;
  for (int n = 0; n < GAMES * 6; n++) {
    if (!nth(n, path) || here(path)) continue;
    arrive(path, true);
    for (int i = 0; i < 7; i++) {
      console_count_step(now_ms += 20);
      CHECK(console_count()->bytes_here >= was);
      was = console_count()->bytes_here;
    }
  }
  for (int i = 0; i < 2300; i++) console_count_step(now_ms += 20);
  check_figures(__LINE__);
  CHECK_EQ(console_count()->games_here, GAMES);

  /* Files in bundles: arriving while the figures are up, then from the start. */
  if (system("rm -rf " CARD "/console/GAME " CARD "/console/MENU " CARD "/console/DISK") != 0) return 1;
  console_count_again();
  count_up();
  check_figures(__LINE__);
  arrive("GAME/51/BUNDLE.BND", false);
  put_bundle("GAME/51/BUNDLE.BND", 0, 11, 9);
  console_count_arrived("GAME/51/BUNDLE.BND");
  put_bundle("MENU/A4/BUNDLE.BND", 3, 20, 14);
  console_count_arrived("MENU/A4/BUNDLE.BND");
  put_bundle("DISK/00/BUNDLE.BND", 4, 40, 13);
  console_count_arrived("DISK/00/BUNDLE.BND");
  CHECK(n_bundled > 20);
  check_bytes(__LINE__);
  file_of(&games[12], 0, path, &before); /* in the bundle too: counted once */
  arrive(path, true);
  for (int i = 0; i < 2300; i++) console_count_step(now_ms += 20);
  check_figures(__LINE__);
  console_count_again();
  count_up();
  check_figures(__LINE__);

  /* A memory too small says so, writes nowhere else and gives no figures. */
  mem[7999] = 0xA5A5A5A5u;
  for (uint32_t words = 1090; words < 1250; words += 7) {
    mem[words] = 0xA5A5A5A5u;
    console_count_open(mem, words * 4);
    count_up();
    CHECK(console_count_too_big());
    CHECK(!console_count());
    CHECK_EQ(mem[words], 0xA5A5A5A5u);
  }
  /* The smallest that is enough gives the right figures. */
  uint32_t enough = 1090;
  do console_count_open(mem, ++enough * 4), count_up();
  while (console_count_too_big() && enough < 2000);
  check_figures(__LINE__);
  console_count_close();
  console_count_step(now_ms);
  console_count_arrived("GAME/12/12345678.PIC");
  TEST_END();
}
