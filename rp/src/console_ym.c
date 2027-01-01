/**
 * File: console_ym.c
 * Description: One VBL of md-console's sound on the YM2149 (console_ym.h).
 *              The menu sounds are the design's (a tick, a note per letter,
 *              arpeggios), as tone periods at the ST's 2 MHz YM clock.
 */
#include "console_ym.h"

#include <string.h>

#define YM_CLOCK 2000000
#define PORTS_OUT 0xC0u   /* register 7: I/O ports A and B as outputs */
#define TONE_C_OFF 0x04u  /* register 7: channel C's tone off */
#define NOISE_C_OFF 0x20u /* register 7: channel C's noise off */
#define ENVELOPE 0x10u    /* a volume register: the envelope drives it */

static uint16_t note(int hz) {
  return (uint16_t)((YM_CLOCK + 8 * hz) / (16 * hz));
}

/* The letter's notes climb this scale from 0 to Z. */
static const int k_scale[] = {262, 294, 330, 392, 440,  523,  587, 659,
                              784, 880, 1047, 1175, 1319, 1568, 1760};
#define SCALE_LEN ((int)(sizeof k_scale / sizeof k_scale[0]))

typedef struct {
  int hz;
  uint8_t volume, noise;
} step_t;

#define S(...) {__VA_ARGS__}
static const step_t k_move[] = {S(1760, 14, 0), S(1760, 10, 0)};
static const step_t k_fast[] = {S(1760, 11, 0)};
static const step_t k_edge[] = {S(80, 15, 20), S(70, 13, 26), S(60, 9, 31)};
static const step_t k_open[] = {S(523, 15, 0),  S(659, 15, 0),  S(784, 15, 0),
                                S(1047, 15, 0), S(1047, 11, 0), S(1047, 7, 0),
                                S(1047, 4, 0)};
static const step_t k_back[] = {S(784, 15, 0), S(523, 13, 0), S(392, 9, 0),
                                S(392, 5, 0)};
static const step_t k_play[] = {
    S(523, 15, 0),  S(659, 15, 0),  S(784, 15, 0),  S(1047, 15, 0),
    S(1319, 15, 0), S(1568, 15, 0), S(2093, 15, 6), S(2093, 13, 4),
    S(2093, 11, 2), S(2093, 8, 1),  S(2093, 5, 1)};
static const step_t k_denied[] = {S(160, 15, 0), S(0, 0, 0), S(0, 0, 0),
                                  S(160, 15, 0), S(160, 10, 0)};
static const step_t k_ready[] = {S(1319, 15, 0), S(1319, 12, 0), S(1976, 15, 0),
                                 S(1976, 13, 0), S(1976, 10, 0), S(1976, 7, 0),
                                 S(1976, 4, 0)};
/* A basketball's bounce, scaled by the landing's loudness: a bright slap
 * (a little noise on the hit), then a hollow tone that falls and dies out
 * in about 120 ms. */
static const step_t k_bounce[] = {S(210, 15, 4), S(190, 14, 0), S(170, 11, 0),
                                  S(155, 8, 0),  S(145, 5, 0),  S(140, 2, 0)};
/* The intro's last word: C, E, then G held and fading, rising. */
static const step_t k_jingle[] = {S(1047, 15, 0), S(1047, 13, 0), S(1047, 9, 0),
                                  S(1319, 15, 0), S(1319, 13, 0), S(1319, 9, 0),
                                  S(1568, 15, 0), S(1568, 14, 0), S(1568, 12, 0),
                                  S(1568, 9, 0),  S(1568, 6, 0),  S(1568, 3, 0)};
#undef S

static const struct {
  const step_t *steps;
  uint8_t len;
} k_sounds[CONSOLE_SND_COUNT] = {
#define T(a) {a, (uint8_t)(sizeof a / sizeof a[0])}
    [CONSOLE_SND_MOVE] = T(k_move),   [CONSOLE_SND_FAST] = T(k_fast),
    [CONSOLE_SND_LETTER] = {NULL, 4}, [CONSOLE_SND_EDGE] = T(k_edge),
    [CONSOLE_SND_OPEN] = T(k_open),   [CONSOLE_SND_BACK] = T(k_back),
    [CONSOLE_SND_PLAY] = T(k_play),   [CONSOLE_SND_DENIED] = T(k_denied),
    [CONSOLE_SND_READY] = T(k_ready), [CONSOLE_SND_BOUNCE] = T(k_bounce),
    [CONSOLE_SND_JINGLE] = T(k_jingle),
#undef T
};

void console_ym_init(console_ym_t *ym) {
  memset(ym, 0, sizeof *ym);
  ym->fade = ym->fade_target = CONSOLE_YM_FADE_ONE;
}

void console_ym_sound(console_ym_t *ym, console_sound_t sound, int arg) {
  if ((unsigned)sound >= CONSOLE_SND_COUNT) return;
  ym->fx_at = 0;
  if (sound == CONSOLE_SND_LETTER) {
    int k = arg < 0 ? 0 : arg;
    int i = k * SCALE_LEN / 28;
    int hz = k_scale[i < SCALE_LEN ? i : SCALE_LEN - 1];
    static const uint8_t vols[] = {15, 14, 10, 6};
    for (int s = 0; s < 4; s++) {
      ym->fx[s].period = note(s == 0 ? hz : hz * 3 / 2);
      ym->fx[s].volume = vols[s];
      ym->fx[s].noise = 0;
    }
    ym->fx_len = 4;
    return;
  }
  for (int s = 0; s < k_sounds[sound].len; s++) {
    const step_t *st = &k_sounds[sound].steps[s];
    ym->fx[s].period = st->hz ? note(st->hz) : 0;
    ym->fx[s].volume = st->volume;
    ym->fx[s].noise = st->noise;
    if (sound == CONSOLE_SND_BOUNCE) {
      int loud = arg < 1 ? 1 : arg > 15 ? 15 : arg;
      ym->fx[s].volume = (uint8_t)(st->volume * loud / 15);
    }
  }
  ym->fx_len = k_sounds[sound].len;
}

void console_ym_fade_to(console_ym_t *ym, int target) {
  ym->fade_target = target < 0 ? 0
                    : target > CONSOLE_YM_FADE_ONE ? CONSOLE_YM_FADE_ONE
                                                   : target;
}

bool console_pace_hold(console_pace_t *p, uint32_t now_us) {
  if (!p->started) {
    *p = (console_pace_t){.from_us = now_us, .started = true};
    return false;
  }
  if (++p->vbls == CONSOLE_PACE_VBLS) { /* 1 s at 50 Hz, 0.83 s at 60 */
    p->fast = now_us - p->from_us < CONSOLE_PACE_VBLS * 18333u;
    p->from_us = now_us;
    p->vbls = 0;
  }
  if (!p->fast || ++p->turn < 6) return false;
  p->turn = 0;
  return true;
}

void console_ym_vbl(console_ym_t *ym, const uint8_t *tune,
                    uint8_t regs[CONSOLE_YM_REGS]) {
  memset(regs, 0, CONSOLE_YM_REGS);
  regs[7] = 0x3F; /* every tone and noise off */
  regs[13] = CONSOLE_YM_NO_WRITE;
  if (ym->fade < ym->fade_target) {
    ym->fade += CONSOLE_YM_FADE_STEP;
    if (ym->fade > ym->fade_target) ym->fade = ym->fade_target;
  } else if (ym->fade > ym->fade_target) {
    ym->fade -= CONSOLE_YM_FADE_STEP;
    if (ym->fade < ym->fade_target) ym->fade = ym->fade_target;
  }
  if (tune) {
    memcpy(regs, tune, CONSOLE_YM_REGS);
    for (int c = 8; c <= 10; c++) {
      if (regs[c] & ENVELOPE) {
        /* an envelope's level cannot be scaled: silent below half */
        if (ym->fade * 2 < CONSOLE_YM_FADE_ONE) regs[c] = 0;
      } else {
        regs[c] = (uint8_t)(((regs[c] & 15) * ym->fade +
                             CONSOLE_YM_FADE_ONE / 2) /
                            CONSOLE_YM_FADE_ONE);
      }
    }
  }
  if (ym->fx_at < ym->fx_len) {
    const console_ym_step_t *s = &ym->fx[ym->fx_at++];
    regs[4] = (uint8_t)(s->period & 0xFF);
    regs[5] = (uint8_t)(s->period >> 8);
    regs[10] = s->volume;
    regs[7] = (uint8_t)((regs[7] & ~(TONE_C_OFF | NOISE_C_OFF)) |
                        (s->noise ? 0 : NOISE_C_OFF));
    if (s->noise) regs[6] = s->noise;
  }
  regs[7] |= PORTS_OUT;
}
