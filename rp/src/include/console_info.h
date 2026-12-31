/**
 * File: console_info.h
 * Description: The information screen (F3): how much of the catalogue is on
 *              the card and still to come, what is arriving now or why
 *              nothing is, the network, the card, the ST and the settings.
 *              It only shows: nothing is changed there.
 */
#ifndef CONSOLE_INFO_H
#define CONSOLE_INFO_H

#include <stdbool.h>
#include <stdint.h>

/* What the menu knows, each frame. */
typedef struct {
  int lists;       /* the letters' lists on the card, of CONSOLE_LETTERS_MAX */
  uint32_t games;  /* and the games in them */
  bool walk_done;  /* the background download has gone through every game */
  bool walk_waiting; /* some files failed: tried again after a wait */
  int prefetch;    /* the PREFETCH setting */
} console_info_menu_t;

/* Shown from now on; `mem` is the counter's (console_count.h). */
void console_info_open(void *mem, uint32_t size);
void console_info_close(void);

/* One frame: a piece of the counting, then the screen drawn, `quiet` for its
 * labels and `bar` for the bar's empty part. */
void console_info_frame(const console_info_menu_t *menu, uint32_t now_ms, uint8_t ground,
                        uint8_t quiet, uint8_t bar);

#endif /* CONSOLE_INFO_H */
