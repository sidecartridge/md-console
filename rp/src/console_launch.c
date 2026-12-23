/**
 * File: console_launch.c
 * Description: starting a game; see console_launch.h.
 */
#include "console_launch.h"

#include "aconfig.h"
#include "blink.h"
#include "cart_shared.h"
#include "commemul.h"
#include "console_content.h"
#include "console_floppy.h"
#include "constants.h"
#include "debug.h"
#include "ff.h"
#include "hardware/watchdog.h"
#include "memfunc.h"
#include "pico/stdlib.h"
#include "reset.h"
#include "romemul.h"
#include "sdcard.h"
#include "settings.h"
#include "target_launch.h" /* the launch image; included here only */

#include <stdlib.h>
#include <string.h>

/* Scratch words 0..3: the SDK's watchdog_reboot() uses 4..7. */
#define LAUNCH_MAGIC 0x4C4E4348u /* "LNCH" */
#define BACK_MAGIC 0x4241434Bu   /* "BACK" */

void console_launch_go(const console_launch_t *launch) {
  DPRINTF("launch: game %08lX, disk set %08lX\n", (unsigned long)launch->game_id,
          (unsigned long)launch->set_id);
  watchdog_hw->scratch[0] = LAUNCH_MAGIC;
  watchdog_hw->scratch[1] = launch->game_id;
  watchdog_hw->scratch[2] = launch->set_id;
  watchdog_hw->scratch[3] =
      (uint32_t)(uint8_t)launch->letter | ((uint32_t)launch->game_disk << 8);
  /* As st_session_return_to_booster(): the ST sees CMD_RESET within a VBL,
   * waits a couple of seconds in its own RAM and cold-resets, by when the
   * RP serves the floppy image. */
  *((volatile uint32_t *)((uintptr_t)&__rom_in_ram_start__ +
                          CART_CMD_SENTINEL_OFFSET)) =
      cart_asM68kLong(CART_CMD_RESET);
  sleep_ms(100); /* several VBLs: the ST must see it before the bus goes */
  reset_device();
}

bool console_launch_take(console_launch_t *out) {
  if (watchdog_hw->scratch[0] != LAUNCH_MAGIC) return false;
  out->game_id = watchdog_hw->scratch[1];
  out->set_id = watchdog_hw->scratch[2];
  out->letter = (char)(watchdog_hw->scratch[3] & 0xFFu);
  out->game_disk = (uint8_t)(watchdog_hw->scratch[3] >> 8);
  watchdog_hw->scratch[0] = 0;
  return true;
}

void console_launch_mark_back(void) { watchdog_hw->scratch[0] = BACK_MAGIC; }

bool console_launch_came_back(void) {
  if (watchdog_hw->scratch[0] != BACK_MAGIC) return false;
  watchdog_hw->scratch[0] = 0;
  return true;
}

void console_launch_rw_path(uint32_t set_id, int disk, char path[CONSOLE_PATH_MAX]) {
  char rel[40];
  snprintf(rel, sizeof rel, "PLAY/%08lX/D%02d.rw", (unsigned long)set_id, disk + 1);
  console_content_file_path(rel, path);
}

/* The preparation's state; its buffer and files on the heap while the
 * launch screen is up (static RAM is short). */
#define COPY_PIECE 4096u
typedef struct {
  FIL src, dst;
  uint8_t buf[COPY_PIECE];
} copy_mem_t;
static copy_mem_t *s_copy;
static uint32_t s_copy_set;
static int s_copy_disks, s_copy_disk; /* the disk being copied, or the next */
static bool s_copy_open;              /* src and dst open for s_copy_disk */
static uint32_t s_copy_size[CONSOLE_SET_DISKS_MAX];
static bool s_copy_needed[CONSOLE_SET_DISKS_MAX];
static uint64_t s_copy_done, s_copy_total;
static const char *s_copy_failed;

static void copy_tmp_path(int disk, char path[CONSOLE_PATH_MAX]) {
  console_launch_rw_path(s_copy_set, disk, path);
  size_t n = strlen(path);
  snprintf(path + n - 3, 5, ".tmp"); /* Dnn.rw -> Dnn.tmp */
}

bool console_launch_prepare(uint32_t set_id, const console_set_t *set) {
  console_launch_prepare_cancel();
  s_copy = malloc(sizeof *s_copy);
  if (!s_copy) return false;
  s_copy_set = set_id;
  s_copy_disks = set->disks;
  s_copy_disk = 0;
  s_copy_open = false;
  s_copy_done = s_copy_total = 0;
  s_copy_failed = NULL;
  char path[CONSOLE_PATH_MAX];
  for (int i = 0; i < set->disks; i++) {
    FILINFO fi;
    console_launch_rw_path(set_id, i, path);
    s_copy_size[i] = set->disk[i].size;
    /* A copy there is the player's, saves and all: kept whatever its size (it
     * took its name only once whole), and never replaced because the card
     * could not be read. */
    FRESULT there = f_stat(path, &fi);
    s_copy_needed[i] = there == FR_NO_FILE || there == FR_NO_PATH;
    if (there != FR_OK && !s_copy_needed[i]) s_copy_failed = "The card cannot be read";
    if (s_copy_needed[i]) s_copy_total += set->disk[i].size;
  }
  /* PLAY/ and PLAY/<set>/; already there is fine. */
  console_content_file_path("PLAY", path);
  f_mkdir(path);
  char rel[24];
  snprintf(rel, sizeof rel, "PLAY/%08lX", (unsigned long)set_id);
  console_content_file_path(rel, path);
  f_mkdir(path);
  DPRINTF("launch: %llu bytes to copy\n", (unsigned long long)s_copy_total);
  return true;
}

static bool copy_fail(const char *why) {
  if (s_copy_open) {
    f_close(&s_copy->src);
    f_close(&s_copy->dst);
    s_copy_open = false;
  }
  s_copy_failed = why;
  DPRINTF("launch: copy failed, %s\n", why);
  return false;
}

bool console_launch_prepare_step(uint32_t budget_us, uint64_t *done, uint64_t *total,
                                 const char **failed) {
  uint32_t start = time_us_32();
  while (s_copy && !s_copy_failed && s_copy_disk < s_copy_disks) {
    int i = s_copy_disk;
    char path[CONSOLE_PATH_MAX], tmp[CONSOLE_PATH_MAX];
    if (!s_copy_needed[i]) {
      s_copy_disk++;
      continue;
    }
    if (!s_copy_open) {
      char ext[8];
      snprintf(ext, sizeof ext, "D%02d", i + 1);
      console_item_path("DISK", s_copy_set, ext, path);
      copy_tmp_path(i, tmp);
      if (f_open(&s_copy->src, path, FA_READ) != FR_OK) return copy_fail("A disk is missing");
      if (f_open(&s_copy->dst, tmp, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) {
        f_close(&s_copy->src);
        return copy_fail("The card cannot be written");
      }
      s_copy_open = true;
    }
    if (time_us_32() - start >= budget_us) break;
    UINT got = 0, put = 0;
    if (f_read(&s_copy->src, s_copy->buf, COPY_PIECE, &got) != FR_OK) {
      return copy_fail("A disk cannot be read");
    }
    if (got && (f_write(&s_copy->dst, s_copy->buf, got, &put) != FR_OK || put != got)) {
      return copy_fail("The card is full");
    }
    s_copy_done += got;
    if (got < COPY_PIECE) { /* the disk's end */
      f_close(&s_copy->src);
      bool ok = f_close(&s_copy->dst) == FR_OK && f_size(&s_copy->dst) == s_copy_size[i];
      s_copy_open = false;
      copy_tmp_path(i, tmp);
      console_launch_rw_path(s_copy_set, i, path);
      if (!ok || f_rename(tmp, path) != FR_OK) {
        f_unlink(tmp);
        return copy_fail("The card cannot be written");
      }
      DPRINTF("launch: copied %s\n", path);
      s_copy_disk++;
    }
  }
  if (done) *done = s_copy_done;
  if (total) *total = s_copy_total;
  if (failed) *failed = s_copy_failed;
  return s_copy && !s_copy_failed && s_copy_disk >= s_copy_disks;
}

void console_launch_prepare_cancel(void) {
  if (!s_copy) return;
  if (s_copy_open) {
    char tmp[CONSOLE_PATH_MAX];
    f_close(&s_copy->src);
    f_close(&s_copy->dst);
    copy_tmp_path(s_copy_disk, tmp);
    f_unlink(tmp); /* never part of a copy under its final name */
    s_copy_open = false;
  }
  free(s_copy);
  s_copy = NULL;
}

/* The disk set's disks in drive A's slots, from the game's own disk on in the
 * set's order, wrapping (a game on a set's third disk boots that disk, and
 * SELECT goes on to the fourth): the Drives Emulator's settings, set in RAM
 * and never saved. Every disk plays from its playing copy (PLAY/<set>/Dnn.rw,
 * the launch screen made it); without one, from the cache, read-only. */
static bool launch_disks(const console_launch_t *launch) {
  static const char *const slot[] = {
      ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A,   ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_2,
      ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_3, ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_4,
      ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_5, ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_6,
      ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_7, ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_8,
      ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_9};
  console_set_t set;
  if (!console_set_load(launch->set_id, &set)) {
    DPRINTF("launch: disk set %08lX not on the card\n", (unsigned long)launch->set_id);
    return false;
  }
  SettingsContext *ctx = aconfig_getContext();
  int first = launch->game_disk >= 1 && launch->game_disk <= set.disks ? launch->game_disk - 1 : 0;
  console_floppy_set_disks(first + 1, set.disks); /* SELECT blinks the set's numbers */
  for (int k = 0; k < set.disks; k++) {
    int i = (first + k) % set.disks; /* slot k holds the set's disk i */
    char ext[8], path[CONSOLE_PATH_MAX], rw[CONSOLE_PATH_MAX];
    snprintf(ext, sizeof ext, "D%02d", i + 1);
    console_item_path("DISK", launch->set_id, ext, path);
    console_launch_rw_path(launch->set_id, i, rw);
    FILINFO fi;
    const char *use = f_stat(rw, &fi) == FR_OK ? rw : path;
    settings_put_string(ctx, slot[k], use);
    DPRINTF("launch: drive A slot %d: %s (%s)\n", k + 1, use,
            set.disk[i].label);
  }
  return true;
}

static void set_ask(uint16_t answer) {
  *((volatile uint16_t *)((uintptr_t)&__rom_in_ram_start__ + CONSOLE_LAUNCH_ASK_OFFSET)) =
      answer;
}

void console_launch_ask_menu(void) {
  set_ask(CONSOLE_LAUNCH_ASK_MENU);
  DPRINTF("launch: the floppy runs; the ST's next boot is the menu\n");
}

void console_launch_run(const console_launch_t *launch) {
  /* As emul_start(): the window cleared, then the image; the bus; the
   * capture ring the floppy's commands arrive through. The image's boot
   * runs the floppy this once (CONSOLE_LAUNCH_ASK_OFFSET). */
  COPY_FIRMWARE_TO_RAM((uint16_t *)target_launch, target_launch_length);
  set_ask(CONSOLE_LAUNCH_ASK_FLOPPY);
  if (init_romemul(false) < 0) panic("init_romemul failed");
  if (commemul_init() < 0) panic("commemul_init failed");

  static FATFS fsys;
  SettingsConfigEntry *folder =
      settings_find_entry(aconfig_getContext(), ACONFIG_PARAM_FOLDER);
  const char *folderName = folder ? folder->value : "/console";
  if (sdcard_initFilesystem(&fsys, folderName) != SDCARD_INIT_OK) {
    DPRINTF("launch: no SD card\n");
  }
  console_content_init(folderName);
  if (!launch_disks(launch)) {
    /* Nothing to boot: the floppy stays off and the ST boots without it. */
    settings_put_string(aconfig_getContext(), ACONFIG_PARAM_DRIVES_FLOPPY_ENABLED,
                        "false");
  }
  blink_init(); /* the green LED shows the floppy's activity */
  console_floppy_run(); /* does not return */
}
