#!/usr/bin/env python3
"""content_fixture.py OUT: a small published layout (docs/content-layout.md) written with
tools/make_sample.py's own writers, for test_console_content.c to read through the RP's reader.
The values here are the ones that test checks: change them together."""

import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import make_sample as ms  # noqa: E402

out = Path(sys.argv[1]) / "console"
for sub in ("INDEX", "GAME/1C", "DISK/A1", "MUSIC", "TILE/B"):
    (out / sub).mkdir(parents=True, exist_ok=True)

games = [
    {"id": 0x1CCEC09E, "title": "B17 Flying Fortress", "publisher": "Microprose", "group": "AUTOMATION",
     "disk": "AUTOMATION/AUTO453.st", "year": 1992, "disks": 2, "flags": 1 | 2 | 8 | 64 | 128, "menu_id": 0x11223344,
     "verdict_st": 1, "verdict_ste": 2, "min_ram": 2, "menu_entry": 3, "set_id": 0xA1B2C3D4, "game_disk": 2,
     "crc_pic": 0x01020304, "crc_ply": 0, "crc_til": 0x05060708, "crc_txt": 0x090A0B0C, "crc_mnu": 0x0D0E0F10, "crc_set": 0x0F1E2D3C},
    {"id": 0xC19C3616, "title": "Baal", "publisher": "Psyclapse", "group": "AUTOMATION",
     "disk": "AUTOMATION/AUTO049.st", "year": 1989, "disks": 1, "flags": 2 | 4, "menu_id": 0,
     "verdict_st": 3, "verdict_ste": 1, "set_id": 0x0BADF00D},
]
# B's tile page: B17's tile (a recognisable pattern), Baal without one.
tile = b"MDCT" + b"\0" * 12 + bytes(range(256)) * 5 + bytes([0xA5]) * 320
page = ms.tile_page_bytes("B", 0, [(0x1CCEC09E, tile), (0xC19C3616, None)])
ms.tile_page_path(out, "B", 0).write_bytes(page)
indexes = {letter: ms.idx_bytes(letter, games if letter == "B" else []) for letter in ms.LETTERS}
for letter, data in indexes.items():
    (out / "INDEX" / f"{letter}.IDX").write_bytes(data)
(ms.item_path(out, "GAME", 0x1CCEC09E, "TXT")).write_bytes(
    ms.txt_bytes(ms.wrap_description("A bomber's crew over occupied Europe: fly, navigate, aim and "
                                     "defend the B-17 through ten missions, each one longer."),
                 ms.wrap_steps("Open MENU_011.PRG on the desktop, press 1, then N, then Space, then "
                               "fire.")))
(ms.item_path(out, "DISK", 0xA1B2C3D4, "SET")).write_bytes(
    ms.set_bytes([(b"\x11" * 819200, "Automation 453 A", False), (b"\x22" * 409600, "Automation 453 B", True)]))
tunes = [(1, b"MDCY" + b"\0" * 76 + b"\1" * 14 * 3, 3, "Rollout tune 2", "Jochen Hippel"),
         (7, b"MDCY" + b"\0" * 76, 0, "walk", "TAO of ACF")]
tunes_idx = ms.tunes_idx_bytes(tunes)
(out / "MUSIC" / "TUNES.IDX").write_bytes(tunes_idx)
(out / "CATALOG.BIN").write_bytes(ms.catalog_bytes(42, 1766140800, indexes, tunes_idx))
(out / "NEW.IDX").write_bytes(ms.new_idx_bytes(42, [(0xC19C3616, 1798675200, "B"), (0x12345678, 1765152000, "0"),
                                                    (0x1CCEC09E, 1765152000, "?")]))
