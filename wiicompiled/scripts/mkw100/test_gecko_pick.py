"""Tests of gecko_pick.py with made-up codes: python -m unittest test_gecko_pick (in this folder)."""

import ast
import json
import re
import subprocess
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


# The same codes as a text list and, without names, as a .gct. "Two writes" is cut into two pieces there;
# "No end" has no end mark, so it and what follows come out as one piece.
NAMED = """$Two writes
04009000 60000000
04009100 60000000
$No end
28001800 00000001
04009200 60000000
$After it
04009300 60000000
E0000000 80008000
$With a blank
2800XXXX 00000002
04001900 00000001
E0000000 80008000
"""
LINES = """04009000 60000000 04009100 60000000
28001800 00000001 04009200 60000000 04009300 60000000 E0000000 80008000
28001804 00000002 04001900 00000001 E0000000 80008000
04001A00 00000001"""


class GctTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.gct = self.folder / "list.gct"
        self.write(LINES)
        self.named = gecko.parse_text(NAMED, "names.txt")

    def write(self, lines):
        self.gct.write_bytes(bytes.fromhex("00D0C0DE00D0C0DE" + "".join(lines.split()) + "F000000000000000"))

    def read(self, names=()):
        return pick.read([self.gct], self.fail, names)

    def test_without_names(self):
        codes = self.read()
        self.assertEqual([len(c.lines) for c in codes], [1, 1, 4, 3, 1])
        self.assertTrue(all(c.nameless for c in codes))
        self.assertEqual(codes[2].name, "part 3 of list.gct")

    def test_names_join_the_pieces(self):
        codes = self.read(self.named)
        self.assertEqual([(c.name, len(c.lines), c.nameless) for c in codes], [
            ("Two writes", 2, False), ("No end", 2, False), ("After it", 2, False), ("With a blank", 3, False),
            ("part 5 of list.gct", 1, True)])
        self.assertEqual(codes[3].lines[0], (0x28001804, 2))  # the player's value, not the blank

    def test_nothing_is_lost_or_moved(self):
        whole = [line for c in self.read() for line in c.lines]
        self.assertEqual([line for c in self.read(self.named) for line in c.lines], whole)

    def test_a_piece_is_not_cut_for_half_a_match(self):
        codes = self.read([c for c in self.named if c.name == "No end"])  # what follows it has no name
        self.assertEqual([len(c.lines) for c in codes], [1, 1, 4, 3, 1])
        self.assertTrue(all(c.nameless for c in codes))

    def test_end_marks_do_not_matter(self):
        self.write(LINES.replace("04009100 60000000", "04009100 60000000 E0000000 80008000"))
        self.assertEqual([c.name for c in self.read(self.named)][:2], ["Two writes", "No end"])
        self.write(LINES.replace("04001900 00000001 E0000000 80008000\n04001A00 00000001", "04001900 00000001"))
        self.assertEqual([c.name for c in self.read(self.named)][-1], "With a blank")

    def test_text_list_in_the_same_folder(self):
        (self.folder / "names.txt").write_text(NAMED, encoding="utf-8")
        codes = pick.read([self.folder], self.fail)
        self.assertEqual(sum(c.nameless for c in codes), 1)
        self.assertEqual(sum(c.name == "Two writes" for c in codes), 1)

    def test_damaged_or_tiny_codes_give_no_name(self):
        self.assertEqual(pick.patterns(gecko.parse_text("$Cut off\n04009000 60000000\n04009100\n$All blank\nXXXXXXXX YYYYYYY1\n", "x")), [])

    def test_one_line_with_a_blank_value(self):
        self.write("04009000 12345678 28001800 00000001 04009200 60000000")
        names = gecko.parse_text("$Size\n04009000 XXXXXXXX\n$Button\n28001800 YYYYZZZZ\n", "x")
        self.assertEqual([c.name for c in self.read(names)], ["Size", "part 2 of list.gct"])

    def test_ticks_survive_the_names(self):
        pieces = self.read()
        joined = self.read(self.named)
        self.assertEqual(pick.ticked(joined, pieces), {n: "yes" for n in range(5)})
        self.assertEqual(pick.ticked(joined, [pieces[1], pieces[4]]), {0: "part", 4: "yes"})
        self.assertEqual(pick.ticked(pieces, joined), {n: "yes" for n in range(5)})  # and without names again
        self.assertEqual(pick.ticked(joined, [gecko.Code("Mine", "x", pieces[1].lines, nameless=True)]), {0: "part"})
        self.assertEqual(pick.ticked(joined, [gecko.Code("Mine", "x", [(0x04009000, 0x60000000)])]), {})

    def test_ticks_of_the_older_window(self):
        old = [gecko.Code(f"code at line {n}", "my-codes.txt", c.lines) for n, c in enumerate(self.read())]
        self.assertEqual(len(pick.ticked(self.read(), old)), 5)
        self.assertTrue(all(c.nameless for c in self.read(old)))  # such a name is none

    def test_own_names(self):
        codes = self.read(self.named)
        pick.give_own_names(codes, {pick.code_id(codes[0].lines): "Mine", pick.code_id(codes[4].lines): " "})
        self.assertEqual((codes[0].name, codes[0].listed_name), ("Mine", "Two writes"))
        self.assertTrue(codes[4].nameless)
        out = self.folder / "picked" / "my-codes.txt"
        pick.write_list(codes, {pick.code_id(codes[0].lines)}, out)
        self.assertIn("$Mine", out.read_text(encoding="utf-8"))

    def test_an_own_name_can_be_taken_away_again(self):
        codes = self.read()
        part = pick.code_id(codes[0].lines)
        listed = codes[0].name
        pick.give_own_names(codes, {part: "Mine"})
        out = self.folder / "picked" / "my-codes.txt"
        pick.write_list(codes, {part}, out)
        again = self.read(gecko.read_codes([out], self.fail))
        pick.give_own_names(again, {})
        self.assertEqual((again[0].name, again[0].listed_name), (listed, listed))

    def test_a_file_name_that_is_not_printable(self):
        odd = self.folder / "My\u00a0codes.gct"
        self.gct.rename(odd)
        out = self.folder / "list.json"
        subprocess.run([sys.executable, pick.__file__, "list", "--codes", str(odd), "--out", str(out)], check=True, capture_output=True)
        rows = json.loads(out.read_text(encoding="utf-8"))
        self.assertEqual(rows["gct"], [rows["codes"][0]["source"]])

    def test_what_a_piece_changes(self):
        game = gecko.load_game(None, None, [])
        tell = lambda text: pick.what_it_changes(gecko.analyse(gecko.parse_text("$x\n" + text, "x")[0], game),
                                                 ([0x80009000, 0x80009100], ["Item::Manager::Update", "zz"]))
        self.assertEqual(tell("04009010 60000000"), "changes items")
        self.assertEqual(tell("283457E2 00000400\n04009010 60000000\nE0000000 80008000"), "changes items, with a button")
        self.assertEqual(tell("04009110 60000000"), "changes the game's code (at 80009110)")
        self.assertEqual(tell("04001900 00000001"), "changes values while the game runs")


def reasons():
    """Every reason in gecko_to_kamek.py that can refuse a single code, with "1" for each filled-in value."""
    text = Path(gecko.__file__).read_text(encoding="utf-8")
    for node in ast.walk(ast.parse(text)):
        if isinstance(node, ast.Raise) and isinstance(node.exc, ast.Call) and node.exc.func.id == "CodeError":
            node = node.exc.args[0]
        elif isinstance(node, ast.Assign) and getattr(node.targets[0], "attr", "") == "problem":
            node = node.value
        elif isinstance(node, ast.Return) and isinstance(node.value, ast.JoinedStr) and "looks like" in ast.unparse(node):
            node = node.value
        else:
            continue
        for part in [node] + (node.values if isinstance(node, ast.BoolOp) else []):
            if isinstance(part, ast.JoinedStr):
                yield "".join(v.value if isinstance(v, ast.Constant) else "1" for v in part.values)
            elif isinstance(part, ast.Constant) and isinstance(part.value, str):
                yield part.value


class PlainTest(unittest.TestCase):
    def test_every_reason_has_a_plain_one(self):
        whole_file = re.compile(r"StaticR|\.gct file|too big|not for the PAL game")
        found = [r for r in reasons() if not whole_file.search(r)]
        self.assertGreater(len(found), 35)
        self.assertEqual([r for r in found if pick.plain_reason(r) == "can't be used by MKW100"], [])

    def test_plain_reasons_are_short_and_plain(self):
        for _, text in pick.PLAIN:
            self.assertLessEqual(len(text), 44, text)
            self.assertIsNone(re.search(r"0x|line \d|[0-9A-F]{8}", text))

    def row(self, text):
        return pick.describe(gecko.parse_text(text, "x"), gecko.load_game(None, None, []))[0]

    def test_both_reasons_are_in_the_row(self):
        row = self.row("$x\nC2000000 00000001\n60000000 00000000\n")
        self.assertEqual(row["plain"], "needs code from outside the game")
        self.assertIn("C2000000", row["why"])

    def test_blanks_with_stars(self):
        row = self.row("$x\n2834XXXX YYYYZZZZ\n04009000 60000000\n*Makes a sound\n*XYZ-activator\n")
        self.assertEqual((row["plain"], row["blanks"]), ("has blanks to fill in first", ["XYZ-activator"]))

    def test_blanks_with_values_below(self):
        row = self.row("My code\n04009000 0000VVVV\n28001800 0000MODE\nV Placeholder\n00 -your first Mii\n4A - your second\n"
                       "A code by someone\nMODE is 1 or 2\n\nOther\n04009100 60000000\n")
        self.assertEqual(row["blanks"], ["V Placeholder", "00 -your first Mii", "4A - your second", "MODE is 1 or 2"])

    def test_blanks_nobody_explains(self):
        self.assertEqual(self.row("$x\n0400900X 60000000\n*By someone\n")["blanks"], ["By someone"])
        self.assertEqual(self.row("$x\n0400900X 60000000\n")["blanks"], [])


if __name__ == "__main__":
    unittest.main()
