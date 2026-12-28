import importlib
import json
import os
import tempfile
import unittest
from pathlib import Path


class BriefTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        os.environ["X4_BRIEF_DIR"] = self.dir.name + "/private"
        os.environ["X4_STORE_DIR"] = self.dir.name + "/store"
        import x4brief
        self.x = importlib.reload(x4brief)
        self.x.HOME.mkdir()
        (self.x.HOME / "code").write_text("abcdefghjkmnpqrstuvw")

    def tearDown(self):
        self.dir.cleanup()

    def test_round_trip_and_tampering(self):
        code = self.x.read_code()
        blob = self.x.seal(code, b"hello")
        self.assertEqual(self.x.unseal(code, blob), b"hello")
        bad = bytearray(blob)
        bad[-1] ^= 1
        with self.assertRaises(Exception):
            self.x.unseal(code, bytes(bad))
        with self.assertRaises(Exception):
            self.x.unseal("z" * 20, blob)

    def test_limits(self):
        w = self.x.widget("a", {"type": "list", "title": "T" * 99, "rows": [{"l": "é" * 20, "t": "x" * 200}] * 8})
        self.assertEqual(len(w["title"]), 24)
        self.assertEqual(len(w["rows"]), 5)
        self.assertEqual(w["more"], 3)
        self.assertEqual(w["rows"][0]["l"], "é" * 6)
        self.assertEqual(len(w["rows"][0]["t"]), 80)
        for bad in (("A", {"type": "text"}), ("../x", {"type": "text"}), ("a", {"type": "chart"})):
            with self.assertRaises(ValueError):
                self.x.widget(*bad)

    def test_order_expiry_size_and_build(self):
        self.x.set_widget("zebra", {"type": "text", "text": "z"}, 1)
        self.x.set_widget("tasks", {"type": "text", "text": "t"}, 1)
        self.x.set_widget("agenda", {"type": "text", "text": "a"}, 1)
        self.x.set_widget("gone", {"type": "text", "text": "g"}, -1)
        self.x.set_headline("Hi", 1)
        brief = self.x.assemble()
        self.assertEqual([w["id"] for w in brief["widgets"]], ["agenda", "tasks", "zebra"])
        self.assertEqual(brief["headline"], "Hi")
        self.assertTrue(self.x.build())
        self.assertFalse(self.x.build())  # unchanged, so not rewritten
        code = self.x.read_code()
        self.assertEqual(json.loads(self.x.unseal(code, self.x.file_of(code).read_bytes()))["headline"], "Hi")
        for i in range(8):
            self.x.set_widget(f"big{i}", {"type": "text", "detail": "word " * 2000}, 1)
        self.assertLessEqual(len(self.x.dump(self.x.assemble())), self.x.MAX_JSON)

    def test_due(self):
        from datetime import datetime
        from zoneinfo import ZoneInfo
        at = lambda h, m: datetime(2026, 12, 28, h, m, tzinfo=ZoneInfo("America/Chicago")).timestamp()
        self.assertFalse(self.x.due(at(5, 30)))
        self.assertTrue(self.x.due(at(5, 45)))
        (self.x.HOME / "at").write_text("0700")
        self.assertFalse(self.x.due(at(6, 0)))
        (self.x.HOME / "last-run").write_text("2026-12-28")
        self.assertFalse(self.x.due(at(9, 0)))


if __name__ == "__main__":
    unittest.main()
