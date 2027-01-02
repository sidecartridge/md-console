/* card_folders.c, unchanged, over FatFs itself (the submodule's ff.c with the
 * firmware's ffconf.h) and a card in memory: every answer is the one of the
 * whole path, with far fewer sectors read; a card changed for another, a
 * folder made later, a file replaced or removed are seen at once. The link's
 * --wrap is done here with names. */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "test.h"

#define HOST_SHIM_FF_H /* not the stand-in */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#define f_open __real_f_open
#define f_stat __real_f_stat
#define f_rename __real_f_rename
#include "../../fatfs-sdk/src/ff15/source/ff.c"
#include "../../fatfs-sdk/src/ff15/source/ffunicode.c"
#undef f_open
#undef f_stat
#undef f_rename
#pragma GCC diagnostic pop
#include "../../rp/src/card_folders.c"

void *ff_memalloc(UINT n) { return malloc(n); }
void ff_memfree(void *p) { free(p); }
DWORD get_fattime(void) { return 0x5A210000; }

/* Two cards, one in the slot; taken out and put back, it asks to be mounted. */
#define SECTORS 140000u
static uint8_t *s_card[2];
static int s_in;
static bool s_changed;
static bool s_dead; /* reads fail */
static unsigned s_reads, s_tries;

DSTATUS disk_status(BYTE d) { (void)d; return s_changed ? STA_NOINIT : 0; }
DSTATUS disk_initialize(BYTE d) { (void)d; s_changed = false; return 0; }
DRESULT disk_read(BYTE d, BYTE *to, LBA_t s, UINT n) {
  (void)d;
  s_tries++;
  if (s_dead) return RES_NOTRDY;
  s_reads++;
  memcpy(to, s_card[s_in] + (size_t)s * 512, (size_t)n * 512);
  return RES_OK;
}
DRESULT disk_write(BYTE d, const BYTE *from, LBA_t s, UINT n) {
  (void)d;
  memcpy(s_card[s_in] + (size_t)s * 512, from, (size_t)n * 512);
  return RES_OK;
}
DRESULT disk_ioctl(BYTE d, BYTE c, void *to) {
  (void)d;
  if (c == GET_SECTOR_COUNT) *(LBA_t *)to = SECTORS;
  if (c == GET_SECTOR_SIZE) *(WORD *)to = 512;
  if (c == GET_BLOCK_SIZE) *(DWORD *)to = 1;
  return RES_OK;
}

static void insert(int card) {
  s_in = card;
  s_changed = true;
}

static void put(const char *path, const char *text) {
  FIL f;
  UINT n;
  CHECK_EQ(__real_f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS), FR_OK);
  f_write(&f, text, (UINT)strlen(text), &n);
  f_close(&f);
}

/* The file's text, "" when it is not there. */
static const char *get(const char *path) {
  static char text[32];
  FIL f;
  UINT n = 0;
  text[0] = '\0';
  if (__wrap_f_open(&f, path, FA_READ) != FR_OK) return text;
  f_read(&f, text, sizeof text - 1, &n);
  f_close(&f);
  text[n] = '\0';
  return text;
}
#define IS(path, text) CHECK(strcmp(get(path), text) == 0)

static FATFS s_vol;

static void format(int card, BYTE type) {
  static BYTE work[4096];
  const MKFS_PARM p = {type, 2, 0, 0, 512};
  s_card[card] = calloc(SECTORS, 512);
  insert(card);
  CHECK_EQ(f_mkfs("", &p, work, sizeof work), FR_OK);
  CHECK_EQ(f_mount(&s_vol, "", 1), FR_OK);
}

/* 256 folders, a file in each with its folder's number in it. */
static void fill(int card, BYTE type, int from, int step, const char *mark) {
  char path[40], text[16];
  format(card, type);
  f_mkdir("/console");
  f_mkdir("/console/MENU");
  f_mkdir("/console/GAME");
  for (int i = 0, k = from; i < 256; i++, k = (k + step) & 255) {
    snprintf(path, sizeof path, "/console/GAME/%02X", k);
    f_mkdir(path);
    snprintf(path, sizeof path, "/console/GAME/%02X/%02X000000.PIC", k, k);
    snprintf(text, sizeof text, "%s%02X", mark, k);
    put(path, text);
  }
}

static unsigned look_at_all(const char *mark) {
  char path[40], text[16];
  s_reads = 0;
  for (int k = 0; k < 256; k++) {
    FILINFO fi;
    snprintf(path, sizeof path, "/console/GAME/%02X/%02X000000.PIC", k, k);
    snprintf(text, sizeof text, "%s%02X", mark, k);
    IS(path, text);
    CHECK_EQ(__wrap_f_stat(path, &fi), FR_OK);
    CHECK_EQ(fi.fsize, strlen(text));
    path[strlen(path) - 1] = 'X';
    CHECK_EQ(__wrap_f_stat(path, &fi), FR_NO_FILE);
  }
  return s_reads;
}

int main(void) {
  FIL f;
  FILINFO fi;

  /* The same answers, a fifth of the reads at most once the folders are known,
   * and fewer already while they are being found; off, as many as ever. */
  fill(0, FM_FAT32, 0, 1, "a");
  card_folders_set(false);
  unsigned before = look_at_all("a");
  card_folders_set(true);
  unsigned first = look_at_all("a");
  unsigned after = look_at_all("a");
  CHECK(first < before);
  CHECK(after * 5 < before);
  card_folders_set(false);
  CHECK_EQ(look_at_all("a"), before);
  card_folders_set(true);
  CHECK_EQ(s_vol.cdir, 0);

  /* A folder made by a download: not there, then there; the file's old name
   * elsewhere, and a file already under the new one. */
  put("/console/tmp.download", "new");
  CHECK_EQ(__wrap_f_open(&f, "/console/MENU/5A/5A000000.MNU", FA_READ), FR_NO_PATH);
  CHECK_EQ(__wrap_f_stat("/console/MENU/5A/5A000000.MNU", &fi), FR_NO_PATH);
  CHECK_EQ(__wrap_f_rename("/console/tmp.download", "/console/MENU/5A/5A000000.MNU"), FR_NO_PATH);
  CHECK_EQ(__wrap_f_rename("/console/none", "/console/MENU/5A/5A000000.MNU"), FR_NO_FILE);
  CHECK_EQ(f_mkdir("/console/MENU/5A"), FR_OK);
  CHECK_EQ(__wrap_f_rename("/console/tmp.download", "/console/MENU/5A/5A000000.MNU"), FR_OK);
  IS("/console/MENU/5A/5A000000.MNU", "new");
  IS("/console/tmp.download", "");
  put("/console/tmp.download", "newer");
  CHECK_EQ(__wrap_f_rename("/console/tmp.download", "/console/MENU/5A/5A000000.MNU"), FR_EXIST);
  IS("/console/MENU/5A/5A000000.MNU", "new");

  /* Folders that share a place, asked for in turn. */
  static const char *const k_shared[] = {"MENU/05", "MENU/85", "DISK/05", "DISK/85"};
  char path[48];
  f_mkdir("/console/DISK");
  for (int i = 0; i < 4; i++) {
    snprintf(path, sizeof path, "/console/%s", k_shared[i]);
    f_mkdir(path);
    snprintf(path, sizeof path, "/console/%s/00000000.SET", k_shared[i]);
    put(path, k_shared[i]);
  }
  for (int i = 0; i < 12; i++) {
    snprintf(path, sizeof path, "/console/%s/00000000.SET", k_shared[i * 3 % 4]);
    IS(path, k_shared[i * 3 % 4]);
  }

  /* A file replaced, and one removed: what the card has now. */
  CHECK_EQ(f_unlink("/console/MENU/5A/5A000000.MNU"), FR_OK);
  IS("/console/MENU/5A/5A000000.MNU", "");
  CHECK_EQ(__wrap_f_rename("/console/tmp.download", "/console/MENU/5A/5A000000.MNU"), FR_OK);
  IS("/console/MENU/5A/5A000000.MNU", "newer");

  /* Written in place, as a bundle's dropped mark. */
  UINT n;
  CHECK_EQ(__wrap_f_open(&f, "/console/GAME/10/10000000.PIC", FA_READ | FA_WRITE), FR_OK);
  CHECK_EQ(f_write(&f, "A", 1, &n), FR_OK);
  CHECK_EQ(f_close(&f), FR_OK);
  IS("/console/GAME/10/10000000.PIC", "A10");
  CHECK_EQ(__wrap_f_open(&f, "/console/GAME/10/10000001.PIC", FA_WRITE | FA_CREATE_ALWAYS), FR_OK);
  CHECK_EQ(f_close(&f), FR_OK);
  CHECK_EQ(__wrap_f_stat("/console/GAME/10/10000001.PIC", &fi), FR_OK);

  /* Another card, its folders elsewhere: nothing of the first one is used, in
   * whatever call finds it out. */
  fill(1, FM_FAT32, 77, 3, "b");
  look_at_all("b");
  insert(0);
  IS("/console/GAME/33/33000000.PIC", "a33");
  insert(1);
  CHECK_EQ(__wrap_f_stat("/console/GAME/33/33000000.PIC", &fi), FR_OK);
  IS("/console/GAME/34/34000000.PIC", "b34");
  IS("/console/GAME/35/35000000.PIC", "b35"); /* its folder known */
  put("/console/tmp.download", "x");
  insert(1);
  CHECK_EQ(__wrap_f_rename("/console/tmp.download", "/console/GAME/35/35000001.PIC"), FR_OK);
  IS("/console/GAME/35/35000001.PIC", "x");
  CHECK_EQ(__real_f_stat("/35000001.PIC", &fi), FR_NO_FILE);
  /* The same, its new name taken: the file goes back where it was. */
  put("/console/tmp.download", "y");
  insert(1);
  CHECK_EQ(__wrap_f_rename("/console/tmp.download", "/console/GAME/35/35000001.PIC"), FR_EXIST);
  IS("/console/tmp.download", "y");
  IS("/console/GAME/35/35000001.PIC", "x");
  CHECK_EQ(__real_f_stat("/35000001.PIC", &fi), FR_NO_FILE);
  /* A file made in a call that mounts: in its folder, not in the root. */
  insert(1);
  CHECK_EQ(__wrap_f_open(&f, "/console/GAME/35/35000002.PIC", FA_WRITE | FA_CREATE_NEW), FR_OK);
  CHECK_EQ(f_close(&f), FR_OK);
  CHECK_EQ(__real_f_stat("/35000002.PIC", &fi), FR_NO_FILE);
  CHECK_EQ(__wrap_f_stat("/console/GAME/35/35000002.PIC", &fi), FR_OK);
  look_at_all("b");

  /* One of its name in the root, opened by a call that mounts: closed again. */
  put("/34000000.PIC", "root");
  insert(1);
  IS("/console/GAME/34/34000000.PIC", "b34");
  CHECK_EQ(f_unlink("/34000000.PIC"), FR_OK);
  /* A start that cannot be: said once, then found again. */
  IS("/console/GAME/34/34000000.PIC", "b34");
  s_start[0x34] = TAG(1) | 1;
  CHECK_EQ(__wrap_f_stat("/console/GAME/34/34000000.PIC", &fi), FR_INT_ERR);
  CHECK_EQ(__wrap_f_stat("/console/GAME/34/34000000.PIC", &fi), FR_OK);

  /* A card that fails, and answers again with its folders elsewhere, no mount
   * in between: the folders are found again. */
  s_dead = true;
  s_vol.winsect = (LBA_t)0 - 1;
  CHECK_EQ(__wrap_f_stat("/console/GAME/36/36000000.PIC", &fi), FR_DISK_ERR);
  s_tries = 0; /* and one that goes on failing is asked once a call */
  CHECK_EQ(__wrap_f_stat("/console/GAME/36/36000000.PIC", &fi), FR_DISK_ERR);
  memset(&f, 0x55, sizeof f);
  CHECK_EQ(__wrap_f_open(&f, "/console/GAME/36/36000000.PIC", FA_READ), FR_DISK_ERR);
  CHECK(f.obj.fs == NULL);
  CHECK_EQ(s_tries, 2);
  s_dead = false;
  CHECK_EQ(__real_f_rename("/console/GAME/36", "/console/GAME/old"), FR_OK);
  CHECK_EQ(f_mkdir("/console/GAME/36"), FR_OK);
  IS("/console/GAME/36/36000000.PIC", "");

  /* Another content folder on the same card, its names the same. */
  f_mkdir("/test");
  f_mkdir("/test/GAME");
  f_mkdir("/test/GAME/33");
  put("/test/GAME/33/33000000.PIC", "t33");
  IS("/test/GAME/33/33000000.PIC", "t33");
  IS("/console/GAME/33/33000000.PIC", "b33");

  /* Paths that are not the content's go as they are. */
  put("/console/CATALOG.BIN", "c");
  IS("/console/CATALOG.BIN", "c");
  IS("/console/GAME/3g/33000000.PIC", "");
  IS("/console/GAME/33/", "");
  IS("GAME/33/33000000.PIC", "");

  /* exFAT: the same, a folder's own entry read as well. */
  free(s_card[0]);
  fill(0, FM_EXFAT, 0, 1, "e");
  card_folders_set(false);
  before = look_at_all("e");
  card_folders_set(true);
  first = look_at_all("e");
  after = look_at_all("e");
  CHECK(first < before);
  CHECK(after * 5 < before);
  CHECK_EQ(s_vol.cdir, 0);
  /* The folder above grows while others are known: those, and the new ones. */
  f_mkdir("/console/DISK");
  for (int i = 0; i < 128; i++) {
    snprintf(path, sizeof path, "/console/DISK/%02X", i);
    CHECK_EQ(f_mkdir(path), FR_OK);
    snprintf(path, sizeof path, "/console/x%d", i); /* its clusters not in a row */
    put(path, "x");
    put("/console/tmp.download", "d");
    snprintf(path, sizeof path, "/console/DISK/%02X/00000000.SET", i);
    CHECK_EQ(__wrap_f_rename("/console/tmp.download", path), FR_OK);
    IS(path, "d");
    IS("/console/DISK/00/00000000.SET", "d");
    snprintf(path, sizeof path, "/console/DISK/%02X/00000000.SET", i / 2);
    IS(path, "d");
  }
  /* A known folder grows by renames into it, past its first cluster: every
   * file is there, the long way too. */
  for (int i = 0; i < 40; i++) {
    put("/console/tmp.download", "g");
    snprintf(path, sizeof path, "/console/GAME/20/200000%02X.TIL", i);
    CHECK_EQ(__wrap_f_rename("/console/tmp.download", path), FR_OK);
  }
  for (int i = 0; i < 40; i++) {
    snprintf(path, sizeof path, "/console/GAME/20/200000%02X.TIL", i);
    IS(path, "g");
    CHECK_EQ(__real_f_stat(path, &fi), FR_OK);
  }
  look_at_all("e");
  /* So does one of DISK/: its size is its own, not GAME/'s folder's. */
  for (int i = 0; i < 40; i++) {
    put("/console/tmp.download", "h");
    snprintf(path, sizeof path, "/console/DISK/20/200000%02X.D01", i);
    CHECK_EQ(__wrap_f_rename("/console/tmp.download", path), FR_OK);
  }
  for (int i = 0; i < 40; i++) {
    snprintf(path, sizeof path, "/console/DISK/20/200000%02X.D01", i);
    IS(path, "h");
    CHECK_EQ(__real_f_stat(path, &fi), FR_OK);
  }
  /* A folder above of two clusters in a row, which has no chain in the FAT. */
  f_mkdir("/row");
  f_mkdir("/row/DISK");
  put("/row/next", "x"); /* the cluster after it, until it is asked for */
  for (int i = 0; i < 10; i++) {
    if (i == 5) CHECK_EQ(f_unlink("/row/next"), FR_OK);
    snprintf(path, sizeof path, "/row/DISK/%02X", i);
    CHECK_EQ(f_mkdir(path), FR_OK);
    snprintf(path, sizeof path, "/row/DISK/%02X/00000000.SET", i);
    put(path, "r");
  }
  for (int i = 0; i < 20; i++) {
    snprintf(path, sizeof path, "/row/DISK/%02X/00000000.SET", i % 10);
    IS(path, "r");
  }
  CHECK_EQ(s_above[2].size, 1024 | 2);
  insert(1); /* a FAT32 card after it, and back */
  IS("/console/GAME/34/34000000.PIC", "b34");
  insert(0);
  IS("/console/GAME/34/34000000.PIC", "e34");
  look_at_all("e");
  TEST_END();
}
