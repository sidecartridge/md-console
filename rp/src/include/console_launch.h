/**
 * File: console_launch.h
 * Description: starting a game. Fire on "play" records the game in the
 *              watchdog's scratch words, which survive the RP's restart and
 *              not a power cycle, asks the ST for a cold reset and restarts
 *              the RP; at the next boot emul.c takes the record (once) and
 *              serves the floppy image instead of the menu.
 */
#ifndef CONSOLE_LAUNCH_H
#define CONSOLE_LAUNCH_H

#include <stdbool.h>
#include <stdint.h>

#include "console_content.h"

/* The launch image asks at every ST boot whether to run the floppy: a word
 * the RP writes in the launch window, just below the floppy's exchange area
 * (the image ends before it: build.sh's launch_max), read by launch.s's
 * pre_auto. FLOPPY on the first boot after the launch; the RP writes MENU
 * once the floppy has spoken, so any later boot (the reset button, a power
 * cycle that left the RP powered) asks for the menu: launch.s then reads
 * the three ROM3 words below in a row, waits in RAM and cold-resets, and
 * the RP restarts into md-console. Mirrored in launch.s (test_layout.py). */
#define CONSOLE_LAUNCH_ASK_OFFSET 0x81FC
#define CONSOLE_LAUNCH_ASK_FLOPPY 0x464C /* "FL" */
#define CONSOLE_LAUNCH_ASK_MENU 0x4D45   /* "ME" */
#define CONSOLE_LAUNCH_MENU_SIGNAL_1 0x4D44 /* ROM3 reads at $FBxxxx, in order */
#define CONSOLE_LAUNCH_MENU_SIGNAL_2 0x434E
#define CONSOLE_LAUNCH_MENU_SIGNAL_3 0x4D4E

typedef struct {
  uint32_t game_id; /* the game's id in its letter's index */
  uint32_t set_id;  /* its disk set, DISK/<xx>/<set>.SET */
  char letter;      /* the letter whose index holds the record */
  uint8_t game_disk; /* the set's disk the game is on, 1-based (0: the first) */
} console_launch_t;

/* A disk's playing copy, PLAY/<set>/Dnn.rw under the app's folder: every
 * disk plays from one (the floppy writes only to images named .rw), made on
 * the launch screen and kept, saves and all, outside the checked cache. */
void console_launch_rw_path(uint32_t set_id, int disk, char path[CONSOLE_PATH_MAX]);

/* The launch screen's preparation: the set's disks without a playing copy
 * copied, a few milliseconds a call, each under a temporary name renamed
 * when whole. Start: false when there is no memory for it. Step: true once
 * every copy is there; the bytes copied of those to copy; a failure (the
 * card full, say) stops it, with a reason. Cancel frees it. */
bool console_launch_prepare(uint32_t set_id, const console_set_t *set);
bool console_launch_prepare_step(uint32_t budget_us, uint64_t *done, uint64_t *total,
                                 const char **failed);
void console_launch_prepare_cancel(void);

/* Records the launch, asks the ST for a cold reset and restarts the RP.
 * Does not return. */
void console_launch_go(const console_launch_t *launch);

/* At boot: true, with the record, when the last restart was a launch. The
 * record is cleared, so the restart after it is the menu again. */
bool console_launch_take(console_launch_t *out);

/* md-console restarting the RP to come back to its own menu (from a game, or
 * SELECT in the menu): marked just before, asked once at the next boot. Any
 * other start (a power-on, Booster starting the app) has no mark, and plays
 * the logo's intro. */
void console_launch_mark_back(void);
bool console_launch_came_back(void);

/* At boot after a launch, in place of the menu: serves the launch image (the
 * Drives Emulator's floppy), puts the game's disk set in drive A's slots in
 * its order and runs the floppy until the RP restarts. Does not return. */
void console_launch_run(const console_launch_t *launch);

/* Once the floppy has spoken: the launch image's next boot asks for the
 * menu (CONSOLE_LAUNCH_ASK_OFFSET). */
void console_launch_ask_menu(void);

#endif /* CONSOLE_LAUNCH_H */
