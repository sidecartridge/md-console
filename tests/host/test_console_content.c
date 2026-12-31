// units: rp/src/console_content.c rp/src/console_bundle.c rp/src/console_inflate.c rp/src/crc32.c
/* The RP's reader of the published layout (docs/content-layout.md) against
 * tools/make_sample.py's writers: content_fixture.py writes a small layout
 * into build/content_fixture with them (the Makefile runs it first), and
 * this reads it back through console_content.c, unchanged, over the files
 * (FatFs's calls stand in below). The values are content_fixture.py's. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console_content.h"
#include "crc32.h"
#include "ff.h"
#include "test.h"

#define ROOT "build/content_fixture"

/* FatFs over the host's files: a file is read whole when it is opened. */
FRESULT f_open(FIL *fp, const char *path, BYTE mode) {
  char host[256];
  snprintf(host, sizeof host, "%s%s", ROOT, path);
  fp->host = NULL;
  if (mode & FA_WRITE) {
    fp->host = fopen(host, "wb");
    fp->data = NULL;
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
  fp->pos = ofs <= fp->size ? ofs : fp->size;
  return FR_OK;
}
FRESULT f_close(FIL *fp) {
  if (fp->host) fclose(fp->host);
  fp->host = NULL;
  free((void *)fp->data);
  fp->data = NULL;
  return FR_OK;
}
/* No bundle in these: the folders' calls and the unpacker's memory only link. */
unsigned int __rom_in_ram_start__[0x4000];
FRESULT f_opendir(DIR *dp, const char *path) { (void)dp; (void)path; return FR_NO_PATH; }
FRESULT f_readdir(DIR *dp, FILINFO *fno) { (void)dp; (void)fno; return FR_NO_FILE; }
FRESULT f_closedir(DIR *dp) { (void)dp; return FR_OK; }
FRESULT f_unlink(const char *path) {
  char host[256];
  snprintf(host, sizeof host, "%s%s", ROOT, path);
  return remove(host) == 0 ? FR_OK : FR_NO_FILE;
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

/* A whole file's CRC-32, as the RP checks a download. */
static uint32_t file_crc(const char *rel, uint32_t *size) {
  FIL f;
  if (f_open(&f, rel, FA_READ) != FR_OK) return 0;
  *size = f.size;
  uint32_t c = crc32_update(0, f.data, f.size);
  f_close(&f);
  return c;
}

int main(void) {
  console_content_init("/console");

  /* The letter index: counts, the ids and flags in one pass, a record's
   * every field. */
  CHECK_EQ(console_index_count('B'), 2);
  CHECK_EQ(console_index_count('A'), 0);
  CHECK_EQ(console_index_count('Q'), 0);
  uint32_t ids[4];
  uint8_t flags[4];
  CHECK_EQ(console_index_load('B', ids, flags, 4), 2);
  CHECK_EQ(ids[0], 0x1CCEC09Eu);
  CHECK_EQ(ids[1], 0xC19C3616u);
  CHECK_EQ(flags[0], 1 | 2 | 8 | 64 | 128);
  console_game_t g;
  CHECK(console_index_record('B', 0, &g));
  CHECK(strcmp(g.title, "B17 Flying Fortress") == 0);
  CHECK(strcmp(g.publisher, "Microprose") == 0);
  CHECK(strcmp(g.disk, "Automation 453") == 0);
  CHECK_EQ(g.year, 1992);
  CHECK_EQ(g.disks, 2);
  CHECK_EQ(g.game_disk, 2);
  CHECK_EQ(g.menu_id, 0x11223344u);
  CHECK_EQ(g.verdict_st, CONSOLE_VERDICT_WORKS);
  CHECK_EQ(g.verdict_ste, CONSOLE_VERDICT_PATCHED);
  CHECK_EQ(g.min_ram, 2);
  CHECK_EQ(g.menu_entry, 3);
  CHECK_EQ(g.set_id, 0xA1B2C3D4u);
  CHECK_EQ(g.crc[CONSOLE_CRC_PIC], 0x01020304u);
  CHECK_EQ(g.crc[CONSOLE_CRC_PLY], 0u);
  CHECK_EQ(g.crc[CONSOLE_CRC_TIL], 0x05060708u);
  CHECK_EQ(g.crc[CONSOLE_CRC_TXT], 0x090A0B0Cu);
  CHECK_EQ(g.crc[CONSOLE_CRC_MNU], 0x0D0E0F10u);
  CHECK_EQ(g.set_crc, 0x0F1E2D3Cu);
  CHECK(console_index_record('B', 1, &g));
  CHECK(strcmp(g.title, "Baal") == 0);
  CHECK_EQ(g.game_disk, 1); /* the default */
  CHECK_EQ(g.verdict_st, CONSOLE_VERDICT_FAILS);
  CHECK_EQ(g.verdict_ste, CONSOLE_VERDICT_WORKS);
  CHECK_EQ(g.min_ram, 0);
  CHECK_EQ(g.set_id, 0x0BADF00Du);
  CHECK(!console_index_record('B', 2, &g)); /* past the end */

  /* A tile from its page: game 0's (its id checked), not game 1's (it has
   * none: zeros), not a game the page does not hold. */
  static uint8_t colours[CONSOLE_TILE_BYTES], ghost[CONSOLE_GHOST_BYTES];
  CHECK(console_tile_load('B', 0, 0x1CCEC09E, colours, ghost));
  CHECK_EQ(colours[0], 0);
  CHECK_EQ(colours[255], 255);
  CHECK_EQ(colours[1279], 255);
  CHECK_EQ(ghost[0], 0xA5);
  CHECK_EQ(ghost[319], 0xA5);
  CHECK(console_tile_load('B', 1, 0xC19C3616, colours, ghost));
  CHECK_EQ(colours[0], 0);
  CHECK(!console_tile_load('B', 0, 0xC19C3616, colours, ghost)); /* the wrong id */
  CHECK(!console_tile_load('B', 2, 0x12345678, colours, ghost)); /* past the entries */
  CHECK(!console_tile_load('B', 8, 0x12345678, colours, ghost)); /* no page 1 */

  /* The catalogue: the serial, and each listing matches its file. */
  console_catalog_t cat;
  CHECK(console_catalog_read(&cat));
  CHECK_EQ(cat.serial, 42u);
  CHECK_EQ(cat.date, 1766140800u);
  uint32_t serial = 0;
  CHECK(console_catalog_serial(&serial));
  CHECK_EQ(serial, 42u);
  uint32_t size = 0;
  CHECK_EQ(cat.letter[2].games, 2); /* '0', 'A', then 'B' */
  CHECK_EQ(cat.letter[2].crc, file_crc("/console/INDEX/B.IDX", &size));
  CHECK_EQ(cat.letter[2].size, size);
  CHECK_EQ(size, 16u + 2u * 128u);
  CHECK_EQ(cat.letter[0].games, 0);
  CHECK_EQ(cat.letter[0].crc, file_crc("/console/INDEX/0.IDX", &size));
  CHECK_EQ(cat.tunes.games, 2);
  CHECK_EQ(cat.tunes.crc, file_crc("/console/MUSIC/TUNES.IDX", &size));
  CHECK_EQ(cat.tunes.size, size);
  uint8_t junk[384] = {0};
  CHECK(!console_catalog_parse(junk, sizeof junk, &cat));
  CHECK_EQ(console_catalog_version(junk, sizeof junk), 0u);
  /* Another layout's catalogue is recognised, and refused. */
  memcpy(junk, "MDCC", 4);
  junk[4] = 6;
  junk[6] = 27;
  CHECK_EQ(console_catalog_version(junk, sizeof junk), 6u);
  CHECK(!console_catalog_parse(junk, sizeof junk, &cat));

  /* A description, wrapped for the 6x8 font on the server. */
  char lines[CONSOLE_TEXT_LINES][CONSOLE_TEXT_LINE + 1];
  CHECK_EQ(console_description_load(0x1CCEC09E, lines), 3);
  CHECK(strcmp(lines[0], "A bomber's crew over occupied Europe: fly,") == 0);
  CHECK(strcmp(lines[1], "navigate, aim and defend the B-17 through ten") == 0);
  CHECK(strcmp(lines[2], "missions, each one longer.") == 0);
  CHECK_EQ(console_description_load(0xC19C3616, lines), 0); /* none */
  char steps[CONSOLE_STEP_LINES][CONSOLE_TEXT_LINE + 1];
  CHECK_EQ(console_steps_load(0x1CCEC09E, steps), 2);
  CHECK(strcmp(steps[0], "Open MENU_011.PRG on the desktop, press 1, then N,") == 0);
  CHECK(strcmp(steps[1], "then Space, then fire.") == 0);
  CHECK_EQ(console_steps_load(0xC19C3616, steps), 0);

  /* A disk set: its disks in order, sizes, checksums, labels, writes. */
  console_set_t set;
  CHECK(console_set_load(0xA1B2C3D4, &set));
  CHECK_EQ(set.disks, 2);
  CHECK_EQ(set.disk[0].size, 819200u);
  CHECK_EQ(set.disk[0].crc, 0x564FAEFCu);
  CHECK(strcmp(set.disk[0].label, "Automation 453 A") == 0);
  CHECK(!set.disk[0].writes);
  CHECK_EQ(set.disk[1].size, 409600u);
  CHECK_EQ(set.disk[1].crc, 0x903DDBCEu);
  CHECK(set.disk[1].writes);
  CHECK(!console_set_load(0x0BADF00D, &set)); /* not on the card */

  /* A game's place in its letter; the ready list written and read back. */
  CHECK_EQ(console_index_find('B', 0xC19C3616), 1);
  CHECK_EQ(console_index_find('B', 0x12345678), -1);
  CHECK_EQ(console_index_find('Q', 0xC19C3616), -1);
  console_ready_t ready[3] = {{0x1CCEC09E, 'B'}, {0xC19C3616, 'B'}, {0xAABBCCDD, 'T'}};
  CHECK(console_ready_save(ready, 3));
  console_ready_t back[CONSOLE_READY_MAX];
  CHECK_EQ(console_ready_load(back, CONSOLE_READY_MAX), 3);
  CHECK_EQ(back[2].id, 0xAABBCCDDu);
  CHECK_EQ(back[2].letter, 'T');
  CHECK_EQ(console_ready_load(back, 2), 2); /* no more than asked */

  /* The newest homebrew: read when whole and the catalogue's, an entry of an
   * unknown letter left out; any byte wrong, or another serial, and it is
   * as if there were none. */
  console_new_t fresh[CONSOLE_NEW_MAX];
  CHECK(console_new_valid());
  CHECK_EQ(console_new_load(fresh, CONSOLE_NEW_MAX), 2);
  CHECK_EQ(fresh[0].id, 0xC19C3616u);
  CHECK_EQ(fresh[0].date, 1798675200u);
  CHECK_EQ(fresh[0].letter, 'B');
  CHECK_EQ(fresh[0].pos, CONSOLE_NEW_UNKNOWN);
  CHECK_EQ(fresh[1].letter, '0');
  CHECK_EQ(console_new_load(fresh, 1), 1); /* no more than asked */
  char new_path[CONSOLE_PATH_MAX];
  uint8_t whole[32 + 3 * 12];
  FIL nf;
  UINT io = 0;
  console_content_file_path("NEW.IDX", new_path);
  CHECK_EQ(f_open(&nf, new_path, FA_READ), FR_OK);
  CHECK_EQ(f_read(&nf, whole, sizeof whole, &io), FR_OK);
  f_close(&nf);
  CHECK_EQ(io, sizeof whole);
  static const int k_at[] = {0, 4, 6, 8, 12, 16, 32, 67}; /* every field, first and last entry byte */
  for (unsigned i = 0; i < sizeof k_at / sizeof *k_at; i++) {
    whole[k_at[i]] ^= 1;
    f_open(&nf, new_path, FA_WRITE | FA_CREATE_ALWAYS);
    f_write(&nf, whole, sizeof whole, &io);
    f_close(&nf);
    whole[k_at[i]] ^= 1;
    CHECK(!console_new_valid());
    CHECK_EQ(console_new_load(fresh, CONSOLE_NEW_MAX), 0);
  }
  f_open(&nf, new_path, FA_WRITE | FA_CREATE_ALWAYS);
  f_write(&nf, whole, sizeof whole - 12, &io); /* cut short */
  f_close(&nf);
  CHECK(!console_new_valid());
  f_unlink(new_path);
  CHECK_EQ(console_new_load(fresh, CONSOLE_NEW_MAX), 0); /* none */
  f_open(&nf, new_path, FA_WRITE | FA_CREATE_ALWAYS); /* the fixture as it was */
  f_write(&nf, whole, sizeof whole, &io);
  f_close(&nf);

  /* A letter's list in parts. */
  uint32_t part_ids[4];
  uint8_t part_flags[4];
  CHECK_EQ(console_index_part('B', 1, part_ids, part_flags, 4), 1);
  CHECK_EQ(part_ids[0], 0xC19C3616u);
  CHECK_EQ(part_flags[0], 2 | 4);
  CHECK_EQ(console_index_part('B', 0, part_ids, part_flags, 1), 1);
  CHECK_EQ(part_ids[0], 0x1CCEC09Eu);
  CHECK_EQ(console_index_part('B', 2, part_ids, part_flags, 4), 0); /* past the last */

  /* The places of listed games: one in the first 16 records of its letter,
   * one in the last part, one in none; a letter of exactly 16; one whose list
   * is not on the card; and one already known, left as it is. */
  static uint8_t list[16 + 40 * 128];
  static const struct { char letter; int games; } k_lists[] = {{'C', 40}, {'D', 16}};
  char list_path[CONSOLE_PATH_MAX];
  for (int l = 0; l < 2; l++) {
    memset(list, 0, sizeof list);
    memcpy(list, "MDCI", 4);
    list[4] = 2;
    list[6] = (uint8_t)k_lists[l].games;
    list[8] = 128;
    for (int k = 0; k < k_lists[l].games; k++) {
      list[16 + 128 * k] = (uint8_t)(k + 1);
      list[16 + 128 * k + 3] = (uint8_t)k_lists[l].letter;
      list[16 + 128 * k + 91] = (uint8_t)(100 + k);
    }
    console_index_path(k_lists[l].letter, list_path);
    f_open(&nf, list_path, FA_WRITE | FA_CREATE_ALWAYS);
    f_write(&nf, list, 16 + 128 * (unsigned)k_lists[l].games, &io);
    f_close(&nf);
  }
  console_index_path('X', list_path);
  f_unlink(list_path);
#define ID(letter, k) ((uint32_t)(letter) << 24 | ((k) + 1))
  console_new_t look[] = {{ID('D', 15), 0, 'D', 0, CONSOLE_NEW_UNKNOWN},
                          {ID('C', 37), 0, 'C', 0, CONSOLE_NEW_UNKNOWN},
                          {ID('C', 3), 0, 'C', 0, CONSOLE_NEW_UNKNOWN},
                          {ID('C', 90), 0, 'C', 0, CONSOLE_NEW_UNKNOWN},
                          {ID('D', 90), 0, 'D', 0, CONSOLE_NEW_UNKNOWN},
                          {ID('X', 0), 0, 'X', 0, CONSOLE_NEW_UNKNOWN},
                          {ID('C', 20), 0, 'C', 7, 5}};
  int li = 0, k = 0, calls = 0;
  while (console_new_scan(look, 7, &li, &k) && calls < 100) calls++;
  CHECK_EQ(calls, 5); /* three parts of C, two of D, no other list read */
  CHECK_EQ(look[0].pos, 15);
  CHECK_EQ(look[0].flags, 115);
  CHECK_EQ(look[1].pos, 37);
  CHECK_EQ(look[1].flags, 137);
  CHECK_EQ(look[2].pos, 3);
  CHECK_EQ(look[3].pos, CONSOLE_NEW_GONE);
  CHECK_EQ(look[4].pos, CONSOLE_NEW_GONE);
  CHECK_EQ(look[5].pos, CONSOLE_NEW_UNKNOWN);
  CHECK_EQ(look[6].pos, 5);
  CHECK_EQ(look[6].flags, 7);
  for (int l = 0; l < 2; l++) { /* the fixture as it was: lists without games */
    console_index_path(k_lists[l].letter, list_path);
    f_open(&nf, list_path, FA_WRITE | FA_CREATE_ALWAYS);
    memset(list + 6, 0, 1);
    f_write(&nf, list, 16, &io);
    f_close(&nf);
  }
  console_index_path('X', list_path);
  f_open(&nf, list_path, FA_WRITE | FA_CREATE_ALWAYS);
  f_write(&nf, list, 16, &io);
  f_close(&nf);

  /* The tunes' list. */
  CHECK_EQ(console_tunes_count(), 2);
  console_tune_entry_t t;
  CHECK(console_tunes_entry(0, &t));
  CHECK_EQ(t.number, 1);
  CHECK_EQ(t.size, 80u + 42u);
  CHECK_EQ(t.frames, 3u);
  CHECK(strcmp(t.name, "Rollout tune 2") == 0);
  CHECK(strcmp(t.author, "Jochen Hippel") == 0);
  CHECK(console_tunes_entry(1, &t));
  CHECK_EQ(t.number, 7);
  CHECK(strcmp(t.author, "TAO of ACF") == 0);

  TEST_END();
}
