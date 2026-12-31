# md-console's published content layout

**Version 5.** This is the contract between the export, which lives in
colections-adaptation-multidevice and publishes the content, and md-console's RP, which reads it.
Both follow this file; a change to it is a change to both. md-browser is to read the published content
too, so a change here may affect it as well.

## Principles

- **Computed when published, not on the RP.** Everything the RP would otherwise derive (a
  picture's palette and its two menu colours, a tile's dithered ghost, a description's line breaks,
  sort order, sizes and checksums) is in the files. The RP reads fixed offsets and parses nothing.
- **The card mirrors the host** (but for the bundles, below). A file at `<base>/console/<path>` is cached on the card at
  `<folder>/<path>` (`<folder>` is the app's `FOLDER` setting, `/console` by default). Every name is
  8.3, upper case.
- **Plain HTTP, final URLs.** `<base>` is `http://ataristdb.sidecartridge.com/v2`. Every file answers `200`
  over HTTP at its own path: no redirect, no HTTPS, no chunked transfer (md-console refuses chunked
  bodies). The `Content-Length` header is always sent.
- **Little-endian numbers.** Text is ASCII 32..126 (what the menu's fonts draw), NUL-padded to its
  field, never NUL-terminated past the field.
- **Every file starts with a 4-byte magic and a u16 version.** The RP refuses a magic or a version
  it does not know.
- **Each file type has its own version.** The layout's version, 5, is `CATALOG.BIN`'s only; the
  others are given with each file below.
- **Checked on arrival.** Each file's size and CRC-32 are listed by the file that points to it
  (`CATALOG.BIN` lists the indexes, an index lists a game's files). The RP compares them after a
  download and before renaming the file into place; a file that does not match is deleted and fetched
  again later.

CRC-32 is the IEEE polynomial (zlib's `crc32()`, init `0xFFFFFFFF`, final XOR `0xFFFFFFFF`).

## The tree

```
console/
  CATALOG.BIN            the root: the catalogue's serial, the letters' indexes, the tunes' list
  INDEX/<L>.IDX          one per letter: 0 (numbers and symbols), A..Z
  TILE/<L>/<nn>.TIL      a page of the letter's tiles: 8 games of its index, in order
  GAME/<xx>/<id>.PIC     a game's title screen
  GAME/<xx>/<id>.PLY     a play screen (when there is one)
  GAME/<xx>/<id>.TXT     the description and the crackers' menu steps, pre-wrapped (when there are any)
  MENU/<xx>/<menu>.MNU   a crackers' menu screen, shared by the games on that disk
  DISK/<xx>/<set>.SET    a disk set: its disks, their order, sizes and checksums
  DISK/<xx>/<set>.D01 .. the set's disks, raw .st images, as the collection tested them
  MUSIC/TUNES.IDX        the tunes: number, length, credit, size, checksum
  MUSIC/<nn>.YMR         a tune: YM register frames
  NEW.IDX                optional: the newest homebrew, with dates (the `!` row)
  BUNDLES.IDX            optional: the bundles below, with their sizes and checksums
  BUNDLE/GAME/<xx>/<crc>.BND   the .PIC, .PLY and .TXT files of GAME/<xx>/, compressed
  BUNDLE/MENU/<nn>/<crc>.BND   the .MNU files whose id's first 6 bits are <nn> (00..3F)
  BUNDLE/SET/<crc>.BND         every .SET file
```

`<id>`, `<menu>` and `<set>` are a u32 written as 8 upper-case hex digits, and `<xx>` is the
first two of them: `GAME/1C/1CCEC09E.PIC`. The per-game folders are sharded so a folder holds about
30 files: FatFs finds a file by reading its folder from the start, and a flat `GAME/` of the whole
catalogue (about 7,500 files) would cost up to 240 KB of card reads per lookup on FAT32, 720 KB on
exFAT. Ids are stable, so a file never changes folder.

## CATALOG.BIN

The one file the RP asks for at every start. If its serial is the card's, nothing else is checked.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | `"MDCC"` |
| 4 | 2 | the layout's version, 5 (the RP reads only the version it was built for, and leaves the card's content as it is when the host publishes another) |
| 6 | 2 | 27, the number of letter entries |
| 8 | 4 | serial: grows by one with every publication |
| 12 | 4 | the publication's date, seconds since 1970 (UTC) |
| 16 | 27 × 12 | per letter, `0` then `A`..`Z`: u16 games, u16 record size, u32 the index's size, u32 its CRC-32 |
| 340 | 12 | the tunes' list: u16 tunes, u16 entry size, u32 `TUNES.IDX`'s size, u32 its CRC-32 |
| 352 | 32 | reserved, 0 |

384 bytes. A letter with no games has 0 games and an index of just its header.

## INDEX/&lt;L&gt;.IDX

A 16-byte header, then one record per game, sorted by title (a leading "The", "A" or "An"
ignored, case folded).

Header, 16 bytes: `"MDCI"`, u16 version 2, u16 games, u16 record size (128), the letter (1 byte),
5 bytes 0.

Record, 128 bytes:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | game id, stable across publications (assigned by the collection, never reused) |
| 4 | 40 | title |
| 44 | 24 | publisher |
| 68 | 19 | the crackers' disk, as the menu shows it ("Automation 453") |
| 87 | 1 | the disk of the set the game is on, 1-based (the crackers' menu asks for it) |
| 88 | 2 | year, 0 when unknown |
| 90 | 1 | disks in the set |
| 91 | 1 | flags: 1 plays on the ST, 2 plays on the STE, 4 patched for the Multi-device, 8 has a title screen, 16 has a play screen, 32 has a crackers' menu screen, 64 has a description, 128 has the crackers' menu steps (64 or 128: the game has a `.TXT`) |
| 92 | 4 | menu id (`MENU/<xx>/<menu>.MNU`), 0 when none |
| 96 | 1 | verdict on the ST (TOS 1.04): 0 untested, 1 works, 2 works patched, 3 fails |
| 97 | 1 | verdict on the STE (TOS 1.62), same values |
| 98 | 1 | the least ST RAM it needs, in 512 KB steps (1 = 512 KB, 2 = 1 MB), 0 unknown |
| 99 | 1 | where it is on the crackers' menu: 1-based entry, 0 unknown |
| 100 | 4 | disk set id (`DISK/<xx>/<set>.SET`) |
| 104 | 4 | CRC-32 of `GAME/<xx>/<id>.PIC`, 0 when none |
| 108 | 4 | CRC-32 of `GAME/<xx>/<id>.PLY` |
| 112 | 4 | CRC-32 of the tile page the game is in (`TILE/<L>/<nn>.TIL`), 0 when the game has no tile |
| 116 | 4 | CRC-32 of `GAME/<xx>/<id>.TXT` |
| 120 | 4 | CRC-32 of `MENU/<xx>/<menu>.MNU` |
| 124 | 4 | CRC-32 of `DISK/<xx>/<set>.SET` (its size is 16 + 32 × the disks in the set) |

Pictures and tiles have fixed sizes (below), so only their checksums are listed. A game is listed
only when it plays on at least one of the two machines.

## GAME/&lt;xx&gt;/&lt;id&gt;.PIC, .PLY and MENU/&lt;xx&gt;/&lt;menu&gt;.MNU

32,048 bytes. A 16-byte header: `"MDCP"`, u16 version 2, u16 width 320, u16 height 200, u8 the
colours used, u8 ground, u8 quiet, 3 bytes 0. Then the 16 palette words (ST `0RGB`, 3 bits a
channel, white at index 15), then 320×200 at 4 bits a pixel, the left pixel in the high nibble.

**Ground** is the darkest of entries 1..14 (0 unless one is darker); **quiet** is the entry of
0..14 nearest mid-brightness (110 of 255) whose colour is not the ground's, 15 when there is none.
Brightness is `(299 r + 587 g + 114 b) / 7` in integers, r, g, b 0..7.

## TILE/&lt;L&gt;/&lt;nn&gt;.TIL

A page of a letter's tiles: game `k` of `INDEX/<L>.IDX` (counted from 0) is entry `k % 8` of page
`nn = k / 8`, written as two decimal digits (`TILE/T/04.TIL` holds T's games 32..39). A row of the
menu then costs one or two requests, not one per game: measured at 250 ms a request, five tiles one
file each took 1.8 s to fill a row.

A 16-byte header: `"MDCK"`, u16 version 1, u16 the first game's index (`8 × nn`), u16 the entries
(1..8: 8 but in the letter's last page), the letter (1 byte), 5 bytes 0. Then per entry, 1,604
bytes: u32 the game's id (the RP checks it is the game it wants), then 64×40 palette indices of the
title screen's palette at 4 bits a pixel (each 5×5 block's mean colour, the nearest entry), then
the ghost: 64×40 bits, 8 bytes a row, the left pixel in bit 7, set where the RP draws the screen's
quiet colour. The ghost is the tile's brightness stretched to its own range (0..15, gamma 0.6)
through a 4×4 ordered dither: set when `29 g + 30 > 30 bayer[y % 4][x % 4]`,
`bayer = 0 8 2 10 / 12 4 14 6 / 3 11 1 9 / 15 7 13 5`. A game without a title screen has an entry
of zeros after its id. A full page is 16 + 8 × 1,604 = 12,848 bytes; its size is
`16 + 1,604 × entries`, where the entries follow from the letter's game count.

Every game of a page lists the page's CRC-32 at record offset 112. Pages are small (about 10 MB for
the whole catalogue) and every row needs them, so the RP keeps them.

## GAME/&lt;xx&gt;/&lt;id&gt;.TXT

358 bytes. `"MDCD"`, u16 version 2, u8 description lines (0..3), u8 step lines (0..4), then 3
description lines and 4 step lines, 50 characters each, NUL-padded (at least one line in all).
Lines are wrapped at word boundaries for the menu's 6×8 font: 50 characters fill the 304 pixels
the preview gives them.

The steps are what the player does on the crackers' menu once the game's disk has booted, in
plain words: "Open MENU_011.PRG on the desktop, press 1, then N, then Space, then fire." The
export writes them from the collection's test scripts (`src/menus/<GROUP>/<disk>.tsv`); md-console
shows them on the launch screen and types nothing.

## DISK/&lt;xx&gt;/&lt;set&gt;.SET and its disks

A disk set is one crackers' compilation (one disk, or several for a set that spans disks); every
game on it shares it, so the card keeps one copy.

Header, 16 bytes: `"MDCS"`, u16 version 1, u8 disks (1..9), 9 bytes 0. Then per disk, 32 bytes:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | size in bytes |
| 4 | 4 | CRC-32 |
| 8 | 20 | the disk's label ("Automation 453 A"), unique in the publication: two disks the database names alike get a suffix, " (2)" and on, in the order of their SHA-256 |
| 28 | 1 | 1 when the game writes to it (saves, high scores), else 0; md-console does not use it: it plays every disk from a writable copy |
| 29 | 3 | reserved, 0 |

Disk *n* (1-based, in the set's order: the one in drive A at the start first) is `DISK/<xx>/<set>.Dnn`.
It is the raw `.st` image the collection's tests passed: the patched copy where there is one, else
the good copy, else the database's original. The floppy emulation reads it as it is.

## MUSIC/TUNES.IDX and MUSIC/&lt;nn&gt;.YMR

`TUNES.IDX`: `"MDCU"`, u16 version 1, u16 tunes, u16 entry size (80), 6 bytes 0; then per tune,
80 bytes: u8 number (`<nn>`, 01..99), 3 bytes 0, u32 the `.YMR`'s size, u32 its CRC-32, u32
frames, name[32], author[32]. The collection chooses the tunes; the app shows each one's name and author.

`<nn>.YMR`: an 80-byte header (`"MDCY"`, u16 version, u16 rate 50, u32 frames, u32 loop frame,
name[32], author[32]), then 14 YM registers a frame, frame-major (register 13 = 255: no write).

## NEW.IDX (optional)

The newest homebrew, for a reader that lists new games (md-console's `!` row, from v1.1.0). It may be
missing, and a reader must work without it. md-console asks for it once the catalogue on the card is
the host's and the card's `NEW.IDX` is not that catalogue's, three times at most, 30 s apart. Adding it changed no other file, so the layout's version
stays 5. It is served uncached, like `CATALOG.BIN`.

Header, 32 bytes: `"MDCN"`, u16 version 1, u16 entries (0..100), u16 entry size (12), 2 bytes 0, u32
the serial of the `CATALOG.BIN` it belongs to, u32 the CRC-32 of the entries, 12 bytes 0. Then per
game, 12 bytes, newest first, equal dates in order of id:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | game id |
| 4 | 4 | the day it reached the Atari ST public floppy DB, seconds since 1970 (UTC); not when it was last corrected |
| 8 | 1 | the letter of its index, `0` or `A`..`Z` |
| 9 | 3 | 0 |

The file is 32 + 12 × entries bytes, 1,232 at most. A reader ignores it when its magic, version,
size, CRC-32 or serial does not match, and skips an entry whose game is not in its letter's index.

## BUNDLES.IDX and the bundles (optional)

The same files again, many to a request, for a reader that fills an empty card (md-console from v1.1.0): a first
fill asks for hundreds of files, not thousands, and a fifth of the bytes. They may be missing, and a reader
must work without them; every file they hold is also published on its own, as above. The disks, the
tiles, the tunes and the indexes are in no bundle. The layout's version stays 5.

`BUNDLES.IDX` is served uncached, like `CATALOG.BIN`, and published with it. Header, 32 bytes: `"MDCX"`, u16
version 1, u16 entries (321), u16 entry size (12), 2 bytes 0, u32 the serial of the `CATALOG.BIN` it belongs
to, u32 the CRC-32 of the entries, 12 bytes 0. Then 321 entries, always in this order: `GAME` 00 to FF, `MENU`
00 to 3F, `SET`. 3,884 bytes in all. An entry, 12 bytes:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | the bundle's size in bytes, 0 when there is none (no files) |
| 4 | 4 | its CRC-32, which is also its name on the host (8 upper-case hex digits) |
| 8 | 2 | the files in it |
| 10 | 2 | 0 |

A reader ignores the list when its magic, version, size, CRC-32 or serial does not match. A bundle's name changes with
its bytes, so it may be cached for ever and a list always matches its bundles. The export keeps a bundle whose files
have not changed, byte for byte (another compressor would give other bytes, and every reader would fetch it again),
uploads the bundles before their list, and leaves the replaced ones on the host: a fill under way still asks for them.

A bundle: a 16-byte header, `"MDCB"`, u16 version 1, u16 files, u8 its group (0 `GAME`, 1 `MENU`, 2 `SET`), u8 its
number in the group, 6 bytes 0; then the directory, 20 bytes a file, sorted by id, then kind; then the files' bytes:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | the id in the file's name |
| 4 | 4 | where its bytes start, from the start of the bundle |
| 8 | 2 | how many they are |
| 10 | 2 | the file's size |
| 12 | 4 | the file's CRC-32 (the one its index record lists) |
| 16 | 1 | kind: 0 `.PIC`, 1 `.PLY`, 2 `.TXT`, 3 `.MNU`, 4 `.SET` |
| 17 | 1 | method: 0 stored, 1 raw deflate (RFC 1951) with a window of 1 KB (zlib's `wbits` -10) |
| 18 | 2 | 0 |

Each file is compressed on its own, or stored when that is no larger; a `.SET` is always stored, since md-console reads
it where it has no memory to unpack. Nothing in a bundle names its publication: the
same files give the same bundle.

On the card, md-console keeps each bundle as it is, as `BUNDLE.BND` in the first folder of those it covers
(`GAME/51/BUNDLE.BND`, `MENU/A0/BUNDLE.BND`, `DISK/00/BUNDLE.BND`), and unpacks a file when it is shown. A file of its
own comes before the bundle's. When a newer catalogue replaces a file, its method in the card's bundle becomes 255:
not there. So a bundle's own CRC-32 is checked when it arrives and never after; each file's is the one to trust. It is
kept as the last four bytes of the card's header, to tell whether the card's bundle is the one the list names.

Bundles are for filling a card. md-console fetches one when the card has fewer than half of its files, and otherwise the
missing files on their own, as after an update that changed a few.

## Changes and the cache

- A new serial in `CATALOG.BIN`: the RP fetches the letter indexes whose size or CRC-32 changed.
- A changed index: for each game the RP compares the record's checksums with the old record's and
  deletes the files whose checksum changed, the disk set's `.SET` included; they are fetched again
  when they are next needed. A game new to the letter has all its files deleted: it may come from
  another letter, with older ones. A tile page is deleted when any of its places holds another game
  or another checksum.
- A changed `MUSIC/TUNES.IDX`: a tune whose checksum changed under its number is deleted.
- Disks never change under a set id: a corrected disk gets a new set id.

## Decided with this version

1. **CRC-32, not SHA-256, on the RP.** md-console runs on a microcontroller: the least computation
   wins. CRC-32 catches corruption in transit; with plain HTTP there is no adversary for SHA-256 to
   stop, and SHA-256 over an 800 KB disk would cost the RP about a second of CPU. The collection
   keeps each disk's SHA-256 for its own records.
2. **Stable ids from the collection.** The game ids (and the menu and set ids) are assigned by the
   collection and never reused, so a corrected title keeps its files on the card. (The development
   sample, `tools/make_sample.py`, derives them from the folded title until the export exists.)
3. **Descriptions in their own file** (`GAME/<xx>/<id>.TXT`), fetched with the preview, so the indexes
   stay small: 2,152 games × 128 bytes is 275 KB in all.
4. **The crackers' menu entry and the least RAM** (record offsets 99 and 98) are 0 until the
   collection records them.

## Changed in version 5

- `GAME/<xx>/<id>.TXT` (version 2) holds the crackers' menu steps after the description: 358 bytes,
  0..3 description lines and 0..4 step lines. Record flag 128: the game has steps.

## Changed in version 4

- Record offset 87 is the disk of the set the game is on (125 games sit on a set's second disk or
  later), and the crackers' disk name before it is 19 characters.
- `CATALOG.BIN`'s version is the layout's version, so the RP can tell layouts apart.
- Disk labels are unique: two disks named alike (`069.ST` and `069.st`) read "Superior 69" and
  "Superior 69 (2)".

## Changed in version 3

- Tiles are published in pages of 8 (`TILE/<L>/<nn>.TIL`) instead of one file per game
  (`GAME/<xx>/<id>.TIL` is gone), and record offset 112 is the page's CRC-32.

## Changed in version 2

- The per-game folders are sharded by the id's first two hex digits (`GAME/<xx>/`, `MENU/<xx>/`,
  `DISK/<xx>/`). No file's contents changed.
- The index record's last 4 bytes, reserved in version 1, carry the CRC-32 of the game's disk set
  file, so every file the RP fetches is listed with its size and checksum.
