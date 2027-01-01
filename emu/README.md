# The firmware in Hatari (EmuMD)

[EmuMD](https://github.com/neilrackett/emumd) builds this firmware's own C code for the computer as
a `.mdfw` and runs it in its fork of Hatari, with a Multi-device on the cartridge port: the ST boots
the firmware's cartridge image, and a folder stands in for the microSD card. It is the fast bench for
the menu's logic, its screens and its input, on every machine Hatari emulates.

It times nothing (the emulated Multi-device is infinitely fast: the DRAW/C2P readout shows about 0)
and has no PIO, DMA or real timing, and SELECT only as a scripted tap during a game, so timing, the bus, the sound as heard and sign-off stay
on the device, with the tools in `tools/dev/`.

## Set-up

macOS: `brew install cmake sdl2 libpng libslirp pkg-config`.

```sh
git submodule update --init emu/emumd
tools/dev/build_hatari_fork.sh                    # EmuMD's Hatari, once
mkdir -p emu/tos emu/sd
ln -s "$HOME/mister_wkspc/TOS/TOS v1.62 (1990)(Atari Corp)(STE)(UK)[a].img" emu/tos/tos162uk.img
ln -s "$HOME/mister_wkspc/TOS/tos104uk.img" emu/tos/tos104uk.img   # the plain ST (TOS 1.62 is STE-only)
ln -s "$HOME/mister_wkspc/TOS/TOS v2.06 (1991)(Atari Corp)(Mega-STE)(US).img" emu/tos/tos206us.img  # the Mega STE
ln -s "$HOME/mister_wkspc/TOS/"*"v3.06"*"(UK)"*.img emu/tos/tos306uk.img   # the TT
ln -s "$HOME/mister_wkspc/TOS/"*"v4.04"*.img emu/tos/tos404.img            # the Falcon
```

`emu/tos/` and `emu/sd/` (the emulated card) are not committed. The fork and its build go to
`tools/dev/builds/emumd-cache/`, not to `~/.cache/emumd`, which other projects share at other EmuMD
versions.

## Build and run

```sh
tools/dev/mdfw.sh build                           # build/md-console.mdfw
tools/dev/mdfw.sh run                             # a window: an STE with TOS 1.62
tools/dev/mdfw.sh run --headless --frames 700 --screenshot menu.png --no-user-config
tools/dev/mdfw.sh run --machine st --tos emu/tos/tos104uk.img   # a plain ST
```

After changing `target/atarist/`, rebuild it first (`target/atarist/build.sh`): the plugin takes the
cartridge image from `rp/src/include/target_firmware.h`.

`mdfw.ini` builds everything in `rp/src` but the hardware layer EmuMD stands in for, plus `emu/`:

- `fb_workers.c`: the framebuffer's Thumb assembly workers as the C they stand for, shared with the
  host tests (`tests/host/`).
- `template_extra.c`: `commemul_latest()` and `commemul_getOverruns()` on EmuMD's ROM3 ring, and
  `select_poll()` (SELECT is pressed by the runner's `select tap` step, during a launch only).

Pointer truncation fails the build: addresses are 64 bits here, so what derives from the cartridge
window or flash is kept in `uintptr_t`. In the firmware, `EMUMD` selects the host's way where the
device's cannot work: the core 1 dispatcher's job travels in a slot, not through the 32-bit FIFO
(`fb_chunked.c`), and the cartridge image is copied with `memcpy`, not the XIP stream
(`memfunc.h`). The device's image is unchanged by these: built before and after, only the build ID
differs. `_DEBUG=0` keeps the debug traces (and their 32-bit address casts) out of the host build.

## Recordings

`tools/dev/hatari_run.py --record` saves the run as `run.avi` (picture and sound, at the ST's 50
frames a second), from the script's first `video` step or from the start. On an STE it is
complete. On a plain ST (TOS 1.04) this Hatari fork's recording drops stretches of frames (about 34
a second kept, in fast-forward or in real time) while the run's screenshots are right: use the
screenshots there.
