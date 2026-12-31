// units: rp/src/console_search.c rp/src/console_content.c rp/src/console_bundle.c rp/src/console_inflate.c rp/src/crc32.c
/* The quick search: titles matched without case on any part; the title
 * file built from content_fixture.py's letter indexes (B holds B17 Flying
 * Fortress and Baal, the other letters nothing), then scanned for queries.
 * FatFs stands in below over the host's files, as in test_console_content.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console_content.h"
#include "console_search.h"
#include "ff.h"
#include "pico/time.h"
#include "test.h"

#define ROOT "build/content_fixture"

uint32_t time_us_32(void) { return 0; } /* every scan runs to its end */

static int open_files;

static void host_path(char *out, size_t n, const char *path) { snprintf(out, n, "%s%s", ROOT, path); }

FRESULT f_open(FIL *fp, const char *path, BYTE mode) {
  char host[256];
  host_path(host, sizeof host, path);
  fp->host = NULL;
  fp->data = NULL;
  if (mode & FA_WRITE) {
    fp->host = fopen(host, "wb");
    open_files++;
    return fp->host ? FR_OK : FR_NO_FILE;
  }
  FILE *f = fopen(host, "rb");
  if (!f) return FR_NO_FILE;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  BYTE *data = malloc(n > 0 ? (size_t)n : 1u);
  size_t got = fread(data, 1, (size_t)n, f);
  fclose(f);
  fp->data = data;
  fp->size = (FSIZE_t)got;
  fp->pos = 0;
  open_files++;
  return FR_OK;
}
FRESULT f_read(FIL *fp, void *buff, UINT btr, UINT *br) {
  UINT left = fp->size - fp->pos;
  *br = btr < left ? btr : left;
  memcpy(buff, fp->data + fp->pos, *br);
  fp->pos += *br;
  return FR_OK;
}
FRESULT f_lseek(FIL *fp, FSIZE_t ofs) {
  if (fp->host) return fseek(fp->host, (long)ofs, SEEK_SET) == 0 ? FR_OK : FR_DISK_ERR;
  fp->pos = ofs <= fp->size ? ofs : fp->size;
  return FR_OK;
}
FRESULT f_close(FIL *fp) {
  open_files--;
  if (fp->host) fclose(fp->host);
  fp->host = NULL;
  free((void *)fp->data);
  fp->data = NULL;
  return FR_OK;
}
FRESULT f_write(FIL *fp, const void *buff, UINT btw, UINT *bw) {
  *bw = (UINT)fwrite(buff, 1, btw, fp->host);
  return *bw == btw ? FR_OK : FR_DISK_ERR;
}
FRESULT f_stat(const char *path, FILINFO *fno) {
  FIL f;
  if (f_open(&f, path, FA_READ) != FR_OK) return FR_NO_FILE;
  fno->fsize = f.size;
  f_close(&f);
  return FR_OK;
}
/* No bundle in these: the folders' calls and the unpacker's memory only link. */
unsigned int __rom_in_ram_start__[0x4000];
FRESULT f_opendir(DIR *dp, const char *path) { (void)dp; (void)path; return FR_NO_PATH; }
FRESULT f_readdir(DIR *dp, FILINFO *fno) { (void)dp; (void)fno; return FR_NO_FILE; }
FRESULT f_closedir(DIR *dp) { (void)dp; return FR_OK; }
FRESULT f_unlink(const char *path) {
  char host[256];
  host_path(host, sizeof host, path);
  return remove(host) == 0 ? FR_OK : FR_NO_FILE;
}
FRESULT f_rename(const char *from, const char *to) {
  char a[256], b[256];
  host_path(a, sizeof a, from);
  host_path(b, sizeof b, to);
  return rename(a, b) == 0 ? FR_OK : FR_NO_FILE;
}

static int search(const char *q, console_hit_t *hits, int max) {
  bool done = false;
  int n = 0;
  console_search_start(q, hits, max);
  for (int i = 0; i < 100 && !done; i++) n = console_search_poll(1000, &done);
  return n;
}

int main(void) {
  /* Matching. */
  CHECK(console_title_matches("B17 Flying Fortress", "fly"));
  CHECK(console_title_matches("B17 Flying Fortress", "17 F"));
  CHECK(console_title_matches("Baal", "BAAL"));
  CHECK(!console_title_matches("Baal", "baals"));
  CHECK(!console_title_matches("Baal", ""));
  CHECK(console_title_matches("The Pawn", "pawn"));

  /* The file, built a few records a frame, then current for that serial. */
  console_content_init("/console");
  char path[CONSOLE_PATH_MAX];
  console_content_file_path("SEARCH.BIN", path);
  f_unlink(path);
  CHECK(!console_search_ready());
  for (int i = 0; i < 200 && !console_search_ready(); i++) console_search_keep(7);
  CHECK(console_search_ready());
  FILINFO fi;
  CHECK_EQ(f_stat(path, &fi), FR_OK);
  CHECK_EQ(fi.fsize, 16u + 2u * 48u); /* B's two games */
  console_search_keep(7);
  CHECK(console_search_ready());

  /* An update begins in the middle of a build: no file stays open, and the
   * titles are built when it is over, for the same catalogue or another. */
  char long_idx[CONSOLE_PATH_MAX];
  static uint8_t kept[16 + 128 * 2], many[16 + 128 * 20]; /* read in several frames */
  FIL b;
  UINT got = 0;
  console_index_path('B', long_idx);
  CHECK_EQ(f_open(&b, long_idx, FA_READ), FR_OK);
  CHECK_EQ(f_read(&b, kept, sizeof kept, &got), FR_OK);
  f_close(&b);
  CHECK_EQ(got, sizeof kept);
  memcpy(many, kept, sizeof kept);
  many[6] = 20;
  f_open(&b, long_idx, FA_WRITE | FA_CREATE_ALWAYS);
  f_write(&b, many, sizeof many, &got);
  f_close(&b);
  f_unlink(path);
  console_search_keep(9);
  for (int steps = 1; steps <= 12; steps++) {
    for (int i = 0; i < steps && !console_search_ready(); i++) console_search_keep(9);
    if (console_search_ready()) break;
    console_search_pause();
    CHECK_EQ(open_files, 0);
    CHECK(!console_search_ready());
  }
  f_open(&b, long_idx, FA_WRITE | FA_CREATE_ALWAYS); /* the fixture as it was */
  f_write(&b, kept, sizeof kept, &got);
  f_close(&b);
  for (int i = 0; i < 200 && !console_search_ready(); i++) console_search_keep(9);
  CHECK(console_search_ready());
  CHECK_EQ(open_files, 0);
  console_search_pause(); /* nothing being built: nothing changes */
  CHECK(console_search_ready());

  /* Queries. */
  console_hit_t hits[4];
  CHECK_EQ(search("fly", hits, 4), 1);
  CHECK_EQ(hits[0].li, 2); /* B */
  CHECK_EQ(hits[0].id, 0x1CCEC09Eu); /* the game, not its place */
  CHECK_EQ(console_index_find('B', hits[0].id), 0);
  CHECK(strcmp(hits[0].title, "B17 Flying Fortress") == 0);
  CHECK_EQ(search("baal", hits, 4), 1);
  CHECK_EQ(hits[0].id, 0xC19C3616u);
  CHECK_EQ(console_index_find('B', hits[0].id), 1);
  CHECK_EQ(search("b", hits, 4), 2);
  CHECK_EQ(search("b", hits, 1), 1); /* no more than the window keeps */
  CHECK_EQ(search("zzz", hits, 4), 0);
  CHECK_EQ(search("", hits, 4), 0);

  /* A letter's list replaced before the titles' file is built again, with a
   * game more in front: a match is still its game, now one place further. */
  FIL f;
  UINT io = 0;
  uint8_t idx[16 + 2 * 128], more[16 + 3 * 128];
  char b_idx[CONSOLE_PATH_MAX];
  console_index_path('B', b_idx);
  CHECK_EQ(f_open(&f, b_idx, FA_READ), FR_OK);
  CHECK(f_read(&f, idx, sizeof idx, &io) == FR_OK && io == sizeof idx);
  f_close(&f);
  memcpy(more, idx, 16 + 128);
  memcpy(more + 16 + 128, idx + 16, 2 * 128);
  more[6] = 3;     /* games */
  more[16] ^= 0xFF; /* the new one's id */
  f_open(&f, b_idx, FA_WRITE | FA_CREATE_ALWAYS);
  f_write(&f, more, sizeof more, &io);
  f_close(&f);
  CHECK_EQ(search("baal", hits, 4), 1);
  CHECK_EQ(console_index_find('B', hits[0].id), 2);
  f_open(&f, b_idx, FA_WRITE | FA_CREATE_ALWAYS); /* the fixture as it was */
  f_write(&f, idx, sizeof idx, &io);
  f_close(&f);

  /* Another catalogue: the file is built again. */
  console_search_keep(8);
  CHECK(!console_search_ready());
  for (int i = 0; i < 200 && !console_search_ready(); i++) console_search_keep(8);
  CHECK(console_search_ready());
  f_unlink(path);
  TEST_END();
}
