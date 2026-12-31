/**
 * File: console_info.c
 * Description: The information screen (console_info.h).
 */
#include "console_info.h"

#include <stdio.h>
#include <string.h>

#include "aconfig.h"
#include "console_content.h"
#include "console_count.h"
#include "console_draw.h"
#include "console_layout.h"
#include "console_net.h"
#include "console_sound.h"
#include "console_sync.h"
#include "constants.h"
#include "debug.h"
#include "console_bundle.h"
#include "fb_blit.h"
#include "fb_chunked.h"
#include "pico/time.h"
#include "st_session.h"

#define W FB_CHUNKED_W
#define LEFT 8
#define VALUE_X 86
#define COL2_X 164
#define VALUE2_X 250
#define COUNT_BUDGET_US 10000u /* of a frame, for the counting */
#define NOW_HOLD_MS 1500u      /* the last file named, between two */

static uint8_t s_quiet;
static bool s_recount;       /* the lists were changing: counted again after */
static uint32_t s_logged;    /* the games on the card, as last logged */
#define NOT_LOGGED 0xFFFFFFFFu
static uint32_t s_serial, s_date;
static bool s_catalogue;
static char s_now[48];       /* the file on its way, in words */
static char s_now_path[CONSOLE_WANT_PATH];
static uint32_t s_now_at;

static void __attribute__((noinline)) read_catalogue(void) {
  console_catalog_t cat;
  s_catalogue = console_catalog_read(&cat);
  if (!s_catalogue) return;
  s_serial = cat.serial;
  s_date = cat.date;
}

void console_info_open(void *mem, uint32_t size) {
  console_count_open(mem, size);
  s_recount = false;
  s_logged = NOT_LOGGED;
  s_now[0] = s_now_path[0] = '\0';
  s_now_at = 0;
  read_catalogue();
}

void console_info_close(void) { console_count_close(); }

/* ---- Drawing ---- */

static void label(const char *s, int x, int y) { console_draw_small(s, x, y, s_quiet); }

/* `s` cut to the room from x to `end`. */
static void value(const char *s, int x, int y, int end) {
  char line[56];
  size_t max = (size_t)((end - x) / CONSOLE_SMALL_W);
  if (max >= sizeof line) max = sizeof line - 1;
  snprintf(line, max + 1, "%s", s);
  if (strlen(s) > max && max > 0) line[max - 1] = '.';
  console_draw_small(line, x, y, 15);
}

static void right(const char *s, int y, uint8_t colour) {
  console_draw_small(s, W - LEFT - (int)strlen(s) * CONSOLE_SMALL_W, y, colour);
}

/* `s` in at most `max` characters, a longer one ending in a dot. */
static const char *clip(const char *s, unsigned max, char out[32]) {
  snprintf(out, max + 1, "%s", s);
  if (strlen(s) > max) out[max - 1] = '.';
  return out;
}

/* "1,240" */
static const char *number(uint32_t n, char out[16]) {
  if (n >= 1000000u) {
    snprintf(out, 16, "%lu,%03lu,%03lu", (unsigned long)(n / 1000000u),
             (unsigned long)(n / 1000u % 1000u), (unsigned long)(n % 1000u));
  } else if (n >= 1000u) {
    snprintf(out, 16, "%lu,%03lu", (unsigned long)(n / 1000u), (unsigned long)(n % 1000u));
  } else {
    snprintf(out, 16, "%lu", (unsigned long)n);
  }
  return out;
}

static void of_mb(uint32_t here, uint32_t all, int y, uint8_t colour) {
  char text[32];
  snprintf(text, sizeof text, "%lu of %lu MB", (unsigned long)(here >> 20),
           (unsigned long)(all >> 20));
  right(text, y, colour);
}

static const char *setting(const char *name) {
  SettingsConfigEntry *e = settings_find_entry(aconfig_getContext(), name);
  return e ? e->value : "";
}

/* ---- What is arriving ---- */

/* A wanted file's path in words: "Midnight Resistance, title screen". */
static void __attribute__((noinline)) name_file(const char *path) {
  snprintf(s_now_path, sizeof s_now_path, "%s", path);
  unsigned long id = 0;
  char letter;
  int pos;
  if (console_bundle_is(path)) {
    snprintf(s_now, sizeof s_now, "a bundle of %s", path[0] == 'G'   ? "games' screens and texts"
                                                    : path[0] == 'M' ? "crackers' menu screens"
                                                                     : "games' lists of disks");
  } else if (strncmp(path, "GAME/", 5) == 0 && sscanf(path + 8, "%8lx", &id) == 1) {
    const char *what = strstr(path, ".PIC") ? "title screen"
                       : strstr(path, ".PLY") ? "play screen"
                                              : "text";
    console_game_t rec;
    if (console_count_find((uint32_t)id, &letter, &pos) &&
        console_index_record(letter, (unsigned)pos, &rec) && rec.id == (uint32_t)id) {
      char title[32];
      snprintf(s_now, sizeof s_now, "%s, %s", clip(rec.title, 23, title), what);
    } else {
      snprintf(s_now, sizeof s_now, "a game's %s", what);
    }
  } else if (strncmp(path, "TILE/", 5) == 0) {
    snprintf(s_now, sizeof s_now, "small pictures of the letter %c", path[5]);
  } else if (strncmp(path, "MENU/", 5) == 0) {
    snprintf(s_now, sizeof s_now, "a crackers' menu screen");
  } else if (strstr(path, ".SET")) {
    snprintf(s_now, sizeof s_now, "a game's list of disks");
  } else if (strncmp(path, "MUSIC/", 6) == 0) {
    snprintf(s_now, sizeof s_now, "a tune");
  } else {
    snprintf(s_now, sizeof s_now, "a disk");
  }
}

/* What is arriving, or why nothing is. */
static const char *now_text(const console_info_menu_t *menu, uint32_t now) {
  console_want_t tune;
  const char *why = console_sync_status(); /* no card, a full one, old firmware */
  if (why) return why;
  why = console_net_status();
  if (why) return why;
  if (!console_net_host()[0]) return "no server set: nothing to download";
  if (console_sync_lists_changing()) return "the game lists";
  const char *path = console_sync_fetching();
  if (!path[0]) path = console_sync_fetching_on(1);
  if (path[0]) {
    if (strcmp(path, s_now_path) != 0) name_file(path);
    s_now_at = now;
    return s_now;
  }
  if (s_now[0] && now - s_now_at < NOW_HOLD_MS) return s_now;
  if (console_sync_busy()) return "asking the server for its catalogue";
  if (!console_sync_current()) return "waiting to ask the server again";
  if (!menu->walk_done) {
    if (!console_sync_room_to_fill()) return "paused: the card is short of space";
    return menu->walk_waiting ? "some files failed: trying again soon"
                              : "looking for what is missing";
  }
  const console_count_t *t = console_count_tunes();
  if (console_count_tunes_ready() && t->tunes_here < t->tunes) {
    if (!console_sound_music_on()) return "the tunes wait for the music (F1)";
    return console_sound_wanted(&tune) && console_sync_failed(tune.path, now)
               ? "a tune failed: trying it again"
               : "waiting for the next tune";
  }
  const console_count_t *c = console_count(); /* files deleted since the walk */
  if (c && c->bytes_here < c->bytes) return "the rest comes as you browse";
  return "nothing: it is all here";
}

/* ---- The two halves ---- */

static void draw_downloads(const console_info_menu_t *menu, uint32_t now, uint8_t bar) {
  char text[64], a[16], b[16];
  console_draw_text("Downloads", LEFT, 24, 1, 15, -1);
  if (s_catalogue) {
    console_date_text(s_date, a);
    snprintf(text, sizeof text, "catalogue %lu, %s", (unsigned long)s_serial, a);
    right(text, 25, s_quiet);
  }

  int to_come = console_sync_lists_left(), lists = menu->lists;
  if (to_come >= 0) lists = CONSOLE_LETTERS_MAX - to_come;
  label("Game lists", LEFT, 38);
  snprintf(text, sizeof text, "%d of %d", lists, CONSOLE_LETTERS_MAX);
  value(text, VALUE_X, 38, W - LEFT);
  int missing = CONSOLE_LETTERS_MAX - menu->lists;
  bool changing = console_sync_lists_changing();
  right(changing                  ? "updating"
        : console_sync_busy()     ? "checking"
        : to_come == 0            ? "done"
        : console_sync_outdated() ? "firmware too old"
                                  : "not checked",
        38, s_quiet);

  const console_count_t *c = console_count(), *t = console_count_tunes();
  bool tunes = console_count_tunes_ready();
  label("Games", LEFT, 48);
  if (changing || menu->lists == 0) {
    snprintf(text, sizeof text, "counted after the lists");
  } else if (console_count_too_big()) {
    snprintf(text, sizeof text, "%s in the catalogue", number(menu->games, a));
  } else if (!c) {
    snprintf(text, sizeof text, "%s, counting: %d%%", number(menu->games, a),
             console_count_percent());
  } else {
    snprintf(text, sizeof text, "%s of %s%s", number(c->games_here, a), number(c->games, b),
             missing ? " so far" : "");
    of_mb(c->bytes_here, c->bytes, 48, 15);
  }
  if (c && !changing && !missing) { /* with a list missing the total is not known */
    int w = W - 2 * LEFT;
    fb_fill_rect(LEFT, 59, w, 5, bar);
    int full = c->bytes ? (int)((uint64_t)c->bytes_here * (unsigned)w / c->bytes) : w;
    if (full > 0) fb_fill_rect(LEFT, 59, full, 5, 15);
  }
  value(text, VALUE_X, 48, W - LEFT);

  label("Tunes", LEFT, 68);
  bool no_tunes = tunes && t->tunes == 0;
  if (no_tunes) {
    value(console_sync_current() ? "none" : "counted after the lists", VALUE_X, 68, W - LEFT);
  } else if (tunes) {
    snprintf(text, sizeof text, "%lu of %lu", (unsigned long)t->tunes_here,
             (unsigned long)t->tunes);
    value(text, VALUE_X, 68, W - LEFT);
    of_mb(t->tune_bytes_here, t->tune_bytes, 68, s_quiet);
  }

  label("Now", LEFT, 78);
  value(now_text(menu, now), VALUE_X, 78, W - LEFT);

  label("Left", LEFT, 88);
  if (c && tunes && !changing) {
    uint32_t bytes = c->bytes - c->bytes_here + (t->tune_bytes - t->tune_bytes_here);
    uint32_t games = c->games - c->games_here, n_tunes = t->tunes - t->tunes_here;
    if (missing) {
      snprintf(text, sizeof text, "%d game list%s, and what they add", missing,
               missing == 1 ? "" : "s");
    } else if (no_tunes && !console_sync_current()) {
      snprintf(text, sizeof text, "%lu MB, and the tunes",
               (unsigned long)((bytes + (1u << 20) - 1) >> 20));
    } else if (!bytes && !games) {
      snprintf(text, sizeof text, "nothing");
    } else {
      int n = snprintf(text, sizeof text, "%lu MB",
                       (unsigned long)((bytes + (1u << 20) - 1) >> 20));
      if (games) {
        n += snprintf(text + n, sizeof text - (size_t)n, ": %s game%s", number(games, a),
                      games == 1 ? "" : "s");
      }
      if (n_tunes) {
        snprintf(text + n, sizeof text - (size_t)n, "%s %lu tune%s", games ? "," : ":",
                 (unsigned long)n_tunes, n_tunes == 1 ? "" : "s");
      }
    }
    value(text, VALUE_X, 88, W - LEFT);
    if (s_logged != c->games_here) {
      s_logged = c->games_here;
      DPRINTF("info: %lu of %lu games, %lu of %lu bytes, %lu of %lu tunes, left %s\n",
              (unsigned long)c->games_here, (unsigned long)c->games,
              (unsigned long)c->bytes_here, (unsigned long)c->bytes,
              (unsigned long)t->tunes_here, (unsigned long)t->tunes, text);
    }
  }
}

static const char *machine_name(void) {
  switch (st_session_machine()) {
    case ST_MACHINE_STE: return "STE";
    case ST_MACHINE_MEGASTE: return "Mega STE";
    case ST_MACHINE_TT: return "TT";
    case ST_MACHINE_FALCON: return "Falcon";
    default: return "ST";
  }
}

static const char *country_name(void) {
  static const char *const k_names[] = {"US",      "German",  "French",       "UK",
                                        "Spanish", "Italian", "Swedish",      "Swiss",
                                        "Swiss"};
  uint8_t c = st_session_country();
  return c < sizeof k_names / sizeof *k_names ? k_names[c] : "other";
}

static void draw_status(const console_info_menu_t *menu) {
  char text[64], a[32], ip[24];
  console_draw_text("Status", LEFT, 102, 1, 15, -1);

  label("Wi-Fi", LEFT, 116);
  const char *net = console_net_status();
  if (net) {
    snprintf(text, sizeof text, "%s", strncmp(net, "Wi-Fi: ", 7) == 0 ? net + 7 : net);
  } else {
    console_net_address(ip, sizeof ip);
    snprintf(text, sizeof text, "%s, %s", clip(console_net_ssid(), 20, a), ip);
  }
  value(text, VALUE_X, 116, W - LEFT);

  label("Server", LEFT, 126);
  const char *host = console_net_host();
  if (strncmp(host, "http://", 7) == 0) host += 7;
  value(host[0] ? host : "none", VALUE_X, 126, W - LEFT);

  label("SD card", LEFT, 136);
  uint32_t mb;
  if (console_sync_free_mb(&mb)) {
    snprintf(text, sizeof text, "%s MB free", number(mb, a));
    value(text, VALUE_X, 136, W - LEFT);
  }

  label("Atari", LEFT, 146);
  uint16_t tos = st_session_tos_version();
  snprintf(text, sizeof text, "%s, TOS %x.%02x, %s keyboard", machine_name(), tos >> 8, tos & 0xFF,
           country_name());
  value(text, VALUE_X, 146, W - LEFT);

  label("Music", LEFT, 158);
  value(console_sound_music_on() ? "on (F1)" : "off (F1)", VALUE_X, 158, COL2_X);
  label("Fetched ahead", COL2_X, 158);
  snprintf(text, sizeof text, menu->prefetch == 1 ? "%d game" : "%d games", menu->prefetch);
  value(text, VALUE2_X, 158, W - LEFT);
  label("Kept free", LEFT, 168);
  snprintf(text, sizeof text, "%s MB", setting(ACONFIG_PARAM_CACHE_FREE));
  value(text, VALUE_X, 168, COL2_X);
  label("Folder", COL2_X, 168);
  value(setting(ACONFIG_PARAM_FOLDER), VALUE2_X, 168, W - LEFT);
}

void console_info_frame(const console_info_menu_t *menu, uint32_t now, uint8_t ground,
                        uint8_t quiet, uint8_t bar) {
  s_quiet = quiet;
  if (console_sync_lists_changing()) {
    s_recount = true; /* the lists are being replaced */
  } else {
    if (s_recount) {
      s_recount = false;
      s_logged = NOT_LOGGED;
      read_catalogue();
      console_count_again();
    }
    uint32_t t0 = time_us_32();
    do console_count_step(now);
    while (!console_count() && !console_count_too_big() && time_us_32() - t0 < COUNT_BUDGET_US);
  }
  fb_chunked_clear(ground);
  console_draw_text("Information", LEFT, 6, 1, 15, -1);
  right(RELEASE_VERSION, 7, quiet);
  draw_downloads(menu, now, bar);
  draw_status(menu);
  label("Disks download when you open a game. Esc: back.", LEFT, 188);
}
