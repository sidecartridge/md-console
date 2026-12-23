/**
 * File: emul.c
 * Description: Template microfirmware boot path. Brings up the cartridge
 *              bus emulator, the 32 KB color framebuffer, the ROM3
 *              command-capture ring, the SD card, and the SELECT
 *              button, then enters a tight main loop that drains the
 *              ROM3 ring into the IKBD demux and re-renders the
 *              framebuffer.
 *
 * The previous u8g2-backed terminal subsystem was stripped
 * (term.c, display.c, display_term.h). The cart-side UI is now driven
 * entirely by fb.c writing into the 32 KB low-res framebuffer at
 * $FA8300, which the m68k userfw VBL loop blits to ST screen each
 * frame. Apps extend this template by drawing into
 * `fb_screen.framebuffer` via fb_font / fb_blit.
 */

#include "emul.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "aconfig.h"
#include "audio.h"
#include "commemul.h"
#include "debug.h"
#include "console_content.h"
#include "console_launch.h"
#include "console_menu.h"
#include "console_net.h"
#include "console_sync.h"
#include "console_sound.h"
#include "devhooks.h"
#include "fb.h"
#include "ff.h"
#include "ikbd.h"
#include "memfunc.h"
#include "palette.h"
#include "pico/stdlib.h"
#include "reset.h"
#include "romemul.h"
#include "sdcard.h"
#include "select.h"
#include "st_session.h"
#include "target_firmware.h"

/* No sleep -- tight loop. The dirty-frame handshake means
 * the m68k only blits cart->ST when fb_publish() actually advances
 * the frame counter. The RP can rewrite the framebuffer at whatever
 * rate it wants; the m68k decides per VBL whether the new content is
 * worth copying. Apps that need a fixed cadence can add their own
 * sleep_ms / sleep_until call here. */

/* SELECT in the menu restarts the RP: no file is left open on the card. */
static void select_restart(void) {
  console_menu_close_files();
  console_launch_mark_back();
  reset_device();
}

static void select_factory_reset(void) {
  console_menu_close_files();
  reset_deviceAndEraseFlash();
}

void emul_start() {
  console_launch_t launch;
  if (console_launch_take(&launch)) {
    DPRINTF("launch: game %08lX of %c, disk set %08lX\n",
            (unsigned long)launch.game_id, launch.letter,
            (unsigned long)launch.set_id);
    console_launch_run(&launch); /* the game's floppy, not the menu */
  }
  // RP2040 RAM is undefined at power-on; firmware.py only emits the
  // bytes up to the last non-zero in BOOT.BIN (padded to 64 KB), so
  // without an explicit erase the framebuffer region at $FA8300+ would
  // be whatever was sitting in RAM and the m68k blit would copy that
  // noise to the ST screen. COPY_FIRMWARE_TO_RAM zeroes the whole 64 KB
  // shared region first, so every byte the m68k can see is deterministic,
  // then copies the cartridge image into it.
  COPY_FIRMWARE_TO_RAM((uint16_t *)target_firmware, target_firmware_length);
#if defined(_DEBUG) && (_DEBUG != 0)
  // The ST must see exactly the generated image.
  if (memcmp((const void *)&__rom_in_ram_start__, target_firmware,
             (size_t)target_firmware_length * sizeof(uint16_t)) != 0) {
    DPRINTF("ERROR: cartridge image in RAM does not match target_firmware\n");
  } else {
    DPRINTF("Cartridge image in RAM verified (%u words)\n",
            (unsigned)target_firmware_length);
  }
  // Nothing from a previous run may survive past the end of the image.
  {
    const uint8_t *window = (const uint8_t *)&__rom_in_ram_start__;
    size_t used = (size_t)target_firmware_length * sizeof(uint16_t);
    size_t leftovers = 0;
    for (size_t i = used; i < ROM_SIZE_BYTES * ROM_BANKS; i++) {
      if (window[i] != 0) leftovers++;
    }
    DPRINTF("Cartridge window after the image: %u non-zero bytes\n",
            (unsigned)leftovers);
  }
#endif

  // Reset the IKBD ring (init order before commemul_init is fine since
  // the producer side runs from the main loop, not from an IRQ).
  ikbd_init();

  // Initialise the cartridge ROM4 read engine. ROM4 reads are served
  // entirely by chained DMAs feeding the PIO TX FIFO -- no CPU/IRQ
  // involvement. IKBD ingest is on ROM3 + commemul ring (see main
  // loop below).
  if (init_romemul(false) < 0) {
    panic("init_romemul failed: PIO/DMA claim or program load returned <0");
  }

  // Bring up the ROM3 cart-bus capture (PIO + 4 KB DMA ring) BEFORE
  // fb_init: fb_init's first fb_publish() drains the ROM3 ring while it
  // waits for the m68k's VBL ack, so the ring must already exist. (At
  // boot the m68k may not be emitting acks yet; the first publish just
  // times out after ~33 ms and proceeds.) The main loop drains the
  // ring via fb_pump_rom3() -> IKBD demux + VBL frame-sync.
  if (commemul_init() < 0) {
    panic("commemul_init failed: PIO/DMA claim or program load returned <0");
  }

  // Initialise the 32 KB low-res framebuffer (320x200, 4 bpp). Sets
  // up `fb_screen` for the font/draw primitives, clears the FB to
  // black (0xFF -> palette index 15 on the default TOS palette), and
  // renders the boot pattern. The m68k VBL loop in userfw.s blits
  // this to an off-screen ST page each frame and flips the video base.
  if (fb_init(&fb_mode_320x200) < 0) {
    panic("fb_init failed");
  }

  // Publish the default 16-colour palette to the cart shared-region
  // slot. The m68k VBL handler applies it to the shifter palette
  // registers ($FFFF8240..) every frame. Apps that want a different
  // palette call palette_set() / palette_set_entry() at any time;
  // the next VBL picks it up.
  palette_init();

  // Initialise the cart audio buffer producer (see audio.h). The
  // m68k Timer-B IRQ in userfw.s consumes the buffer at ~5,585 Hz
  // (2 B/sample dual-channel mode). audio_init() leaves the buffer
  // silent until a callback is installed; the playback source is
  // chosen below, after the SD card has had a chance to mount.
  audio_init();

  // SD card -- best-effort. Apps that need persistent storage can
  // ignore the failure path or treat it as fatal. The folder name is
  // taken from per-app config (ACONFIG_PARAM_FOLDER) so apps can be
  // reconfigured from Booster without recompiling.
  // Static, not on core 0's stack: the FATFS object is about 600 bytes and
  // f_mount keeps a pointer to it for as long as the card is used.
  static FATFS fsys;
  SettingsConfigEntry *folder =
      settings_find_entry(aconfig_getContext(), ACONFIG_PARAM_FOLDER);
  const char *folderName = folder ? folder->value : "/console"; /* the default, as a launch */
  bool card = sdcard_initFilesystem(&fsys, folderName) == SDCARD_INIT_OK;
  if (!card) {
    DPRINTF("SD card unavailable. Continuing without SD.\n");
  }

  // Cartridge SELECT button, configured in main() (held at power-on it goes
  // to Booster). While the app runs, as md-microfirmware-template: a short
  // press restarts the RP, a press held 10 s is a factory reset (the global
  // settings are erased and Booster then clears every app's settings).
  // select_poll() in the main loop runs them; it never blocks.
  select_setResetCallback(select_restart);
  select_setLongResetCallback(select_factory_reset);

  // md-console's menu: the input mode (the keyboard and both joystick
  // ports) and its first state. ESC still leaves to GEM (ikbd.c).
  console_content_init(folderName);
  // The network before the sound: bringing the Wi-Fi chip up loads its
  // firmware, which blocks for a moment, before the tune's queue starts.
  console_net_init();
  console_sync_init(card); /* the cache's recency file and margin */
  console_sound_init();
  console_menu_init(card);
  /* The logo's intro at every start but md-console's own restarts, back from
   * a game or after SELECT: at a power-on, and when Booster starts the app
   * (also a watchdog restart, so the watchdog cannot tell them apart).
   * EmuMD's scripts press keys as soon as the ST says hello: there only when
   * asked. */
  if (console_launch_came_back()) {
    DPRINTF("menu: back in the menu, no intro\n");
  }
#ifdef EMUMD
  else if (getenv("MD_CONSOLE_INTRO") != NULL) {
    console_menu_intro();
  }
#else
  else {
    console_menu_intro();
  }
#endif

  // Main loop:
  //   1. Drain the ROM3 commemul ring; ikbd_consume_rom3_sample keeps the
  //      IKBD samples (every byte the m68k ACIA interrupt forwarded, the
  //      ST's byte counts, overruns and input mode reports) in order.
  //   2. Decode them: keys, mouse and joysticks (ikbd_pump).
  //   3. The menu: its controls, its frame, published to the cart
  //      framebuffer, which the m68k VBL loop in userfw.s blits into an ST
  //      screen page once per VBL.
  DPRINTF("Entering main loop\n");
  while (true) {
    if (consoleQuiet) { /* the probe is about to stop or restart the RP */
      if (!consoleQuietAck) {
        console_net_stop(); /* a download stopped, its file closed */
        consoleQuietAck = 1;
        DPRINTF("quiet: the card is left alone for the probe\n");
      }
      fb_pump_rom3();
      continue;
    }
    uint32_t t0 = time_us_32();
    fb_pump_rom3();  /* drains ROM3 ring -> IKBD demux + VBL frame-sync */
    devhooks_poll(); /* debug builds: keys from the host */
    ikbd_pump();
    select_poll();

    /* The ST rebooted: start its session over (see st_session.h). */
    if (st_session_consume_boot()) {
      console_menu_restart();
    }

    uint32_t t1 = time_us_32();
    console_menu_frame();
    uint32_t t2 = time_us_32();
    console_net_poll(); /* lwIP, the Wi-Fi join, a download's next piece */
    uint32_t t3 = time_us_32();
    console_sound_poll();
    audio_render_frame();
    uint32_t t4 = time_us_32();
    /* Where the loop's time goes (consoleFrameTimes, swd.py frames). */
    uint32_t ack_us, waited_us;
    fb_publish_timing(&ack_us, &waited_us);
    console_net_frame_work((t2 - t1) - waited_us + (t4 - t3));
    consoleFrameTimes.menuUs += t2 - t1;
    consoleFrameTimes.netUs += t3 - t2;
    consoleFrameTimes.soundUs += t4 - t3;
    uint32_t pass = t4 - t0;
    consoleFrameTimes.loopUs += pass;
    if (pass > consoleFrameTimes.longestUs) consoleFrameTimes.longestUs = pass;
    static const uint32_t k_slow_us[5] = {20000, 40000, 60000, 100000, 200000};
    for (int i = 0; i < 5 && pass > k_slow_us[i]; i++) consoleFrameTimes.slow[i]++;
    consoleFrameTimes.passes++;
  }
}
