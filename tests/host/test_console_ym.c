// units: rp/src/console_ym.c rp/src/ym_ring.c
/* One VBL of the menu's sound: the tune's registers through, the ports kept
 * as outputs, the fade, a menu sound on channel C and given back; and the
 * ring's words and end marker. */
#include <string.h>

#include "cart_shared.h"
#include "console_ym.h"
#include "test.h"
#include "ym_ring.h"

static const uint8_t k_frame[CONSOLE_YM_REGS] = {23, 14, 125, 2, 150, 6, 0,
                                                 0x38, 12, 15, 16, 53, 0, 10};

static void silence(void) {
  console_ym_t ym;
  uint8_t r[CONSOLE_YM_REGS];
  console_ym_init(&ym);
  console_ym_vbl(&ym, NULL, r);
  CHECK_EQ(r[7], 0xFF); /* everything off, the ports outputs */
  CHECK_EQ(r[8] | r[9] | r[10], 0);
  CHECK_EQ(r[13], CONSOLE_YM_NO_WRITE);
}

static void tune_through(void) {
  console_ym_t ym;
  uint8_t r[CONSOLE_YM_REGS];
  console_ym_init(&ym);
  console_ym_vbl(&ym, k_frame, r);
  for (int i = 0; i < CONSOLE_YM_REGS; i++) {
    if (i != 7) CHECK_EQ(r[i], k_frame[i]);
  }
  CHECK_EQ(r[7], 0x38 | 0xC0); /* port A drives the floppy: never an input */
}

static void fade(void) {
  console_ym_t ym;
  uint8_t r[CONSOLE_YM_REGS];
  console_ym_init(&ym);
  console_ym_fade_to(&ym, 0);
  int frames = 0;
  do {
    console_ym_vbl(&ym, k_frame, r);
    frames++;
    if (frames == 10) { /* fade 60: 12 -> 7, 15 -> 9, the envelope kept */
      CHECK_EQ(r[8], 7);
      CHECK_EQ(r[9], 9);
      CHECK_EQ(r[10], 16);
    }
    if (frames == 14) CHECK_EQ(r[10], 0); /* below half: the envelope off */
  } while (ym.fade > 0 && frames < 100);
  CHECK_EQ(frames, CONSOLE_YM_FADE_ONE / CONSOLE_YM_FADE_STEP);
  CHECK_EQ(r[8] | r[9] | r[10], 0);
  console_ym_fade_to(&ym, CONSOLE_YM_FADE_ONE);
  for (int i = 0; i < 25; i++) console_ym_vbl(&ym, k_frame, r);
  CHECK_EQ(r[8], 12);
  CHECK_EQ(r[10], 16);
}

static void sound_on_c(void) {
  console_ym_t ym;
  uint8_t r[CONSOLE_YM_REGS];
  console_ym_init(&ym);
  console_ym_sound(&ym, CONSOLE_SND_MOVE, 0);
  console_ym_vbl(&ym, k_frame, r);
  CHECK_EQ(r[4] | r[5] << 8, 71); /* 1,760 Hz at 2 MHz */
  CHECK_EQ(r[10], 14);
  CHECK_EQ(r[7] & 0x24, 0x20); /* tone C on, noise C off */
  CHECK_EQ(r[8], 12);          /* A and B still the tune's */
  console_ym_vbl(&ym, k_frame, r);
  CHECK_EQ(r[10], 10);
  console_ym_vbl(&ym, k_frame, r); /* given back */
  CHECK_EQ(r[4], 150);
  CHECK_EQ(r[10], 16);
  CHECK_EQ(r[7], 0x38 | 0xC0);
  /* noise: the edge's thud */
  console_ym_sound(&ym, CONSOLE_SND_EDGE, 0);
  console_ym_vbl(&ym, NULL, r);
  CHECK_EQ(r[7] & 0x24, 0);
  CHECK_EQ(r[6], 20);
  CHECK_EQ(r[7] & 0xC0, 0xC0);
  /* a letter's pitch rises from 0 to Z */
  uint8_t r0[CONSOLE_YM_REGS], rz[CONSOLE_YM_REGS];
  console_ym_sound(&ym, CONSOLE_SND_LETTER, 0);
  console_ym_vbl(&ym, NULL, r0);
  console_ym_sound(&ym, CONSOLE_SND_LETTER, 26);
  console_ym_vbl(&ym, NULL, rz);
  CHECK((rz[4] | rz[5] << 8) < (r0[4] | r0[5] << 8));
  /* the intro's landing: a basketball's slap, softer for a lower hop */
  uint8_t loud[CONSOLE_YM_REGS], soft[CONSOLE_YM_REGS];
  console_ym_sound(&ym, CONSOLE_SND_BOUNCE, 15);
  console_ym_vbl(&ym, NULL, loud);
  console_ym_sound(&ym, CONSOLE_SND_BOUNCE, 6);
  console_ym_vbl(&ym, NULL, soft);
  CHECK_EQ(loud[7] & 0x20, 0); /* noise on channel C */
  CHECK_EQ(loud[10], 15);
  CHECK(soft[10] > 0 && soft[10] < loud[10]);
  /* the intro's jingle: three notes, rising */
  console_ym_sound(&ym, CONSOLE_SND_JINGLE, 0);
  uint16_t last = 0xFFFF;
  int notes = 0;
  for (int i = 0; i < ym.fx_len; i++) {
    uint16_t period = ym.fx[i].period;
    if (period != last) {
      CHECK(period < last); /* higher */
      notes++;
      last = period;
    }
  }
  CHECK_EQ(notes, 3);
  /* every sound fits and ends */
  for (int s = 0; s < CONSOLE_SND_COUNT; s++) {
    console_ym_sound(&ym, (console_sound_t)s, 13);
    CHECK(ym.fx_len > 0 && ym.fx_len <= CONSOLE_YM_FX_MAX);
    for (int i = 0; i < CONSOLE_YM_FX_MAX + 1; i++) console_ym_vbl(&ym, NULL, r);
    CHECK_EQ(r[10], 0);
  }
}

static void ring(void) {
  uint16_t words[CART_YM_RING_SIZE / 2];
  memset(words, 0xAA, sizeof words);
  ym_ring_reset(words);
  CHECK_EQ(words[0], CART_YM_RING_END);
  ym_ring_push(words, 8, 15);
  CHECK_EQ(words[0], 0x080F);
  CHECK_EQ(words[1], CART_YM_RING_END);
  /* round the end of the ring */
  for (unsigned i = 1; i < CART_YM_RING_SIZE / 2; i++) ym_ring_push(words, 1, (uint8_t)i);
  CHECK_EQ(words[0], CART_YM_RING_END);
  CHECK_EQ(words[CART_YM_RING_SIZE / 2 - 1], 0x01FF);
}

/* 50 frames a second whatever the display's rate. */
static unsigned frames_in(console_pace_t *p, uint32_t *now, uint32_t vbl_us, unsigned vbls) {
  unsigned played = 0;
  for (unsigned i = 0; i < vbls; i++) {
    *now += vbl_us;
    if (!console_pace_hold(p, *now - *now % 2000)) played++; /* seen by a 2 ms timer */
  }
  return played;
}
static void pace(void) {
  console_pace_t p = {0};
  uint32_t now = 0xFFF00000u; /* across the clock's wrap */
  CHECK_EQ(frames_in(&p, &now, 20000, 500), 500);
  CHECK_EQ(frames_in(&p, &now, 19968, 500), 500); /* an ST's 50.05 Hz */
  frames_in(&p, &now, 16667, 100);                /* the display changes */
  CHECK_EQ(frames_in(&p, &now, 16667, 600), 500);
  frames_in(&p, &now, 20000, 100);
  CHECK_EQ(frames_in(&p, &now, 20000, 500), 500);
}

int main(void) {
  pace();
  silence();
  tune_through();
  fade();
  sound_on_c();
  ring();
  TEST_END();
}
