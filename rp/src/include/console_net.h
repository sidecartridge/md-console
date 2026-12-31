/**
 * File: console_net.h
 * Description: md-console's network: joins the Wi-Fi network Booster set up
 *              and fetches files from the content host onto the card, one
 *              at a time, polled from the main loop. Nothing here waits: a
 *              join and a download go on across the loop's passes while the
 *              menu draws its frames and the music plays.
 */
#ifndef CONSOLE_NET_H
#define CONSOLE_NET_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
  CONSOLE_NET_OFF,     /* no Wi-Fi set up (no network name, or AP mode) */
  CONSOLE_NET_JOINING, /* joining, or waiting for an address */
  CONSOLE_NET_UP,      /* joined, with an address */
  CONSOLE_NET_FAILED,  /* the join failed: console_net_status() says why */
} console_net_state_t;

typedef enum {
  CONSOLE_FETCH_IDLE,   /* none asked for, or its result already taken */
  CONSOLE_FETCH_BUSY,   /* on its way */
  CONSOLE_FETCH_DONE,   /* on the card under its destination */
  CONSOLE_FETCH_FAILED, /* not on the card; the destination is untouched */
  CONSOLE_FETCH_READY,  /* whole and checked in its temporary file: the next
                           fetch may start, then console_net_complete() */
} console_fetch_t;

/* Reads the global settings' Wi-Fi and the app's host, brings the Wi-Fi chip
 * up and starts the join. Call once, after the card is mounted. */
void console_net_init(void);

/* One pass of the network: lwIP's work, the join's progress, a download's
 * next piece (at most one card write). Call on every pass of the main loop. */
void console_net_poll(void);

/* The main loop's own work in the last pass, its waits left out (the menu
 * without the publish's wait for the ST, the sound): a download's card
 * writes in the next pass give it room before the frame after (see
 * console_net.c). */
void console_net_frame_work(uint32_t us);

console_net_state_t console_net_state(void);

/* A line for the screen while the network is not up ("Joining Wi-Fi", "Wi-Fi:
 * wrong password", ...), or NULL when it is up. */
const char *console_net_status(void);

/* The Wi-Fi network's name, this device's address in it (while up) and the
 * HOST setting ("" when empty): for the information screen. */
const char *console_net_ssid(void);
void console_net_address(char *out, unsigned size);
const char *console_net_host(void);

/* Starts fetching `path` (relative to the host, "console/INDEX/Q.IDX") to
 * `dest` on the card (a full path; missing folders are made). It must arrive
 * with `size` bytes and CRC-32 `crc`, as the published layout lists them, or
 * it fails and the card keeps nothing (size 0: not checked). False if the
 * network is not up, no host is set, or a fetch is already on its way. */
#include <stdint.h>
bool console_net_fetch(const char *path, const char *dest, uint32_t size,
                       uint32_t crc);

/* What the fetch on its way has written to the card so far (0 when none):
 * a progress bar's part of it. */
uint32_t console_net_bytes(void);

/* Stops the fetch on its way; it then reports FAILED, the card keeping
 * nothing of it. */
void console_net_cancel(void);

/* The download in flight stopped at once, its file closed on the card:
 * before the RP restarts. */
void console_net_stop(void);

/* The fetch's state; DONE and FAILED are reported once, then IDLE. READY
 * stays until console_net_complete(), and a new fetch may start meanwhile:
 * its request goes out while the finished file waits for its rename. */
console_fetch_t console_net_fetch_result(void);

/* The probe's request for a quiet card (tools/dev/swd.py): before it stops
 * or restarts the RP (a flash, a halt), it writes 1 to consoleQuiet; the
 * main loop stops the downloads, their files closed, leaves the card alone
 * and answers with consoleQuietAck = 1. Writing 0 to both resumes. */
extern volatile uint32_t consoleQuiet, consoleQuietAck;

/* The READY file under its destination (its folders made if missing): DONE,
 * or FAILED with the destination untouched. IDLE when none is ready. */
console_fetch_t console_net_complete(void);

/* Two files may be on their way at once (download.h's DOWNLOAD_SLOTS): the
 * functions above act on slot 0, these on the slot given. */
bool console_net_fetch_on(int slot, const char *path, const char *dest, uint32_t size,
                          uint32_t crc);
console_fetch_t console_net_fetch_result_on(int slot);
console_fetch_t console_net_complete_on(int slot);
void console_net_cancel_on(int slot);
uint32_t console_net_bytes_on(int slot);

/* Where a file's time goes, summed over the files fetched whole, in µs, read
 * over SWD (tools/dev/swd.py downloads, which knows this order) in release
 * builds too. The gap is from one file's end to the next one's start, only
 * gaps under a second (the slot left idle is not the client's time); a card
 * check is console_sync's f_stat of a file it may lack. */
typedef struct {
  uint32_t files;
  uint32_t startUs;   /* the fetch's call: folders, the file opened, request sent */
  uint32_t headersUs; /* request sent to the 2xx headers */
  uint32_t bodyUs;    /* headers to the last byte */
  uint32_t seenUs;    /* the last byte to the main loop noticing it */
  uint32_t closeUs;   /* the file closed and checked */
  uint32_t renameUs;  /* the file put in its place */
  uint32_t gapUs;
  uint32_t gaps;
  uint32_t checkUs;
  uint32_t checks;
  uint32_t bytes;
} console_net_times_t;
extern volatile console_net_times_t consoleNetTimes;

/* The files that failed since boot, by cause, and the last one: read over SWD
 * (tools/dev/swd.py downloads). */
typedef struct {
  uint32_t timeouts;  /* nothing received for lwIP's 15 s */
  uint32_t transfers; /* DNS, the connection, a body cut short, a write */
  uint32_t statuses;  /* an HTTP status that is not 2xx */
  uint32_t checks;    /* not the size or the CRC-32 its list gives */
  uint32_t others;
  uint32_t retries;   /* requests sent again within a file's three tries */
  uint32_t lastError, lastStatus, lastResult, lastBytes; /* download_err_t, HTTP, httpc_result_t */
  char lastPath[24];  /* "GAME/99/99DF74D3.PIC" */
} console_net_failures_t;
extern volatile console_net_failures_t consoleNetFailures;

#endif /* CONSOLE_NET_H */
