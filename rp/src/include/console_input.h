/**
 * File: console_input.h
 * Description: The menu's controls: four directions and fire, from the
 *              keyboard's arrows and space and from either joystick port,
 *              with a held direction repeating faster the longer it is
 *              held. Plain C, no SDK: the host tests drive it with times
 *              of their own (tests/host/test_console_input.c).
 */
#ifndef CONSOLE_INPUT_H
#define CONSOLE_INPUT_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
  CONSOLE_UP = 0,
  CONSOLE_DOWN = 1,
  CONSOLE_LEFT = 2,
  CONSOLE_RIGHT = 3,
  CONSOLE_FIRE = 4,
} console_button_t;

#define CONSOLE_DIRECTIONS 4u

/* The scancodes the menu listens to (the ST's arrows and space). */
#define CONSOLE_SCAN_UP 0x48u
#define CONSOLE_SCAN_DOWN 0x50u
#define CONSOLE_SCAN_LEFT 0x4Bu
#define CONSOLE_SCAN_RIGHT 0x4Du
#define CONSOLE_SCAN_FIRE 0x39u
#define CONSOLE_SCAN_MUSIC 0x3Bu  /* F1: the music off and on */
#define CONSOLE_SCAN_RANDOM 0x3Cu /* F2: a random game of the catalogue */
#define CONSOLE_SCAN_INFO 0x3Du   /* F3: the information screen */
#define CONSOLE_SCAN_ESC 0x01u    /* Esc: back to Booster (in the search: close) */
#define CONSOLE_SCAN_TAB 0x0Fu    /* Tab: the quick search */
#define CONSOLE_SCAN_RETURN 0x1Cu /* Return: the search's match */
#define CONSOLE_SCAN_BACKSPACE 0x0Eu
#define CONSOLE_SCAN_LSHIFT 0x2Au  /* with Control and S: the intro again */
#define CONSOLE_SCAN_RSHIFT 0x36u
#define CONSOLE_SCAN_SETTINGS 0x44u /* F10, with Shift: the hidden settings */
#define CONSOLE_SCAN_CONTROL 0x1Du
#define CONSOLE_SCAN_S 0x1Fu       /* the key, whatever the country's letter */

/* TOS countries whose keyboards put letters elsewhere (os_conf >> 1). */
#define CONSOLE_COUNTRY_GERMANY 1u
#define CONSOLE_COUNTRY_FRANCE 2u
#define CONSOLE_COUNTRY_SWISS_FRENCH 7u
#define CONSOLE_COUNTRY_SWISS_GERMAN 8u

/* The row a key jumps to: 'A'..'Z' by the letter printed on it on the
 * keyboard of TOS's country (QWERTZ for Germany and Switzerland, AZERTY for
 * France, QWERTY otherwise), '0' for a digit, 0 for any other key. */
char console_key_row(uint8_t scancode, uint8_t country);

/* The character a key types in the search box: 'A'..'Z' as console_key_row()
 * reads the letters, '0'..'9' for the digits, ' ' for space; 0 otherwise. */
char console_key_char(uint8_t scancode, uint8_t country);

/* Repeat timing, in milliseconds. A held direction repeats after
 * CONSOLE_REPEAT_DELAY_MS; up and down every CONSOLE_REPEAT_UPDOWN_MS; left
 * and right every 120 ms in the first second, every 60 ms in the second,
 * then every CONSOLE_REPEAT_FASTEST_MS (one game a frame at 50 Hz). */
#define CONSOLE_REPEAT_DELAY_MS 300u
#define CONSOLE_REPEAT_UPDOWN_MS 150u
#define CONSOLE_REPEAT_FASTEST_MS 20u

/* One action for the menu: a button, and whether it comes from a repeat
 * running at 60 ms or faster (the menu's sound plays softer then). */
typedef struct {
  console_button_t button;
  bool fast;
} console_action_t;

typedef struct {
  uint8_t keys;      /* directions held on the keyboard, bit per button */
  uint8_t stick;     /* directions held on the joysticks */
  uint8_t pending[CONSOLE_DIRECTIONS + 1]; /* presses not yet given, per
                        button (fire last): every press acts once, even if
                        released before the poll, even several in one */
  bool fire_key;     /* space held */
  bool fire_stick;   /* a stick's fire held */
  int8_t held;       /* the direction that repeats (the last pressed), -1 */
  uint32_t held_since;
  uint32_t next_at;  /* when it repeats next */
} console_input_t;

void console_input_init(console_input_t *in);

/* A key event (scancode without bit 7, press or release) at now_ms. */
void console_input_key(console_input_t *in, uint8_t scancode, bool press,
                       uint32_t now_ms);

/* The joystick's switches closed now (IKBD_JOY_* bits) at now_ms. */
void console_input_sticks(console_input_t *in, uint8_t state,
                          uint32_t now_ms);

/* Whether a direction is held now (keys or sticks): while it is, the menu
 * loads no pictures. */
bool console_input_holding(const console_input_t *in);

/* The actions due at now_ms, at most `max`: a new press at once, then the
 * held direction's repeats. Returns how many were written. */
unsigned console_input_poll(console_input_t *in, uint32_t now_ms,
                            console_action_t *out, unsigned max);

#endif /* CONSOLE_INPUT_H */
