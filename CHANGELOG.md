# Changelog

## v1.1.0 (unreleased)

- New `!` row, before `0`: the 100 newest homebrew games, newest first, each with the day
  it was added.
- An empty card fills with a fraction of the requests: the games' pictures and texts now
  come compressed, many in one file. A card that already has the games stays as it is.
- New information screen, on F3: how much of the catalogue is on the card and how much is
  still to download, what is arriving now (or why nothing is), your network, card, Atari
  and settings.
- The menu works on a TT and a Falcon with a colour or VGA monitor. Before, the TT's picture
  was garbled and the Falcon left for the desktop. Checked on a Falcon with a VGA monitor; the
  TT only in an emulator. Many ST games do not run on these machines.
- The menu stutters less when browsing and while the card fills: finding a file on the card
  takes far fewer reads.
- **SELECT** held while you power on opens Booster before the app does anything else. Let it
  go after two seconds: at 10, Booster does a factory reset.
- Leaving for Booster no longer changes the settings shared by all the apps.
- On TOS 1.00 to 1.04, what another program left in memory can no longer make the app stop or
  take the computer for another model after a reset.
- Search opens the game you picked. While the catalogue was being updated it could open
  the game before it in the list.
- The game on the screen stays there when its letter's list is updated, and each letter
  remembers its game. Before, the menu could move to another game by itself.
- The game last played stays in the `*` row when an update moves it to another letter.
- An update of the catalogue that the card interrupts is tried again. Before, a letter
  could keep its old list.
- A search typed while the titles are being prepared finds its games once they are ready.
  Before, it stayed on "No game found." until another key was pressed.
- Wi-Fi is never given up: when the network goes away, for example because the router
  restarts, the app keeps trying and the downloads go on once it is back. Before, it
  stopped after three tries until the next start.
- A file that fails in the background download is tried again a minute later. Before, it
  waited for the next start.
- The background download fetches every page of small pictures. Before, it skipped a page
  when the first of its eight games had no picture, until you browsed there.

---

## v1.0.1 (2026-12-23)

- The SidecarTridge logo also plays when Booster starts the app, so you see it the first
  time too. Before, it played only when the Atari was powered on. It is still skipped on
  the way back from a game and after SELECT.
- Booster downloads the app from its release page on GitHub.
- The app is in the store's existing categories: Game, Floppy and Catalogs.

### For developers

- The code only HTTPS downloads needed is removed: the app downloads over plain HTTP, and
  an `https://` address is refused, as before.

---

## v1.0.0 (2026-12-23)

The first release of Games Console, which turns the Atari ST into a games console
playing the collection SidecarTridge publishes.

### The menu

- Browse by letter through each game's title screen: a rail of the letters, a row of
  tiles, and the focused game's picture with its year, publisher and crackers' disk. A
  letter or digit key jumps to its row. Tab searches by title, F2 picks a random game,
  and F1 turns the music on or off and remembers it.
- A game's page shows its title, screenshots and crackers' menu, the machines it plays
  on and its disks. Fire on *play* opens the launch screen, which prepares the disks and
  says what to press in the crackers' menu; Fire again starts the game.
- The `*` row holds the game you last played, and the menu starts there after a game.
- On power-on the SidecarTridge logo bounces in with a jingle; any key skips it.
- Hints under the row show a first-time user the controls. Problems are explained in
  plain words: no card, a full card, no Wi-Fi, firmware too old for the catalogue.
- Chip music plays while you browse, from tunes the host publishes or the firmware's
  own. Each menu action has its own sound.

### Games

- The disks play through the Drives Emulator's floppy emulation (md-drives-emulator
  v1.2.2), from your own copy on the card, so saves are kept.
- SELECT puts the next disk of a set in drive A, and the green LED blinks its number.
  The LED also flickers while the floppy is read or written.
- To come back to the menu, reset the ST.

### Downloads and the card

- Uses the Wi-Fi network set up in Booster; the catalogue is downloaded over plain
  HTTP.
- What the screen shows is downloaded first, then the games ahead in the direction you
  browse, then the rest of the catalogue in the background. The background walk
  resumes where it stopped after a power-on or a game.
- Two files download at once. Each file is checked against its CRC-32 before it gets
  its final name, so a file under its final name is always complete.
- The card is a cache kept in step with the host: a changed game's files are replaced,
  and the oldest files are deleted when the card has less than 64 MB free. Your
  own disk copies are never removed or replaced. When nothing can be removed the menu
  says the card is full and stops downloading pictures and disks.
- Measured on the device while filling an empty card: about 2 files a second, with the menu
  at 21–23 frames a second. At rest the menu runs at 50 frames a second.

### Machines

- Tested on an ST (TOS 1.04) and a Mega STE (TOS 2.06, 8 MHz).
- The display is set to 50 Hz on every machine, including those with a 60 Hz US TOS,
  where a frame did not fit in a VBL and the music played 20% too fast.
- On an STE or a Mega STE the blitter copies the screen; elsewhere the 68000 does.

### For developers

- `tools/dev/swd.py` asks md-console to leave the card alone before it flashes, halts
  or restarts the RP, so the card stays in.
- `swd.py frames`, `downloads` and `card` show where each frame's time, each file's
  time and the card's time go.
