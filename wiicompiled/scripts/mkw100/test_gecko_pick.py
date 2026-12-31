"""Tests of gecko_pick.py with made-up codes: python -m unittest test_gecko_pick (in this folder)."""

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gecko_pick as pick  # noqa: E402
import gecko_to_kamek as gecko  # noqa: E402

LIST = """RMCP01
Test list

$First
04009000 60000000
*a note
$Clashes with the first
04009000 38600001
$To fill in
0400900C XXXXXXXX
$First again
04009000 60000000
$+ Data
04001900 00000001
"""


class PickTest(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.file = Path(self.folder.name) / "list.txt"
        self.file.write_text(LIST, encoding="utf-8")
        self.codes = pick.read([self.file], lambda _: None)

    def tearDown(self):
        self.folder.cleanup()

    def test_list(self):
        rows = pick.describe(self.codes, gecko.load_game(None, None, []))
        self.assertEqual([r["name"] for r in rows][:3], ["First", "Clashes with the first", "To fill in"])
        self.assertEqual(len(rows), 4)  # the same code twice is one
        self.assertTrue(rows[0]["works"] and rows[1]["works"])
        self.assertIn("First", rows[1]["clash"])
        self.assertFalse(rows[2]["works"])
        self.assertIn("blanks", rows[2]["why"])

    def test_write_and_read_back(self):
        out = Path(self.folder.name) / "picked" / "my-codes.txt"
        wanted = [self.codes[0], self.codes[3]]
        count = pick.write_list(self.codes, {pick.code_id(c.lines) for c in wanted}, out)
        back = gecko.read_codes([out], self.fail)
        self.assertEqual(count, 2)
        self.assertEqual([c.lines for c in back], [c.lines for c in wanted])
        self.assertEqual(back[0].name, "First")

    def test_picked_folder_is_not_read_with_its_parent(self):
        pick.write_list(self.codes, {pick.code_id(self.codes[0].lines)}, Path(self.folder.name) / "picked" / "my-codes.txt")
        self.assertEqual(len(pick.read([Path(self.folder.name)], lambda _: None)), 4)


if __name__ == "__main__":
    unittest.main()
