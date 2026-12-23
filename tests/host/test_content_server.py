"""tools/dev/content_server.py: each knob and each failure, fetched from this computer.

The server runs on a free port over a folder of synthetic files; the log goes to a temporary file.
"""
import http.client
import os
import socket
import sys
import tempfile
import time
import unittest
from pathlib import Path

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools", "dev"))
import content_server as cs  # noqa: E402

DATA = bytes(range(256)) * 32  # 8 KB


class ContentServer(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        root = Path(cls.dir.name) / "root"
        (root / "console" / "INDEX").mkdir(parents=True)
        (root / "console" / "INDEX" / "B.IDX").write_bytes(DATA)
        (Path(cls.dir.name) / "outside.txt").write_text("secret")
        cls.knobs = cs.Knobs()
        cls.server = cs.serve(root, "127.0.0.1", 0, cls.knobs, Path(cls.dir.name) / "log.txt", echo=False)
        cls.port = cls.server.server_address[1]

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown(); cls.server.server_close()
        cls.dir.cleanup()

    def setUp(self):
        self.get("/_knobs?latency=0&kbps=0&first_byte=0&drop=0&fail=")

    def get(self, path, timeout=10, headers=None):
        """(status, body, seconds); the body as far as it came."""
        t0 = time.monotonic()
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=timeout)
        c.request("GET", path)
        r = c.getresponse()
        if headers is not None:
            headers.update(r.getheaders())
        try:
            body = r.read()
        except http.client.IncompleteRead as e:
            body = e.partial
        c.close()
        return r.status, body, time.monotonic() - t0

    def test_file(self):
        status, body, _ = self.get("/console/INDEX/B.IDX")
        self.assertEqual((status, body), (200, DATA))

    def test_latency(self):
        self.get("/_knobs?latency=300")
        _, body, t = self.get("/console/INDEX/B.IDX")
        self.assertEqual(body, DATA)
        self.assertGreaterEqual(t, 0.3)

    def test_bandwidth(self):
        self.get("/_knobs?kbps=16")  # 8 KB at 16 KB/s: about half a second
        _, body, t = self.get("/console/INDEX/B.IDX")
        self.assertEqual(body, DATA)
        self.assertGreaterEqual(t, 0.4)
        self.assertLess(t, 2.0)

    def test_first_byte(self):
        self.get("/_knobs?first_byte=400")
        _, body, t = self.get("/console/INDEX/B.IDX")
        self.assertEqual(body, DATA)
        self.assertGreaterEqual(t, 0.4)

    def test_drop_rate(self):
        self.get("/_knobs?drop=1")
        status, body, _ = self.get("/console/INDEX/B.IDX")
        self.assertEqual(status, 200)
        self.assertEqual(body, DATA[:len(DATA) // 2])

    def test_failures(self):
        self.assertEqual(self.get("/_404/console/INDEX/B.IDX")[0], 404)
        self.assertEqual(self.get("/_500/console/INDEX/B.IDX")[0], 500)
        status, body, _ = self.get("/_html200/console/INDEX/B.IDX")
        self.assertEqual(status, 200)
        self.assertTrue(body.startswith(b"<!DOCTYPE html>"))
        for prefix in ("_truncated", "_drop"):
            status, body, _ = self.get(f"/{prefix}/console/INDEX/B.IDX")
            self.assertEqual((status, body), (200, DATA[:len(DATA) // 2]), prefix)

    def test_stall(self):
        with self.assertRaises(socket.timeout):
            self.get("/_stall/console/INDEX/B.IDX", timeout=1)

    def test_slow(self):
        _, body, t = self.get("/_slow/console/INDEX/B.IDX")  # 8 KB at 4 KB/s, the first KB at once
        self.assertEqual(body, DATA)
        self.assertGreaterEqual(t, 1.6)

    def test_missing_and_outside(self):
        self.assertEqual(self.get("/console/INDEX/Q.IDX")[0], 404)
        self.assertEqual(self.get("/../outside.txt")[0], 404)
        self.assertEqual(self.get("/%2e%2e/outside.txt")[0], 404)

    def test_knobs_answer(self):
        _, body, _ = self.get("/_knobs?latency=5&kbps=7")
        self.assertEqual(body, b"latency=5 kbps=7 first_byte=0 drop=0.0 fail=\n")

    def test_redirect(self):
        h = {}
        status, body, _ = self.get("/_redirect/console/INDEX/B.IDX", headers=h)
        self.assertEqual((status, body, h["Location"]), (302, b"", "/console/INDEX/B.IDX"))
        self.assertEqual(self.get(h["Location"])[1], DATA)

    def test_chunked(self):
        h = {}
        status, body, _ = self.get("/_chunked/console/INDEX/B.IDX", headers=h)
        self.assertEqual((status, body, h["Transfer-Encoding"]), (200, DATA, "chunked"))

    def test_fail_knob(self):
        # every plain path fails as its prefix would, for a client whose paths are fixed
        self.get("/_knobs?fail=404")
        self.assertEqual(self.get("/console/INDEX/B.IDX")[0], 404)
        self.get("/_knobs?fail=drop")
        self.assertEqual(self.get("/console/INDEX/B.IDX")[1], DATA[:len(DATA) // 2])
        # a redirect goes to the file as it is, past the knob
        self.get("/_knobs?fail=redirect")
        h = {}
        status, _, _ = self.get("/console/INDEX/B.IDX", headers=h)
        self.assertEqual((status, h["Location"]), (302, "/_direct/console/INDEX/B.IDX"))
        self.assertEqual(self.get(h["Location"])[:2], (200, DATA))
        # an unknown failure is refused; an empty one ends it
        self.assertEqual(self.get("/_knobs?fail=nonsense")[0], 400)
        self.get("/_knobs?fail=")
        self.assertEqual(self.get("/console/INDEX/B.IDX")[:2], (200, DATA))


if __name__ == "__main__":
    unittest.main()
