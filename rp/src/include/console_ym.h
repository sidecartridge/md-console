/**
 * File: console_ym.h
 * Description: One VBL of md-console's sound on the ST's YM2149: the
 *              tune's frame of registers, the music's fade, and a menu
 *              sound that takes channel C for its frames. Plain C, no SDK:
 *              tests/host/test_console_ym.c.
 */
#ifndef CONSOLE_YM_H
#define CONSOLE_YM_H

#include <stdbool.h>
#include <stdint.h>

#define CONSOLE_YM_REGS 14        /* registers 0..13 a frame, as a tune stores them */
#define CONSOLE_YM_NO_WRITE 255u  /* register 13: no write (it restarts the envelope) */
#define CONSOLE_YM_FADE_ONE 100   /* the music at full volume */
#define CONSOLE_YM_FADE_STEP 4    /* a fade's step a VBL: half a second end to end */
#define CONSOLE_YM_FX_MAX 12      /* the longest menu sound, in VBLs */

typedef enum {
  CONSOLE_SND_MOVE,   /* a step left or right */
  CONSOLE_SND_FAST,   /* a step of a fast repeat: softer */
  CONSOLE_SND_LETTER, /* a new letter: its pitch rises from 0 to Z */
  CONSOLE_SND_EDGE,   /* the end of a row */
  CONSOLE_SND_OPEN,   /* the preview opens */
  CONSOLE_SND_BACK,   /* back to browsing */
  CONSOLE_SND_PLAY,   /* the game starts */
  CONSOLE_SND_DENIED, /* fire cannot act yet */
  CONSOLE_SND_READY,  /* the disks have arrived */
  CONSOLE_SND_BOUNCE, /* the intro's logo lands: arg its loudness, 1..15 */
  CONSOLE_SND_JINGLE, /* the intro's logo has landed for good: three notes */
  CONSOLE_SND_COUNT
} console_sound_t;

typedef struct {
  uint16_t period; /* channel C's tone period */
  uint8_t volume;  /* 0..15 */
  uint8_t noise;   /* the noise period, 0: no noise */
} console_ym_step_t;

typedef struct {
  console_ym_step_t fx[CONSOLE_YM_FX_MAX];
  uint8_t fx_len, fx_at;
  int fade, fade_target; /* 0..CONSOLE_YM_FADE_ONE */
} console_ym_t;

void console_ym_init(console_ym_t *ym);

/* A tune has 50 frames a second and the ST plays one a VBL: with a 60 Hz
 * display (a TT, a Falcon on a VGA monitor) one VBL in six holds the last
 * frame. The rate is measured, over CONSOLE_PACE_VBLS at a time. */
#define CONSOLE_PACE_VBLS 50
typedef struct {
  uint32_t from_us;
  uint8_t vbls, turn;
  bool started, fast;
} console_pace_t;
/* A VBL seen at `now_us`: true when it holds. */
bool console_pace_hold(console_pace_t *p, uint32_t now_us);

/* Start a menu sound, cutting off the one playing; `arg` is the letter's
 * place on the rail (0..26) for CONSOLE_SND_LETTER. */
void console_ym_sound(console_ym_t *ym, console_sound_t sound, int arg);

/* Fade the music towards `target` (0..CONSOLE_YM_FADE_ONE). */
void console_ym_fade_to(console_ym_t *ym, int target);

/* One VBL's registers into regs[CONSOLE_YM_REGS]: the tune's frame (NULL:
 * no music), faded, with the menu sound on channel C; register 13 is
 * CONSOLE_YM_NO_WRITE when it must not be written. Register 7 always keeps
 * both I/O ports as outputs (port A selects the ST's floppy drive). */
void console_ym_vbl(console_ym_t *ym, const uint8_t *tune,
                    uint8_t regs[CONSOLE_YM_REGS]);

#endif /* CONSOLE_YM_H */
