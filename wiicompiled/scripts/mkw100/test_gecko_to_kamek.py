#!/usr/bin/env python3
"""Tests for gecko_to_kamek.py on codes made for the tests (no game files needed)."""

import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import gecko_to_kamek as g  # noqa: E402

A = 0x80520000          # a made-up function in StaticR's code
B = 0x80520100
REPLACED = 0x80520200
CONTINUE = "60000000 00000000"


def game():
    image = g.Image()
    words = [0x38600000 + i for i in range(0x100)]
    image.parts.append((A, bytearray(struct.pack(f">{len(words)}I", *words))))
    return g.Game(starts=[A, B, REPLACED, 0x80520300], replaced={REPLACED: "Native"}, sites={B + 8: "array-sites.txt"},
                  image=image)


def code(text, name="test"):
    lines = [tuple(int(w, 16) for w in line.split()) for line in text.strip().splitlines()]
    return g.Code(name, "test.txt", lines)


def plan(text):
    return g.analyse(code(text), game())


class Chunk:
    """A chunk read back: module bytes, commands, the text part."""

    def __init__(self, data):
        _, _, self.bss, size, _, _, total, _ = struct.unpack_from(">8I", data)
        self.module, body = data[32:32 + size], data[32 + size:total]
        assert self.module[4:16] == g.MAGIC
        self.commands, at = [], 0
        while at < len(body):
            word, address = struct.unpack_from(">II", body, at)
            cid, at = word >> 24, at + 8
            relative = word & 0xFFFFFF != 0xFFFFFE
            arg = address if relative else struct.unpack_from(">I", body, at)[0]
            at += 0 if relative else 4
            self.commands.append((cid, word & 0xFFFFFF if relative else address, arg))
        hexes = lambda o, n=1: [int(self.module[o + 8 * i:o + 8 * i + 8], 16) for i in range(n)]
        text = hexes(16)[0]
        count = hexes(text)[0]
        pairs = hexes(text + 8, 2 * count)
        self.sites = list(zip(pairs[::2], pairs[1::2]))
        words_at = text + 8 + 16 * count
        self.no_code = hexes(words_at + 8, hexes(words_at)[0])
        size_at = words_at + 8 + 8 * len(self.no_code)
        size = hexes(size_at)[0]
        self.data = bytes.fromhex(self.module[size_at + 8:size_at + 8 + 2 * size].decode())
        n, actions, codes_at, actions_at = struct.unpack_from(">4I", self.data)
        self.codes = [struct.unpack_from(">4I", self.data, codes_at + 16 * i) for i in range(n)]
        self.actions = [struct.unpack_from(">4I", self.data, actions_at + 16 * i) for i in range(actions)]

    def words(self, address, n):
        return list(struct.unpack_from(f">{n}I", self.module, address - g.MODULE_BASE))


def build(*texts):
    gm = game()
    plans, refused = g.convert([code(t, f"code {i}") for i, t in enumerate(texts)], gm)
    assert not refused, refused
    return Chunk(g.build(plans, gm)[0])


class Reading(unittest.TestCase):
    def test_dollar_list(self):
        codes = g.parse_text("$One [me]\n04520000 60000000\n*a note\n\n$Two\n04520000 38600001\n", "x")
        self.assertEqual([(c.name, len(c.lines)) for c in codes], [("One [me]", 1), ("Two", 1)])

    def test_blocks(self):
        codes = g.parse_text("RMCP01\nMario Kart Wii\n\nOne\n04520000 60000000\na note\n\nTwo\n04520000 38600001\n", "x")
        self.assertEqual([c.name for c in codes], ["One", "Two"])

    def test_ini_takes_only_the_ticked_codes(self):
        text = "[Gecko]\n$One\n04520000 60000000\n$Two\n04520000 38600001\n[Gecko_Enabled]\n$Two\n[ActionReplay]\n$Three\n04520000 1\n"
        self.assertEqual([c.name for c in g.parse_text(text, "x")], ["Two"])

    def test_blanks_to_fill_in(self):
        c, = g.parse_text("$One\n2834XXXX YYYYZZZZ\n04520000 60000000\n", "x")
        with self.assertRaisesRegex(g.CodeError, "blanks"):
            g.analyse(c, game())

    def test_two_lists_in_one_block(self):
        c, = g.parse_text("One\n04520000 60000000\nor this:\n04520000 38600001\n", "x")
        self.assertIn("after a note", c.problem)

    def test_damaged_lines(self):
        good = "04520000 60000000\n"
        for bad in ("04520004", "04520004 6000000", "04520004 600000000", "0452000 60000000", "04520004 6000000Ox"):
            for text in (f"$One\n{bad}\n{good}", f"$One\n{good}{bad}\n", f"$One\n{bad}\n",
                         f"One\n{bad}\n{good}", f"One\n{good}{bad}\n", f"One\n{bad}\n", f"{bad}\n{good}"):
                with self.subTest(text=text):
                    c, = g.parse_text(text, "x")
                    self.assertRegex(c.problem or "", r"^line \d+ .*(cut off or damaged|more code lines)")

    def test_words_are_not_damaged_lines(self):
        for note in ("Facade", "by Me, 2012", "100 cc", "20 000 points", "Decade 2009", "[Me] v1.2"):
            with self.subTest(note=note):
                c, = g.parse_text(f"$One\n{note}\n04520000 60000000\n", "x")
                self.assertIsNone(c.problem)
                c, = g.parse_text(f"One\n{note}\n04520000 60000000\n{note}\n", "x")
                self.assertIsNone(c.problem)

    def test_another_region(self):
        with self.assertRaisesRegex(g.CodeError, "PAL"):
            g.parse_text("RMCE01\nMario Kart Wii\n\nOne\n04520000 60000000\n", "x")

    def test_words_are_no_game_ids(self):
        self.assertTrue(g.GAME_ID_LINE.match("RMCP01") and g.GAME_ID_LINE.match("RMCE01"))
        self.assertIsNone(g.GAME_ID_LINE.match("README"))

    def test_gct(self):
        body = "00D0C0DE00D0C0DE" "0452000060000000" "2833000000000001" "0433000000000001" "E000000080008000" "F000000000000000"
        codes = g.parse_gct(bytes.fromhex(body), "x.gct")
        self.assertEqual([len(c.lines) for c in codes], [1, 3])
        with self.assertRaises(g.CodeError):
            g.parse_gct(b"not a gct file at all...", "x.gct")

    def test_big_and_missing_files(self):
        with tempfile.TemporaryDirectory() as folder:
            Path(folder, "RMCJ01.txt").write_text("$One\n04520000 60000000\n")
            Path(folder, "mine.txt").write_text("$Two\n04520000 60000000\n")
            said = []
            self.assertEqual([c.name for c in g.read_codes([Path(folder)], said.append)], ["Two"])
            self.assertEqual(len(said), 1)


class Refusing(unittest.TestCase):
    def refused(self, text, why):
        with self.assertRaisesRegex(g.CodeError, why):
            plan(text)

    def test_whole_code_goes(self):
        text = "04520000 60000000\n0A000000 00000000"
        self.refused(text, "0A")
        plans, refused = g.convert([code(text)], game())
        self.assertEqual((plans, len(refused)), ([], 1))

    def test_reasons(self):
        self.refused("C2520000 00000002\n60000000 00000000", "incomplete")
        self.refused("04520200 60000000", "replaces")
        self.refused("04520108 60000000", "itself changes")
        self.refused("04520000 00000000", "not an instruction")
        self.refused("04520000 4BAE3200", "not game code")            # b 0x80003200
        self.refused("28330000 00000001\n02520002 00000001\nE0000000 80008000", "part of an instruction")
        self.refused("C2520000 00000001\n7C001FAC 00000000", "icbi")
        self.refused("0D006800 00000001", "0C")
        self.refused("48000000 80330000\nD2000000 00000001\n" + CONTINUE, "only known while")
        self.refused("C2330000 00000001\n" + CONTINUE, "not game code")

    def test_hardware_and_nowhere(self):
        self.refused("42000000 CC000000\n04008000 00000001", "hardware")
        self.refused("42000000 70000000\n04008000 00000001", "not memory")

    def test_hook_that_leaves_its_lines(self):
        self.refused("C2520000 00000001\n48001000 00000000", "outside its own lines")
        self.refused("C2520000 00000001\n00000000 00000000", "would run the word 00000000")

    def test_store_into_code(self):
        self.refused("C2520000 00000003\n3D808052 38600000\n906C0100 7C0004AC\n60000000 00000000", "stores into game code")

    def test_call_that_is_not_a_function(self):
        self.refused("C2520000 00000003\n3D808052 618C0104\n7D8903A6 4E800421\n60000000 00000000", "not the start")


class Building(unittest.TestCase):
    def test_plain_writes(self):
        chunk = build("04520000 60000000\n0252000A 00010007\n04330000 00000005")
        self.assertIn((g.WRITE[4], A, 0x60000000), chunk.commands)
        self.assertIn((g.WRITE[2], A + 0xA, 7), chunk.commands)
        self.assertIn((g.WRITE[2], A + 0xC, 7), chunk.commands)
        self.assertEqual([c[1] for c in chunk.commands if c[1] == 0x80330000], [])  # bss: only while running
        self.assertEqual([a[1] for a in chunk.actions], [g.SKIP, g.SKIP])

    def test_later_write_wins(self):
        chunk = build("04520000 60000000\n04520000 38600005")
        self.assertEqual(chunk.commands, [(g.WRITE[4], A, 0x38600005)])

    def test_hook(self):
        chunk = build("C2520010 00000002\n38600001 38800002\n60000000 00000000")
        (cid, address, at), = chunk.commands
        self.assertEqual((cid, address), (g.BRANCH, A + 0x10))
        words = chunk.words(at, 4)
        self.assertEqual(words[:3], [0x38600001, 0x38800002, 0x60000000])
        self.assertEqual(g.branch_target(words[3], at + 12), A + 0x14)

    def test_hook_with_data(self):
        # bl over two words of data, then mflr r12: the address of the data, without a call.
        chunk = build("C2520000 00000004\n4800000D 12345678\n00000000 7D8802A6\n806C0000 60000000\n60000000 00000000")
        at = chunk.commands[0][2]
        words = chunk.words(at, 12)
        stub = g.branch_target(words[0], at)
        self.assertEqual(stub, at + 32)
        self.assertEqual(words[8:11], [0x3D800000 | (at + 4) >> 16, 0x618C0000 | (at + 4) & 0xFFFF, 0x7D8803A6])
        self.assertEqual(g.branch_target(words[11], stub + 12), at + 16)

    def test_button_activated(self):
        chunk = build("28330000 00000100\n04520000 60000000\nC2520020 00000001\n60000000 00000000\nE0000000 80008000")
        self.assertEqual(chunk.commands, [])
        self.assertEqual(chunk.sites[0], (A, 0x60000000))
        address, word = chunk.sites[1]
        self.assertEqual(address, A + 0x20)
        self.assertEqual([a[1:] for a in chunk.actions], [(g.HOOK, A + 0x20, word)])
        self.assertGreaterEqual(g.branch_target(word, address), g.MODULE_BASE)

    def test_end_of_condition(self):
        p = plan("28330000 00000100\n04330010 00000001\nE2000001 00000000\n04520000 60000000")
        self.assertEqual([w.conditional for w in p.writes], [False])
        p = plan("28330000 00000100\n04330010 00000001\nE2100000 00000000\n04520000 60000000\nE0000000 80008000")
        self.assertEqual([w.conditional for w in p.writes], [True])

    def test_search(self):
        text = "F6000001 80528100\n38600004 38600005\n14000004 60000000\nE0000000 80008000"
        p = plan(text)
        self.assertEqual([(w.address, w.value, w.conditional) for w in p.writes], [(A + 0x14, 0x60000000, False)])
        self.assertEqual(p.code.lines[0], (0xF6000301, A + 0x10))
        with self.assertRaisesRegex(g.CodeError, "doesn't have there"):
            plan(text.replace("38600005", "38600009"))

    def test_checksum_hook(self):
        # Two half words after the hooked instruction: 3860 ^ 0001.
        good = 0x3860 ^ 0x0001
        p = plan(f"F2520000 02{good:04X}01\n60000000 00000000")
        self.assertEqual((p.writes[0].kind, p.writes[0].address), ("hook", A))
        with self.assertRaisesRegex(g.CodeError, "another version"):
            plan("F2520000 02123401\n60000000 00000000")

    def test_routine(self):
        chunk = build("C0000000 00000001\n38600001 4E800020")
        (cid, seed, at), = chunk.commands
        self.assertEqual(cid, g.BRANCH)
        self.assertEqual(chunk.words(at, 2), [0x38600001, 0x4E800020])
        self.assertEqual(g.branch_target(chunk.words(g.MODULE_BASE + seed, 1)[0], g.MODULE_BASE + seed), at)
        self.assertEqual([a[1:3] for a in chunk.actions], [(g.CALL, at)])

    def test_data_words(self):
        # bl over; two data words that look like an instruction and one that can't be; over: mflr r4
        chunk = build("C2520000 00000004\n48000011 3F800000\n11111100 00000000\n7C8802A6 60000000\n60000000 00000000")
        first = min(chunk.no_code)
        self.assertEqual(chunk.no_code, [first, first + 4, first + 8])
        self.assertEqual(chunk.words(first, 2), [0x3F800000, 0x11111100])
        # The same with a routine there: it stays code.
        chunk = build("C2520000 00000003\n4800000D 38600001\n4E800020 7C8802A6\n60000000 00000000")
        self.assertEqual(chunk.no_code, [])

    def test_lists_go_in_as_they_are(self):
        text = "20330000 00000001\nCC000000 00000000\n80000001 00000010\nA8000008 00000003\n04330004 00000001\nE0000000 80008000"
        chunk = build(text, "04330008 00000002")
        self.assertEqual([c[1] for c in chunk.codes], [6, 1])
        at, lines, name_at, length = chunk.codes[0]
        self.assertEqual(chunk.data[at:at + 8 * lines].hex().upper(), "".join(text.split()))
        self.assertEqual(chunk.data[name_at:name_at + length], b"code 0")
        self.assertGreaterEqual(chunk.bss, len(chunk.data))

    def test_conflicts(self):
        gm = game()
        codes = [code("04520000 60000000", "first"), code("04520000 38600001", "second"), code("04520000 60000000", "same")]
        plans, refused = g.convert(codes, gm)
        self.assertEqual([p.code.name for p in plans], ["first", "same"])
        self.assertIn('"first"', refused[0][1])

    def test_unused_function(self):
        gm = game()
        words = [0x60000000] * 0x100
        words[(REPLACED - A) // 4] = 0x4BFFFF01  # the replaced function calls B, and nothing else does
        gm.image.parts[0][1][:] = struct.pack(">256I", *words)
        gm.unused = g.find_unused(gm)
        self.assertEqual(gm.unused, {B})
        with self.assertRaisesRegex(g.CodeError, "never runs"):
            g.analyse(code("04520110 60000000"), gm)
        words[0] = 0x48000101  # now A calls it too
        gm.image.parts[0][1][:] = struct.pack(">256I", *words)
        self.assertEqual(g.find_unused(gm), set())

    def test_other_region(self):
        hook = "C2520000 00000001\n{} 00000000"
        switch = "20330000 00000001\n04520000 38000001\nE0000000 80008000\n20330000 00000002\n04520000 {}\nE0000000 80008000"
        self.assertIs(plan(hook.format("38600000")).fits, True)
        self.assertIs(plan(switch.format("38600000")).fits, True)
        self.assertIsNone(plan("04520000 60000000").fits)
        wrong = [code(hook.format("38800000"), "a"), code(switch.format("7C800038"), "b")]
        plans, _ = g.convert([wrong[0]], game())
        self.assertIn("another region", plans[0].notes[0])
        self.assertEqual(g.doubtful_lists(plans), [])
        both = [g.analyse(c, game()) for c in wrong]
        self.assertEqual(g.doubtful_lists(both), ["test.txt"])
        self.assertEqual(g.doubtful_lists(both + [plan(hook.format("38600000"))]), [])


if __name__ == "__main__":
    unittest.main(verbosity=1)
