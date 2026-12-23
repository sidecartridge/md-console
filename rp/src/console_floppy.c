/**
 * File: console_floppy.c
 * Description: the Drives Emulator's floppy during a launch; see
 *              console_floppy.h.
 */
#include "console_floppy.h"

#include "blink.h"
#include "chandler.h"
#include "console_launch.h"
#include "console_net.h"
#include "fb_chunked.h"
#include "floppy.h"
#include "reset.h"
#include "select.h"

static bool s_active;
static bool s_spoke;            /* the floppy has sent a command this boot */
static int s_signal_at;         /* words of the menu signal seen in a row */
static volatile bool s_to_menu; /* the ST rebooted and asked for the menu */

bool console_floppy_active(void) { return s_active; }

static int s_first_disk = 1, s_disks = 1;

void console_floppy_set_disks(int first, int disks) {
  s_first_disk = first >= 1 ? first : 1;
  s_disks = disks >= 1 ? disks : 1;
}

void console_floppy_select(void) {
  if (!s_active) return;
  if (!floppy_canCycleDriveA()) {
    DPRINTF("launch: SELECT, the set has one disk\n");
    return;
  }
  uint8_t slot = 0;
  FRESULT res = floppy_cycleDriveA(&slot);
  if (res != FR_OK) {
    DPRINTF("launch: SELECT, the disk did not change (FRESULT %d)\n", (int)res);
    return;
  }
  /* The set's number of the disk now in drive A, blinked on the LED. */
  int disk = (s_first_disk - 1 + (slot >= 1 ? slot - 1 : 0)) % s_disks + 1;
  DPRINTF("launch: SELECT, drive A slot %u: the set's disk %d\n", (unsigned)slot, disk);
  blink_startCountSequence((uint8_t)disk);
}

/* Every ROM3 word, before the floppy's parser: its first command header
 * makes the image's next boot ask for the menu; the image's menu signal,
 * three words in a row, brings the RP back to md-console. */
static void watch_sample(uint16_t sample) {
  static const uint16_t k_signal[3] = {CONSOLE_LAUNCH_MENU_SIGNAL_1, CONSOLE_LAUNCH_MENU_SIGNAL_2,
                                       CONSOLE_LAUNCH_MENU_SIGNAL_3};
  if (!s_spoke && (uint16_t)(sample ^ CHANDLER_ADDRESS_HIGH_BIT) == PROTOCOL_HEADER) {
    s_spoke = true;
    console_launch_ask_menu();
  }
  if (sample == k_signal[s_signal_at]) {
    if (++s_signal_at == 3) {
      s_signal_at = 0;
      s_to_menu = true;
    }
  } else {
    s_signal_at = sample == k_signal[0] ? 1 : 0;
  }
}

static void select_tap(void) { console_floppy_select(); }

void console_floppy_run(void) {
  /* The command buffers (12.5 KB) in the menu's framebuffer, which nothing
   * draws into during a launch. */
  _Static_assert(CHANDLER_MEMORY_BYTES <= sizeof(fb_chunked_buffer),
                 "the command buffers do not fit the framebuffer");
  chandler_setMemory(fb_chunked_buffer);
  chandler_init();
  floppy_init();
  chandler_addCB(floppy_loop);
  chandler_setSampleHook(watch_sample);
  select_setResetCallback(select_tap);
  s_active = true;
  DPRINTF("launch: the floppy is ready\n");
  while (true) {
    select_poll();
    if (consoleQuiet) { /* the probe is about to stop or restart the RP */
      if (!consoleQuietAck) {
        floppy_flush(); /* the game's disk writes on the card first */
        consoleQuietAck = 1;
      }
      continue;
    }
    chandler_loop();
    floppy_tick();
    blink_poll();
    if (s_to_menu) {
      DPRINTF("launch: the ST rebooted, back to the menu\n");
      floppy_flush(); /* the game's writes on the card before the restart */
      console_launch_mark_back();
      reset_device();
    }
  }
}
