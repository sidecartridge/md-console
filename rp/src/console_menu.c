/**
 * File: console_menu.c
 * Description: md-console's menu (console_menu.h): browsing by letter. The
 *              focused game's title screen as the hero, its palette the
 *              screen's; the rail of every letter, the current one in white;
 *              where the focus is in its letter; a row of the letter's
 *              tiles, the focused one in colour, the others as ghosts in its
 *              colours. Up and down change letter, left and right move
 *              through it; the controls are read once a frame and logged.
 */
#include "st_session.h"
#include "console_launch.h"
#include "console_menu.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aconfig.h"
#include "card_folders.h"
#include "cart_shared.h"
#include "console_bundle.h"
#include "console_content.h"
#include "console_count.h"
#include "console_draw.h"
#include "console_info.h"
#include "console_input.h"
#include "console_intro.h"
#include "console_logo.h"
#include "console_layout.h"
#include "console_net.h"
#include "console_search.h"
#include "console_sync.h"
#include "console_sound.h"
#include "constants.h"
#include "debug.h"
#include "fb.h"
#include "fb_blit.h"
#include "fb_chunked.h"
#include "ff.h"
#include "ikbd.h"
#include "palette.h"
#include "pico/rand.h"
#include "pico/time.h"

#define W FB_CHUNKED_W

/* The hero: the title screen's rows 30..149 on screen rows 0..119. */
#define HERO_ROWS 120
#define HERO_TEXT_Y 104 /* the title's band ends here, the facts below it */
#define HERO_FACTS_Y 108
/* Below the hero: the rail, where the focus is, the row. */
#define RAIL_Y 125
#define COUNT_Y 137
#define ROW_Y 150
#define ROW_TOP 146 /* the row's band, the focus frame included */
#define ROW_BOTTOM 192
#define CREDIT_Y 192 /* the tune's credit, under the row */
#define ROW_SLIDE 52 /* a new letter's row slides in from this far */
#define TITLE_2X_CHARS 19 /* 2x fits 19 characters across the screen */
#define HERO_DWELL_MS 120 /* the hero follows a focus that stays this long */
/* The hero scrolls through its whole picture, a row at a time, while the
 * focus rests: down to where the picture's last row meets the title's band,
 * a pause, back up, a pause, and so on. */
#define HERO_STRIP_ROWS 16       /* the quick search's matches' memory, in rows */
/* A picture change cuts to the new picture and its palette in one frame
 * (0), which feels faster when browsing, or fades the palette out and in
 * (1). */
#ifndef CONSOLE_MENU_FADE
#define CONSOLE_MENU_FADE 0
#endif
#define NO_GAME 0xFFFFFFFFu

#define MAX_LETTER_GAMES CART_LETTER_GAMES_MAX
#define TILE_CACHE 6         /* the tiles on screen, one more while scrolling */

typedef struct {
  uint32_t id;
  bool loaded;
  bool missing;
  char letter;      /* its game's letter */
  int k;            /* its place in the row */
  int pos;          /* its game's place in its letter's index (its tile page) */
  uint32_t crc;     /* its tile page's CRC-32, when it is not on the card */
  uint32_t want_at; /* when it was first wanted (for the log) */
  uint32_t used;
  uint8_t colours[CONSOLE_TILE_BYTES];
  uint8_t ghost[CONSOLE_GHOST_BYTES];
} tile_slot_t;

static console_input_t s_input;
static int s_counts[CONSOLE_LETTERS]; /* -1: the letter's index is not here */
static uint16_t s_focus_of[CONSOLE_LETTERS];
static uint32_t s_id_of[CONSOLE_LETTERS]; /* the game there: its place may change (0: none) */
static uint32_t s_follow;             /* the game in focus, gone from its letter's new list */
static int s_li;                      /* the row in view: a letter, READY_ROW or NEW_ROW */
/* The '*' row (READY.BIN), first on the rail: the game last played, and only it,
 * where the menu starts after the way back from a game. It comes from any
 * letter, so it keeps its letter and its place there. */
#define READY_ROW (-2)
static console_ready_t s_ready[CONSOLE_READY_MAX];
static int s_nready;
static char s_row_letter[CONSOLE_READY_MAX];
static int16_t s_row_pos[CONSOLE_READY_MAX];
static uint16_t s_ready_focus;
/* The '!' row (NEW.IDX), between the '*' and '0': the newest homebrew. Its
 * games come from any letter too; each one's place there is looked up when
 * it is needed (new_pos()), the rest while the row is in view, a few records
 * of the letters' lists a frame (console_new_scan()). */
#define NEW_ROW (-1)
_Static_assert(CONSOLE_NEW_MAX * sizeof(console_new_t) <= CART_NEW_LIST_SIZE,
               "the newest homebrew outgrew its place in the window");
#define s_new                                                                 \
  ((console_new_t *)((uint8_t *)__rom_in_ram_start__ + CART_NEW_LIST_OFFSET))
static int s_nnew;
static uint16_t s_new_focus;
static uint32_t s_new_id;  /* the game there (0: none) */
static bool s_new_arrived; /* another list on the card: read when browsing */
static int s_scan_li, s_scan_k; /* the lists being read for the places of its games */
#if defined(_DEBUG) && (_DEBUG != 0)
/* Debug builds: test downloads from the card's NETTEST.TXT, fetched after the
 * missing letters, one line each, "host-path card-path" (tools/dev/README.md:
 * a disk-sized file downloaded while the menu runs). */
#define DEV_FETCHES 4
static char s_dev_fetch[DEV_FETCHES][2][CONSOLE_PATH_MAX];
static int s_dev_count, s_dev_next;

static void load_dev_fetches(void) {
  char path[CONSOLE_PATH_MAX], text[512];
  console_content_file_path("NETTEST.TXT", path);
  FIL f;
  if (f_open(&f, path, FA_READ) != FR_OK) return;
  UINT got = 0;
  f_read(&f, text, sizeof text - 1, &got);
  f_close(&f);
  text[got] = '\0';
  for (char *line = strtok(text, "\r\n"); line && s_dev_count < DEV_FETCHES;
       line = strtok(NULL, "\r\n")) {
    char *dest = strchr(line, ' ');
    if (dest == NULL || line[0] == '#') continue;
    *dest++ = '\0';
    snprintf(s_dev_fetch[s_dev_count][0], CONSOLE_PATH_MAX, "%s", line);
    snprintf(s_dev_fetch[s_dev_count][1], CONSOLE_PATH_MAX, "%s", dest);
    DPRINTF("menu: test fetch %s to %s\n", line, dest);
    s_dev_count++;
  }
}
#endif
static int s_count;                   /* its games (0 when its index is not here) */
/* The letter's ids and flags, in the cartridge window's free arena
 * (cart_shared.h): RP-only memory the ST never reads. */
#define s_ids                                                                 \
  ((uint32_t *)((uint8_t *)__rom_in_ram_start__ + CART_LETTER_IDS_OFFSET))
#define s_flags                                                               \
  ((uint8_t *)__rom_in_ram_start__ + CART_LETTER_FLAGS_OFFSET)
static int s_focus;
static int s_scroll, s_slide;
static uint32_t s_focus_at; /* when the focus last changed */
static uint32_t s_fires;

static console_game_t s_shown; /* the game in the hero */
static bool s_has_shown;
/* One memory area, three uses: browsing holds the hero's rows and the tiles,
 * the preview the whole picture (it shows no tiles), the information screen
 * its counter's tables. Entering either empties the tile slots; leaving it
 * reloads the hero. */
static union {
  struct {
    uint8_t hero[HERO_ROWS * CONSOLE_PIC_ROW_BYTES];
    tile_slot_t tiles[TILE_CACHE];
    uint8_t strip[HERO_STRIP_ROWS * CONSOLE_PIC_ROW_BYTES]; /* the search's matches */
  } browse;
  uint8_t picture[CONSOLE_PIC_H * CONSOLE_PIC_ROW_BYTES]; /* or the information's counter's */
} s_mem;
#define s_hero s_mem.browse.hero
#define s_tiles s_mem.browse.tiles
#define s_strip s_mem.browse.strip
_Static_assert(sizeof s_mem.browse <= sizeof s_mem.picture,
               "the search's strip must fit beside the hero and the tiles");
static bool s_hero_picture;
static uint16_t s_palette[16]; /* the picture's: what a fade arrives at */
static uint16_t s_pal_now[16]; /* the frame being drawn's */
static uint16_t s_pal_sent[16]; /* the last frame published's, sent after it */
static int s_fade;             /* frames left: >0 fading out, <0 fading in */
static uint32_t s_hero_for = NO_GAME; /* the game the hero was loaded for */
static uint32_t s_hero_want_at;        /* when its picture was wanted (the log) */
static uint8_t s_ground = 0, s_quiet = 7;

static uint32_t s_tick;

/* The preview of the focused game: its shots (title, play, crackers' menu),
 * the one shown, and the disks' state (a stand-in until downloads exist: the
 * disks "arrive" over two seconds each, so the action bar's states show). */
/* MODE_LAUNCH: the launch screen, over the preview's picture. */
/* MODE_INFO: the information screen (console_info.c). */
typedef enum { MODE_BROWSE, MODE_PREVIEW, MODE_LAUNCH, MODE_SEARCH, MODE_INFO } menu_mode_t;
static menu_mode_t s_mode = MODE_BROWSE;
#define SHOTS_MAX 3
static const char *s_shot_kind[SHOTS_MAX];
static int s_shots, s_shot; /* the shots, the one on screen */
static bool s_shot_loaded;
static bool s_disks_logged;
/* The preview's disk set (DISK/<xx>/<set>.SET) and which disks are on the
 * card; its description's lines (GAME/<xx>/<id>.TXT). */
static console_set_t s_set;
static bool s_set_loaded;
static bool s_disk_here[CONSOLE_SET_DISKS_MAX];
static char s_text[CONSOLE_TEXT_LINES][CONSOLE_TEXT_LINE + 1];
static int s_text_lines;
static char s_steps[CONSOLE_STEP_LINES][CONSOLE_TEXT_LINE + 1]; /* the crackers' menu's */
static int s_step_lines;

/* The game's text (GAME/<xx>/<id>.TXT): its description and steps. */
static void load_text(void) {
  bool has = s_shown.flags & (CONSOLE_HAS_TEXT | CONSOLE_HAS_STEPS);
  s_text_lines = has ? console_description_load(s_shown.id, s_text) : 0;
  s_step_lines = has ? console_steps_load(s_shown.id, s_steps) : 0;
}

static const char *const k_names[] = {"UP", "DOWN", "LEFT", "RIGHT", "FIRE"};
/* Until a picture brings its own: greys, white at 15, with the ground and
 * quiet colours the server's rule picks for them (the darkest, and the one
 * nearest mid-brightness). */
static const uint16_t k_grey[16] = {0x000, 0x111, 0x222, 0x333, 0x444, 0x555,
                                    0x666, 0x222, 0x333, 0x444, 0x555, 0x666,
                                    0x111, 0x222, 0x333, 0x777};
static const console_roles_t k_grey_roles = {.ground = 0, .quiet = 3};

static uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

static char letter(void) {
  return s_li == READY_ROW ? '*' : s_li == NEW_ROW ? '!' : console_rail_letter(s_li);
}
static int letter_index(char c) { return c == '0' ? 0 : c - 'A' + 1; }

/* The '!' row's game k: its place in its letter's list, looked up once,
 * with its flags; below 0 when it is not there, or the list is not here. */
static int new_pos(int k) {
  console_new_t *g = &s_new[k];
  console_game_t rec;
  if (g->pos != CONSOLE_NEW_UNKNOWN || s_counts[letter_index(g->letter)] < 0) return g->pos;
  int pos = console_index_find(g->letter, g->id);
  if (pos < 0) {
    g->pos = CONSOLE_NEW_GONE;
  } else if (console_index_record(g->letter, (unsigned)pos, &rec)) {
    g->pos = (int16_t)pos;
    g->flags = s_flags[k] = rec.flags;
  }
  return g->pos;
}

/* Game k of the row: its letter, and its place in that letter's index. */
static char game_letter(int k) {
  return s_li == READY_ROW ? s_row_letter[k] : s_li == NEW_ROW ? s_new[k].letter : letter();
}
static int game_pos(int k) {
  return s_li == READY_ROW ? s_row_pos[k] : s_li == NEW_ROW ? new_pos(k) : k;
}
/* The row before (-1) or after (1) row li, li itself at the rail's ends:
 * the '*' and '!' rows only when they have games. */
static int next_row(int li, int dir) {
  int to = li + dir;
  if (to == NEW_ROW && s_nnew == 0) to += dir;
  if (to == READY_ROW && s_nready == 0) to = li;
  return to >= READY_ROW && to < CONSOLE_LETTERS ? to : li;
}

/* The letter in view: its ids and flags in one pass, its focus as left. */
/* The way the user last went along the row and along the rail: the
 * prefetch looks that way (right and down until they move). */
static int s_dir_h = 1, s_dir_v = 1;
/* Games and letters ahead to load (the app's PREFETCH setting, at most
 * PREFETCH_MAX). */
#define PREFETCH_MAX 6
static int s_prefetch = 3;
static void plan_ahead(void);

/* The ready row's games, found in their letters; one no longer there (its
 * letter's index changed) leaves the list. */
static int find_game(int *li, uint32_t id);

static void load_ready_row(void) {
  int n = 0, kept = 0;
  bool moved = false;
  for (int i = 0; i < s_nready; i++) {
    int li = 0;
    while (li < CONSOLE_LETTERS - 1 && console_rail_letter(li) != s_ready[i].letter) li++;
    int pos = find_game(&li, s_ready[i].id); /* an update may have moved it */
    console_game_t rec;
    if (pos < 0 || !console_index_record(console_rail_letter(li), (unsigned)pos, &rec)) {
      /* its new letter's list may be on its way: gone only once all are here */
      if (!console_sync_current()) s_ready[kept++] = s_ready[i];
      continue;
    }
    if (s_ready[i].letter != console_rail_letter(li)) {
      s_ready[i].letter = console_rail_letter(li);
      moved = true;
    }
    s_ready[kept++] = s_ready[i];
    s_ids[n] = rec.id;
    s_flags[n] = rec.flags;
    s_row_letter[n] = console_rail_letter(li);
    s_row_pos[n] = (int16_t)pos;
    n++;
  }
  if (kept != s_nready || moved) {
    s_nready = kept;
    console_ready_save(s_ready, s_nready);
  }
  s_count = n;
}

/* A game whose disks are all on the card joins the ready row (the most
 * recent last; the oldest leaves when it is full). */
/* The game played becomes the '*' row's one game. */
static void mark_played(uint32_t id, char c) {
  s_ready[0].id = id;
  s_ready[0].letter = c;
  s_nready = 1;
  console_ready_save(s_ready, s_nready);
  DPRINTF("menu: %08lX played, the '*' row\n", (unsigned long)id);
}

/* The row in view left for another: its focus is kept, by its game. */
static void leave_row(void) {
  if (s_li == READY_ROW) {
    s_ready_focus = (uint16_t)s_focus;
  } else if (s_li == NEW_ROW) {
    s_new_focus = (uint16_t)s_focus;
    s_new_id = s_focus < s_count ? s_ids[s_focus] : 0;
  } else {
    s_focus_of[s_li] = (uint16_t)s_focus;
    s_id_of[s_li] = s_focus < s_count ? s_ids[s_focus] : 0;
  }
}

static void enter_letter(int li) {
  s_li = li;
  if (li == READY_ROW) {
    load_ready_row();
    s_focus = s_ready_focus < s_count ? s_ready_focus : 0;
  } else if (li == NEW_ROW) {
    s_count = s_nnew;
    s_focus = s_new_focus < s_count ? s_new_focus : s_count ? s_count - 1 : 0;
    for (int k = 0; k < s_count; k++) {
      s_ids[k] = s_new[k].id;
      s_flags[k] = s_new[k].pos >= 0 ? s_new[k].flags : CONSOLE_HAS_TITLE; /* until looked up */
      if (s_new_id && s_ids[k] == s_new_id) s_focus = k;
    }
  } else {
    s_count = s_counts[li] > 0
                  ? console_index_load(letter(), s_ids, s_flags, MAX_LETTER_GAMES)
                  : 0;
    if (s_count < 0) s_count = 0;
    s_focus = s_focus_of[li] < s_count ? s_focus_of[li] : s_count ? s_count - 1 : 0;
    for (int k = 0; s_id_of[li] && k < s_count; k++) {
      if (s_ids[k] == s_id_of[li]) s_focus = k;
    }
  }
  s_scroll = console_row_scroll(s_focus);
  s_focus_at = now_ms();
  DPRINTF("menu: letter %c, %d games\n", letter(), s_count);
}

/* The picture's palette, what the screen shows once a fade ends. */
static void set_palette(const uint16_t *p, const console_roles_t *roles) {
  memcpy(s_palette, p, sizeof s_palette);
  s_palette[15] = 0x777;
  s_ground = roles->ground;
  s_quiet = roles->quiet;
}

/* The picture's palette from this frame on. */
static void cut_palette(void) {
  s_fade = 0;
  memcpy(s_pal_now, s_palette, sizeof s_pal_now);
}

/* Publish the frame, then its palette with it. The ST sets the palette
 * from the cartridge every VBL but shows a published frame only after it
 * has copied it: a palette written with its frame reaches the screen a VBL
 * or two before the pixels (a fade's colours over the last picture). So a
 * frame's palette goes out once the next publish returns: fb_publish()
 * waits for the ST to have copied the frame before it, which it shows from
 * the next VBL, the one that applies the palette. */
/* "Leave for Booster?": a window over whatever is on screen
 * while ESC waits for its answer (Return or fire: yes; Esc again or any
 * direction: no). */
static bool s_confirm;

static void draw_confirm(void) {
  const int w = 240, h = 44, x0 = (W - w) / 2, y0 = 60;
  fb_fill_rect(x0, y0, w, h, s_ground);
  console_draw_dither(x0, y0, w, 1, s_quiet);
  console_draw_dither(x0, y0 + h - 1, w, 1, s_quiet);
  console_draw_dither(x0, y0, 1, h, s_quiet);
  console_draw_dither(x0 + w - 1, y0, 1, h, s_quiet);
  static const char k_ask[] = "Leave for Booster?";
  static const char k_keys[] = "Return or fire: yes. Esc: no.";
  console_draw_text(k_ask, (W - (int)(sizeof k_ask - 1) * 8) / 2, y0 + 10, 1, 15, -1);
  console_draw_small(k_keys, (W - (int)(sizeof k_keys - 1) * CONSOLE_SMALL_W) / 2, y0 + 28,
                     s_quiet);
}

/* The hidden settings (Shift+F10 while browsing), named nowhere on screen or
 * in the user's documents: a window over the browsing screen. */
static bool s_settings;
static bool s_settings_low;       /* its second line: the card's folders */
static bool s_folders_on = true;  /* ACONFIG_PARAM_FOLDERS */

static void set_folders(bool on) {
  s_folders_on = on;
  card_folders_set(on);
  DPRINTF("menu: card folders %s\n", on ? "remembered" : "searched");
}

static void draw_settings(void) {
  const int w = 256, h = 87, x0 = (W - w) / 2, y0 = 50;
  fb_fill_rect(x0, y0, w, h, s_ground);
  console_draw_dither(x0, y0, w, 1, s_quiet);
  console_draw_dither(x0, y0 + h - 1, w, 1, s_quiet);
  console_draw_dither(x0, y0, 1, h, s_quiet);
  console_draw_dither(x0 + w - 1, y0, 1, h, s_quiet);
  bool on = console_sync_bundles_on();
  int there = console_sync_bundles();
  console_draw_text("Settings", x0 + 8, y0 + 7, 1, 15, -1);
  console_draw_small("Download games in", x0 + 8, y0 + 22, s_settings_low ? s_quiet : 15);
  console_draw_small(on ? "< bundles >" : "< single files >", x0 + 122, y0 + 22,
                     s_settings_low ? s_quiet : 15);
  console_draw_small(!on         ? "Each file on its own, as before."
                     : there > 0 ? "The server has them."
                     : there < 0 ? "Not known yet if the server has them."
                                 : "The server has none: single files.",
                     x0 + 8, y0 + 33, s_quiet);
  console_draw_small("Card folders", x0 + 8, y0 + 47, s_settings_low ? 15 : s_quiet);
  console_draw_small(s_folders_on ? "< remembered >" : "< searched >", x0 + 122, y0 + 47,
                     s_settings_low ? 15 : s_quiet);
  console_draw_small(s_folders_on ? "Found once: faster browsing." : "At each file, as before.", x0 + 8,
                     y0 + 58, s_quiet);
  console_draw_small("Arrows: choose, change. Esc: close.", x0 + 8, y0 + 73, s_quiet);
}

static void publish(void) {
  if (s_settings) draw_settings();
  if (s_confirm) draw_confirm();
  uint32_t t0 = time_us_32();
  fb_publish();
  consoleFrameTimes.publishUs += time_us_32() - t0;
  palette_set(s_pal_sent);
  memcpy(s_pal_sent, s_pal_now, sizeof s_pal_sent);
}

static void show_game(int k) {
  s_hero_for = k >= 0 && k < s_count ? s_ids[k] : NO_GAME;
  if (k < 0 || k >= s_count) {
    if (s_has_shown) {
      s_has_shown = false;
      set_palette(k_grey, &k_grey_roles);
    }
    return;
  }
  if (s_has_shown && s_shown.id == s_ids[k]) return;
  int pos = game_pos(k);
  if (pos < 0 || !console_index_record(game_letter(k), (unsigned)pos, &s_shown)) {
    /* its list is not on the card: nothing shown, not the game before; shown
     * once it has a place (console_menu_frame()) */
    if (pos < 0) s_hero_for = NO_GAME;
    DPRINTF("menu: no record of %c %d\n", letter(), k + 1);
    s_has_shown = false;
    set_palette(k_grey, &k_grey_roles);
    return;
  }
  s_has_shown = true;
  uint16_t pal[16];
  console_roles_t roles;
  s_hero_picture = (s_shown.flags & CONSOLE_HAS_TITLE) &&
                   console_picture_load(s_shown.id, "PIC", 0, HERO_ROWS, s_hero, pal,
                                        &roles);
  if (s_hero_picture) {
    set_palette(pal, &roles);
  } else {
    set_palette(k_grey, &k_grey_roles);
  }
  console_sync_seen(s_shown.id, false);
  if (!s_hero_picture) s_hero_want_at = now_ms();
  if (k == s_focus) plan_ahead();
  DPRINTF("menu: hero %s (%08lX)%s\n", s_shown.title, (unsigned long)s_shown.id,
          s_hero_picture ? "" : ", no picture");
}

static tile_slot_t *tile_for(int k) {
  uint32_t id = s_ids[k];
  if (game_pos(k) < 0) return NULL; /* no place yet: asked again next frame */
  tile_slot_t *slot = NULL, *oldest = &s_tiles[0];
  for (int i = 0; i < TILE_CACHE; i++) {
    if (s_tiles[i].loaded && s_tiles[i].id == id && s_tiles[i].k == k) slot = &s_tiles[i];
    if (s_tiles[i].used < oldest->used) oldest = &s_tiles[i];
  }
  if (!slot) {
    slot = oldest;
    slot->id = id;
    slot->letter = game_letter(k);
    slot->k = k;
    slot->pos = game_pos(k);
    slot->loaded = true;
    slot->crc = 0;
    slot->missing = !(s_flags[k] & CONSOLE_HAS_TITLE) ||
                    !console_tile_load(slot->letter, (unsigned)slot->pos, id, slot->colours,
                                       slot->ghost);
    console_game_t rec; /* not on the card: what it must arrive as */
    if (slot->missing && (s_flags[k] & CONSOLE_HAS_TITLE) &&
        console_index_record(slot->letter, (unsigned)slot->pos, &rec)) {
      slot->crc = rec.crc[CONSOLE_CRC_TIL];
      slot->want_at = now_ms();
    }
  }
  slot->used = ++s_tick;
  return slot->missing ? NULL : slot;
}

static bool s_no_card;

void console_menu_init(bool card) {
  s_no_card = !card;
  ikbd_set_esc_auto_exit(false); /* ESC goes back to Booster, below */
  SettingsConfigEntry *pf = settings_find_entry(aconfig_getContext(), ACONFIG_PARAM_PREFETCH);
  s_prefetch = pf ? atoi(pf->value) : 3;
  if (s_prefetch < 0) s_prefetch = 0;
  if (s_prefetch > PREFETCH_MAX) s_prefetch = PREFETCH_MAX;
  SettingsConfigEntry *cf = settings_find_entry(aconfig_getContext(), ACONFIG_PARAM_FOLDERS);
  set_folders(!cf || strcmp(cf->value, "false") != 0);
  console_input_init(&s_input);
  /* The keyboard works in every mode; the stick in port 1, where games
   * expect it. Port 0 stays the mouse: read as a joystick, a mouse there
   * holds impossible directions (down, left and right at once) for ever. */
  ikbd_set_input_mode(IKBD_INPUT_MOUSE_JOY1);
  memset(s_tiles, 0, sizeof s_tiles);
  memset(s_focus_of, 0, sizeof s_focus_of);
  int first = -1;
  for (int i = 0; i < CONSOLE_LETTERS; i++) {
    s_counts[i] = console_index_count(console_rail_letter(i));
    if (first < 0 && s_counts[i] > 0) first = i;
  }
  set_palette(k_grey, &k_grey_roles);
#if defined(_DEBUG) && (_DEBUG != 0)
  load_dev_fetches();
#endif
  /* Start at the game last played when there is one, else at A when it is
   * there, else at the first letter that is. A card from before keeps only
   * its most recent game. */
  s_nready = console_ready_load(s_ready, CONSOLE_READY_MAX);
  if (s_nready > 1) {
    s_ready[0] = s_ready[s_nready - 1];
    s_nready = 1;
    console_ready_save(s_ready, s_nready);
  }
  s_ready_focus = 0;
  s_nnew = console_new_load(s_new, CONSOLE_NEW_MAX);
  enter_letter(s_counts[1] > 0 ? 1 : first >= 0 ? first : 1);
  if (s_nready > 0) {
    enter_letter(READY_ROW);
    if (s_count == 0) enter_letter(s_counts[1] > 0 ? 1 : first >= 0 ? first : 1);
  }
  show_game(s_focus);
  cut_palette();
  memcpy(s_pal_sent, s_pal_now, sizeof s_pal_sent);
  palette_set(s_pal_now);
  DPRINTF("menu: ready\n");
}

/* ---- The power-on intro: the logo bounces in (console_intro.c) ---- */

/* The logo's artwork within its bitmap, columns 4 to 251: its walls are
 * where the artwork, not the bitmap, meets the screen's edges. */
#define INTRO_ART_LEFT 4
#define INTRO_ART_RIGHT 251

static enum { INTRO_OFF, INTRO_ARMED, INTRO_PLAYING } s_intro;
static uint32_t s_intro_at;   /* when it started */
static int s_intro_landed;    /* the hops whose bounce was heard */
static bool s_intro_jingled;  /* the jingle after the last one */
#define INTRO_JINGLE_AFTER_MS 150 /* the last bounce heard first */
static bool s_intro_music;    /* the music's state to give back */
static bool s_lshift, s_control; /* held: with S, the intro again */
static bool s_rshift;

void console_menu_intro(void) { s_intro = INTRO_ARMED; }

static void intro_start(void) {
  s_intro = INTRO_PLAYING;
  s_intro_at = now_ms();
  s_intro_landed = 0;
  s_intro_jingled = false;
  s_lshift = s_rshift = s_control = false; /* their releases go to the intro */
  s_intro_music = console_sound_music_on();
  console_sound_music_now(false); /* the thuds alone; the music with the menu */
  DPRINTF("menu: intro\n");
}

static void intro_end(bool skipped) {
  s_intro = INTRO_OFF;
  console_sound_music(s_intro_music);
  console_sound_credit_again(); /* the first tune's credit, hidden by the logo */
  DPRINTF("menu: intro over%s\n", skipped ? ", skipped" : "");
}

/* Any key pressed, or fire: the intro gives way to the menu. The presses
 * are taken here, so the one that skips does nothing in the menu. */
static bool intro_skipped(void) {
  bool any = false;
  ikbd_key_event_t k;
  while (ikbd_pop_key(&k)) {
    if (k.is_press) any = true;
  }
  ikbd_joystick_t j;
  ikbd_read_joystick(1, &j);
  return any || (j.pressed & IKBD_JOY_FIRE);
}

/* One frame of it. Its palette follows the frames as the menu's does
 * (publish()): sent once the next frame is published, so the last
 * frame's palette is the logo's when the menu takes over. */
static void intro_frame(uint32_t now) {
  console_intro_pos_t p = console_intro_at(now - s_intro_at, CONSOLE_LOGO_W, CONSOLE_LOGO_H,
                                           -INTRO_ART_LEFT, W - 1 - INTRO_ART_RIGHT,
                                           FB_CHUNKED_H);
  if (p.landed > s_intro_landed) {
    console_sound_effect(CONSOLE_SND_BOUNCE, console_intro_thud(p.landed - 1));
    s_intro_landed = p.landed;
  }
  if (!s_intro_jingled &&
      now - s_intro_at >= console_intro_rest_ms() + INTRO_JINGLE_AFTER_MS) {
    console_sound_effect(CONSOLE_SND_JINGLE, 0);
    s_intro_jingled = true;
  }
  fb_chunked_clear(0);
  fb_blit_key(&console_logo, p.x, p.y, 0); /* on black; fb_blit would add 196 B of RAM code */
  uint32_t t0 = time_us_32();
  fb_publish();
  consoleFrameTimes.publishUs += time_us_32() - t0;
  palette_set(s_pal_sent);
  memcpy(s_pal_sent, console_logo_palette, sizeof s_pal_sent);
  if (p.done) intro_end(false);
}

void console_menu_restart(void) {
  s_confirm = false; /* a question asked before the ST's reset */
  console_input_init(&s_input);
  ikbd_set_input_mode(IKBD_INPUT_MOUSE_JOY1);
  palette_set(s_pal_sent);
  DPRINTF("menu: new ST session\n");
  if (s_intro == INTRO_ARMED) intro_start();
}

static void enter_preview(uint32_t now);
static void leave_preview(void);
static void show_shot(int k);
static bool disks_here(uint32_t now);

/* ---- Picture changes: fade out, swap the picture and its palette, fade in
 * (or cut). The swap waits for the screen to be dark. ---- */

typedef enum { SWAP_NONE, SWAP_HERO, SWAP_SHOT, SWAP_BROWSE } swap_t;
static swap_t s_swap;
static int s_swap_shot;

static void do_swap(void) {
  swap_t what = s_swap;
  s_swap = SWAP_NONE;
  switch (what) {
    case SWAP_HERO:
      show_game(s_focus); /* the focus now: the eye may have moved on */
      break;
    case SWAP_SHOT:
      show_shot(s_swap_shot);
      break;
    case SWAP_BROWSE:
      leave_preview();
      break;
    default:
      break;
  }
}

static void change_picture(swap_t what, int shot) {
  s_swap = what;
  s_swap_shot = shot;
  if (!CONSOLE_MENU_FADE) {
    do_swap();
    cut_palette();
  } else if (s_fade <= 0) {
    s_fade = CONSOLE_FADE_STEPS; /* out from wherever a fade in has got to */
  }
}

/* One frame of a fade; the swap on the frame the screen is dark. */
static void fade_frame(void) {
  if (s_fade > 0) {
    console_fade_out(s_pal_now);
    if (--s_fade == 0) {
      do_swap();
      for (int k = 0; k < 15; k++) s_pal_now[k] = 0;
      s_fade = -CONSOLE_FADE_STEPS;
    }
  } else if (s_fade < 0) {
    console_fade_in(s_pal_now, s_palette);
    s_fade++;
  }
}

/* The ST that said hello can play the game in the preview: its verdict on
 * this family of machines (the collection tested an ST on TOS 1.04 and an
 * STE on TOS 1.62; a Mega ST is an ST, a Mega STE an STE). A TT or a Falcon
 * was never tested: nothing is refused there. */
static bool plays_here(void) {
  uint8_t m = st_session_machine();
  if (m == ST_MACHINE_ST) return s_shown.flags & CONSOLE_WORKS_ST;
  if (m == ST_MACHINE_STE || m == ST_MACHINE_MEGASTE) return s_shown.flags & CONSOLE_WORKS_STE;
  return true;
}

/* ---- The launch screen: the crackers' menu steps while each disk is
 * copied to its playing copy (console_launch_prepare), the music faded;
 * then Fire starts the game, up goes back to the preview. ---- */

static bool s_launch_ready;   /* every playing copy is there */
static bool s_music_before;   /* the music's state to give back */

static void enter_launch(void) {
  if (!s_set_loaded || !console_launch_prepare(s_shown.set_id, &s_set)) {
    DPRINTF("menu: no memory to prepare the disks\n");
    console_sound_effect(CONSOLE_SND_DENIED, 0);
    return;
  }
  DPRINTF("menu: launch screen for %s\n", s_shown.title);
  s_mode = MODE_LAUNCH;
  s_launch_ready = false;
  s_music_before = console_sound_music_on();
  console_sound_music(false);
}

static void leave_launch(void) {
  console_launch_prepare_cancel();
  s_mode = MODE_PREVIEW;
  console_sound_music(s_music_before);
}

static void act_launch(const console_action_t *a) {
  switch (a->button) {
    case CONSOLE_UP:
      DPRINTF("menu: UP on the launch screen, back to the preview\n");
      console_sound_effect(CONSOLE_SND_BACK, 0);
      leave_launch();
      break;
    case CONSOLE_FIRE:
      if (!s_launch_ready) {
        console_sound_effect(CONSOLE_SND_DENIED, 0);
        break;
      }
      DPRINTF("menu: START %s\n", s_shown.title);
      /* After the way back the menu starts on it; its disks stay. */
      mark_played(s_shown.id, game_letter(s_focus));
      console_sync_played(s_shown.set_id);
      console_sync_save_now();
      console_menu_close_files();
      console_launch_t launch = {s_shown.id, s_shown.set_id, game_letter(s_focus),
                                 s_shown.game_disk};
      console_launch_go(&launch);
      break;
    default:
      break;
  }
}

static void search_act(const console_action_t *a, uint32_t now);
static void back_to_booster(void);
static void close_info(void);

void console_menu_close_files(void) {
  console_launch_prepare_cancel();
  console_search_close();
  console_net_stop();
}

static void restart_background(void);

static void act(const console_action_t *a, uint32_t now) {
  if (s_confirm) { /* fire: yes; a direction: no */
    if (a->button == CONSOLE_FIRE) {
      DPRINTF("menu: Booster confirmed\n");
      back_to_booster();
    } else {
      s_confirm = false;
      console_sound_effect(CONSOLE_SND_BACK, 0);
      DPRINTF("menu: staying in md-console\n");
    }
    return;
  }
  if (s_settings) {
    if (a->button == CONSOLE_UP || a->button == CONSOLE_DOWN) {
      s_settings_low = a->button == CONSOLE_DOWN;
      console_sound_effect(CONSOLE_SND_MOVE, 0);
      return;
    }
    if (s_settings_low) {
      set_folders(!s_folders_on);
      settings_put_bool(aconfig_getContext(), ACONFIG_PARAM_FOLDERS, s_folders_on);
      settings_save(aconfig_getContext(), true);
    } else {
      console_sync_set_bundles(!console_sync_bundles_on());
      restart_background(); /* the rest comes the other way from now on */
    }
    console_sound_effect(CONSOLE_SND_MOVE, 0);
    return;
  }
  if (s_mode == MODE_SEARCH) {
    search_act(a, now);
    return;
  }
  if (s_mode == MODE_INFO) {
    if (a->button == CONSOLE_FIRE) close_info();
    return;
  }
  if (s_mode == MODE_LAUNCH) {
    act_launch(a);
    return;
  }
  if (s_mode == MODE_PREVIEW) {
    int shot = s_shot;
    if (s_swap == SWAP_BROWSE) return; /* on its way back */
    switch (a->button) {
      case CONSOLE_LEFT:
      case CONSOLE_RIGHT: {
        /* from the shot on its way, if one is */
        int from = s_swap == SWAP_SHOT ? s_swap_shot : s_shot;
        if (s_shots > 1) {
          shot = (from + (a->button == CONSOLE_RIGHT ? 1 : s_shots - 1)) %
                 s_shots;
          change_picture(SWAP_SHOT, shot);
        }
        console_sound_effect(s_shots > 1 ? CONSOLE_SND_MOVE : CONSOLE_SND_EDGE, 0);
        break;
      }
      case CONSOLE_UP:
        DPRINTF("menu: UP in the preview, back at %c %d\n", letter(),
                s_focus + 1);
        console_sound_effect(CONSOLE_SND_BACK, 0);
        /* The title screen's palette is the hero's: no fade for it. */
        if (s_swap == SWAP_NONE && s_shot == 0 && s_shots &&
            strcmp(s_shot_kind[0], "PIC") == 0) {
          leave_preview();
          cut_palette();
        } else {
          change_picture(SWAP_BROWSE, 0);
        }
        return;
      case CONSOLE_FIRE:
        if (disks_here(now) && !plays_here()) {
          DPRINTF("menu: FIRE, not for this machine, %s\n", s_shown.title);
          console_sound_effect(CONSOLE_SND_DENIED, 0);
          return;
        }
        DPRINTF("menu: %s %s\n", disks_here(now) ? "PLAY" : "FIRE not ready,",
                s_shown.title);
        console_sound_effect(
            disks_here(now) ? CONSOLE_SND_PLAY : CONSOLE_SND_DENIED, 0);
        if (disks_here(now)) enter_launch();
        return;
      default:
        break;
    }
    DPRINTF("menu: %s in the preview, shot %d of %d\n", k_names[a->button],
            shot + 1, s_shots);
    return;
  }
  if (a->button != CONSOLE_FIRE) s_follow = 0; /* the user goes on from here */
  int focus = s_focus, li = s_li;
  switch (a->button) {
    case CONSOLE_LEFT:
      if (s_focus > 0) s_focus--;
      s_dir_h = -1;
      break;
    case CONSOLE_RIGHT:
      if (s_focus < s_count - 1) s_focus++;
      s_dir_h = 1;
      break;
    case CONSOLE_UP:
    case CONSOLE_DOWN: {
      int to = next_row(s_li, a->button == CONSOLE_UP ? -1 : 1);
      s_dir_v = a->button == CONSOLE_UP ? -1 : 1;
      if (to != s_li) {
        leave_row();
        enter_letter(to);
        s_slide = a->button == CONSOLE_UP ? -ROW_SLIDE : ROW_SLIDE;
      }
      break;
    }
    case CONSOLE_FIRE:
      s_fires++;
      /* Fire opens the preview of the game in the hero (the focus, once its
       * picture is there). */
      if (s_count && s_swap == SWAP_NONE && s_has_shown &&
          s_shown.id == s_ids[s_focus]) {
        enter_preview(now);
        DPRINTF("menu: FIRE at %c %d, preview of %s\n", letter(), s_focus + 1,
                s_shown.title);
        console_sound_effect(CONSOLE_SND_OPEN, 0);
        return;
      }
      console_sound_effect(CONSOLE_SND_DENIED, 0);
      break;
  }
  /* A step, a fast step, a new letter's note, or the end of the way. */
  if (a->button == CONSOLE_LEFT || a->button == CONSOLE_RIGHT) {
    console_sound_effect(s_focus == focus ? CONSOLE_SND_EDGE
                         : a->fast        ? CONSOLE_SND_FAST
                                          : CONSOLE_SND_MOVE,
                         0);
  } else if (a->button == CONSOLE_UP || a->button == CONSOLE_DOWN) {
    console_sound_effect(s_li == li ? CONSOLE_SND_EDGE : CONSOLE_SND_LETTER,
                         s_li < 0 ? 0 : s_li + 1);
  }
  if (s_focus != focus || s_li != li) s_focus_at = now;
  DPRINTF("menu: %s%s at %c %d\n", k_names[a->button], a->fast ? " (fast)" : "",
          letter(), s_count ? s_focus + 1 : 0);
}

static void forget_tiles(void);

/* Browsing: the '!' row's list read again when another has arrived, and,
 * while the row is in view and no direction is held, its games looked up; one
 * that is not in its letter's list leaves the row. */
static void new_row_frame(void) {
  if (s_new_arrived) {
    s_new_arrived = false;
    if (s_li == NEW_ROW) leave_row();
    s_nnew = console_new_load(s_new, CONSOLE_NEW_MAX);
    s_scan_li = s_scan_k = 0;
    DPRINTF("menu: %d new homebrew games\n", s_nnew);
    if (s_li == NEW_ROW) {
      forget_tiles();
      enter_letter(s_nnew ? NEW_ROW : 0);
      plan_ahead();
    }
  }
  if (s_li != NEW_ROW || console_input_holding(&s_input)) return;
  if (console_new_scan(s_new, s_nnew, &s_scan_li, &s_scan_k)) {
    for (int k = 0; k < s_nnew; k++) {
      if (s_new[k].pos >= 0) s_flags[k] = s_new[k].flags;
    }
  }
  /* its letter's list, or this one, may be about to change */
  if (console_sync_busy() || console_sync_new_pending()) return;
  for (int k = 0; k < s_nnew; k++) {
    if (s_new[k].pos != CONSOLE_NEW_GONE) continue;
    DPRINTF("menu: %08lX is not in the list of %c\n", (unsigned long)s_new[k].id, s_new[k].letter);
    s_nnew--;
    memmove(&s_new[k], &s_new[k + 1], (size_t)(s_nnew - k) * sizeof *s_new);
    memmove(&s_ids[k], &s_ids[k + 1], (size_t)(s_nnew - k) * sizeof *s_ids);
    memmove(&s_flags[k], &s_flags[k + 1], (size_t)(s_nnew - k));
    s_count = s_nnew;
    if (k < s_focus || (s_focus == s_count && s_focus > 0)) s_focus--;
    forget_tiles();
    if (s_nnew == 0) enter_letter(0);
    plan_ahead();
    return;
  }
}

/* Straight to row `to` while browsing, at game `focus` of it (-1: where
 * that row was left), as up and down go: the row left keeps its focus, the
 * new one slides in from the side it lies on, its note plays. */
static void go_to(int to, int focus, uint32_t now) {
  s_follow = 0; /* the user goes on from there */
  if (to == s_li && (focus < 0 || focus == s_focus)) return;
  leave_row();
  int from = s_li;
  if (focus >= 0) {
    s_focus_of[to] = (uint16_t)focus;
    s_id_of[to] = 0;
  }
  enter_letter(to);
  if (to != from) {
    s_slide = to < from ? -ROW_SLIDE : ROW_SLIDE;
    s_dir_v = to < from ? -1 : 1;
  }
  s_focus_at = now;
  console_sound_effect(CONSOLE_SND_LETTER, s_li < 0 ? 0 : s_li + 1);
}

/* A letter key: its row (a digit: 0), when the letter has games. */
static void key_row(uint8_t scancode, uint32_t now) {
  char c = console_key_row(scancode, st_session_country());
  if (!c) return;
  int li = letter_index(c);
  if (s_counts[li] <= 0) {
    console_sound_effect(CONSOLE_SND_DENIED, 0);
    return;
  }
  go_to(li, -1, now);
  DPRINTF("menu: key %c, at %c %d\n", c, letter(), s_count ? s_focus + 1 : 0);
}

/* F2: a game of the whole catalogue, every game as likely. */
static void random_game(uint32_t now) {
  int total = 0;
  for (int i = 0; i < CONSOLE_LETTERS; i++) total += s_counts[i] > 0 ? s_counts[i] : 0;
  if (total == 0) return;
  int r = (int)(get_rand_32() % (uint32_t)total);
  int li = 0;
  for (; li < CONSOLE_LETTERS - 1; li++) {
    int games = s_counts[li] > 0 ? s_counts[li] : 0;
    if (r < games) break;
    r -= games;
  }
  go_to(li, r, now);
  DPRINTF("menu: random game, at %c %d\n", letter(), s_focus + 1);
}

/* ---- The quick search (TAB): a window over the hero where the user types
 * part of a title; the matches below, up and down through them, Return (or
 * fire) shows the game as F2 does; Esc or TAB closes it. The titles come
 * from the card's title file (console_search.c); the matches live in a
 * strip of the browsing screen's memory area kept for them. ---- */

#define SEARCH_HITS 64
#define SEARCH_LINES 7 /* matches on screen */
#define SEARCH_SCAN_US 3000u
_Static_assert(SEARCH_HITS * sizeof(console_hit_t) <= sizeof s_mem.browse.strip,
               "the matches must fit in the strip");
static struct {
  char query[CONSOLE_SEARCH_QUERY_MAX + 1];
  int len, n, sel, top;
  bool done, logged;
  bool waiting; /* asked before the titles were ready: asked again then */
  uint32_t keep; /* the match to mark again when it is */
  bool missing; /* the one picked is in no list now */
} s_find;
#define s_hits ((console_hit_t *)s_strip)

static void search_restart(void) {
  s_find.sel = s_find.top = s_find.n = 0;
  s_find.done = false;
  s_find.logged = false;
  s_find.keep = 0;
  s_find.missing = false;
  s_find.waiting = !console_search_ready();
  console_search_start(s_find.query, s_hits, SEARCH_HITS);
}

static void open_search(void) {
  memset(&s_find, 0, sizeof s_find);
  s_mode = MODE_SEARCH;
  search_restart();
  console_sound_effect(CONSOLE_SND_OPEN, 0);
  DPRINTF("menu: search open\n");
}

static void close_search(void) {
  console_search_stop();
  s_mode = MODE_BROWSE;
}

/* Where a game is now, its letter in *li (first tried there): its place, and
 * even its letter, may have changed since they were read. -1 when it is in
 * no list on the card. */
static int find_game(int *li, uint32_t id) {
  int pos = -1;
  if (*li >= 0 && *li < CONSOLE_LETTERS) pos = console_index_find(console_rail_letter(*li), id);
  for (int i = 0; pos < 0 && i < CONSOLE_LETTERS; i++) {
    pos = console_index_find(console_rail_letter(i), id);
    if (pos >= 0) *li = i;
  }
  return pos < s_counts[*li] ? pos : -1;
}

static void pick_search(uint32_t now) {
  if (s_find.sel >= s_find.n) {
    console_sound_effect(CONSOLE_SND_DENIED, 0);
    return;
  }
  console_hit_t hit = s_hits[s_find.sel];
  int li = hit.li, pos = find_game(&li, hit.id);
  if (pos < 0) { /* the window stays, and says so */
    DPRINTF("menu: search picked %s, not in the lists\n", hit.title);
    s_find.missing = true;
    console_sound_effect(CONSOLE_SND_DENIED, 0);
    return;
  }
  close_search();
  go_to(li, pos, now);
  DPRINTF("menu: search picked %c %d, %s\n", console_rail_letter(li), pos + 1, hit.title);
}

/* The keys the search window takes: what types, and its own keys (the
 * arrows and fire go on to the list; F1 stays the music). */
static bool search_owns(uint8_t scancode) {
  return scancode == CONSOLE_SCAN_ESC || scancode == CONSOLE_SCAN_TAB ||
         scancode == CONSOLE_SCAN_RETURN || scancode == CONSOLE_SCAN_BACKSPACE ||
         console_key_char(scancode, st_session_country()) != 0;
}

/* A key while the window is open: true when the search took it. */
static bool search_key(uint8_t scancode, uint32_t now) {
  if (scancode == CONSOLE_SCAN_ESC || scancode == CONSOLE_SCAN_TAB) {
    close_search();
    console_sound_effect(CONSOLE_SND_BACK, 0);
    DPRINTF("menu: search closed\n");
    return true;
  }
  if (scancode == CONSOLE_SCAN_RETURN) {
    pick_search(now);
    return true;
  }
  if (scancode == CONSOLE_SCAN_BACKSPACE) {
    if (s_find.len > 0) s_find.query[--s_find.len] = '\0';
    search_restart();
    return true;
  }
  char c = console_key_char(scancode, st_session_country());
  if (!c) return false; /* the arrows, for the list */
  if (s_find.len < CONSOLE_SEARCH_QUERY_MAX) {
    s_find.query[s_find.len++] = c;
    s_find.query[s_find.len] = '\0';
    search_restart();
  }
  return true;
}

/* Up and down through the matches, fire shows the one marked. */
static void search_act(const console_action_t *a, uint32_t now) {
  s_find.missing = false;
  if (a->button == CONSOLE_UP && s_find.sel > 0) s_find.sel--;
  if (a->button == CONSOLE_DOWN && s_find.sel + 1 < s_find.n) s_find.sel++;
  if (a->button == CONSOLE_FIRE) pick_search(now);
}

static void search_frame(void) {
  if (!console_search_ready()) {
    s_find.waiting = true;
  } else if (s_find.waiting) { /* the titles are ready: asked again, on the same match */
    uint32_t id = s_find.sel < s_find.n ? s_hits[s_find.sel].id : 0;
    search_restart();
    s_find.keep = id;
  }
  if (!s_find.done) s_find.n = console_search_poll(SEARCH_SCAN_US, &s_find.done);
  if (s_find.done && s_find.keep) {
    for (int k = 0; k < s_find.n; k++) {
      if (s_hits[k].id == s_find.keep) s_find.sel = k;
    }
    s_find.keep = 0;
  }
  if (s_find.done && !s_find.waiting && !s_find.logged && s_find.len) {
    s_find.logged = true;
    DPRINTF("menu: search \"%s\", %d found\n", s_find.query, s_find.n);
  }
}

static void draw_search(void) {
  const int x0 = 8, y0 = 6, w = W - 16, h = 118;
  fb_fill_rect(x0, y0, w, h, s_ground);
  console_draw_dither(x0, y0, w, 1, s_quiet);
  console_draw_dither(x0, y0 + h - 1, w, 1, s_quiet);
  char line[64];
  snprintf(line, sizeof line, "Find: %s_", s_find.query);
  console_draw_text(line, x0 + 8, y0 + 8, 1, 15, -1);
  if (s_find.sel < s_find.top) s_find.top = s_find.sel;
  if (s_find.sel >= s_find.top + SEARCH_LINES) s_find.top = s_find.sel - SEARCH_LINES + 1;
  for (int i = 0; i < SEARCH_LINES && s_find.top + i < s_find.n; i++) {
    int k = s_find.top + i;
    snprintf(line, sizeof line, "%s%s", k == s_find.sel ? "> " : "  ", s_hits[k].title);
    console_draw_small(line, x0 + 8, y0 + 24 + i * 10, k == s_find.sel ? 15 : s_quiet);
  }
  const char *status;
  char count[48];
  if (s_find.missing) {
    status = console_sync_busy() ? "Its list is on its way: try again soon."
                                 : "It is not in the lists on the card.";
  } else if (!console_search_ready()) {
    status = "Getting the titles ready...";
  } else if (!s_find.len) {
    status = "Type part of a title.";
  } else if (!s_find.done) {
    status = "Searching...";
  } else if (!s_find.n) {
    status = "No game found.";
  } else {
    snprintf(count, sizeof count, "%s%d found. Return: show it. Esc: close.",
             s_find.n == SEARCH_HITS ? "Over " : "", s_find.n);
    status = count;
  }
  console_draw_small(status, x0 + 8, y0 + h - 14, s_quiet);
}

/* ESC: back to Booster. The card is left quiet first: a download in flight
 * is stopped and its file closed, the launch screen's copy closed, the
 * recency written; then Booster becomes the boot app and the RP restarts
 * (the ST waits a couple of seconds in its own RAM, then cold-resets into
 * Booster's cartridge). */
static void back_to_booster(void) {
  DPRINTF("menu: ESC, back to Booster\n");
  console_menu_close_files();
  console_sync_save_now();
  st_session_return_to_booster();
}

/* ---- The information screen (F3): console_info.c ---- */

static void open_info(void) {
  s_mode = MODE_INFO;
  s_swap = SWAP_NONE;
  s_has_shown = false; /* the hero's memory and the tiles' are the counter's */
  set_palette(k_grey, &k_grey_roles);
  cut_palette();
  console_info_open(&s_mem, sizeof s_mem);
  console_sound_effect(CONSOLE_SND_OPEN, 0);
  DPRINTF("menu: information\n");
}

static void close_info(void) {
  console_info_close();
  s_mode = MODE_BROWSE;
  forget_tiles();
  change_picture(SWAP_HERO, 0);
  console_sound_effect(CONSOLE_SND_BACK, 0);
  DPRINTF("menu: information closed\n");
}

static void read_controls(uint32_t now) {
  ikbd_key_event_t k;
  while (ikbd_pop_key(&k)) {
    /* Left Shift + Control + S while browsing: the logo's intro again. */
    if (k.scancode == CONSOLE_SCAN_LSHIFT) s_lshift = k.is_press;
    if (k.scancode == CONSOLE_SCAN_RSHIFT) s_rshift = k.is_press;
    if (k.scancode == CONSOLE_SCAN_CONTROL) s_control = k.is_press;
    if (k.scancode == CONSOLE_SCAN_SETTINGS || (s_settings && k.scancode == CONSOLE_SCAN_ESC)) {
      if (!k.is_press) continue;
      if (s_settings) {
        s_settings = false;
        console_sound_effect(CONSOLE_SND_BACK, 0);
        DPRINTF("menu: settings closed\n");
      } else if ((s_lshift || s_rshift) && s_mode == MODE_BROWSE && !s_confirm) {
        s_settings = true;
        s_settings_low = false;
        console_sound_effect(CONSOLE_SND_OPEN, 0);
        DPRINTF("menu: settings\n");
      }
      continue;
    }
    if (s_settings) { /* the arrows and fire only, to act() */
      if (k.scancode == CONSOLE_SCAN_FIRE || k.scancode == CONSOLE_SCAN_LEFT ||
          k.scancode == CONSOLE_SCAN_RIGHT || k.scancode == CONSOLE_SCAN_UP ||
          k.scancode == CONSOLE_SCAN_DOWN) {
        console_input_key(&s_input, k.scancode, k.is_press, now);
      }
      continue;
    }
    if (k.is_press && k.scancode == CONSOLE_SCAN_S && s_lshift && s_control &&
        s_mode == MODE_BROWSE && !s_confirm) {
      intro_start();
      return; /* the keys after it are the intro's */
    }
    if (s_mode == MODE_SEARCH && search_owns(k.scancode)) {
      if (k.is_press) search_key(k.scancode, now);
      continue; /* the arrows go on to the list, below */
    }
    if (s_mode == MODE_INFO && (k.scancode == CONSOLE_SCAN_ESC || k.scancode == CONSOLE_SCAN_INFO)) {
      if (k.is_press) close_info();
      continue;
    }
    if (k.scancode == CONSOLE_SCAN_INFO) {
      if (k.is_press && s_mode == MODE_BROWSE && !s_confirm) open_info();
      continue;
    }
    if (k.scancode == CONSOLE_SCAN_TAB) {
      if (k.is_press && s_mode == MODE_BROWSE && !s_confirm) open_search();
      continue;
    }
    if (s_confirm) { /* the question waits for its answer */
      if (k.is_press && k.scancode == CONSOLE_SCAN_RETURN) {
        DPRINTF("menu: Booster confirmed\n");
        back_to_booster();
      } else if (k.is_press && k.scancode == CONSOLE_SCAN_ESC) {
        s_confirm = false;
        console_sound_effect(CONSOLE_SND_BACK, 0);
        DPRINTF("menu: staying in md-console\n");
      } else if (k.scancode == CONSOLE_SCAN_FIRE || k.scancode == CONSOLE_SCAN_UP ||
                 k.scancode == CONSOLE_SCAN_DOWN || k.scancode == CONSOLE_SCAN_LEFT ||
                 k.scancode == CONSOLE_SCAN_RIGHT) {
        console_input_key(&s_input, k.scancode, k.is_press, now); /* answered in act() */
      }
      continue; /* any other key: nothing */
    }
    if (k.scancode == CONSOLE_SCAN_ESC) {
      if (k.is_press) {
        s_confirm = true;
        console_sound_effect(CONSOLE_SND_OPEN, 0);
        DPRINTF("menu: ESC, leave for Booster?\n");
      }
      continue;
    }
    if (k.scancode == CONSOLE_SCAN_MUSIC) {
      if (k.is_press) console_sound_toggle_music();
      continue;
    }
    if (k.scancode == CONSOLE_SCAN_RANDOM) {
      if (k.is_press && s_mode == MODE_BROWSE) random_game(now);
      continue;
    }
    if (console_key_row(k.scancode, st_session_country())) {
      if (k.is_press && s_mode == MODE_BROWSE) key_row(k.scancode, now);
      continue;
    }
    console_input_key(&s_input, k.scancode, k.is_press, now);
  }
  ikbd_joystick_t j1;
  ikbd_read_joystick(1, &j1);
  console_input_sticks(&s_input, j1.state, now);
  console_action_t actions[6];
  unsigned n = console_input_poll(&s_input, now, actions, 6);
  for (unsigned i = 0; i < n; i++) act(&actions[i], now);
}

/* `s` cut to fit `width` pixels of the 8-pixel font, with a final '.'. */
/* s cut to what fits in `width` pixels at `char_w` a character, its last
 * character then a dot. */
static void fit(char *out, size_t size, const char *s, int width, int char_w) {
  int max = width / char_w;
  snprintf(out, size, "%s", s);
  if ((int)strlen(out) > max && max > 1) {
    out[max - 1] = '.';
    out[max] = 0;
  }
}

static void draw_row(void) {
  int y = ROW_Y + s_slide;
  if (s_li >= 0 && s_counts[s_li] < 0) { /* the letter's list is on its way */
    for (int i = 0; i < 5; i++) {
      console_draw_tile_waiting(CONSOLE_ROW_X + i * CONSOLE_TILE_PITCH, y,
                                s_ground, s_quiet);
    }
    return;
  }
  int first, last;
  console_row_visible(s_scroll, s_count, W, &first, &last);
  for (int k = first; k <= last; k++) {
    int x = CONSOLE_ROW_X + k * CONSOLE_TILE_PITCH - s_scroll;
    tile_slot_t *t = tile_for(k);
    bool focused = k == s_focus;
    if (t) {
      console_draw_tile(t->colours, t->ghost, x, y,
                        focused && s_has_shown && s_shown.id == s_ids[k],
                        s_ground, s_quiet);
    } else {
      console_draw_tile_waiting(x, y, s_ground, s_quiet);
      if (k < s_count && !(s_flags[k] & CONSOLE_HAS_TITLE)) { /* none published */
        static const char k_none[] = "No image";
        console_draw_small(k_none, x + (CONSOLE_TILE_W - (int)(sizeof k_none - 1) * CONSOLE_SMALL_W) / 2,
                           y + (CONSOLE_TILE_H - 8) / 2, s_quiet);
      }
    }
    if (focused) console_draw_frame(x, y, CONSOLE_TILE_W, CONSOLE_TILE_H, 15);
  }
}

/* The hero's scroll, counted in frames so every step is as far apart as
 * the last. A step moves the hero's rows by one and takes the new row from
 * the strip, which is filled 16 rows at a time on a frame without a step
 * (one file open, never on the step's own frame). Rows past the picture's
 * end fall under the title's band and are never read. */
static void draw_hero(void) {
  if (!s_has_shown) return;
  int scale = strlen(s_shown.title) <= TITLE_2X_CHARS ? 2 : 1;
  int title_y = HERO_TEXT_Y - 8 * scale;
  if (s_hero_picture) {
    console_draw_picture_rows(s_hero, HERO_ROWS, 0);
    console_draw_dither(0, title_y - 10, W, HERO_TEXT_Y - title_y + 10,
                        s_ground);
    fb_fill_rect(0, HERO_TEXT_Y, W, HERO_ROWS - HERO_TEXT_Y, s_ground);
    console_draw_dither(0, HERO_TEXT_Y - 4, W, 4, s_ground);
  } else if (!(s_shown.flags & CONSOLE_HAS_TITLE)) {
    /* No title screen published: said faintly, out of the title's way. */
    static const char k_none[] = "No image available";
    console_draw_small(k_none, (W - (int)(sizeof k_none - 1) * CONSOLE_SMALL_W) / 2, 40, s_quiet);
  }
  console_draw_text(s_shown.title, 8, title_y, scale, 15, s_ground);
  char facts[48], line[64];
  if (s_shown.year) {
    snprintf(facts, sizeof facts, "%u %s", (unsigned)s_shown.year,
             s_shown.publisher);
  } else {
    snprintf(facts, sizeof facts, "%s", s_shown.publisher);
  }
  int disk_w = (int)strlen(s_shown.disk) * CONSOLE_SMALL_W;
  fit(line, sizeof line, facts, W - 24 - disk_w, CONSOLE_SMALL_W);
  console_draw_small(line, 8, HERO_FACTS_Y, 15);
  console_draw_small(s_shown.disk, W - 8 - disk_w, HERO_FACTS_Y, s_quiet);
}

/* Every letter, the one in view in white; a letter whose list is not on the
 * card yet is faint. */
static void draw_rail(void) {
  int before = (s_nready > 0) + (s_nnew > 0), at = -before;
  for (int li = READY_ROW; li < 0; li++) { /* last played, then new homebrew */
    if ((li == READY_ROW ? s_nready : s_nnew) == 0) continue;
    int x = console_rail_x(at++, before, W);
    if (s_li == li) fb_fill_rect(x - 2, RAIL_Y - 2, 11, 11, 15);
    console_draw_text(li == READY_ROW ? "*" : "!", x, RAIL_Y, 1, s_li == li ? s_ground : s_quiet,
                      -1);
  }
  for (int i = 0; i < CONSOLE_LETTERS; i++) {
    int x = console_rail_x(i, before, W);
    char s[2] = {console_rail_letter(i), 0};
    if (i == s_li) {
      fb_fill_rect(x - 2, RAIL_Y - 2, 11, 11, 15);
      console_draw_text(s, x, RAIL_Y, 1, s_ground, -1);
    } else {
      console_draw_text(s, x, RAIL_Y, 1, s_quiet, -1);
      if (s_counts[i] < 0) console_draw_dither(x, RAIL_Y, 8, 8, s_ground);
    }
  }
}

/* Where the focus is in its letter: a count, and a bar with its place. */
static void draw_position(void) {
  char text[40];
  if (s_no_card) {
    snprintf(text, sizeof text, "No SD card");
  } else if (s_li == READY_ROW) {
    snprintf(text, sizeof text, "%d of %d ready", s_count ? s_focus + 1 : 0, s_count);
  } else if (s_li == NEW_ROW) {
    char day[CONSOLE_DATE_TEXT];
    console_date_text(s_new[s_focus].date, day);
    snprintf(text, sizeof text, "%d of %d, added %s", s_focus + 1, s_count, day);
  } else if (s_counts[s_li] < 0) {
    snprintf(text, sizeof text, "%s",
             console_net_state() == CONSOLE_NET_UP ||
                     console_net_state() == CONSOLE_NET_JOINING
                 ? "Getting the list"
                 : "The list needs Wi-Fi");
  } else {
    snprintf(text, sizeof text, "%d of %d", s_count ? s_focus + 1 : 0, s_count);
  }
  int end = console_draw_small(text, 8, COUNT_Y, 15);
  int bx = end + 8, bw = W - 8 - bx;
  if (s_count > 4 && bw > 8) {
    console_draw_dither(bx, COUNT_Y + 3, bw, 1, s_quiet);
    int mx, mw;
    console_bar_marker(s_focus, s_count, bw, &mx, &mw);
    fb_fill_rect(bx + mx, COUNT_Y + 2, mw, 3, 15);
  }
}

/* ---- The preview ---- */

static void show_shot(int k) {
  uint32_t id = strcmp(s_shot_kind[k], "MNU") == 0 ? s_shown.menu_id : s_shown.id;
  uint16_t pal[16];
  console_roles_t roles;
  s_shot = k;
  s_shot_loaded = console_picture_load(id, s_shot_kind[k], 0, CONSOLE_PIC_H,
                                       s_mem.picture, pal, &roles);
  if (s_shot_loaded) {
    set_palette(pal, &roles);
  } else {
    set_palette(k_grey, &k_grey_roles);
  }
}

static void disk_path(char *out, int i);
static void game_path(char *out, const char *dir, uint32_t id, const char *ext);

/* The disk set, if it is on the card, and which of its disks are. */
static void load_set(void) {
  s_set_loaded = s_shown.set_crc != 0 && console_set_load(s_shown.set_id, &s_set);
  for (int i = 0; s_set_loaded && i < s_set.disks; i++) {
    char rel[CONSOLE_WANT_PATH], path[CONSOLE_PATH_MAX];
    FILINFO fi;
    disk_path(rel, i);
    console_content_file_path(rel, path);
    s_disk_here[i] = f_stat(path, &fi) == FR_OK && fi.fsize == s_set.disk[i].size;
  }
}

static void enter_preview(uint32_t now) {
  (void)now;
  /* Seen, and its disks and its menu's picture with it, written now. */
  if (s_shown.menu_id) console_sync_seen(s_shown.menu_id, false);
  console_sync_seen(s_shown.set_id, false);
  console_sync_seen(s_shown.id, true);
  s_mode = MODE_PREVIEW;
  /* the picture takes the tiles' memory */
  for (int i = 0; i < TILE_CACHE; i++) s_tiles[i].loaded = false;
  s_shots = 0;
  if (s_shown.flags & CONSOLE_HAS_TITLE) s_shot_kind[s_shots++] = "PIC";
  if (s_shown.flags & CONSOLE_HAS_PLAY) s_shot_kind[s_shots++] = "PLY";
  if (s_shown.flags & CONSOLE_HAS_MENU) s_shot_kind[s_shots++] = "MNU";
  s_disks_logged = false;
  memset(s_disk_here, 0, sizeof s_disk_here);
  load_set();
  load_text();
  /* the same picture as the hero, whole: no fade */
  s_swap = SWAP_NONE;
  s_shot = 0;
  if (s_shots) {
    show_shot(0);
  } else {
    s_shot_loaded = false;
  }
  cut_palette();
}

static void leave_preview(void) {
  s_mode = MODE_BROWSE;
  console_sync_drop("DISK/"); /* its disks are not needed now */
  /* the hero's rows were overwritten: load them again */
  s_has_shown = false;
  show_game(s_focus);
}

static void disk_path(char *out, int i);

/* The preview's disk set or one of its disks failed lately. */
static bool preview_failed(uint32_t now) {
  char path[CONSOLE_WANT_PATH];
  game_path(path, "DISK", s_shown.set_id, "SET");
  if (console_sync_failed(path, now)) return true;
  for (int i = 0; s_set_loaded && i < s_set.disks; i++) {
    disk_path(path, i);
    if (!s_disk_here[i] && console_sync_failed(path, now)) return true;
  }
  return false;
}

/* Every disk of the set on the card. */
static bool disks_here(uint32_t now) {
  (void)now;
  if (!s_set_loaded) return false;
  for (int i = 0; i < s_set.disks; i++) {
    if (!s_disk_here[i]) return false;
  }
  return true;
}

/* The game's short description, wrapped to the strip's lines on the server. */
static int description_lines(const char *lines[3]) {
  for (int i = 0; i < s_text_lines; i++) lines[i] = s_text[i];
  return s_text_lines;
}

static const char *shot_name(const char *kind) {
  return strcmp(kind, "PIC") == 0   ? "Title screen"
         : strcmp(kind, "PLY") == 0 ? "In play"
                                    : "Crackers' menu";
}

/* The action bar: "Fire: play", or the disks arriving, the bar filling in
 * white, its words white on the dark part and dark on the white part. */
static void draw_action_bar(uint32_t now) {
  const int x0 = 8, y0 = 186, w = W - 16, h = 11;
  char label[32];
  int end = x0 + w;
  if (s_shown.set_crc == 0) {
    snprintf(label, sizeof label, "No disks for this game");
    end = x0;
  } else if (!disks_here(now) && console_sync_card_full()) {
    snprintf(label, sizeof label, "The card is full");
    end = x0;
  } else if (!disks_here(now) && console_net_state() != CONSOLE_NET_UP &&
             console_net_state() != CONSOLE_NET_JOINING) {
    snprintf(label, sizeof label, "The disks need Wi-Fi");
    end = x0;
  } else if (!disks_here(now) && preview_failed(now)) {
    snprintf(label, sizeof label, "Download failed: retrying");
    end = x0;
  } else if (!disks_here(now)) {
    /* The bytes on the card, the disk on its way as it arrives. */
    uint64_t total = 0, have = 0;
    unsigned disk = 1, disks = s_set_loaded ? s_set.disks : (s_shown.disks ? s_shown.disks : 1);
    for (int i = 0; s_set_loaded && i < s_set.disks; i++) {
      char rel[CONSOLE_WANT_PATH];
      disk_path(rel, i);
      total += s_set.disk[i].size;
      if (s_disk_here[i]) {
        have += s_set.disk[i].size;
        if (disk == (unsigned)i + 1) disk++;
      } else if (strcmp(console_sync_fetching_on(0), rel) == 0) {
        have += console_net_bytes_on(0);
      } else if (strcmp(console_sync_fetching_on(1), rel) == 0) {
        have += console_net_bytes_on(1);
      }
    }
    end = x0 + (total ? (int)((uint64_t)w * have / total) : 0);
    if (disks > 1) {
      snprintf(label, sizeof label, "Getting disk %u of %u", disk > disks ? disks : disk, disks);
    } else {
      snprintf(label, sizeof label, "Getting the disk");
    }
  } else if (!plays_here()) {
    snprintf(label, sizeof label, "%s",
             s_shown.flags & CONSOLE_WORKS_STE ? "It plays on an STE only"
             : s_shown.flags & CONSOLE_WORKS_ST ? "It plays on an ST only"
                                                : "Not for this machine");
    end = x0;
  } else {
    snprintf(label, sizeof label, "Fire: play");
  }
  /* The dark bar and its words in white; then the filled part turned
   * around: its words dark, everything else white. */
  fb_fill_rect(x0, y0, w, h, s_ground);
  console_draw_dither(x0, y0, w, 1, s_quiet);
  console_draw_dither(x0, y0 + h - 1, w, 1, s_quiet);
  console_draw_text(label, x0 + 4, y0 + 2, 1, 15, -1);
  console_draw_text("Up: back", W - 12 - 64, y0 + 2, 1, 15, -1);
  for (int y = y0; y < y0 + h; y++) {
    for (int x = x0; x < end; x++) {
      uint8_t *p = &fb_chunked_buffer[y * W + x];
      *p = *p == 15 ? s_ground : 15;
    }
  }
}

/* A frame's copying: about a quarter of it, the rest for the frame. */
#define LAUNCH_COPY_US 5000u

static void draw_launch(uint64_t done, uint64_t total, const char *failed) {
  if (s_shot_loaded) {
    console_draw_picture_rows(s_mem.picture, CONSOLE_PIC_H, 0);
  } else {
    fb_chunked_clear(s_ground);
  }
  /* From the bottom up on a 10-pixel pitch: the reminder, SELECT's two
   * uses, the steps (or where the game is on the menu), the title. */
  char line[64];
  const char *steps[CONSOLE_STEP_LINES + 1];
  int n = 0;
  for (int k = 0; k < s_step_lines; k++) steps[n++] = s_steps[k];
  if (n == 0) {
    if (s_shown.menu_entry) {
      snprintf(line, sizeof line, "Choose entry %u on the crackers' menu.",
               (unsigned)s_shown.menu_entry);
    } else {
      snprintf(line, sizeof line, "Start it from the crackers' menu.");
    }
    steps[n++] = line;
  }
  const int reminder_y = 174, select_y = 164;
  int first_y = select_y - n * 10;
  int scale = strlen(s_shown.title) <= TITLE_2X_CHARS ? 2 : 1;
  int title_y = first_y - 4 - 8 * scale, top = title_y - 2;
  console_draw_dither(0, top - 8, W, 8, s_ground);
  fb_fill_rect(0, top, W, FB_CHUNKED_H - top, s_ground);
  console_draw_text(s_shown.title, 8, title_y, scale, 15, s_ground);
  for (int k = 0; k < n; k++) console_draw_small(steps[k], 8, first_y + k * 10, 15);
  console_draw_small(s_set.disks > 1 ? "SELECT: next disk. Back here: reset the ST."
                                     : "Back here: reset the ST.",
                     8, select_y, s_quiet);
  console_draw_small("Take any disk out of the ST's drive first.", 8, reminder_y, s_quiet);

  /* The action bar: the copies filling it, then Fire. */
  const int x0 = 8, y0 = 186, w = W - 16, h = 11;
  char label[40];
  int end = x0 + w;
  if (failed) {
    snprintf(label, sizeof label, "%s", failed);
    end = x0;
  } else if (!s_launch_ready) {
    snprintf(label, sizeof label, "Preparing the disks");
    end = x0 + (total ? (int)((uint64_t)w * done / total) : 0);
  } else {
    snprintf(label, sizeof label, "Fire: start");
  }
  fb_fill_rect(x0, y0, w, h, s_ground);
  console_draw_dither(x0, y0, w, 1, s_quiet);
  console_draw_dither(x0, y0 + h - 1, w, 1, s_quiet);
  console_draw_text(label, x0 + 4, y0 + 2, 1, 15, -1);
  console_draw_text("Up: back", W - 12 - 64, y0 + 2, 1, 15, -1);
  for (int y = y0; y < y0 + h; y++) {
    for (int x = x0; x < end; x++) {
      uint8_t *p = &fb_chunked_buffer[y * W + x];
      *p = *p == 15 ? s_ground : 15;
    }
  }
}

static void draw_preview(uint32_t now) {
  if (s_shot_loaded) {
    console_draw_picture_rows(s_mem.picture, CONSOLE_PIC_H, 0);
  } else {
    fb_chunked_clear(s_ground);
    console_draw_small("No picture for this game", 8, 40, s_quiet);
  }
  const char *lines[3];
  int n = description_lines(lines);
  int scale = strlen(s_shown.title) <= TITLE_2X_CHARS ? 2 : 1;
  int desc_y = 150 - (n - 1) * 10, meta_y = n ? desc_y - 12 : 152;
  int title_y = meta_y - 2 - 8 * scale, top = title_y - 2;
  console_draw_dither(0, top - 8, W, 8, s_ground);
  fb_fill_rect(0, top, W, FB_CHUNKED_H - top, s_ground);
  console_draw_text(s_shown.title, 8, title_y, scale, 15, s_ground);
  for (int k = 0; k < s_shots; k++) {
    fb_fill_rect(W - 8 - (s_shots - k) * 6, top - 4, 4, 2,
                 k == s_shot ? 15 : s_quiet);
  }
  const char *label = s_shots ? shot_name(s_shot_kind[s_shot]) : "";
  int label_w = (int)strlen(label) * CONSOLE_SMALL_W;
  char facts[48], line[64];
  if (s_shown.year) {
    snprintf(facts, sizeof facts, "%u %s", (unsigned)s_shown.year,
             s_shown.publisher);
  } else {
    snprintf(facts, sizeof facts, "%s", s_shown.publisher);
  }
  fit(line, sizeof line, facts, W - 24 - label_w, CONSOLE_SMALL_W);
  console_draw_small(line, 8, meta_y, n ? s_quiet : 15);
  console_draw_small(label, W - 8 - label_w, meta_y, s_quiet);
  for (int k = 0; k < n; k++) {
    console_draw_small(lines[k], 8, desc_y + k * 10, 15);
  }
  bool st = s_shown.flags & CONSOLE_WORKS_ST, ste = s_shown.flags & CONSOLE_WORKS_STE;
  snprintf(facts, sizeof facts, "%s%s",
           st && ste ? "Plays on the ST and the STE"
           : ste    ? "Plays on the STE"
                    : "Plays on the ST",
           (s_shown.flags & CONSOLE_PATCHED) ? ", patched" : "");
  console_draw_small(facts, 8, 164, s_quiet);
  if (s_shown.disks > 1) {
    snprintf(facts, sizeof facts, "%s, %u disks (SELECT)", s_shown.disk,
             (unsigned)s_shown.disks);
  } else {
    snprintf(facts, sizeof facts, "%s", s_shown.disk);
  }
  fit(line, sizeof line, facts, W - 16, CONSOLE_SMALL_W);
  console_draw_small(line, 8, 174, s_quiet);
  draw_action_bar(now);
}

/* What a first-time user needs, one line at a time under the row (every
 * session, nothing remembered): the browsing screen's controls, and what
 * the game's page, the disks and the launch will ask. At most 50
 * characters, the small font's line. */
#define HINT_MS 5000u
static const char *const k_hints[] = {
    "Up and down: change letter. Left and right: games.",
    "Fire or Space: open the game in the picture.",
    "A joystick in port 1 works as well as the arrows.",
    "Hold a direction to move faster.",
    "In a game's page, left and right show its shots.",
    "The disks download in the game's page.",
    "Fire: play shows once the disks are on the card.",
    "Before the game starts, you see its menu's keys.",
    "In a game, SELECT puts the next disk in drive A.",
    "Back from a game: reset the ST.",
    "The game you played last waits in the * row.",
    "The newest homebrew games are in the ! row.",
    "A letter key jumps to its games; a digit to 0.",
    "F2: a random game from the whole catalogue.",
    "TAB: find a game by typing part of its name.",
    "F1: music on or off. Esc: back to Booster.",
    "F3: what is on the card and still to download.",
};
#define HINTS ((uint32_t)(sizeof k_hints / sizeof *k_hints))
#define HINT_NEW 11 /* the '!' row's: only when there is one */
static int s_hint = -1;

/* The line's text now: a hint, or the network's state every other turn. */
/* The hints' turns count from when the line became free (the tune's credit
 * or a card problem had it), so the first hint after them gets its full
 * time, and they go on from the next hint. */
static bool s_hint_on;
static uint32_t s_hint_from;
static int s_hint_base;

static const char *hint_or(const char *net, uint32_t now) {
  if (!s_hint_on) {
    s_hint_on = true;
    s_hint_from = now;
    s_hint_base = s_hint + 1;
  }
  uint32_t turn = (now - s_hint_from) / HINT_MS;
  if (net && turn % 2u == 0) return net;
  int k = (int)((s_hint_base + (int)(net ? turn / 2u : turn)) % HINTS);
  if (k == HINT_NEW && s_nnew == 0) k++;
  if (k != s_hint) {
    s_hint = k;
    DPRINTF("menu: hint %d\n", k + 1);
  }
  return k_hints[k];
}

static void draw(void) {
  fb_chunked_clear(s_ground);
  draw_row();
  /* the row's band only: a row sliding in stops at its edges */
  fb_fill_rect(0, 0, W, ROW_TOP, s_ground);
  fb_fill_rect(0, ROW_BOTTOM, W, FB_CHUNKED_H - ROW_BOTTOM, s_ground);
  draw_hero();
  draw_rail();
  draw_position();
  /* Under the row: a card problem; else the tune's credit; else the hints,
   * taking turns with the network's state while it is not up. */
  const char *credit = console_sound_credit();
  const char *net = console_net_status();
  const char *card = console_sync_status();
  bool card_problem = card && (s_no_card || console_sync_card_full());
  if (!net || card_problem) net = card ? card : net;
  char line[64], text[80];
  if (card_problem) {
    s_hint_on = false;
    snprintf(text, sizeof text, "%s", net);
  } else if (credit) {
    s_hint_on = false;
    snprintf(text, sizeof text, "Music: %s", credit);
  } else {
    snprintf(text, sizeof text, "%s", hint_or(net, now_ms()));
  }
  fit(line, sizeof line, text, W - 16, CONSOLE_SMALL_W);
  console_draw_small(line, 8, CREDIT_Y, s_quiet);
}

#define PIC_FILE_BYTES 32048u /* docs/content-layout.md */


/* A wanted file, once: two tiles of one page want it together. */
static void want(console_want_t *w, int *n, const char *path, uint32_t size, uint32_t crc) {
  if (*n >= CONSOLE_WANTS_MAX || crc == 0) return;
  for (int i = 0; i < *n; i++) {
    if (strcmp(w[i].path, path) == 0) return;
  }
  console_want_t *e = &w[(*n)++];
  snprintf(e->path, sizeof e->path, "%s", path);
  e->size = size;
  e->crc = crc;
  e->absent = false;
}

/* A file this code already found missing on the card (its own check):
 * console_sync does not ask the card again. */
static void want_absent(console_want_t *w, int *n, const console_want_t *x) {
  int before = *n;
  want(w, n, x->path, x->size, x->crc);
  if (*n > before) w[*n - 1].absent = true;
}

static void game_path(char *out, const char *dir, uint32_t id, const char *ext) {
  snprintf(out, CONSOLE_WANT_PATH, "%s/%02lX/%08lX.%s", dir, (unsigned long)(id >> 24),
           (unsigned long)id, ext);
}

static void disk_path(char *out, int i) {
  snprintf(out, CONSOLE_WANT_PATH, "DISK/%02lX/%08lX.D%02d", (unsigned long)(s_shown.set_id >> 24),
           (unsigned long)s_shown.set_id, i + 1);
}

/* A shot's file: the title or play screen by the game's id, the crackers'
 * menu by its menu id. */
static void shot_path(char *out, const char *kind) {
  bool menu = strcmp(kind, "MNU") == 0;
  game_path(out, menu ? "MENU" : "GAME", menu ? s_shown.menu_id : s_shown.id, kind);
}

static uint32_t shot_crc(const char *kind) {
  return s_shown.crc[strcmp(kind, "PIC") == 0   ? CONSOLE_CRC_PIC
                     : strcmp(kind, "PLY") == 0 ? CONSOLE_CRC_PLY
                                                : CONSOLE_CRC_MNU];
}

/* In a preview, most wanted first: the shot on screen, the other shots, the
 * description, the disk set, its disks. */
static int preview_wants(console_want_t *w, int n) {
  char path[CONSOLE_WANT_PATH];
  if (s_shots && !s_shot_loaded) {
    shot_path(path, s_shot_kind[s_shot]);
    want(w, &n, path, PIC_FILE_BYTES, shot_crc(s_shot_kind[s_shot]));
  }
  for (int k = 0; k < s_shots; k++) {
    shot_path(path, s_shot_kind[k]);
    want(w, &n, path, PIC_FILE_BYTES, shot_crc(s_shot_kind[k]));
  }
  if ((s_shown.flags & (CONSOLE_HAS_TEXT | CONSOLE_HAS_STEPS)) && s_text_lines + s_step_lines == 0) {
    game_path(path, "GAME", s_shown.id, "TXT");
    want(w, &n, path, 358u, s_shown.crc[CONSOLE_CRC_TXT]);
  }
  if (s_shown.set_crc && !s_set_loaded) {
    unsigned disks = s_shown.disks ? s_shown.disks : 1;
    game_path(path, "DISK", s_shown.set_id, "SET");
    want(w, &n, path, 16u + 32u * disks, s_shown.set_crc);
  }
  for (int i = 0; s_set_loaded && i < s_set.disks; i++) {
    if (s_disk_here[i]) continue;
    disk_path(path, i);
    want(w, &n, path, s_set.disk[i].size, s_set.disk[i].crc);
  }
  return n;
}

static void page_path(char *out, char c, int page) {
  snprintf(out, CONSOLE_WANT_PATH, "TILE/%c/%02d.TIL", c, page);
}

/* ---- Ahead of the user: the next games along the row and the next letters
 * along the rail (where each one's focus lands), the way the user last went
 * on each, each with what browsing
 * shows and what its preview opens; never disks. Planned when the hero
 * settles, a record read a frame, a file checked on the card once. ---- */

#define AHEAD_ASKS_A_FRAME 2 /* card checks (f_stat) a frame */
enum { AHEAD_PIC, AHEAD_TIL, AHEAD_PLY, AHEAD_MNU, AHEAD_TXT, AHEAD_SET };

typedef struct {
  char letter;
  bool filled;          /* its record read */
  int16_t pos;
  uint8_t flags, disks;
  uint8_t checked, done; /* a bit a file: the card asked, on the card */
  uint32_t id, menu_id, set_id, set_crc;
  uint32_t crc[CONSOLE_CRCS];
} ahead_t;

#define AHEAD_MAX (2 * PREFETCH_MAX + 1)
/* The focused game first (its own preview's files), then the next games
 * and the next letters' focus, taking turns by distance. */
static ahead_t s_ahead[AHEAD_MAX];
static int s_nahead;
static bool s_ahead_focus; /* entry 0 is the focused game */

static void plan_ahead(void) {
  ahead_t old[AHEAD_MAX];
  int nold = s_nahead;
  memcpy(old, s_ahead, sizeof old);
  char at[AHEAD_MAX];
  int16_t pos[AHEAD_MAX];
  int n = 0, games = 0;
  bool focus = s_focus < s_count && game_pos(s_focus) >= 0;
  if (focus) {
    at[n] = game_letter(s_focus);
    pos[n++] = (int16_t)game_pos(s_focus);
  }
  int lis[PREFETCH_MAX];
  int nl = console_ahead_letters(s_li < 0 ? -1 : s_li, s_counts, CONSOLE_LETTERS, s_prefetch, s_dir_v, lis);
  char names[2 * PREFETCH_MAX + 1]; /* "B C D" */
  for (int d = 0; d < s_prefetch; d++) {
    int k = s_focus + s_dir_h * (1 + d);
    if (k >= 0 && k < s_count && game_pos(k) >= 0) {
      at[n] = game_letter(k);
      pos[n++] = (int16_t)game_pos(k);
      games++;
    }
    if (d < nl) {
      int li = lis[d];
      at[n] = console_rail_letter(li);
      pos[n++] = (int16_t)(s_focus_of[li] < s_counts[li] ? s_focus_of[li] : 0);
      names[2 * d] = console_rail_letter(li);
      names[2 * d + 1] = ' ';
    }
  }
  names[nl ? 2 * nl - 1 : 0] = '\0';
  for (int i = 0; i < n; i++) {
    ahead_t *a = &s_ahead[i];
    int j = 0;
    while (j < nold && !(old[j].letter == at[i] && old[j].pos == pos[i])) j++;
    if (j < nold) {
      *a = old[j]; /* what is known about it stays known */
    } else {
      memset(a, 0, sizeof *a);
      a->letter = at[i];
      a->pos = pos[i];
    }
  }
  bool same = n == nold && focus == s_ahead_focus;
  for (int i = 0; same && i < n; i++) same = old[i].letter == at[i] && old[i].pos == pos[i];
  s_nahead = n;
  s_ahead_focus = focus;
  if (!same) {
    DPRINTF("menu: ahead %d games %s, letters %s %s\n", games, s_dir_h > 0 ? "right" : "left",
            s_dir_v > 0 ? "down" : "up", nl ? names : "none");
  }
}

/* A letter's list changed: what was read or checked for its games is read
 * again; the rest of the plan stays known. */
static void forget_ahead(char c) {
  for (int i = 0; i < s_nahead; i++) {
    if (s_ahead[i].letter != c) continue;
    s_ahead[i].filled = false;
    s_ahead[i].checked = s_ahead[i].done = 0;
  }
}

/* One record a frame, so the card is read a little at a time. */
static void fill_ahead(void) {
  for (int i = 0; i < s_nahead; i++) {
    ahead_t *a = &s_ahead[i];
    if (a->filled) continue;
    console_game_t rec;
    a->filled = true;
    if (!console_index_record(a->letter, (unsigned)a->pos, &rec)) {
      a->done = 0xFF; /* nothing to fetch for it */
      return;
    }
    a->flags = rec.flags;
    a->disks = rec.disks ? rec.disks : 1;
    a->id = rec.id;
    a->menu_id = rec.menu_id;
    a->set_id = rec.set_id;
    a->set_crc = rec.set_crc;
    memcpy(a->crc, rec.crc, sizeof a->crc);
    return;
  }
}

/* File f of a game ahead, as a want; false when the game has no such file. */
static bool ahead_file(const ahead_t *a, int f, console_want_t *w) {
  uint32_t crc = 0, size = PIC_FILE_BYTES;
  switch (f) {
    case AHEAD_PIC:
      if (a->flags & CONSOLE_HAS_TITLE) crc = a->crc[CONSOLE_CRC_PIC];
      game_path(w->path, "GAME", a->id, "PIC");
      break;
    case AHEAD_TIL: {
      int count = s_counts[letter_index(a->letter)];
      int page = a->pos / (int)CONSOLE_TILES_A_PAGE, first = page * (int)CONSOLE_TILES_A_PAGE;
      int entries = count - first < (int)CONSOLE_TILES_A_PAGE ? count - first
                                                                : (int)CONSOLE_TILES_A_PAGE;
      if (entries <= 0) return false;
      crc = a->crc[CONSOLE_CRC_TIL];
      size = CONSOLE_TILE_PAGE_HEADER + CONSOLE_TILE_ENTRY * (uint32_t)entries;
      page_path(w->path, a->letter, page);
      break;
    }
    case AHEAD_PLY:
      if (a->flags & CONSOLE_HAS_PLAY) crc = a->crc[CONSOLE_CRC_PLY];
      game_path(w->path, "GAME", a->id, "PLY");
      break;
    case AHEAD_MNU:
      if (a->flags & CONSOLE_HAS_MENU) crc = a->crc[CONSOLE_CRC_MNU];
      game_path(w->path, "MENU", a->menu_id, "MNU");
      break;
    case AHEAD_TXT:
      if (a->flags & (CONSOLE_HAS_TEXT | CONSOLE_HAS_STEPS)) crc = a->crc[CONSOLE_CRC_TXT];
      size = 358u;
      game_path(w->path, "GAME", a->id, "TXT");
      break;
    default: /* AHEAD_SET: the disk set's list, never its disks */
      crc = a->set_crc;
      size = 16u + 32u * a->disks;
      game_path(w->path, "DISK", a->set_id, "SET");
      break;
  }
  w->size = size;
  w->crc = crc;
  return crc != 0;
}

/* The files ahead the card lacks, after what the screen wants, the likeliest
 * first. While the user is on the move, what browsing will show next: the
 * title pictures and tile pages of the games and letters ahead, by
 * distance; then the focused game's own preview (text, disk set, shots);
 * then the others' previews. Once the focus has rested (AHEAD_REST_MS),
 * Fire is the likeliest step and the focused game's preview comes first. */
#define AHEAD_REST_MS 1500u
enum { PASS_FOCUS, PASS_BROWSE, PASS_EXTRAS };
static void ahead_wants(console_want_t *w, int *n, uint32_t now) {
  static const int8_t k_files[3][4] = {{AHEAD_TXT, AHEAD_SET, AHEAD_MNU, AHEAD_PLY},
                                       {AHEAD_PIC, AHEAD_TIL, -1, -1},
                                       {AHEAD_PLY, AHEAD_MNU, AHEAD_TXT, AHEAD_SET}};
  bool resting = now - s_focus_at >= AHEAD_REST_MS;
  const int order[3] = {resting ? PASS_FOCUS : PASS_BROWSE, resting ? PASS_BROWSE : PASS_FOCUS,
                        PASS_EXTRAS};
  if (console_sync_low_space()) return;
  int asks = AHEAD_ASKS_A_FRAME;
  for (int o = 0; o < 3; o++) {
    int p = order[o];
    for (int i = 0; i < s_nahead; i++) {
      ahead_t *a = &s_ahead[i];
      if (!a->filled) continue;
      bool is_focus = s_ahead_focus && i == 0;
      if (is_focus != (p == PASS_FOCUS)) continue; /* the focus: its own pass */
      for (int j = 0; j < 4 && k_files[p][j] >= 0; j++) {
        if (*n >= CONSOLE_WANTS_MAX) return;
        int f = k_files[p][j];
        uint8_t bit = (uint8_t)(1u << f);
        console_want_t x;
        if (a->done & bit) continue;
        if (!ahead_file(a, f, &x)) {
          a->done |= bit;
          continue;
        }
        if (!(a->checked & bit)) {
          if (asks == 0) continue;
          asks--;
          a->checked |= bit;
          if (console_sync_have(&x, true)) {
            a->done |= bit;
            continue;
          }
        } else if (console_sync_have(&x, false)) {
          a->done |= bit; /* it arrived */
          continue;
        }
        if (console_sync_failed(x.path, now)) continue;
        want_absent(w, n, &x);
      }
    }
  }
}

/* What the screen lacks, most wanted first: the hero's picture, then the
 * visible tiles from the focus outward. */
/* ---- In the background, whenever nothing nearer is wanted, from boot:
 * every game's files but its disks (its tile page, title picture, shots,
 * text and disk set), letter after letter from the one in view, wrapping
 * once round the catalogue, once the lists are all on the card (a list that
 * changes starts it over), so the card fills with it while the user
 * browses. One game's record read at a time, one card check a frame; it
 * stops while the card has less than twice the eviction margin free, so it
 * never makes the cache evict what it fetched. ---- */
static const int8_t k_bg_files[] = {AHEAD_TIL, AHEAD_PIC, AHEAD_MNU, AHEAD_TXT, AHEAD_SET,
                                    AHEAD_PLY};
#define BG_FILES ((int)(sizeof k_bg_files / sizeof *k_bg_files))
static struct {
  bool started, done;
  bool missed;      /* files left out that no list names: another lap */
  bool waiting;     /* some failed: tried again at retry_at */
  uint32_t retry_at;
  int rounds;       /* waits so far, each twice as long as the last */
  int nf;           /* files that failed, in s_bg_failed, oldest first */
  int again;        /* how many of them this round has still to try */
  int first_li;     /* where the lap started */
  int li, k;        /* the game the walk is at */
  bool loaded;      /* its record read */
  int file;         /* its next file, an index in k_bg_files */
  bool checked;     /* that file asked of the card */
  bool through;     /* the cursor has gone round: the lap ends with the queue */
  int walked, total; /* games walked this lap, and the catalogue's */
  int page;         /* the last tile page looked for, from 1 (0: none) */
  int nq;           /* missing files found ahead, offered in order */
  bool bundled;     /* the bundles have been gone through, before the games */
  int bundle, shard; /* the next one, and the next folder it covers */
  unsigned here;    /* its files found on the card so far */
  uint8_t whole[(CONSOLE_BUNDLES + 7) / 8]; /* the bundles on the card with all their files */
  ahead_t game;
} s_bg;
/* The walk's look-ahead: missing files it found and offers until they arrive
 * or fail, so the next one is known when a download ends and its request can
 * go out before the last file's rename (console_sync's finish_ready()). On
 * the heap, taken once: the debug build has no static room for it. */
#define BG_QUEUE 4
static console_want_t *s_bg_queue;
/* The files that failed, after the queue in the same memory: tried again when
 * the lap has ended, after a wait. More than these: the whole lap again. */
#define BG_FAILED 12
#define BG_RETRY_MS 60000u /* the first wait; doubled up to 16 minutes */
#define BG_RETRY_DOUBLINGS 4
static console_want_t *s_bg_failed;

static void background_failed(const console_want_t *w) {
  if (s_bg.nf < BG_FAILED) {
    s_bg_failed[s_bg.nf++] = *w;
  } else {
    s_bg.missed = true;
  }
}

/* The walk starts over (a new list, a new catalogue): from the letter in view. */
static void restart_background(void) {
  memset(&s_bg, 0, sizeof s_bg);
}

/* On to the next game; `walked` when the one left was walked (not a letter
 * skipped for having none). The lap ends once it has walked as many games
 * as the catalogue holds, wherever it started. Where it is goes to the card
 * at every tile page (8 games) and every new letter (WALK.BIN), so a new
 * start goes on within a page of it. */
static void background_step(bool walked) {
  s_bg.loaded = false;
  s_bg.file = 0;
  s_bg.checked = false;
  if (walked && ++s_bg.walked >= s_bg.total) {
    s_bg.through = true; /* the lap ends once its queue is settled */
    return;
  }
  if (++s_bg.k < (s_counts[s_bg.li] > 0 ? s_counts[s_bg.li] : 0)) {
    if (s_bg.k % (int)CONSOLE_TILES_A_PAGE == 0) console_sync_save_walk(s_bg.li, s_bg.k);
    return;
  }
  s_bg.k = 0;
  s_bg.li = (s_bg.li + 1) % CONSOLE_LETTERS;
  console_sync_save_walk(s_bg.li, 0);
  DPRINTF("menu: background at %c\n", console_rail_letter(s_bg.li));
}

static void background_next_game(void) { background_step(true); }

static void bundle_whole(int k) { s_bg.whole[k / 8] |= (uint8_t)(1u << (k % 8)); }

/* The queue settled: a file that arrived leaves it, one that failed goes to
 * the list of those tried again later; the others are offered, in order. */
static void background_queue(console_want_t *w, int *n, uint32_t now) {
  int kept = 0;
  for (int i = 0; i < s_bg.nq; i++) {
    console_want_t *e = &s_bg_queue[i];
    if (console_sync_have(e, false)) {
      if (console_bundle_is(e->path)) {
        console_bundle_arrived(e->path, e->crc);
        bundle_whole(console_bundle_index(e->path));
      }
      continue;
    }
    if (console_sync_failed(e->path, now)) {
      if (!console_bundle_is(e->path)) background_failed(e); /* else its files, one by one */
      continue;
    }
    if (kept != i) s_bg_queue[kept] = *e;
    want_absent(w, n, &s_bg_queue[kept]);
    kept++;
  }
  s_bg.nq = kept;
}

/* The lap has ended with files that failed: after a wait, those again, or
 * the lap when there were too many to keep. True when the card is whole. */
static bool background_again(uint32_t now) {
  if (s_bg.again > 0) { /* this round's next, one a frame */
    console_want_t x = s_bg_failed[0];
    s_bg.again--;
    s_bg.nf--;
    memmove(s_bg_failed, s_bg_failed + 1, (size_t)s_bg.nf * sizeof *s_bg_failed);
    if (!console_sync_have(&x, true)) s_bg_queue[s_bg.nq++] = x;
    return false;
  }
  if (s_bg.nq > 0) return false;
  if (s_bg.nf == 0 && !s_bg.missed) return true;
  if (!s_bg.waiting) {
    uint32_t wait = BG_RETRY_MS << (s_bg.rounds < BG_RETRY_DOUBLINGS ? s_bg.rounds
                                                                     : BG_RETRY_DOUBLINGS);
    s_bg.rounds++;
    s_bg.waiting = true;
    s_bg.retry_at = now + wait;
    DPRINTF("menu: background, %d files failed%s, again in %lu s\n", s_bg.nf,
            s_bg.missed ? " and more" : "", (unsigned long)(wait / 1000u));
    return false;
  }
  if ((int32_t)(now - s_bg.retry_at) < 0) return false;
  s_bg.waiting = false;
  if (s_bg.missed) { /* every game again: the cursor is where the lap began */
    s_bg.missed = s_bg.through = false;
    s_bg.nf = s_bg.walked = s_bg.page = 0;
    s_bg.loaded = false;
    s_bg.file = 0;
  } else {
    s_bg.again = s_bg.nf;
  }
  DPRINTF("menu: background, the failed files again\n");
  return false;
}

/* The bundles first: one is fetched when the card has fewer than half of its
 * files (as files of their own or in an older bundle, which it replaces).
 * A folder a frame. False once through and the last ones have arrived or
 * failed: what is still missing then comes file by file. */
static bool bundle_step(void) {
  if (s_bg.bundle >= CONSOLE_BUNDLES) return s_bg.nq > 0;
  console_bundle_t b;
  bool there = console_bundles_entry(s_bg.bundle, &b);
  if (there && s_bg.shard == 0) {
    s_bg.here = console_bundle_files_in(&b);
    if (console_bundle_whole(&b, s_bg.here)) {
      bundle_whole(s_bg.bundle++);
      return true;
    }
  }
  if (there && s_bg.shard < (b.shards ? b.shards : 256)) {
    s_bg.here += console_bundle_files_alone(&b, (unsigned)s_bg.shard++);
    return true;
  }
  if (there && 2u * s_bg.here < b.files && console_sync_remove_bundle(b.path)) {
    console_want_t *x = &s_bg_queue[s_bg.nq++];
    snprintf(x->path, sizeof x->path, "%s", b.path);
    x->size = b.size;
    x->crc = b.crc;
    x->absent = true;
  }
  s_bg.bundle++;
  s_bg.shard = 0;
  return true;
}

static void background_wants(console_want_t *w, int *n, uint32_t now) {
  if (s_bg.done || *n >= CONSOLE_WANTS_MAX || !console_sync_room_to_fill()) return;
  if (console_sync_busy()) return; /* the lists first: the walk needs them all */
  if (s_bg_queue == NULL) {
    s_bg_queue = malloc((BG_QUEUE + BG_FAILED) * sizeof *s_bg_queue);
    if (s_bg_queue == NULL) return; /* tried again next frame */
    s_bg_failed = s_bg_queue + BG_QUEUE;
  }
  background_queue(w, n, now);
  if (s_bg.nq >= BG_QUEUE) return; /* enough found ahead */
  if (s_bg.through) {
    if (!background_again(now)) return;
    s_bg.done = true;
    DPRINTF("menu: background done, every game's files on the card\n");
    console_sync_mark_walked();
    return;
  }
  if (!s_bg.started) {
    s_bg.started = true;
    if (console_sync_walked()) {
      s_bg.done = true;
      DPRINTF("menu: background not needed, the card holds the catalogue whole\n");
      return;
    }
    /* From where the last walk got to (WALK.BIN), or else the start of the
     * letter in view; a lap walks every game once, wherever it starts. */
    int from, at = 0;
    bool resumed = console_sync_walk_letter(&from, &at) && from < CONSOLE_LETTERS &&
                   at >= 0 && at < (s_counts[from] > 0 ? s_counts[from] : 0);
    if (!resumed) {
      from = s_li < 0 ? 0 : s_li;
      at = 0;
    }
    s_bg.first_li = s_bg.li = from;
    s_bg.k = at;
    for (int i = 0; i < CONSOLE_LETTERS; i++) s_bg.total += s_counts[i] > 0 ? s_counts[i] : 0;
    DPRINTF("menu: background from %c %d%s\n", console_rail_letter(s_bg.li), at,
            resumed ? ", where the last walk got to" : "");
    if (s_bg.total == 0) s_bg.through = true;
  }
  if (!s_bg.bundled) {
    int bundles = console_sync_bundles();
    if (bundles < 0) return; /* the host's answer first */
    if (bundles > 0) {
      if (bundle_step()) return;
      s_bg.bundled = true;
      DPRINTF("menu: background, the bundles are done\n");
    }
  }
  for (int guard = 0; guard < CONSOLE_LETTERS && s_counts[s_bg.li] <= 0 && !s_bg.through;
       guard++) {
    s_bg.k = s_counts[s_bg.li] > 0 ? s_counts[s_bg.li] : 0; /* past its end */
    background_step(false); /* a letter without games: nothing walked */
  }
  if (s_bg.through) return;
  if (!s_bg.loaded) { /* one record a frame */
    console_game_t rec;
    memset(&s_bg.game, 0, sizeof s_bg.game);
    s_bg.game.letter = console_rail_letter(s_bg.li);
    s_bg.game.pos = (int16_t)s_bg.k;
    if (console_index_record(s_bg.game.letter, (unsigned)s_bg.k, &rec)) {
      s_bg.game.filled = true;
      s_bg.game.flags = rec.flags;
      s_bg.game.disks = rec.disks ? rec.disks : 1;
      s_bg.game.id = rec.id;
      s_bg.game.menu_id = rec.menu_id;
      s_bg.game.set_id = rec.set_id;
      s_bg.game.set_crc = rec.set_crc;
      memcpy(s_bg.game.crc, rec.crc, sizeof s_bg.game.crc);
      s_bg.loaded = true;
    } else {
      s_bg.missed = true; /* its files unknown: the lap leaves no mark */
      background_next_game();
    }
    return;
  }
  while (s_bg.file < BG_FILES) {
    int f = k_bg_files[s_bg.file];
    console_want_t x;
    /* A tile page once, with the first of its games that has a tile. */
    int page = s_bg.li * MAX_LETTER_GAMES + s_bg.k / (int)CONSOLE_TILES_A_PAGE + 1;
    int in = -1;
    if ((f == AHEAD_TIL && page == s_bg.page) || !ahead_file(&s_bg.game, f, &x) ||
        ((in = console_bundle_index(x.path)) >= 0 && (s_bg.whole[in / 8] >> (in % 8) & 1u))) {
      s_bg.file++;
      s_bg.checked = false;
      continue;
    }
    /* One card check a frame: a missing file joins the queue (offered from
     * now on), and the cursor goes on to the next. */
    s_bg.file++;
    s_bg.checked = false;
    if (f == AHEAD_TIL) s_bg.page = page;
    if (console_sync_failed(x.path, now)) {
      background_failed(&x);
      return;
    }
    if (!console_sync_have(&x, true)) {
      s_bg_queue[s_bg.nq++] = x;
      want_absent(w, n, &x);
    }
    return;
  }
  background_next_game();
}

static int s_nscreen; /* how many of the wants the screen shows */

/* background_wants(), timed. */
static void walk_wants(console_want_t *w, int *n, uint32_t now) {
  uint32_t t0 = time_us_32();
  background_wants(w, n, now);
  consoleFrameTimes.walkUs += time_us_32() - t0;
}

static int wants(console_want_t *w, uint32_t now) {
  int n = 0;
  char path[CONSOLE_WANT_PATH];
  if (s_mode == MODE_PREVIEW || s_mode == MODE_LAUNCH) {
    n = preview_wants(w, n);
    s_nscreen = n;
    ahead_wants(w, &n, now);
    walk_wants(w, &n, now);
    return n;
  }
  if (s_has_shown && !s_hero_picture &&
      (s_shown.flags & CONSOLE_HAS_TITLE)) {
    game_path(path, "GAME", s_shown.id, "PIC");
    want(w, &n, path, PIC_FILE_BYTES, s_shown.crc[CONSOLE_CRC_PIC]);
  }
  for (int d = 0; s_mode != MODE_INFO && d < TILE_CACHE * 2; d++) { /* the focus outward */
    int k = s_focus + (d & 1 ? -(d + 1) / 2 : d / 2);
    for (int i = 0; i < TILE_CACHE; i++) {
      tile_slot_t *t = &s_tiles[i];
      if (!t->loaded || !t->missing || t->k != k) continue;
      int count = s_counts[letter_index(t->letter)];
      int page = t->pos / (int)CONSOLE_TILES_A_PAGE, first = page * (int)CONSOLE_TILES_A_PAGE;
      int entries = count - first < (int)CONSOLE_TILES_A_PAGE ? count - first
                                                                : (int)CONSOLE_TILES_A_PAGE;
      page_path(path, t->letter, page);
      want(w, &n, path, CONSOLE_TILE_PAGE_HEADER + CONSOLE_TILE_ENTRY * (uint32_t)entries, t->crc);
    }
  }
  s_nscreen = n;
  /* Then ahead of the user, unless the card is short of space. */
  ahead_wants(w, &n, now);
  console_want_t tune; /* last: the next tune while one plays */
  if (!console_sync_low_space() && console_sound_wanted(&tune)) {
    want(w, &n, tune.path, tune.size, tune.crc);
  }
  walk_wants(w, &n, now); /* then the rest of the catalogue */
  return n;
}

/* The tiles read again. In a preview their memory is the picture's, and they
 * are forgotten already. */
static void forget_tiles(void) {
  if (s_mode == MODE_BROWSE || s_mode == MODE_SEARCH) memset(s_tiles, 0, sizeof s_tiles);
}

/* The game in focus is not in its letter's new list: the menu goes to the
 * letter that has it now or, when that letter's list is still on its way,
 * once it arrives. */
static void follow(uint32_t id) {
  int li = s_li, pos = find_game(&li, id);
  s_follow = pos < 0 ? id : 0;
  if (pos < 0) return;
  s_focus_of[li] = (uint16_t)pos;
  s_id_of[li] = 0;
  forget_tiles();
  enter_letter(li);
}

/* True when what arrived is the file at `path`, or the bundle it is in. */
static bool brought(const console_arrival_t *a, const char *path) {
  return strcmp(path, a->path) == 0 || console_bundle_covers(a->path, path);
}

/* A file that arrived: the tile or the picture it belongs to, again. */
static void arrived(const console_arrival_t *a, uint32_t now) {
  if (a->letter < 0) console_sound_arrived(a->path);
  if (a->letter < 0 && s_mode == MODE_INFO) console_count_arrived(a->path);
  if (a->letter < 0 && strcmp(a->path, "NEW.IDX") == 0) s_new_arrived = true;
  if (a->letter >= 0) {
    int li = a->letter;
    s_counts[li] = console_index_count(console_rail_letter(li));
    DPRINTF("menu: the list of %c arrived, %d games\n", console_rail_letter(li), s_counts[li]);
    char c = console_rail_letter(li);
    for (int k = 0; k < s_nnew; k++) { /* the '!' row's: looked up again in the new list */
      if (s_new[k].letter == c) s_new[k].pos = CONSOLE_NEW_UNKNOWN;
    }
    s_scan_li = s_scan_k = 0;
    if (li == s_li) {
      forget_tiles(); /* a tile may have changed */
      /* The focus stays on its game, whose place may have changed. */
      uint32_t id = s_focus < s_count ? s_ids[s_focus] : 0;
      leave_row();
      enter_letter(li);
      if (id && (s_focus >= s_count || s_ids[s_focus] != id)) follow(id);
    } else if (s_follow && console_index_find(c, s_follow) >= 0) {
      follow(s_follow);
    } else if (s_li == NEW_ROW) {
      forget_tiles();
    } else if (s_li == READY_ROW) {
      /* its games from that letter may have moved in it */
      for (int i = 0; i < s_nready; i++) {
        if (s_ready[i].letter == c || console_index_find(c, s_ready[i].id) >= 0) {
          forget_tiles();
          load_ready_row();
          if (s_focus >= s_count) s_focus = s_count ? s_count - 1 : 0;
          break;
        }
      }
    }
    forget_ahead(c); /* its games' records read again from the new list */
    plan_ahead();
    restart_background(); /* a list changed: the walk starts over */
    /* The hero's record from the new list (its flags, its files' checksums);
     * the preview keeps the one it opened with. */
    if (s_has_shown && s_mode == MODE_BROWSE && s_focus < s_count &&
        s_ids[s_focus] == s_shown.id && game_letter(s_focus) == c) {
      console_index_record(c, (unsigned)game_pos(s_focus), &s_shown);
    }
    return;
  }
  char path[CONSOLE_WANT_PATH];
  if (s_mode == MODE_PREVIEW || s_mode == MODE_LAUNCH) {
    if (s_shots && !s_shot_loaded) {
      shot_path(path, s_shot_kind[s_shot]);
      if (brought(a, path)) {
        show_shot(s_shot);
        cut_palette();
      }
    }
    game_path(path, "GAME", s_shown.id, "TXT");
    if (brought(a, path)) load_text();
    game_path(path, "DISK", s_shown.set_id, "SET");
    if (brought(a, path)) load_set();
    for (int i = 0; s_set_loaded && i < s_set.disks; i++) {
      disk_path(path, i);
      if (strcmp(path, a->path) == 0) s_disk_here[i] = true;
    }
    return;
  }
  if (s_mode == MODE_INFO) return; /* the tiles' memory is the counter's */
  for (int i = 0; i < TILE_CACHE; i++) {
    tile_slot_t *t = &s_tiles[i];
    if (!t->loaded || !t->missing) continue;
    page_path(path, t->letter, t->pos / (int)CONSOLE_TILES_A_PAGE);
    if (strcmp(path, a->path) != 0) continue;
    DPRINTF("menu: tile %d after %lu ms\n", t->k, (unsigned long)(now - t->want_at));
    t->loaded = false; /* loaded again from the card */
  }
  if (s_has_shown && s_mode == MODE_BROWSE && !s_hero_picture) {
    game_path(path, "GAME", s_shown.id, "PIC");
    if (brought(a, path)) {
      DPRINTF("menu: hero picture %08lX after %lu ms\n", (unsigned long)s_shown.id,
              (unsigned long)(now - s_hero_want_at));
      s_has_shown = false; /* loaded again for the same game */
      change_picture(SWAP_HERO, 0); /* and faded in to its palette */
    }
  }
}

/* The cache kept in step with the host, and the download's next file
 * (console_sync.c): the letter in view and what the screen lacks first.
 * Debug builds then fetch NETTEST.TXT's test downloads. */
/* The title file kept in step with the catalogue, once the catalogue is up
 * to date: its serial read again each time the sync goes quiet. */
static void keep_titles(void) {
  static bool was_busy = true;
  static bool have_serial;
  static uint32_t serial;
  bool busy = console_sync_busy() || s_no_card;
  if (!busy && was_busy) {
    console_catalog_t cat;
    have_serial = console_catalog_read(&cat);
    serial = cat.serial;
  }
  was_busy = busy;
  if (busy) console_search_pause(); /* no index open while they are replaced */
  if (!busy && have_serial) console_search_keep(serial);
}

volatile console_frame_times_t consoleFrameTimes;

/* What the cache should fetch, handed to it before its poll. Its own frame,
 * not inlined: the list is about 640 bytes, and the poll below goes deep into
 * FatFs on core 0's 4 KB stack. */
static void __attribute__((noinline)) hand_wants(uint32_t now) {
  uint32_t t0 = time_us_32();
  console_want_t w[CONSOLE_WANTS_MAX];
  console_sync_focus(s_li < 0 ? 0 : s_li);
  fill_ahead();
  uint32_t t1 = time_us_32();
  keep_titles();
  uint32_t t2 = time_us_32();
  int n = wants(w, now);
  console_sync_wants(w, n);
  uint32_t t3 = time_us_32();
  consoleFrameTimes.aheadUs += t1 - t0;
  consoleFrameTimes.searchUs += t2 - t1;
  consoleFrameTimes.listUs += t3 - t2;
  /* A file fetched ahead (or a tune) gives way to one the screen shows and
   * lacks and that is not on its way in the other download, and is wanted
   * again after it. */
  for (int s = 0; s < 2 && s_nscreen > 0; s++) {
    const char *busy = console_sync_fetching_on(s);
    if (!busy[0]) continue;
    if (s == 0 && console_bundle_is(busy)) continue; /* the other download makes room */
    bool for_screen = false, lacking = false;
    for (int i = 0; i < s_nscreen; i++) {
      if (strcmp(w[i].path, busy) == 0) for_screen = true;
      if (strcmp(w[i].path, console_sync_fetching_on(1 - s)) == 0) continue;
      if (!console_sync_have(&w[i], false) && !console_sync_failed(w[i].path, now)) lacking = true;
    }
    if (!for_screen && lacking) console_sync_drop(busy);
  }
  consoleFrameTimes.wantsUs += time_us_32() - t0;
}

static void fetch_lists(uint32_t now) {
  hand_wants(now);
  console_arrival_t a;
  uint32_t t0 = time_us_32();
  bool arrival = console_sync_poll(now, &a);
  consoleFrameTimes.syncUs += time_us_32() - t0;
  if (arrival) arrived(&a, now);
#if defined(_DEBUG) && (_DEBUG != 0)
  if (s_dev_next < s_dev_count &&
      console_sync_extra(s_dev_fetch[s_dev_next][0], s_dev_fetch[s_dev_next][1])) {
    s_dev_next++;
  }
#endif
}

static void info_frame(uint32_t now) {
  console_info_menu_t m = {.walk_done = s_bg.done, .walk_waiting = s_bg.waiting,
                           .prefetch = s_prefetch};
  for (int i = 0; i < CONSOLE_LETTERS; i++) {
    if (s_counts[i] < 0) continue;
    m.lists++;
    m.games += (uint32_t)s_counts[i];
  }
  console_info_frame(&m, now, s_ground, 5, 2);
}

void console_menu_frame(void) {
  uint32_t now = now_ms();
  fetch_lists(now);
  if (s_intro == INTRO_PLAYING) {
    if (intro_skipped()) {
      intro_end(true);
    } else {
      intro_frame(now);
      return;
    }
  }
  read_controls(now);
  fade_frame();
  if (s_mode == MODE_LAUNCH) {
    uint64_t done = 0, total = 0;
    const char *failed = NULL;
    bool ready = console_launch_prepare_step(LAUNCH_COPY_US, &done, &total, &failed);
    if (ready && !s_launch_ready) {
      DPRINTF("menu: disks ready to start %s\n", s_shown.title);
      console_sound_effect(CONSOLE_SND_READY, 0);
    }
    s_launch_ready = ready;
    draw_launch(done, total, failed);
    publish();
    return;
  }
  if (s_mode == MODE_PREVIEW) {
    if (!s_disks_logged && disks_here(now)) {
      s_disks_logged = true;
      DPRINTF("menu: disks of %s here\n", s_shown.title);
      console_sound_effect(CONSOLE_SND_READY, 0);
    }
    draw_preview(now);
    publish();
    return;
  }
  if (s_mode == MODE_INFO) {
    info_frame(now);
    publish();
    return;
  }
  if (s_mode == MODE_SEARCH) {
    search_frame();
    draw();
    draw_search();
    publish();
    return;
  }
  new_row_frame();
  s_scroll = console_ease(s_scroll, console_row_scroll(s_focus));
  s_slide = console_ease(s_slide, 0);
  /* The hero follows a focus that has stayed, and never while a direction
   * is held: browsing fast loads no pictures. */
  uint32_t want = s_focus < s_count ? s_ids[s_focus] : NO_GAME;
  if (want != NO_GAME && !(s_has_shown && s_shown.id == want) && game_pos(s_focus) < 0) {
    want = NO_GAME; /* the '!' row's, its list not here yet */
  }
  if (s_swap == SWAP_NONE && want != s_hero_for &&
      !console_input_holding(&s_input) && now - s_focus_at >= HERO_DWELL_MS) {
    change_picture(SWAP_HERO, 0);
  }
  draw();
  publish();
}
