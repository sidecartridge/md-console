// units: rp/src/console_bundle.c rp/src/console_inflate.c rp/src/console_content.c rp/src/crc32.c
/* The content's bundles, read by console_bundle.c and console_inflate.c,
 * unchanged, from files tools/make_sample.py's writers made (bundle_fixture.py,
 * run by the Makefile): every file of a card that has only bundles is the one
 * published on its own; a file a newer catalogue replaced is gone and the
 * others stay; the unpacker takes every kind of block, refuses cut and
 * damaged streams, and writes nowhere else. */
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "console_bundle.h"
#include "console_content.h"
#include "console_inflate.h"
#include "crc32.h"
#include "ff.h"
#include "test.h"

#define ROOT "build/bundle_fixture"
static const char *s_root;
unsigned int __rom_in_ram_start__[0x4000];

FRESULT f_open(FIL *fp, const char *path, BYTE mode) {
  char p[300];
  snprintf(p, sizeof p, "%s/%s%s", ROOT, s_root, path);
  fp->host = fopen(p, mode & FA_WRITE ? "rb+" : "rb");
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
FRESULT f_close(FIL *fp) { return fclose(fp->host) == 0 ? FR_OK : FR_DISK_ERR; }
FRESULT f_stat(const char *path, FILINFO *fno) { (void)path; (void)fno; return FR_NO_FILE; }
FRESULT f_unlink(const char *path) { (void)path; return FR_NO_FILE; }
FRESULT f_opendir(DIR *dp, const char *path) { (void)dp; (void)path; return FR_NO_PATH; }
FRESULT f_readdir(DIR *dp, FILINFO *fno) { (void)dp; (void)fno; return FR_NO_FILE; }
FRESULT f_closedir(DIR *dp) { (void)dp; return FR_OK; }

static unsigned slurp(const char *name, uint8_t *to, unsigned max) {
  char p[300];
  snprintf(p, sizeof p, "%s/%s", ROOT, name);
  FILE *f = fopen(p, "rb");
  if (!f) return 0;
  unsigned n = (unsigned)fread(to, 1, max, f);
  fclose(f);
  return n;
}

/* ---- A file, on its own and from its bundle ---- */

static void same(const char *dir, uint32_t id, const char *ext, uint32_t crc, unsigned size) {
  static uint8_t loose[40000], unpacked[40000];
  char name[64];
  snprintf(name, sizeof name, "loose/console/%s/%02X/%08X.%s", dir, id >> 24, id, ext);
  CHECK_EQ(slurp(name, loose, sizeof loose), size);
  CHECK(console_bundle_has(dir, id, ext));
  CHECK(console_bundle_has_file(name + strlen("loose/console/")));
  const console_piece_t all = {0, size, unpacked};
  memset(unpacked, 0xEE, sizeof unpacked);
  CHECK(console_bundle_read(dir, id, ext, &all, 1));
  CHECK(memcmp(loose, unpacked, size) == 0);
  CHECK_EQ(unpacked[size], 0xEE);
  CHECK_EQ(crc32_update(0, unpacked, size), crc);
  /* Two pieces with a gap, and across the window's edges. */
  if (size < 3000) return;
  const console_piece_t two[2] = {{0, 48, unpacked}, {1000, 1500, unpacked + 100}};
  memset(unpacked, 0xEE, sizeof unpacked);
  CHECK(console_bundle_read(dir, id, ext, two, 2));
  CHECK(memcmp(loose, unpacked, 48) == 0 && memcmp(loose + 1000, unpacked + 100, 1500) == 0);
  CHECK_EQ(unpacked[48], 0xEE);
  CHECK_EQ(unpacked[1600], 0xEE);
  const console_piece_t past = {size - 10, 20, unpacked};
  CHECK(!console_bundle_read(dir, id, ext, &past, 1));
}

static void every_file(void) {
  s_root = "card";
  console_game_t g;
  int n = console_index_count('G');
  CHECK_EQ(n, 40);
  for (int k = 0; k < n; k++) {
    CHECK(console_index_record('G', (unsigned)k, &g));
    same("GAME", g.id, "PIC", g.crc[CONSOLE_CRC_PIC], 32048);
    if (g.crc[CONSOLE_CRC_PLY]) same("GAME", g.id, "PLY", g.crc[CONSOLE_CRC_PLY], 32048);
    CHECK_EQ(console_bundle_has("GAME", g.id, "PLY"), g.crc[CONSOLE_CRC_PLY] != 0);
    same("GAME", g.id, "TXT", g.crc[CONSOLE_CRC_TXT], 358);
    same("MENU", g.menu_id, "MNU", g.crc[CONSOLE_CRC_MNU], 32048);
    same("DISK", g.set_id, "SET", g.set_crc, 80);
  }
  CHECK(!console_bundle_has("GAME", 0x51000001u, "PIC"));
  CHECK(!console_bundle_has("GAME", 0x53000001u, "PIC")); /* no such bundle */
  CHECK(!console_bundle_has("DISK", g.set_id, "D01"));
  CHECK(!console_bundle_has_file("TILE/G/00.TIL"));
  CHECK(!console_bundle_has_file("MUSIC/01.YMR"));

  /* Through the reader the menu uses: a card with bundles alone. */
  static uint8_t rows[120 * CONSOLE_PIC_ROW_BYTES], loose[40000];
  uint16_t pal[16];
  console_roles_t roles;
  char text[CONSOLE_TEXT_LINES][CONSOLE_TEXT_LINE + 1];
  console_set_t set;
  CHECK(console_index_record('G', 1, &g));
  CHECK(console_picture_load(g.id, "PIC", 0, 120, rows, pal, &roles));
  slurp("loose/console/GAME/51/51010301.PIC", loose, sizeof loose);
  CHECK(memcmp(rows, loose + 48, sizeof rows) == 0);
  CHECK_EQ(console_description_load(g.id, text), 1);
  CHECK(strcmp(text[0], "The text of game 1.") == 0);
  CHECK(console_set_load(g.set_id, &set));
  CHECK_EQ(set.disks, 2);
  CHECK(strcmp(set.disk[1].label, "Disk 1 B") == 0 && set.disk[1].writes);
}

/* ---- The list, and the names ---- */

static void the_list(void) {
  s_root = "card";
  CHECK(console_bundles_valid());
  console_bundle_t b;
  int there = 0;
  char host[32];
  static uint8_t data[600000];
  for (int k = 0; k < CONSOLE_BUNDLES; k++) {
    if (!console_bundles_entry(k, &b)) continue;
    there++;
    char name[80];
    console_bundle_host_path(b.path, b.crc, host);
    snprintf(name, sizeof name, "loose/console/%s", host);
    unsigned n = slurp(name, data, sizeof data);
    CHECK_EQ(n, b.size);
    CHECK_EQ(crc32_update(0, data, n), b.crc);
    CHECK(console_bundle_is(b.path));
    console_bundle_list_t l;
    uint32_t id;
    const char *ext;
    unsigned files = 0;
    CHECK(console_bundle_list(b.path, &l));
    while (console_bundle_next(&l, &id, &ext)) files++;
    CHECK_EQ(files, b.files);
    CHECK_EQ(console_bundle_files_in(&b), b.files);
    CHECK_EQ(console_bundle_index(b.path), k);
  }
  CHECK_EQ(there, 2 + 3 + 1); /* 51, 52; A0..A3, A4..A7, A8; the sets */
  CHECK(!console_bundles_entry(0, &b));
  CHECK(console_bundles_entry(320, &b));
  CHECK(strcmp(b.path, "DISK/00/BUNDLE.BND") == 0 && b.shards == 0);
  CHECK(console_bundles_entry(256 + 0xA4 / 4, &b));
  CHECK(strcmp(b.path, "MENU/A4/BUNDLE.BND") == 0 && b.shards == 4);
  CHECK(console_bundle_covers("MENU/A4/BUNDLE.BND", "MENU/A7/A7123456.MNU"));
  CHECK(!console_bundle_covers("MENU/A4/BUNDLE.BND", "MENU/A8/A8123456.MNU"));
  CHECK(!console_bundle_covers("GAME/A4/BUNDLE.BND", "MENU/A4/A4123456.MNU"));
  CHECK(console_bundle_covers("DISK/00/BUNDLE.BND", "DISK/F1/F1123456.SET"));
  CHECK(!console_bundle_is("GAME/51/51000000.PIC"));
  CHECK_EQ(console_bundle_index("GAME/51/51000000.PIC"), 0x51);
  CHECK_EQ(console_bundle_index("MENU/A7/A7123456.MNU"), 256 + 0xA4 / 4);
  CHECK_EQ(console_bundle_index("DISK/F1/F1123456.SET"), 320);
  CHECK_EQ(console_bundle_index("TILE/G/00.TIL"), -1);
}

/* ---- A newer catalogue ---- */

static void a_newer_one(void) {
  s_root = "card";
  console_game_t g, h;
  CHECK(console_index_record('G', 4, &g));
  CHECK(console_index_record('G', 5, &h));
  CHECK_EQ(console_bundle_drop("GAME", g.id, "PIC", g.crc[CONSOLE_CRC_PIC]), 0); /* the same */
  CHECK(console_bundle_has("GAME", g.id, "PIC"));
  CHECK_EQ(console_bundle_drop("GAME", g.id, "PIC", 1), 1);
  CHECK(!console_bundle_has("GAME", g.id, "PIC"));
  CHECK_EQ(console_bundle_drop("GAME", g.id, "PIC", 1), 0); /* gone already */
  CHECK_EQ(console_bundle_drop("GAME", 0x53000001u, "PIC", 1), 0);
  console_bundle_t b;
  CHECK(console_bundles_entry(0x51, &b));
  CHECK_EQ(console_bundle_files_in(&b), b.files - 1); /* no longer whole */
  same("GAME", g.id, "PLY", g.crc[CONSOLE_CRC_PLY], 32048);
  same("GAME", h.id, "PIC", h.crc[CONSOLE_CRC_PIC], 32048);
  console_bundle_list_t l;
  uint32_t id;
  const char *ext;
  CHECK(console_bundle_list("GAME/51/BUNDLE.BND", &l));
  while (console_bundle_next(&l, &id, &ext)) CHECK(id != g.id || strcmp(ext, "PIC") != 0);
}

/* What makes the card's bundle the listed one: its CRC-32, kept when it
 * arrived, and none of its files replaced since. */
static void the_listed_one(void) {
  s_root = "card";
  console_bundle_t b, other;
  console_game_t g;
  CHECK(console_bundles_entry(0x52, &b));
  unsigned n = console_bundle_files_in(&b);
  CHECK_EQ(n, b.files);
  CHECK(!console_bundle_whole(&b, n)); /* not known to have arrived */
  console_bundle_arrived(b.path, b.crc);
  CHECK(console_bundle_whole(&b, n));
  other = b; /* a newer list: as many files, not the same ones */
  other.crc ^= 1;
  CHECK(!console_bundle_whole(&other, n));
  int k = 0;
  do CHECK(console_index_record('G', (unsigned)k++, &g));
  while (g.id >> 24 != 0x52 && k < 40);
  same("GAME", g.id, "PIC", g.crc[CONSOLE_CRC_PIC], 32048); /* the header alone changed */
  CHECK_EQ(console_bundle_drop("GAME", g.id, "PIC", 1), 1);
  CHECK(!console_bundle_whole(&b, console_bundle_files_in(&b)));
}

/* A set is read when the unpacker's memory is another's: never a packed one. */
static void a_packed_set(void) {
  s_root = "card";
  console_game_t g;
  console_set_t set;
  char path[300];
  CHECK(console_index_record('G', 1, &g));
  CHECK(console_set_load(g.set_id, &set));
  console_content_file_path("DISK/00/BUNDLE.BND", path);
  FIL f;
  UINT got;
  uint8_t e[20];
  CHECK_EQ(f_open(&f, path, FA_READ | FA_WRITE), FR_OK);
  for (unsigned at = 16;; at += 20) {
    f_lseek(&f, at);
    if (f_read(&f, e, sizeof e, &got) != FR_OK || got != sizeof e) break;
    if ((e[0] | e[1] << 8 | e[2] << 16 | (uint32_t)e[3] << 24) != g.set_id) continue;
    e[17] = 1;
    f_lseek(&f, at + 17);
    f_write(&f, e + 17, 1, &got);
    break;
  }
  f_close(&f);
  CHECK(!console_bundle_has("DISK", g.set_id, "SET"));
  CHECK(!console_set_load(g.set_id, &set));
}

/* ---- The unpacker ---- */

typedef struct {
  const uint8_t *in;
  unsigned left, piece;
  uint8_t *out;
  unsigned n, most;
} io_t;
static unsigned in(void *ctx, uint8_t *buf, unsigned max) {
  io_t *io = ctx;
  unsigned n = io->left < max ? io->left : max;
  if (io->piece && n > io->piece) n = io->piece;
  memcpy(buf, io->in, n);
  io->in += n;
  io->left -= n;
  return n;
}
static bool out(void *ctx, const uint8_t *data, unsigned n) {
  io_t *io = ctx;
  CHECK(io->n + n <= io->most);
  if (io->n + n > io->most) return false;
  memcpy(io->out + io->n, data, n);
  io->n += n;
  return true;
}

static void the_unpacker(void) {
  static uint8_t raw[70000], def[70000], got[70000];
  console_inflate_t *m = malloc(sizeof *m); /* the sanitizer watches its edges */
  srand(1);
  for (int c = 0; c < 12; c++) {
    char name[32];
    snprintf(name, sizeof name, "inflate/%02d.raw", c);
    unsigned n = slurp(name, raw, sizeof raw);
    snprintf(name, sizeof name, "inflate/%02d.def", c);
    unsigned d = slurp(name, def, sizeof def);
    CHECK(d > 0);
    for (unsigned piece = 0; piece < 3; piece++) { /* 0: as many as it asks for */
      memset(m, 0xA5, sizeof *m);
      io_t io = {.in = def, .left = d, .piece = piece, .out = got, .most = n};
      CHECK(console_inflate(m, in, out, &io, n));
      CHECK_EQ(io.n, n);
      CHECK(memcmp(raw, got, n) == 0);
    }
    /* Another size than it has: refused. */
    io_t io = {.in = def, .left = d, .out = got, .most = n + 1};
    CHECK(!console_inflate(m, in, out, &io, n + 1));
    if (n) {
      io = (io_t){.in = def, .left = d, .out = got, .most = n - 1};
      CHECK(!console_inflate(m, in, out, &io, n - 1));
    }
    /* Cut short: refused, at any place. */
    for (int i = 0; i < 40 && d > 20; i++) {
      io = (io_t){.in = def, .left = (unsigned)rand() % (d - 16), .out = got, .most = n};
      CHECK(!console_inflate(m, in, out, &io, n));
    }
    /* Damaged: it ends, and nothing is written out of place. */
    for (int i = 0; i < 300; i++) {
      unsigned at = (unsigned)rand() % (i < 150 && d > 60 ? 60 : d);
      uint8_t was = def[at];
      def[at] ^= (uint8_t)(1u << rand() % 8);
      io = (io_t){.in = def, .left = d, .out = got, .most = n};
      console_inflate(m, in, out, &io, n);
      def[at] = was;
    }
  }
  for (int i = 0; i < 3000; i++) { /* noise */
    for (int k = 0; k < 200; k++) def[k] = (uint8_t)rand();
    io_t io = {.in = def, .left = 200, .out = got, .most = 5000};
    console_inflate(m, in, out, &io, 5000);
  }
  /* A copy from before the first byte: refused, not the window's old bytes. */
  static const uint8_t before[] = {0x03, 0x02, 0x00, 0x00};
  io_t io = {.in = before, .left = sizeof before, .out = got, .most = 3};
  CHECK(!console_inflate(m, in, out, &io, 3));
  free(m);
}

int main(void) {
  console_content_init("/console");
  the_unpacker();
  the_list();
  every_file();
  a_newer_one();
  the_listed_one();
  a_packed_set();
  TEST_END();
}
