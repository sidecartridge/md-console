#!/usr/bin/env python3
"""bundle_fixture.py OUT: a small publication with bundles (docs/content-layout.md), written with
tools/make_sample.py's writers, for test_console_bundle.c. OUT/loose/console has every file on its own;
OUT/card/console has the lists and the bundles where the card keeps them, and no file of its own.
OUT/inflate has streams for the unpacker: <n>.raw and <n>.def."""

import random
import shutil
import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import make_sample as ms  # noqa: E402

out = Path(sys.argv[1])
con, card = out / "loose" / "console", out / "card" / "console"
rnd = random.Random(1)


def put(folder, ident, ext, data):
    path = ms.item_path(con, folder, ident, ext)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return zlib.crc32(data)


def picture(kind):
    """Flat, a gradient with noise, or noise alone (which no method makes smaller)."""
    pal = [(k % 8, k % 5, k % 3) for k in range(16)]
    ind = [0 if kind == 0 else (x // 20 + (rnd.random() < .1)) % 16 if kind == 1 else rnd.randrange(16)
           for y in range(200) for x in range(320)]
    return ms.pic_bytes(ind, pal, 16)


pictures = [picture(k) for k in (0, 1, 2)]
games = []
for n in range(40):
    ident = (0x51000000 if n < 30 else 0x52000000) + n * 0x10301
    menu, dset = 0xA2000000 + n % 7 * 0x01000001, 0x13579BDF * (n % 20 + 1) & 0xFFFFFFFF
    g = {"id": ident, "title": f"Game {n:02d}", "publisher": "", "group": "AUTOMATION", "disk": "A/A.st",
         "year": 1990, "disks": 2, "flags": 1 | 8 | 32 | 64, "menu_id": menu, "set_id": dset}
    g["crc_pic"] = put("GAME", ident, "PIC", pictures[n % 3])
    if n % 4 == 0:
        g["crc_ply"] = put("GAME", ident, "PLY", pictures[(n + 1) % 3])
        g["flags"] |= 16
    g["crc_txt"] = put("GAME", ident, "TXT", ms.txt_bytes([f"The text of game {n}."], [f"Step {n}"]))
    g["crc_mnu"] = put("MENU", menu, "MNU", pictures[1 + n % 7 % 2])
    g["crc_set"] = put("DISK", dset, "SET", ms.set_bytes([(bytes([n % 20]) * 512, f"Disk {n % 20} A", False),
                                                           (b"x", f"Disk {n % 20} B", True)]))
    games.append(g)
(con / "INDEX").mkdir(parents=True)
indexes = {letter: ms.idx_bytes(letter, games if letter == "G" else []) for letter in ms.LETTERS}
for letter, data in indexes.items():
    (con / "INDEX" / f"{letter}.IDX").write_bytes(data)
(con / "CATALOG.BIN").write_bytes(ms.catalog_bytes(7, 0, indexes, ms.tunes_idx_bytes([])))
ms.write_bundles(con)

card.mkdir(parents=True)
shutil.copytree(con / "INDEX", card / "INDEX")
for name in ("CATALOG.BIN", "BUNDLES.IDX"):
    shutil.copy(con / name, card / name)
for path in (con / "BUNDLE").rglob("*.BND"):
    rel = path.relative_to(con / "BUNDLE").parts
    shard = "DISK/00" if rel[0] == "SET" else "GAME/" + rel[1] if rel[0] == "GAME" else f"MENU/{int(rel[1], 16) * 4:02X}"
    (card / shard).mkdir(parents=True, exist_ok=True)
    shutil.copy(path, card / shard / "BUNDLE.BND")

streams = out / "inflate"
streams.mkdir()
text = (Path(__file__).read_bytes() * 9)[:60000]
cases = [(b"", 9, 0), (b"a", 9, 0), (b"a" * 60000, 9, 0), (text, 9, 0), (text, 1, 0), (text, 0, 0),
         (text[:3000], 9, zlib.Z_FIXED), (rnd.randbytes(5000), 9, 0), (pictures[1], 9, 0),
         (text[:1024], 9, 0), (text[:2048], 9, zlib.Z_HUFFMAN_ONLY),
         (bytes(min(255, int(rnd.expovariate(.05))) for _ in range(40000)), 9, 0)]
for n, (raw, level, strategy) in enumerate(cases):
    c = zlib.compressobj(level, zlib.DEFLATED, -10, 9, strategy)
    (streams / f"{n:02d}.raw").write_bytes(raw)
    (streams / f"{n:02d}.def").write_bytes(c.compress(raw) + c.flush())
