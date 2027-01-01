/**
 * File: console_sound.c
 * Description: md-console's sound on the YM2149 (console_sound.h).
 *
 * The ST writes the whole register ring to its YM once a VBL, right after
 * its wake (userfw_ym), so the RP must add exactly one frame of registers a
 * VBL: frames added together would play together. A repeating timer
 * interrupt finds each new VBL from the ST's audio slice report
 * ($FB86xx, sent every VBL on both sound paths) and adds the next frame
 * PUSH_DELAY_US later, mid-frame: well after the ST drained the ring at
 * that VBL's wake and well before the next one. Pushed as soon as the
 * report is seen, a frame landed on either side of the drain (in EmuMD a
 * third of the VBLs got two frames and as many got none). The tune's
 * frames come from a queue in RAM that the main loop fills from the card,
 * so the card is read outside the interrupt and a slow frame (a picture
 * loading) never stops the music.
 */
#include "console_sound.h"

#include <stdio.h>
#include <string.h>

#include "aconfig.h"
#include "cart_shared.h"
#include "commemul.h"
#include "console_content.h"
#include "console_tune_builtin.h"
#include "constants.h"
#include "debug.h"
#include "ff.h"
#include "hardware/sync.h"
#include "pico/rand.h"
#include "pico/time.h"
#include "st_session.h"
#include "ym_ring.h"

#define TICK_US 2000      /* the report is seen 0..2 ms after its VBL */
#define PUSH_DELAY_US 5000 /* the frame goes out 5..7 ms into the VBL: 13 ms before the next drain, for a late interrupt */
#define REPORT_LOOKBACK 64u
#define QUEUE_FRAMES (CART_TUNE_QUEUE_SIZE / CONSOLE_YM_REGS) /* 1.3 s of music */
#define READ_FRAMES 16u   /* a card read */
#define CREDIT_MS 6000u

/* ---- The interrupt's state; the main loop writes only what is marked. */
static console_ym_t s_ym;
_Static_assert(CART_INFLATE_OFFSET >= CART_NEW_LIST_OFFSET + CART_NEW_LIST_SIZE &&
                   CART_NEW_LIST_OFFSET >= CART_RECENCY_OFFSET + CART_RECENCY_SIZE,
               "the RP's areas in the window do not overlap");
_Static_assert(CART_APP_SCRATCH_END <= CART_FRAMEBUFFER_OFFSET,
               "the RP's scratch in APP_FREE runs into the framebuffer");
/* The queue lives in the cartridge window's free arena (cart_shared.h). */
#define s_queue                                                               \
  ((uint8_t(*)[CONSOLE_YM_REGS])((uint8_t *)__rom_in_ram_start__ +           \
                                 CART_TUNE_QUEUE_OFFSET))
static volatile uint32_t s_head;      /* main loop: frames queued */
static volatile uint32_t s_tail;      /* interrupt: frames played */
static volatile uint32_t s_fx_seq;    /* main loop: a sound asked for */
static volatile uint32_t s_fx_what;   /* main loop: sound | arg << 8 */
static volatile bool s_music_on = true; /* main loop */
static uint32_t s_fx_seen;
static uint32_t s_hellos_seen;
static uint16_t s_last_report;
static bool s_report_known;
static bool s_push_due;          /* a VBL seen, its frame not sent yet */
static uint32_t s_seen_us;       /* when */
static console_pace_t s_pace;    /* a 60 Hz display: one frame in six held */
static bool s_hold;              /* this VBL's */
static uint8_t s_held[CONSOLE_YM_REGS]; /* the tune's last frame */
static repeating_timer_t s_timer;
volatile uint32_t consoleSoundVbls;      /* frames sent, over SWD */
volatile uint32_t consoleSoundUnderruns; /* VBLs with the queue empty */

/* ---- The main loop's state. */
/* The tunes: MUSIC/TUNES.IDX's entries when the list is on the card (only
 * those whose .YMR is there play; the next missing one is wanted), else the
 * card's 01.YMR, 02.YMR, ... up to the first gap. */
static unsigned s_tunes;                   /* listed */
static uint8_t s_numbers[99];              /* their numbers (<nn>.YMR) */
static bool s_listed;                      /* from TUNES.IDX */
static uint8_t s_order[99];                /* places in s_numbers, shuffled */
static unsigned s_order_at, s_order_len;
static int s_wanted = -1;                  /* the next tune not on the card */
static bool s_wanted_listed;              /* its entry found in the list */
static console_want_t s_wanted_file;      /* that entry, for the cache */
static bool s_tune_playing;                /* a tune is open for reading */
static bool s_builtin;                     /* it is the firmware's own */
static uint32_t s_builtin_at;              /* its next frame */
static uint32_t s_rand;
static char s_credit[72];
static char s_credit_next[72];
static uint32_t s_credit_from = UINT32_MAX; /* queue position where it starts */
static uint32_t s_credit_ms;
static bool s_credit_shown;

static volatile uint16_t *ring(void) {
  return (volatile uint16_t *)((uint8_t *)__rom_in_ram_start__ +
                               CART_YM_RING_OFFSET);
}

static void set_mode(uint16_t mode) {
  *(volatile uint16_t *)((uint8_t *)__rom_in_ram_start__ +
                         CART_YM_MODE_OFFSET) = mode;
}

static void push_frame(void);

static bool __not_in_flash_func(sound_tick)(repeating_timer_t *timer) {
  (void)timer;
  /* A new ST session: its ring position starts at 0 again. */
  uint32_t hellos = st_session_hellos();
  if (hellos != s_hellos_seen) {
    s_hellos_seen = hellos;
    ym_ring_reset(ring());
    s_report_known = false;
    s_push_due = s_hold = false;
    s_pace.started = false;
  }
  uint16_t report;
  if (!commemul_latest(CART_ROM3_WINDOW_MASK, CART_ROM3_AUDIO_SLICE_WINDOW,
                       REPORT_LOOKBACK, &report)) {
    return true;
  }
  uint32_t now = time_us_32();
  if (!s_report_known || report != s_last_report) {
    s_report_known = true;
    s_last_report = report;
    /* A VBL whose frame never went out (the ST's VBLs came faster than
     * the delay) sends it now, before this VBL's. */
    if (s_push_due) push_frame();
    s_hold = console_pace_hold(&s_pace, now);
    s_push_due = true;
    s_seen_us = now;
  }
  if (s_push_due && now - s_seen_us >= PUSH_DELAY_US) {
    s_push_due = false;
    push_frame();
  }
  return true;
}

/* One VBL's frame of registers into the ring. */
static void __not_in_flash_func(push_frame)(void) {
  uint32_t seq = s_fx_seq;
  if (seq != s_fx_seen) {
    s_fx_seen = seq;
    uint32_t what = s_fx_what;
    console_ym_sound(&s_ym, (console_sound_t)(what & 0xFF), (int)(what >> 8));
  }
  console_ym_fade_to(&s_ym, s_music_on ? CONSOLE_YM_FADE_ONE : 0);
  const uint8_t *frame = NULL;
  /* Off and faded out: the music waits where it was. */
  if (s_music_on || s_ym.fade > 0) {
    uint32_t tail = s_tail;
    if (s_hold && tail != 0 && tail != s_head) {
      frame = s_held;
    } else if (tail != s_head) {
      frame = memcpy(s_held, s_queue[tail % QUEUE_FRAMES], CONSOLE_YM_REGS);
      __dmb();
      s_tail = tail + 1;
    } else {
      consoleSoundUnderruns++;
    }
  }
  uint8_t regs[CONSOLE_YM_REGS];
  console_ym_vbl(&s_ym, frame, regs);
  s_held[13] = CONSOLE_YM_NO_WRITE; /* a held frame does not restart the envelope */
  volatile uint16_t *r = ring();
  for (uint8_t i = 0; i < CONSOLE_YM_REGS; i++) {
    if (i == 13 && regs[13] == CONSOLE_YM_NO_WRITE) continue;
    ym_ring_push(r, i, regs[i]);
  }
  consoleSoundVbls++;
}

/* ---- The main loop's part. */

static uint32_t rand32(void) {
  s_rand ^= s_rand << 13;
  s_rand ^= s_rand >> 17;
  s_rand ^= s_rand << 5;
  return s_rand;
}

static void load_tunes(void) {
  int n = console_tunes_count();
  s_listed = n >= 0;
  s_tunes = 0;
  if (s_listed) {
    console_tune_entry_t e;
    for (int k = 0; k < n && s_tunes < sizeof s_numbers; k++) {
      if (console_tunes_entry((unsigned)k, &e)) s_numbers[s_tunes++] = e.number;
    }
  } else {
    unsigned count = console_tune_count();
    for (unsigned i = 0; i < count && i < sizeof s_numbers; i++) s_numbers[s_tunes++] = (uint8_t)(i + 1);
  }
}

static bool tune_file_here(unsigned number) {
  char rel[16], path[CONSOLE_PATH_MAX];
  FILINFO fi;
  snprintf(rel, sizeof rel, "MUSIC/%02u.YMR", number);
  console_content_file_path(rel, path);
  return f_stat(path, &fi) == FR_OK;
}

/* A new random order of every tune, not starting with the one just played. */
static void shuffle(unsigned last) {
  s_order_len = s_tunes;
  for (unsigned i = 0; i < s_tunes; i++) s_order[i] = (uint8_t)i;
  for (unsigned i = s_tunes; i > 1; i--) {
    unsigned j = rand32() % i;
    uint8_t t = s_order[i - 1];
    s_order[i - 1] = s_order[j];
    s_order[j] = t;
  }
  if (s_tunes > 1 && s_numbers[s_order[0]] == last) {
    s_order[0] = s_order[1];
    s_order[1] = (uint8_t)last;
  }
  s_order_at = 0;
}

static void set_credit(const char *name, const char *author) {
  if (author[0]) {
    snprintf(s_credit_next, sizeof s_credit_next, "%s, %s", name, author);
  } else {
    snprintf(s_credit_next, sizeof s_credit_next, "%s", name);
  }
  s_credit_from = s_head;
}

/* The next tune: a random one from the card, or the firmware's own while
 * the card has none (the very first start). At each end of the built-in
 * one the card is looked at again, so tunes that arrive take over. */
/* The next tune in the order whose file is not on the card: the one to
 * fetch while this one plays. */
/* The wanted tune's entry in the list, looked up once: the cache asks for
 * it every frame, and each entry read opens the list (about 10 ms a time on
 * the card). */
static void find_wanted_entry(void) {
  s_wanted_listed = false;
  console_tune_entry_t e;
  int count = console_tunes_count();
  for (int k = 0; k < count; k++) {
    if (console_tunes_entry((unsigned)k, &e) && e.number == s_numbers[s_wanted]) {
      snprintf(s_wanted_file.path, sizeof s_wanted_file.path, "MUSIC/%02u.YMR", e.number);
      s_wanted_file.size = e.size;
      s_wanted_file.crc = e.crc;
      s_wanted_listed = true;
      return;
    }
  }
}

static void choose_wanted(void) {
  s_wanted = -1;
  s_wanted_listed = false;
  if (!s_listed) return;
  for (unsigned i = 0; i < s_tunes; i++) {
    unsigned place = s_order_len ? s_order[(s_order_at + i) % s_order_len] : i;
    if (!tune_file_here(s_numbers[place])) {
      s_wanted = (int)place;
      find_wanted_entry();
      return;
    }
  }
}

static void next_tune(void) {
  s_tune_playing = false;
  if (s_tunes == 0 || s_listed != (console_tunes_count() >= 0)) load_tunes();
  bool any = false;
  for (unsigned i = 0; i < s_tunes && !any; i++) any = tune_file_here(s_numbers[i]);
  if (!any) {
    choose_wanted();
    if (!s_builtin) {
      set_credit(CONSOLE_TUNE_BUILTIN_NAME, CONSOLE_TUNE_BUILTIN_AUTHOR);
      DPRINTF("sound: the built-in tune\n");
    }
    s_builtin = true;
    s_builtin_at = 0;
    s_tune_playing = true;
    return;
  }
  s_builtin = false;
  if (s_order_len != s_tunes) s_order_at = s_order_len = 0;
  for (unsigned tries = 0; tries < s_tunes; tries++) {
    if (s_order_at >= s_order_len) {
      shuffle(s_order_len ? s_order[s_order_len - 1] : 0);
    }
    unsigned n = s_numbers[s_order[s_order_at++]];
    console_tune_t tune;
    if (console_tune_open(n, &tune)) {
      s_tune_playing = true;
      set_credit(tune.name, tune.author);
      DPRINTF("sound: tune %02u, %s (%lu frames)\n", n, s_credit_next,
              (unsigned long)tune.frames);
      choose_wanted();
      return;
    }
  }
}

bool console_sound_wanted(console_want_t *w) {
  if (s_wanted < 0 || !s_wanted_listed) return false;
  *w = s_wanted_file;
  w->absent = false;
  return true;
}

void console_sound_tunes_changed(void) {
  choose_wanted(); /* one just dropped is wanted again */
}

void console_sound_arrived(const char *path) {
  if (s_wanted >= 0 && strncmp(path, "MUSIC/", 6) == 0) choose_wanted();
}

void console_sound_init(void) {
  console_ym_init(&s_ym);
  s_head = s_tail = 0;
  ym_ring_reset(ring());
  s_hellos_seen = st_session_hellos();
  set_mode(CART_YM_MODE_REGISTERS);
  SettingsConfigEntry *music =
      settings_find_entry(aconfig_getContext(), ACONFIG_PARAM_MUSIC);
  s_music_on = !(music && strcmp(music->value, "false") == 0);
  console_ym_fade_to(&s_ym, s_music_on ? CONSOLE_YM_FADE_ONE : 0);
  s_ym.fade = s_ym.fade_target; /* no fade at power-on */
  /* Real entropy: the boot takes the same time at every power-on. */
  s_rand = get_rand_32() | 1u;
  load_tunes();
  DPRINTF("sound: %u tunes %s, music %s\n", s_tunes, s_listed ? "listed" : "on the card",
          s_music_on ? "on" : "off");
  next_tune();
  add_repeating_timer_us(-TICK_US, sound_tick, NULL, &s_timer);
}

void console_sound_poll(void) {
  /* Top the queue up; at the end of a tune, the next one. */
  for (int guard = 0; guard < 4 && s_tune_playing; guard++) {
    uint32_t room = QUEUE_FRAMES - (s_head - s_tail);
    if (room < READ_FRAMES) break;
    uint8_t frames[READ_FRAMES][CONSOLE_YM_REGS];
    unsigned got;
    if (s_builtin) {
      got = CONSOLE_TUNE_BUILTIN_FRAMES - s_builtin_at;
      if (got > READ_FRAMES) got = READ_FRAMES;
      memcpy(frames, console_tune_builtin + s_builtin_at * CONSOLE_YM_REGS,
             got * CONSOLE_YM_REGS);
      s_builtin_at += got;
    } else {
      got = console_tune_read(&frames[0][0], READ_FRAMES);
    }
    for (unsigned i = 0; i < got; i++) {
      memcpy(s_queue[(s_head + i) % QUEUE_FRAMES], frames[i], CONSOLE_YM_REGS);
    }
    __dmb();
    s_head = s_head + got;
    if (got < READ_FRAMES) next_tune();
  }
  /* The credit from the VBL its tune's first frame plays. */
  if (s_credit_from != UINT32_MAX && (int32_t)(s_tail - s_credit_from) > 0) {
    memcpy(s_credit, s_credit_next, sizeof s_credit);
    s_credit_ms = to_ms_since_boot(get_absolute_time());
    s_credit_shown = true;
    s_credit_from = UINT32_MAX;
  }
}

void console_sound_effect(console_sound_t sound, int arg) {
  s_fx_what = (uint32_t)sound | (uint32_t)arg << 8;
  __dmb();
  s_fx_seq = s_fx_seq + 1;
}

void console_sound_music(bool on) {
  s_music_on = on;
  DPRINTF("sound: music %s\n", on ? "on" : "off");
}

void console_sound_music_now(bool on) {
  s_music_on = on;
  s_ym.fade = on ? CONSOLE_YM_FADE_ONE : 0; /* no fade: the tick follows */
}

bool console_sound_music_on(void) { return s_music_on; }

void console_sound_toggle_music(void) {
  console_sound_music(!s_music_on);
  /* Interrupts off while the sector is written: the music pauses a few
   * VBLs. Core 1 is parked between publishes, as a flash write needs. */
  settings_put_bool(aconfig_getContext(), ACONFIG_PARAM_MUSIC, s_music_on);
  settings_save(aconfig_getContext(), true);
}

void console_sound_credit_again(void) {
  if (s_credit[0] == '\0') return; /* no tune's credit yet */
  s_credit_ms = to_ms_since_boot(get_absolute_time());
  s_credit_shown = true;
}

const char *console_sound_credit(void) {
  if (!s_credit_shown || !s_music_on) return NULL;
  if (to_ms_since_boot(get_absolute_time()) - s_credit_ms >= CREDIT_MS) {
    s_credit_shown = false;
    return NULL;
  }
  return s_credit;
}
