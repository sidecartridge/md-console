"""tools/make_sample.py: the sample's formats, from synthetic data only (no game is in the repository).

A Hatari screenshot is made here (the 416x276 screen with its border, doubled), converted, and read
back from the bytes the RP will read; so are an index record and a tune.
"""
import os
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import make_sample as ms  # noqa: E402


def write_png(path: Path, w: int, h: int, pixel) -> None:
    """An 8-bit RGB PNG, filter 0 on every row."""
    raw = b"".join(b"\0" + bytes(c for x in range(w) for c in pixel(x, y)) for y in range(h))

    def chunk(t, body):
        return struct.pack(">I", len(body)) + t + body + struct.pack(">I", zlib.crc32(t + body))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


LV = [0, 36, 73, 109, 146, 182, 219, 255]


def st_colour(k: int):
    """A distinct ST colour per k (0..19), never white."""
    return (k % 8, (k * 3) % 8, (k * 5 + 1) % 7)


def picture(x: int, y: int, colours: int):
    """The synthetic ST picture: vertical bands of `colours` colours, white in the top-left 8x8."""
    if x < 8 and y < 8:
        return (7, 7, 7)
    return st_colour((x * colours) // 320)


def screenshot(path: Path, colours: int, border=True, scale=2) -> None:
    def px(x, y):
        x //= scale; y //= scale
        if border:
            if not (48 <= x < 368 and 29 <= y < 229):
                return (LV[1], LV[1], LV[1])
            x -= 48; y -= 29
        return tuple(LV[v] for v in picture(x, y, colours))
    w, h = (416, 276) if border else (320, 200)
    write_png(path, w * scale, h * scale, px)


class Pictures(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.tmp = Path(self.dir.name)

    def tearDown(self):
        self.dir.cleanup()

    def check_exact(self, border: bool):
        png = self.tmp / "shot.png"
        screenshot(png, 10, border=border)
        ind, pal, seen = ms.st_screen(png)
        self.assertEqual(seen, 11)  # ten bands and white
        self.assertEqual(pal[15], (7, 7, 7))
        for y in (0, 50, 199):
            for x in (0, 9, 100, 319):
                self.assertEqual(pal[ind[y * 320 + x]], picture(x, y, 10), (x, y))
        blob = ms.pic_bytes(ind, pal, seen)
        self.assertEqual(len(blob), 16 + 32 + 32000)
        magic, version, w, h, used, ground, quiet = struct.unpack("<4sHHHBBB", blob[:13])
        self.assertEqual((magic, version, w, h, used), (b"MDCP", 2, 320, 200, 11))
        self.assertEqual((ground, quiet), ms.palette_roles(pal))
        words = struct.unpack("<16H", blob[16:48])
        self.assertEqual(words[15], 0x777)
        # the RP's reading: the left pixel in the high nibble, a palette word per index
        for y, x in ((0, 0), (120, 33), (199, 318)):
            byte = blob[48 + (y * 320 + x) // 2]
            k = byte >> 4 if x % 2 == 0 else byte & 15
            r, g, b = picture(x, y, 10)
            self.assertEqual(words[k], (r << 8) | (g << 4) | b, (x, y))

    def test_bordered_screenshot(self):
        self.check_exact(border=True)

    def test_picture_alone(self):
        self.check_exact(border=False)

    def test_deeper_bottom_border(self):
        png = self.tmp / "deep.png"

        def px(x, y):
            x //= 2; y //= 2
            if not (48 <= x < 368 and 29 <= y < 229):
                return (0, 0, 0)
            return tuple(LV[v] for v in picture(x - 48, y - 29, 4))
        write_png(png, 832, 588, px)
        ind, pal, _ = ms.st_screen(png)
        self.assertEqual(pal[ind[100 * 320 + 200]], picture(200, 100, 4))

    def test_more_than_sixteen_colours(self):
        png = self.tmp / "many.png"
        screenshot(png, 20)
        ind, pal, seen = ms.st_screen(png)
        self.assertEqual(seen, 21)
        self.assertEqual(pal[15], (7, 7, 7))
        self.assertTrue(all(0 <= k < 16 for k in ind))

    def test_other_size_refused(self):
        png = self.tmp / "odd.png"
        write_png(png, 100, 100, lambda x, y: (0, 0, 0))
        with self.assertRaises(ValueError):
            ms.st_screen(png)

    def test_tile(self):
        png = self.tmp / "shot.png"
        screenshot(png, 8)
        ind, pal, _ = ms.st_screen(png)
        blob = ms.tile_bytes(ind, pal)
        self.assertEqual(len(blob), 16 + 1280 + 320)
        self.assertEqual(blob[:6], b"MDCT" + struct.pack("<H", 2))
        mask = blob[16 + 1280:]
        bits = [(mask[k // 8] >> (7 - k % 8)) & 1 for k in range(64 * 40)]
        self.assertIn(0, bits)
        self.assertIn(1, bits)

    def test_ghost_mask(self):
        # the darkest level is all ground but the dither's lowest threshold, the brightest all quiet
        dark = ms.ghost_mask([0] * (64 * 40))
        self.assertEqual(sum(bin(b).count("1") for b in dark), 64 * 40 // 16)
        self.assertEqual(ms.ghost_mask([15] * (64 * 40)), b"\xff" * 320)
        # the left pixel in bit 7, the dither's threshold at (x % 4, y % 4)
        one = [0] * (64 * 40)
        one[1] = 15
        # (0, 0) and (4, 0) have threshold 0, so even level 0 lights them
        self.assertEqual(ms.ghost_mask(one)[0], 0x80 | 0x40 | 0x08)
        # a level lights the dither cells below it: 29 g + 30 > 30 bayer
        for g in range(16):
            row = ms.ghost_mask([g] * (64 * 40))[:1]
            cells = [x for x in range(4) if row[0] & (0x80 >> x)]
            self.assertEqual(cells, [x for x in range(4) if 29 * g + 30 > 30 * ms.BAYER[x]], g)

    def test_palette_roles(self):
        # the RP's own grey palette (console_menu.c's k_grey) uses ground 0 and quiet 3
        grey = [(v, v, v) for v in (0, 1, 2, 3, 4, 5, 6, 2, 3, 4, 5, 6, 1, 2, 3, 7)]
        self.assertEqual(ms.palette_roles(grey), (0, 3))
        # the darkest of 1..14 beats 0; white (15) is never quiet
        pal = [(1, 1, 1)] + [(7, 7, 7)] * 14 + [(7, 7, 7)]
        pal[9] = (0, 0, 0)
        pal[4] = (3, 3, 3)
        self.assertEqual(ms.palette_roles(pal), (9, 4))
        # every entry the ground's colour: no quiet but white
        self.assertEqual(ms.palette_roles([(0, 0, 0)] * 15 + [(7, 7, 7)]), (0, 15))


class Index(unittest.TestCase):
    def test_letters_and_sorting(self):
        self.assertEqual(ms.letter_of("The Empire Strikes Back"), "E")
        self.assertEqual(ms.letter_of("A Question of Sport"), "Q")
        self.assertEqual(ms.letter_of("1943"), "0")
        self.assertEqual(ms.letter_of("!Bang"), "0")
        self.assertLess(ms.sort_key("The Empire"), ms.sort_key("Enduro"))

    def test_record(self):
        g = {"id": 0x12345678, "title": "Café Game", "publisher": "Ocean", "group": "DBUG",
             "disk": "DBUG/DBUG012.st", "year": 1990, "disks": 2, "flags": 2 | 4 | 8, "menu_id": 7}
        blob = ms.idx_bytes("C", [g])
        self.assertEqual(len(blob), 16 + 128)
        self.assertEqual(struct.unpack("<4sHHH", blob[:10]), (b"MDCI", 2, 1, 128))
        r = blob[16:]
        self.assertEqual(struct.unpack("<I", r[:4])[0], 0x12345678)
        self.assertEqual(r[4:44].rstrip(b"\0"), b"Cafe Game")
        self.assertEqual(r[68:87].rstrip(b"\0"), b"D-Bug 12")
        self.assertEqual(r[87], 1)  # the set's disk the game is on (layout 4)
        self.assertEqual(struct.unpack("<HBBI", r[88:96]), (1990, 2, 14, 7))


class Tunes(unittest.TestCase):
    def ym5(self, frames, interleaved=True):
        n = len(frames)
        regs = (bytes(frames[f][r] for r in range(16) for f in range(n)) if interleaved
                else b"".join(bytes(fr) for fr in frames))
        head = (b"YM5!LeOnArD!" + struct.pack(">IIHIHI", n, 1 if interleaved else 0, 0, 2000000, 50, 3)
                + struct.pack(">H", 0))
        return head + b"Name\0Author\0Comment\0" + regs + b"End!"

    def test_ym5_both_layouts(self):
        frames = [[(f * 16 + r) & 255 for r in range(16)] for f in range(5)]
        for inter in (True, False):
            name, author, out, loop = ms.ym_frames(self.ym5(frames, inter))
            self.assertEqual((name, author, loop), ("Name", "Author", 3))
            self.assertEqual(out, [bytes(fr[:14]) for fr in frames])

    def test_ymr(self):
        frames = [bytes(range(14))] * 3
        blob = ms.ymr_bytes("Tune", "Someone", frames, 1)
        self.assertEqual(len(blob), 80 + 3 * 14)
        self.assertEqual(struct.unpack("<4sHHII", blob[:16]), (b"MDCY", 1, 50, 3, 1))
        self.assertEqual(blob[16:48].rstrip(b"\0"), b"Tune")



class Layout(unittest.TestCase):
    """The published layout's writers (docs/content-layout.md); test_console_content.c reads
    what they write through the RP's reader."""

    def test_sizes(self):
        self.assertEqual(len(ms.idx_bytes("B", [])), 16)
        g = {"id": 1, "title": "T", "publisher": "", "group": "G", "disk": "G/D.st", "year": 0,
             "disks": 1, "flags": 2, "menu_id": 0}
        self.assertEqual(len(ms.idx_bytes("T", [g, g])), 16 + 2 * 128)
        self.assertEqual(len(ms.txt_bytes(["one"])), 358)
        self.assertEqual(len(ms.set_bytes([(b"x", "A", False)] * 3)), 16 + 3 * 32)
        self.assertEqual(len(ms.tunes_idx_bytes([])), 16)
        idx = {letter: ms.idx_bytes(letter, []) for letter in ms.LETTERS}
        self.assertEqual(len(ms.catalog_bytes(1, 0, idx, ms.tunes_idx_bytes([]))), 384)

    def test_description(self):
        lines = ms.wrap_description("word " * 40)
        self.assertEqual(len(lines), 3)
        self.assertTrue(all(len(line) <= 50 for line in lines))
        self.assertEqual(ms.wrap_description("Short."), ["Short."])
        with self.assertRaises(ValueError):
            ms.txt_bytes([])
        with self.assertRaises(ValueError):
            ms.txt_bytes(["x" * 51])
        # Steps only, and both: the counts in the header, the steps after 3 lines.
        data = ms.txt_bytes([], ["Press 1."])
        self.assertEqual(data[4:8], bytes([2, 0, 0, 1]))
        self.assertEqual(data[8 + 150:8 + 158], b"Press 1.")
        self.assertEqual(len(ms.wrap_steps("word " * 60)), 4)
        with self.assertRaises(ValueError):
            ms.txt_bytes(["a"], ["s"] * 5)

    def test_set_limits(self):
        with self.assertRaises(ValueError):
            ms.set_bytes([])
        with self.assertRaises(ValueError):
            ms.set_bytes([(b"x", "A", False)] * 10)


class Bundles(unittest.TestCase):
    def test_a_bundle_holds_its_files(self):
        files = [(0x5100BEEF, "TXT", b"t" * 358), (0x5100BEEF, "PIC", os.urandom(3000)), (0x51000001, "PIC", bytes(32048)),
                 (0x51000002, "SET", bytes(48))]
        data = ms.bundle_bytes(0, 0x51, files)
        self.assertEqual(data[:10], b"MDCB\1\0\4\0\0\x51")
        self.assertEqual(data, ms.bundle_bytes(0, 0x51, files[::-1]))  # the same files, the same bundle
        seen, end = [], 16 + 4 * 20
        for k in range(4):
            ident, at, packed, size, crc, kind, method, zero = struct.unpack_from("<IIHHIBBH", data, 16 + 20 * k)
            self.assertEqual((at, zero), (end, 0))
            raw = data[at:at + packed] if method == 0 else zlib.decompress(data[at:at + packed], -10)
            self.assertEqual((len(raw), zlib.crc32(raw)), (size, crc))
            self.assertIn((ident, ms.BUNDLE_KINDS[kind], raw), files)
            seen.append((ident, kind, method))
            end = at + packed
        self.assertEqual(end, len(data))
        self.assertEqual(seen, [(0x51000001, 0, 1), (0x51000002, 4, 0), (0x5100BEEF, 0, 0), (0x5100BEEF, 2, 1)])


if __name__ == "__main__":
    unittest.main()
