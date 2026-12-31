#!/usr/bin/env python3
"""make_sample.py: md-console's sample content, made from the crackers' collection.

Reads the collection's committed tables (colections-adaptation-multidevice: src/results/*.tsv,
src/catalogue/*.csv) and its screenshot store (the mirror's shots/), and a folder of .ym tunes,
and writes the card's `console` folder: the files md-console reads with fixed offsets and no
parsing. Nothing of the games is ever written inside the repository: the default output is
build/sample (gitignored). Standard library only.

    python3 tools/make_sample.py [--collection DIR] [--shots DIR] [--ym DIR]
                                 [--letters BT] [--out build/sample]

The files follow docs/content-layout.md (version 4), the layout the collection's export publishes
and the RP reads: CATALOG.BIN, INDEX/<L>.IDX (128-byte records), GAME/<xx>/<id>.PIC/.PLY,
MENU/<xx>/<menu>.MNU (sharded by the id's first two hex digits), TILE/<L>/<nn>.TIL (8 tiles a page), MUSIC/TUNES.IDX, MUSIC/<nn>.YMR, BUNDLES.IDX and
the bundles. Two differences from a publication: game,
menu and set ids are the crc32 of the folded title or disk name (the collection assigns stable
ones), and no descriptions or disk sets are written (the collection has none yet; txt_bytes() and
set_bytes() write them).

Only the letters given (--letters) get pictures and tiles; every letter gets its index.
"""

from __future__ import annotations

import argparse
import csv
import os
import re
import struct
import sys
import time
import unicodedata
import zlib
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
HOME = Path.home()
VERSION = 1
IDX_VERSION = 2  # 128-byte records: verdicts, the disk set, the files' CRC-32
LAYOUT_VERSION = 5  # docs/content-layout.md, in CATALOG.BIN
IDX_RECORD = 128
PIC_VERSION = 2  # the ground and quiet colours in the header
LETTERS = ["0"] + [chr(c) for c in range(ord("A"), ord("Z") + 1)]
VERDICTS = {"works": 1, "patched-works": 2, "fails": 3, "expected-fail": 3}
TIL_VERSION = 2  # the ghost as a dithered mask
BAYER = (0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5)
GROUPS = {"AUTOMATION": "Automation", "DBUG": "D-Bug", "MEDWAY": "Medway Boys",
          "POMPEY": "Pompey Pirates", "ADRENALIN": "Adrenalin", "CYNX": "Cynix",
          "KLAPAUZIUS": "Klapauzius", "SUPERIOR": "Superior", "FOF": "Flame of Finland"}
TUNES = ["Hippel.Jochen (Mad Max)/Rollout/Rollout2.ym",
         "Alderton.Nic (Count 0)/Awesome/Awesome5.ym",
         "Daglish.Ben/Terramex.ym",
         "Gaubatz.Gunnar (Big Alec)/Punish Your Machine/PYM Menu.ym",
         "Lary.Emmanuel (Lap)/Lap12.ym",
         "Follin.Bros/Bionic Commando/Bionic Commando 1.ym",
         "Seemann.Frank (Tao)/Stmygm 2/Walk_on_ice.ym"]


# ---- Text -------------------------------------------------------------------------------------

def ascii_text(s: str, n: int) -> bytes:
    """`s` in the font's characters (ASCII 32..127), accents dropped, cut to `n` bytes, padded."""
    t = unicodedata.normalize("NFKD", s or "").encode("ascii", "ignore").decode()
    t = "".join(c if 32 <= ord(c) < 127 else "?" for c in t)
    return t.encode()[:n].ljust(n, b"\0")


def sort_key(title: str) -> str:
    return re.sub(r"^(the|a|an)\s+", "", title.strip(), flags=re.I).upper()


def letter_of(title: str) -> str:
    c = sort_key(title)[:1]
    return c if "A" <= c <= "Z" else "0"


def crc_id(s: str) -> int:
    return zlib.crc32(s.lower().encode()) & 0xFFFFFFFF


def disk_name(group: str, disk: str) -> str:
    n = (re.search(r"\d+", disk.split("/")[-1]) or [""])[0].lstrip("0")
    return GROUPS.get(group, group.title()) + (f" {n}" if n else "")


# ---- Pictures ---------------------------------------------------------------------------------

def png_pixels(path: Path):
    """(width, height, pixel(x, y) -> (r, g, b)) of an 8-bit PNG: palette, RGB or RGBA."""
    d = path.read_bytes()
    assert d[:8] == b"\x89PNG\r\n\x1a\n", path
    i, idat, plte = 8, b"", None
    while i < len(d):
        n, t = struct.unpack(">I4s", d[i:i + 8]); body = d[i + 8:i + 8 + n]; i += 12 + n
        if t == b"IHDR":
            w, h, bd, ct, _, _, il = struct.unpack(">IIBBBBB", body)
        elif t == b"PLTE":
            plte = [tuple(body[k:k + 3]) for k in range(0, n, 3)]
        elif t == b"IDAT":
            idat += body
    if bd != 8 or il or ct not in (2, 3, 6):
        raise ValueError(f"{path}: only 8-bit, non-interlaced palette, RGB or RGBA PNGs")
    bpp = {2: 3, 3: 1, 6: 4}[ct]; stride = w * bpp
    raw = zlib.decompress(idat); out = bytearray(); prev = bytearray(stride); p = 0
    for _ in range(h):
        f = raw[p]; line = bytearray(raw[p + 1:p + 1 + stride]); p += 1 + stride
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0; b = prev[x]; c = prev[x - bpp] if x >= bpp else 0
            if f == 1: line[x] = (line[x] + a) & 255
            elif f == 2: line[x] = (line[x] + b) & 255
            elif f == 3: line[x] = (line[x] + (a + b) // 2) & 255
            elif f == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        out += line; prev = line

    def px(x, y):
        k = (y * w + x) * bpp
        return plte[out[k]] if ct == 3 else tuple(out[k:k + 3])
    return w, h, px


def st_screen(path: Path):
    """A Hatari screenshot (the 416x276 screen with its border, or the 320x200 picture alone, at any
    whole scale) as the ST's
    320x200 picture: indices 0..15 and a palette of ST colours (r, g, b in 0..7), white at 15.
    Returns (indices, palette, colours seen before reduction)."""
    w, h, px = png_pixels(path)
    if w % 416 == 0 and h >= 229 * (w // 416):  # Hatari's border (any bottom depth): the picture at (48, 29)
        sx = sy = w // 416
        ox, oy = 48, 29
    elif w % 320 == 0 and h % 200 == 0:    # the picture alone
        sx, sy, ox, oy = w // 320, h // 200, 0, 0
    else:
        raise ValueError(f"{path}: {w}x{h} is neither a Hatari screen nor a 320x200 picture")
    st = lambda v: (v * 7 + 127) // 255
    pix = [tuple(st(v) for v in px((ox + x) * sx, (oy + y) * sy)) for y in range(200) for x in range(320)]
    count: dict = {}
    for c in pix:
        count[c] = count.get(c, 0) + 1
    white = (7, 7, 7)
    others = sorted((c for c in count if c != white), key=lambda c: -count[c])[:15]
    pal = others + [(0, 0, 0)] * (15 - len(others)) + [white]
    near: dict = {}

    def idx(c):
        if c not in near:
            near[c] = min(range(16), key=lambda k: sum((a - b) ** 2 for a, b in zip(pal[k], c)))
        return near[c]
    return [idx(c) for c in pix], pal, len(count)


def pack4(indices) -> bytes:
    return bytes((indices[k] << 4) | indices[k + 1] for k in range(0, len(indices), 2))


def palette_words(pal) -> bytes:
    return b"".join(struct.pack("<H", (r << 8) | (g << 4) | b) for r, g, b in pal)


def st_luma(c) -> int:
    """Brightness of an ST colour (3 bits a channel), 0..1000, in integers."""
    return (299 * c[0] + 587 * c[1] + 114 * c[2]) // 7


def palette_roles(pal) -> tuple[int, int]:
    """The menu's ground (the darkest of entries 1..14, else 0) and quiet colour (the entry of 0..14
    nearest mid-brightness, 110 of 255, whose colour is not the ground's; 15 if none)."""
    dark = 0
    for k in range(1, 15):
        if st_luma(pal[k]) < st_luma(pal[dark]):
            dark = k
    best, best_gap = 15, None
    for k in range(15):
        if tuple(pal[k]) == tuple(pal[dark]):
            continue
        gap = abs(st_luma(pal[k]) - 431)
        if best_gap is None or gap < best_gap:
            best, best_gap = k, gap
    return dark, best


def pic_bytes(indices, pal, colours: int) -> bytes:
    ground, quiet = palette_roles(pal)
    head = b"MDCP" + struct.pack("<HHHBBB", PIC_VERSION, 320, 200, min(colours, 255), ground,
                                 quiet) + b"\0" * 3
    return head + palette_words(pal) + pack4(indices)


def luma(c) -> float:
    return (0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2]) * 255 / 7


def tile_bytes(indices, pal) -> bytes:
    """64x40: each 5x5 block's mean colour, then the nearest entry of the palette (the commonest
    colour turned dithered skies into noise); the ghost's brightness stretched to the tile's range."""
    tile = []
    for ty in range(40):
        for tx in range(64):
            m = [0, 0, 0]
            for y in range(5):
                for x in range(5):
                    c = pal[indices[(ty * 5 + y) * 320 + tx * 5 + x]]
                    m = [m[0] + c[0], m[1] + c[1], m[2] + c[2]]
            tile.append(min(range(16), key=lambda k: sum((pal[k][j] - m[j] / 25) ** 2 for j in range(3))))
    ls = [luma(pal[k]) for k in tile]
    lo, hi = min(ls), max(ls)
    ghost = [min(15, round(15 * ((v - lo) / max(1.0, hi - lo)) ** 0.6)) for v in ls]
    head = b"MDCT" + struct.pack("<HHH", TIL_VERSION, 64, 40) + b"\0" * 6
    return head + pack4(tile) + ghost_mask(ghost)


def ghost_mask(ghost) -> bytes:
    """The ghost's brightness through the 4x4 ordered dither, a bit a pixel, the left in bit 7."""
    out = bytearray(64 * 40 // 8)
    for y in range(40):
        for x in range(64):
            if 29 * ghost[y * 64 + x] + 30 > 30 * BAYER[(y & 3) * 4 + (x & 3)]:
                out[(y * 64 + x) // 8] |= 0x80 >> (x & 7)
    return bytes(out)


# ---- Tunes (.ym: LHA -lh5- around YM5!/YM6!, or the old YM2!/YM3! dumps) ----------------------

class Bits:
    def __init__(self, data: bytes):
        self.d, self.pos = data, 0

    def peek(self, n: int) -> int:
        v = 0
        for k in range(n):
            p = self.pos + k
            byte = self.d[p >> 3] if (p >> 3) < len(self.d) else 0
            v = (v << 1) | ((byte >> (7 - (p & 7))) & 1)
        return v

    def get(self, n: int) -> int:
        v = self.peek(n); self.pos += n; return v


def canonical(lengths):
    table, code = {}, 0
    for ln in range(1, 17):
        for sym, l in enumerate(lengths):
            if l == ln:
                table[(ln, code)] = sym; code += 1
        code <<= 1
    return table


def decode_sym(b: Bits, table, single):
    if single is not None:
        return single
    code = ln = 0
    while True:
        code = (code << 1) | b.get(1); ln += 1
        s = table.get((ln, code))
        if s is not None:
            return s
        if ln > 16:
            raise ValueError("bad Huffman code")


def read_pt_len(b: Bits, nn: int, nbit: int, special: int):
    n = b.get(nbit)
    if n == 0:
        return None, b.get(nbit)
    lens = [0] * nn; i = 0
    while i < n:
        c = b.peek(3); b.get(3)
        if c == 7:
            while b.get(1):
                c += 1
        lens[i] = c; i += 1
        if i == special:
            for _ in range(b.get(2)):
                lens[i] = 0; i += 1
    return canonical(lens), None


def lh5(data: bytes, size: int) -> bytes:
    """LHA's -lh5- (an 8 KB window, static Huffman blocks), as ar002 decodes it."""
    NC, NP, NT, CBIT, PBIT, TBIT = 510, 14, 19, 9, 4, 5
    b, out, block = Bits(data), bytearray(), 0
    while len(out) < size:
        if block == 0:
            block = b.get(16)
            pt, pt1 = read_pt_len(b, NT, TBIT, 3)
            n = b.get(CBIT)
            if n == 0:
                ct, ct1 = None, b.get(CBIT)
            else:
                lens = [0] * NC; i = 0
                while i < n:
                    c = decode_sym(b, pt, pt1)
                    if c <= 2:
                        for _ in range(1 if c == 0 else b.get(4) + 3 if c == 1 else b.get(CBIT) + 20):
                            lens[i] = 0; i += 1
                    else:
                        lens[i] = c - 2; i += 1
                ct, ct1 = canonical(lens), None
            pp, pp1 = read_pt_len(b, NP, PBIT, -1)
        block -= 1
        c = decode_sym(b, ct, ct1)
        if c < 256:
            out.append(c)
        else:
            j = decode_sym(b, pp, pp1)
            if j:
                j = (1 << (j - 1)) + b.get(j - 1)
            start = len(out) - j - 1
            for k in range(c - 253):
                out.append(out[start + k])
    return bytes(out[:size])


def ym_frames(data: bytes):
    """(name, author, frames of 14 registers, loop frame) of a .ym file's bytes."""
    if data[2:7] == b"-lh5-":
        packed, size = struct.unpack("<II", data[7:15])
        start = data[0] + 2
        data = lh5(data[start:start + packed], size)
    tag = data[:4]
    if tag in (b"YM2!", b"YM3!", b"YM3b"):
        body = data[4:-4] if tag == b"YM3b" else data[4:]
        loop = struct.unpack("<I", data[-4:])[0] if tag == b"YM3b" else 0
        n = len(body) // 14
        return "", "", [bytes(body[r * n + f] for r in range(14)) for f in range(n)], loop
    if tag not in (b"YM5!", b"YM6!"):
        raise ValueError(f"not a YM2/3/5/6 tune: {tag!r}")
    n, attrs, drums, _clock, _rate, loop = struct.unpack(">IIHIHI", data[12:32])
    p = 34 + struct.unpack(">H", data[32:34])[0]
    for _ in range(drums):
        p += 4 + struct.unpack(">I", data[p:p + 4])[0]
    strs = []
    for _ in range(3):
        e = data.index(b"\0", p); strs.append(data[p:e].decode("latin-1")); p = e + 1
    regs = data[p:p + 16 * n]
    if attrs & 1:  # interleaved: every frame of register 0, then register 1...
        frames = [bytes(regs[r * n + f] for r in range(14)) for f in range(n)]
    else:
        frames = [bytes(regs[f * 16:f * 16 + 14]) for f in range(n)]
    return strs[0], strs[1], frames, loop


def ymr_bytes(name: str, author: str, frames, loop: int) -> bytes:
    head = (b"MDCY" + struct.pack("<HHII", VERSION, 50, len(frames), loop)
            + ascii_text(name, 32) + ascii_text(author, 32))
    return head + b"".join(frames)


# ---- The catalogue ----------------------------------------------------------------------------

def table(path: Path):
    with open(path, newline="", encoding="utf-8") as f:
        return list(csv.DictReader(f, delimiter="\t" if path.suffix == ".tsv" else ","))


def publishers(collection: Path) -> dict:
    """The collection's own lookup (games_json.publishers: Atarimania, then TOSEC), by folded title."""
    for sub in ("tools/catalogue", "tools/dev"):
        sys.path.insert(0, str(collection / sub))
    import games_json  # noqa: E402  (the collection's committed code)
    return games_json.publishers(), games_json.fold


def games(collection: Path):
    """Every game that works on the STE (works or patched-works), once per title, with its facts."""
    res = table(collection / "src/results/results.tsv")
    excluded = {(r["disk"], r["title"]) for r in table(collection / "src/results/excluded.tsv")}
    sets = {(r["disk"], r["title"]): r for r in table(collection / "src/catalogue/catalogue.csv")}
    years = {r["title"].lower(): r["year"] for r in table(collection / "src/catalogue/years.csv")}
    menus = {r["disk"]: r["shot"] for r in table(collection / "src/results/menus.tsv")}
    st = {(r["title"], r["disk"]): r["verdict"] for r in res if r["machine"] == "st-104"}
    pubs, fold = publishers(collection)
    seen, out = set(), []
    for r in res:
        t = r["title"]
        if (r["machine"] != "ste-162" or r["verdict"] not in ("works", "patched-works")
                or t.lower().endswith(" data") or t.lower() in seen or (r["disk"], t) in excluded):
            continue
        seen.add(t.lower())
        c = sets.get((r["disk"], t), {})
        y = years.get(t.lower(), "")
        flags = 2 | (1 if "works" in st.get((t, r["disk"]), "") else 0) | (4 if r["verdict"] == "patched-works" else 0)
        set_name = c.get("set") or r["disk"]
        out.append({"title": t, "group": r["group"], "disk": r["disk"], "year": int(y) if y.isdigit() else 0,
                    "verdict_st": VERDICTS.get(st.get((t, r["disk"]), ""), 0),
                    "verdict_ste": VERDICTS[r["verdict"]], "set_id": crc_id(set_name),
                    "publisher": pubs.get(fold(t), ""), "disks": max(1, int(c.get("set_size") or 1)),
                    "flags": flags, "title_shot": r["thumbnail"] or r["evidence"], "play_shot": r["evidence"],
                    "menu_shot": menus.get(r["disk"], ""), "menu_id": crc_id(r["disk"]), "id": crc_id(t)})
    ids = {}
    for g in out:
        if g["id"] in ids:
            raise SystemExit(f"two titles share id {g['id']:08x}: {ids[g['id']]!r}, {g['title']!r}")
        ids[g["id"]] = g["title"]
    return sorted(out, key=lambda g: sort_key(g["title"]))


TILE_ENTRY = 4 + 1280 + 320  # a game's id, its colours, its ghost
TILES_A_PAGE = 8


def tile_page_path(con: Path, letter: str, page: int) -> Path:
    """A page of a letter's tiles: games 8 page .. 8 page + 7 of its index."""
    return con / "TILE" / letter / f"{page:02d}.TIL"


def tile_page_bytes(letter: str, first: int, entries) -> bytes:
    """A tile page: (id, tile file bytes or None) per game, in index order."""
    if not 1 <= len(entries) <= TILES_A_PAGE:
        raise ValueError("a tile page has 1..8 entries")
    out = b"MDCK" + struct.pack("<HHH", 1, first, len(entries)) + letter.encode() + b"\0" * 5
    for ident, til in entries:
        body = til[16:] if til else b"\0" * (TILE_ENTRY - 4)
        assert len(body) == TILE_ENTRY - 4
        out += struct.pack("<I", ident) + body
    return out


def item_path(con: Path, folder: str, ident: int, ext: str) -> Path:
    """A game's, a menu's or a disk set's file, sharded by the id's first two hex digits."""
    return con / folder / f"{ident >> 24:02X}" / f"{ident:08X}.{ext}"


def idx_record(g) -> bytes:
    """A game's 128-byte index record (docs/content-layout.md)."""
    rec = (struct.pack("<I", g["id"]) + ascii_text(g["title"], 40) + ascii_text(g["publisher"], 24)
           + ascii_text(disk_name(g["group"], g["disk"]), 19) + bytes([g.get("game_disk", 1)])
           + struct.pack("<HBBI", g["year"], g["disks"], g["flags"], g["menu_id"])
           + struct.pack("<BBBBI", g.get("verdict_st", 0), g.get("verdict_ste", 0), g.get("min_ram", 0),
                         g.get("menu_entry", 0), g.get("set_id", 0))
           + struct.pack("<6I", *(g.get(k, 0) for k in ("crc_pic", "crc_ply", "crc_til", "crc_txt", "crc_mnu",
                                                         "crc_set"))))
    assert len(rec) == IDX_RECORD
    return rec


def idx_bytes(letter: str, entries) -> bytes:
    head = b"MDCI" + struct.pack("<HHH", IDX_VERSION, len(entries), IDX_RECORD) + letter.encode() + b"\0" * 5
    return head + b"".join(idx_record(g) for g in entries)


def catalog_bytes(serial: int, date: int, indexes: dict, tunes_idx: bytes) -> bytes:
    """CATALOG.BIN: the serial, then each letter's index (games, record size, size, CRC-32), 0 then
    A..Z, then the tunes' list."""
    out = b"MDCC" + struct.pack("<HHII", LAYOUT_VERSION, len(LETTERS), serial, date)
    for letter in LETTERS:
        data = indexes[letter]
        games_n = struct.unpack_from("<H", data, 6)[0]
        out += struct.pack("<HHII", games_n, IDX_RECORD, len(data), zlib.crc32(data))
    tunes_n = struct.unpack_from("<H", tunes_idx, 6)[0]
    out += struct.pack("<HHII", tunes_n, 80, len(tunes_idx), zlib.crc32(tunes_idx)) + b"\0" * 32
    assert len(out) == 384
    return out


def new_idx_bytes(serial: int, entries) -> bytes:
    """NEW.IDX: the newest homebrew, (id, date, letter) newest first."""
    body = b"".join(struct.pack("<IIc3x", ident, date, letter.encode()) for ident, date, letter in entries)
    return b"MDCN" + struct.pack("<HHHHII12x", 1, len(entries), 12, 0, serial, zlib.crc32(body)) + body


def sample_new_idx(con: Path) -> bytes:
    """A NEW.IDX for the sample, for the row to show something (the sample knows no real dates): each
    letter's last games with a title screen, a day apart."""
    serial = struct.unpack_from("<I", (con / "CATALOG.BIN").read_bytes(), 8)[0]
    entries = []
    for letter in LETTERS:
        data = (con / "INDEX" / f"{letter}.IDX").read_bytes()
        records = [data[i:i + IDX_RECORD] for i in range(16, len(data), IDX_RECORD)]
        shown = [struct.unpack_from("<I", r)[0] for r in records if r[91] & 8]
        entries += [(ident, letter) for ident in shown[-6:]]
    entries = entries[::2] + entries[1::2]  # the letters mixed, from 31 Dec 2026
    return new_idx_bytes(serial, [(ident, 1798675200 - 86400 * i, letter) for i, (ident, letter) in enumerate(entries)])


def txt_bytes(lines, steps=()) -> bytes:
    """A game's text: 0..3 description lines and 0..4 lines of the crackers' menu steps, at most
    50 characters each, already wrapped for the 6x8 font; at least one line in all."""
    lines, steps = list(lines), list(steps)
    if (len(lines) > 3 or len(steps) > 4 or not lines + steps
            or any(len(l) > 50 for l in lines + steps)):
        raise ValueError("a text is 0..3 description and 0..4 step lines of at most 50 characters")
    body = b"".join(ascii_text(l, 50) for l in lines + [""] * (3 - len(lines)))
    body += b"".join(ascii_text(l, 50) for l in steps + [""] * (4 - len(steps)))
    return b"MDCD" + struct.pack("<HBB", 2, len(lines), len(steps)) + body


def wrap_description(text: str):
    """Words to at most 3 lines of 50 characters; what does not fit is dropped."""
    return wrap_text(text, 3)


def wrap_steps(text: str):
    """The crackers' menu steps: words to at most 4 lines of 50 characters."""
    return wrap_text(text, 4)


def wrap_text(text: str, most: int):
    lines, line = [], ""
    for word in text.split():
        if len(line) + (1 if line else 0) + len(word) <= 50:
            line = f"{line} {word}" if line else word
        else:
            lines.append(line)
            line = word[:50]
    if line:
        lines.append(line)
    return lines[:most]


def set_bytes(disks) -> bytes:
    """A disk set: (data, label, writes) per disk, in the set's order."""
    if not 1 <= len(disks) <= 9:
        raise ValueError("a disk set has 1..9 disks")
    out = b"MDCS" + struct.pack("<HB", 1, len(disks)) + b"\0" * 9
    for data, label, writes in disks:
        out += struct.pack("<II", len(data), zlib.crc32(data)) + ascii_text(label, 20) + bytes([1 if writes else 0]) + b"\0" * 3
    return out


BUNDLE_KINDS = ("PIC", "PLY", "TXT", "MNU", "SET")
BUNDLE_GROUPS = (("GAME", 256), ("MENU", 64), ("SET", 1))  # BUNDLES.IDX's order


def bundle_bytes(group: int, number: int, files) -> bytes:
    """A bundle: (id, kind, data) per file, packed one by one (a .SET stays as it is)."""
    head = b"MDCB" + struct.pack("<HHBB6x", 1, len(files), group, number)
    directory, body = b"", b""
    for ident, kind, data in sorted(files, key=lambda f: (f[0], BUNDLE_KINDS.index(f[1]))):
        packer = zlib.compressobj(9, zlib.DEFLATED, -10, 9)
        packed, method = packer.compress(data) + packer.flush(), 1
        if kind == "SET" or len(packed) >= len(data):
            packed, method = data, 0
        directory += struct.pack("<IIHHIBBH", ident, 16 + 20 * len(files) + len(body), len(packed),
                                 len(data), zlib.crc32(data), BUNDLE_KINDS.index(kind), method, 0)
        body += packed
    return head + directory + body


def write_bundles(con: Path) -> int:
    """BUNDLES.IDX and the bundles, of the files the indexes in `con` list; how many bundles."""
    groups: dict = {}
    for letter in LETTERS:
        data = (con / "INDEX" / f"{letter}.IDX").read_bytes()
        for at in range(16, len(data), IDX_RECORD):
            game, menu, dset = (struct.unpack_from("<I", data, at + o)[0] for o in (0, 92, 100))
            for folder, ident, kind, crc_at in (("GAME", game, "PIC", 104), ("GAME", game, "PLY", 108),
                                                ("GAME", game, "TXT", 116), ("MENU", menu, "MNU", 120),
                                                ("DISK", dset, "SET", 124)):
                crc = struct.unpack_from("<I", data, at + crc_at)[0]
                if not crc:
                    continue
                key = (0, ident >> 24) if folder == "GAME" else (1, ident >> 26) if folder == "MENU" else (2, 0)
                groups.setdefault(key, {})[ident, kind] = (folder, crc)
    entries, made = b"", 0
    for group, (name, count) in enumerate(BUNDLE_GROUPS):
        for number in range(count):
            files = []
            for (ident, kind), (folder, crc) in groups.get((group, number), {}).items():
                path = item_path(con, folder, ident, kind)
                if not path.is_file():
                    continue  # the sample lists disk sets it does not write
                data = path.read_bytes()
                if zlib.crc32(data) != crc:
                    raise ValueError(f"{ident:08X}.{kind} is not the file its index lists")
                files.append((ident, kind, data))
            if not files:
                entries += bytes(12)
                continue
            data = bundle_bytes(group, number, files)
            crc, made = zlib.crc32(data), made + 1
            folder = con / "BUNDLE" / name / (f"{number:02X}" if count > 1 else "")
            folder.mkdir(parents=True, exist_ok=True)
            (folder / f"{crc:08X}.BND").write_bytes(data)
            entries += struct.pack("<IIHH", len(data), crc, len(files), 0)
    serial = struct.unpack_from("<I", (con / "CATALOG.BIN").read_bytes(), 8)[0]
    (con / "BUNDLES.IDX").write_bytes(b"MDCX" + struct.pack("<HHHHII12x", 1, len(entries) // 12, 12, 0, serial,
                                                            zlib.crc32(entries)) + entries)
    return made


def tunes_idx_bytes(tunes) -> bytes:
    """MUSIC/TUNES.IDX: (number, .YMR bytes, frames, name, author) per tune."""
    out = b"MDCU" + struct.pack("<HHH", 1, len(tunes), 80) + b"\0" * 6
    for n, ymr, frames, name, author in tunes:
        out += (struct.pack("<B3xIII", n, len(ymr), zlib.crc32(ymr), frames)
                + ascii_text(name, 32) + ascii_text(author, 32))
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--collection", type=Path, default=HOME / "mister_wkspc" / "colections-adaptation-multidevice")
    ap.add_argument("--shots", type=Path, default=Path("/Volumes/MacData/floppydb-mirror/shots"),
                    help="the collection's screenshot store (its MIRROR/shots)")
    ap.add_argument("--ym", type=Path, default=HOME / "mister_wkspc" / "YM")
    ap.add_argument("--letters", default="BT", help="the letters whose games get pictures")
    ap.add_argument("--out", type=Path, default=REPO / "build" / "sample")
    ap.add_argument("--serial", type=int, default=1, help="the catalogue's serial (CATALOG.BIN)")
    args = ap.parse_args()

    con = args.out / "console"
    for sub in ("INDEX", "GAME", "MENU", "MUSIC"):
        (con / sub).mkdir(parents=True, exist_ok=True)

    def shot(p: str):
        m = re.match(r"tools/dev/logs/([^/]+)/shots/(.+)", p or "")
        q = m and args.shots / m.group(1) / "shots" / m.group(2)
        return q if q and q.is_file() else None

    every = games(args.collection)
    by_letter: dict = {}
    for g in every:
        by_letter.setdefault(letter_of(g["title"]), []).append(g)
    over, skipped, menus_done, pictures = [], [], set(), 0
    menu_crc = {}

    def put(path: Path, data: bytes) -> int:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return zlib.crc32(data)

    def screen(path):
        try:
            return st_screen(path)
        except ValueError as err:
            skipped.append(str(err))
            return None
    for g in every:
        if letter_of(g["title"]) not in args.letters.upper():
            continue
        title = shot(g["title_shot"])
        conv = screen(title) if title else None
        if conv:
            ind, pal, n = conv
            g["crc_pic"] = put(item_path(con, "GAME", g["id"], "PIC"), pic_bytes(ind, pal, n))
            g["tile"] = tile_bytes(ind, pal)  # into its letter's page below
            g["flags"] |= 8; pictures += 1
            if n > 16:
                over.append((g["title"], "title", n))
        play = shot(g["play_shot"])
        conv = screen(play) if play and play != title else None
        if conv:
            ind, pal, n = conv
            g["crc_ply"] = put(item_path(con, "GAME", g["id"], "PLY"), pic_bytes(ind, pal, n))
            g["flags"] |= 16; pictures += 1
            if n > 16:
                over.append((g["title"], "play", n))
        menu = shot(g["menu_shot"])
        if menu and g["menu_id"] not in menus_done:
            conv = screen(menu)
            if conv:
                ind, pal, n = conv
                menu_crc[g["menu_id"]] = put(item_path(con, "MENU", g["menu_id"], "MNU"), pic_bytes(ind, pal, n))
                menus_done.add(g["menu_id"]); pictures += 1
                if n > 16:
                    over.append((g["disk"], "menu", n))
        if g["menu_id"] in menus_done:
            g["flags"] |= 32
            g["crc_mnu"] = menu_crc[g["menu_id"]]
    for letter, entries in by_letter.items():  # the tile pages, 8 games of the index each
        for first in range(0, len(entries), TILES_A_PAGE):
            page = entries[first:first + TILES_A_PAGE]
            if not any(g.get("tile") for g in page):
                continue
            crc = put(tile_page_path(con, letter, first // TILES_A_PAGE),
                      tile_page_bytes(letter, first, [(g["id"], g.get("tile")) for g in page]))
            for g in page:
                if g.get("tile"):
                    g["crc_til"] = crc
    indexes = {}
    for letter in LETTERS:
        indexes[letter] = idx_bytes(letter, by_letter.get(letter, []))
        (con / "INDEX" / f"{letter}.IDX").write_bytes(indexes[letter])
    tunes = []
    for n, rel in enumerate(TUNES, 1):
        name, author, frames, loop = ym_frames((args.ym / rel).read_bytes())
        ymr = ymr_bytes(name, author, frames, loop)
        (con / "MUSIC" / f"{n:02d}.YMR").write_bytes(ymr)
        tunes.append((n, ymr, len(frames), name, author))
    tunes_idx = tunes_idx_bytes(tunes)
    (con / "MUSIC" / "TUNES.IDX").write_bytes(tunes_idx)
    (con / "CATALOG.BIN").write_bytes(catalog_bytes(args.serial, int(time.time()), indexes, tunes_idx))
    (con / "NEW.IDX").write_bytes(sample_new_idx(con))
    write_bundles(con)
    with open(args.out / "over16.txt", "w") as f:
        for what, kind, n in over:
            f.write(f"{n}\t{kind}\t{what}\n")
    (args.out / "skipped.txt").write_text("".join(s + "\n" for s in skipped))
    print(f"{len(every)} games in {len(by_letter)} letters; {pictures} pictures for {args.letters}; "
          f"{len(over)} had more than 16 colours (over16.txt), {len(skipped)} skipped (skipped.txt); "
          f"{len(TUNES)} tunes -> {con}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
