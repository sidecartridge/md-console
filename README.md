<div align="center">

<img src="icon.png" alt="SidecarTridge Multi-device Games Console" width="180" />

# Games Console

[![Build](https://github.com/sidecartridge/md-console/actions/workflows/build.yml/badge.svg)](https://github.com/sidecartridge/md-console/actions/workflows/build.yml)
[![Release](https://github.com/sidecartridge/md-console/actions/workflows/release.yml/badge.svg)](https://github.com/sidecartridge/md-console/actions/workflows/release.yml)
[![License: GPL v3](https://img.shields.io/badge/license-GPLv3-blue.svg)](LICENSE)

</div>

A [SidecarTridge Multi-device](https://sidecartridge.com) microfirmware that turns the
Atari ST, STe, Mega ST and Mega STe into a **games console**. Flip through more than
two thousand classics by their title screens with chip music playing, pick one and
press fire. The Multi-device fetches the game's disks over Wi-Fi and boots it straight
away. No floppies to swap, no files to hunt for, and your saves stay on the microSD
card.

We have tested thousands of games with the Multi-device and patched every game that
failed. We tested them on TOS 1.04 for the Atari ST and Mega ST, and TOS 1.62 for the
Atari STe. We recommend at least **1 MB of memory** in the computer.

The games are those cracked and packed by legendary crackers and demoscene crews:
Adrenalin, Automation, Cynix, D-Bug, FOF, Medway Boys, Pompey Pirates, Superior and
others. We truly think their intros and cracktros are sometimes worth more than some of the
games on the disks.

> Learn how to install and use it:
> <https://docs.sidecartridge.com/sidecartridge-multidevice/microfirmwares/games-console/>

> 🛒 **Get the hardware:** [SidecarTridge Multi-device](https://sidecartridge.com/products/sidecartridge-multidevice-atari-st/)

## Installation

To install the Games Console app on your SidecarTridge Multi-device:

1. Launch the **Booster App** on your SidecarTridge Multi-device.
2. Open the Booster web interface.
3. Set up your **Wi-Fi** network in Booster: the Games Console downloads its catalogue
   and games through it.
4. In the **Apps** tab, select **"Games Console"** from the list of available apps.
5. Click **"Download"** to install the app to your SidecarTridge's microSD card.
6. Once installed, select the app and click **"Launch"** to activate it.

After launching, the app will automatically run every time your Atari computer is powered on.

## Usage

When the app starts, the SidecarTridge logo bounces onto the screen; press
any key to skip it. Then the menu starts and the catalogue downloads in the
background, starting with the letter you are looking at. Every few seconds, the line
under the games shows a hint about the controls.

### Browsing

| Control | Description |
|---------|-------------|
| **Up / Down** | Change the letter. `0` holds the numbers and symbols, `!` the newest homebrew, and `*` the game you played last. |
| **Left / Right** | Move through the letter's games. |
| **A letter or a digit** | Jump to that letter. |
| **Fire / Space** | Open the game's page. |
| **[TAB]** | Search by title: type part of it, pick a match with Up / Down and Fire. |
| **[F2]** | A random game from the whole catalogue. |
| **[F3]** | Information: what is on the card, what is still to download, and the settings. **[Esc]** goes back. |
| **[F1]** | Music on or off. The choice is kept for the next power-on. |
| **[ESC]** | Leave for Booster, after asking for confirmation. |

The keyboard's arrow keys and space work, and so does a joystick in port 1.

### Playing a game

The game's page shows its title screen and screenshots (Left / Right), the year, the
publisher, the machines it plays on and the crackers' disk it comes from. Up goes back
to the menu.

1. The game's disks start downloading when its page opens, if they are not on the card
   yet. The bar at the bottom fills as they arrive, then says **Fire: play**.
2. **Fire** opens the launch screen and prepares the disks. It tells you what to press in
   the crackers' menu. **Take any disk out of the Atari's floppy drive.**
3. **Fire: start** boots the game from its disks.

Games play from your own copy of their disks on the microSD card, so saves are kept. Games
on the same crackers' disks share one copy.

During a game:

- A short press on **`SELECT`** puts the next disk of the set in drive **A:**. The green
  LED blinks that disk's number.
- The green LED flickers while the floppy is read or written.
- **Reset** the Atari to come back to the menu. The game you played waits in the `*` row.

### The microSD card

Everything lives in the app's folder, `/console` by default. The folder is created on
first use.

- The catalogue, its pictures and its music are a cache that keeps itself up to date with
  the host. When the card has less than 64 MB free, the oldest files are deleted.
- `PLAY/` holds your own copy of the disks of each game you have started, saves included.
  The app never deletes or replaces them.

### SELECT in the menu

SELECT is for changing disks during a game. In the menu a short press restarts the
Multi-device, and the Atari then needs a reset. **Do not hold it for 10 seconds in the
menu**: that is a factory reset, which erases the Multi-device's settings.

### The screen

The screen runs at 50 Hz on every machine, including one with a 60 Hz TOS, and returns
to TOS's rate on exit.

### Exiting to Booster

Press **[ESC]** in the menu and confirm. To start Booster at power-on instead, hold
**`SELECT`** while you power on the Multi-device, and let it go after two seconds. **Do not
hold it for 10 seconds**: Booster takes that as a factory reset.

## Building

Build with the repo-root `build.sh` (see `CLAUDE.md` for the full toolchain
requirements):

```bash
# ./build.sh <board_type> <build_type> <app_uuid>
./build.sh pico_w release <app-uuid>
```

The build produces `dist/<uuid>-<version>.uf2` (the firmware you flash) and
`dist/<uuid>.json` (the app descriptor from `desc/app.json`).

This project is based on the [SidecarTridge Multi-device Framebuffer Template](https://github.com/sidecartridge/md-framebuffer-template).
To set up your development environment, please follow the instructions provided in the [official documentation](https://docs.sidecartridge.com/sidecartridge-multidevice/programming/).

## Testing

- `make -C tests/host test` runs the host tests: the menu's controls and layout, the sound,
  the cache's decisions, the content reader, the parsers and the constants both sides share.
  CI runs them on every pull request.
- `tools/make_sample.py` builds a sample of the content and `tools/dev/content_server.py`
  serves it, with latency and failures on demand.
- Without hardware, the firmware runs in EmuMD's Hatari, headless and scripted
  (`emu/README.md`, `tools/dev/scripts/`).
- With a Debug Probe, `tools/dev/` flashes, reads and drives the device (`tools/dev/README.md`).

## Project docs

- `CLAUDE.md`: build, architecture, and contributor playbook.
- `docs/content-layout.md`: the content the host publishes, and the card's layout.

## Credits

Built on:

- [Raspberry Pi Pico SDK](https://github.com/raspberrypi/pico-sdk) and
  [Pico Extras](https://github.com/raspberrypi/pico-extras), by Raspberry Pi, with
  [lwIP](https://savannah.nongnu.org/projects/lwip/) for the network.
- [no-OS-FatFS-SD-SDIO-SPI-RPi-Pico](https://github.com/carlk3/no-OS-FatFS-SD-SDIO-SPI-RPi-Pico)
  by Carl John Kugler III (carlk3), with ChaN's [FatFs](http://elm-chan.org/fsw/ff/): the microSD card and
  its file system.
- [md-drives-emulator](https://github.com/sidecartridge/md-drives-emulator) v1.2.2: the floppy
  emulation the games play from.
- [EmuMD](https://github.com/neilrackett/emumd) and its [Hatari fork](https://github.com/neilrackett/hatari)
  by Neil Rackett, on [Hatari](https://github.com/hatari/hatari): the firmware runs and is tested
  without hardware.

## License

Licensed under the GNU General Public License v3.0. See [LICENSE](LICENSE).

## Contributing

Made with ❤️ by [SidecarTridge](https://sidecartridge.com)
