"""tools/dev/swd.py's quiet and resume against a model of the app's loop.

The model is the quiet branch of emul.c's main loop: the app gets a pass
after every single write or read of the probe, the worst moment for both."""
import contextlib
import io
import os
import re
import sys
import unittest
from unittest import mock

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.path.insert(0, os.path.join(ROOT, "tools", "dev"))
import swd  # noqa: E402

QUIET, ACK = 0x20001000, 0x20001004


class App:
    def __init__(self, passes=True):
        self.mem = {QUIET: 0, ACK: 0}
        self.downloading = True
        self.passes = passes  # False: busy in one long pass

    def loop(self):
        if not self.passes:
            return
        if self.mem[QUIET]:
            if not self.mem[ACK]:
                self.downloading = False  # console_net_stop()
                self.mem[ACK] = 1
        else:
            self.downloading = True  # the menu fetches its next file

    def openocd(self, *commands, **_):
        for c in commands:
            m = re.fullmatch(r"mww (0x[0-9a-f]+) (\d+)", c)
            if m:
                self.mem[int(m[1], 16)] = int(m[2])
                self.loop()
        return ""

    def read_words(self, addresses):
        self.loop()
        return [self.mem[a] for a in addresses]


class Quiet(unittest.TestCase):
    def setUp(self):
        self.app = App()
        clock = iter(range(1000))
        for p in (
            mock.patch.object(swd, "openocd", self.app.openocd),
            mock.patch.object(swd, "read_words", lambda a: self.app.read_words(a)),
            mock.patch.object(swd, "elf_symbols", lambda *_: {
                "consoleQuiet": (QUIET, 4), "consoleQuietAck": (ACK, 4)}),
            mock.patch.object(swd.time, "sleep", lambda _: None),
            mock.patch.object(swd.time, "time", lambda: next(clock)),
        ):
            p.start()
            self.addCleanup(p.stop)

    def quiet(self):
        with contextlib.redirect_stdout(io.StringIO()):
            return swd.quiet_card("x.elf")

    def test_quiet_stops_the_download(self):
        self.quiet()
        self.assertFalse(self.app.downloading)

    def test_resume_leaves_no_answer(self):
        self.quiet()
        swd.unquiet_card("x.elf")
        self.assertEqual(self.app.mem, {QUIET: 0, ACK: 0})
        self.app.loop()
        self.assertTrue(self.app.downloading)

    def test_quiet_again_after_resume(self):
        self.quiet()
        swd.unquiet_card("x.elf")
        self.app.loop()
        self.quiet()
        self.assertFalse(self.app.downloading)

    def test_an_old_answer_is_not_believed(self):
        self.app.mem[ACK] = 1
        self.quiet()
        self.assertFalse(self.app.downloading)

    def test_an_old_answer_from_a_busy_app_is_an_error(self):
        self.app.mem[ACK] = 1
        self.app.passes = False
        with self.assertRaises(swd.SwdError):
            self.quiet()


if __name__ == "__main__":
    unittest.main()
