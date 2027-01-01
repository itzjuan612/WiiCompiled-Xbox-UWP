#!/usr/bin/env python3
"""Turn a player's own PAL Mario Kart Wii Gecko codes into a Kamek chunk for translate-mod.

MKW100 is the game translated ahead of time: nothing at run time can execute PowerPC code, so a code
that changes game code has to be there when the game is built. This script reads the usual code lists
(Dolphin .ini, Ocarina/"$Name" text lists, .gct), checks every code, and writes one raw Kamek chunk
(translate-mod --code-pul <chunk>, module base 0x81800000):

  * C2/C4 blocks and C0 routines become module code; the hook becomes a Branch;
  * unconditional writes into game code (00/02/04/06/08/C6) become Write8/16/32 or Branch patches;
  * writes into game code inside a condition (button-activated ones) become run-time patch sites: the
    translator compiles the game's instruction and every word the code can put there
    (Translator.Core.Mods.RuntimePatchSites), and the code picks one while the game runs;
  * the code lists themselves go into the chunk as text (ASCII hex, so the translator can't take them
    for instructions) and runtime/src/hle/gecko_codes.cpp runs them once per frame, as a console's
    code handler does. It skips the lines that were built in and never writes to translated code.

A code list is untrusted input. Each code is checked on its own and taken whole or refused whole, with
the reason. Nothing from a code list is ever copied into MKW100's repository.

    python -I gecko_to_kamek.py --codes MyCodes.txt --map projects/mkwii/MAP.txt \
        --natives runtime/src --out Code.pul --report gecko_codes.json

Type meanings follow the public code handler (Dolphin's docs/codehandler.s). docs/mkw100/gecko-codes.md
explains the result for players.
"""

from __future__ import annotations

import argparse
import bisect
import json
import re
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path

GAME_ID = "RMCP01"
MODULE_BASE = 0x81800000
MAGIC = b"MKW100GECKO1"
MASK32 = 0xFFFFFFFF
NOP = 0x60000000

# A list bigger than this is not a code list.
MAX_FILE_BYTES = 4 * 1024 * 1024
MAX_LINES_PER_CODE = 0x4000
MAX_WRITES_PER_LINE = 0x10000      # a fill or serial write covers at most this many elements
MAX_MODULE_BYTES = 0x100000

# Executable sections (first translated function .. section end) and everything the disc loads, PAL.
CODE_RANGES = ((0x80004000, 0x80006460), (0x800072C0, 0x80244DE0), (0x805103B4, 0x8088F400))
FIRST_FUNCTION = 0x80005F34        # below it .init holds no translated function
# Data the game's files put in memory: a fixed write there is also made once before the game starts.
LOADED_DATA = ((0x80006460, 0x800072C0), (0x80244DE0, 0x802A4040), (0x80384C00, 0x80385FC0),
               (0x80386FA0, 0x80389140), (0x8088F400, 0x808DD3D4))
RAM = ((0x80000000, 0x81800000), (0x90000000, 0x94000000))
UNCACHED = 0x40000000
# The runtime keeps things of its own here (Kamek digest, MKW100's array shadows sit above RAM).
RESERVED = ((0x800017B0, 0x800017C4),)
HANDLER_DATA = (0x80001808, 0x800018C8)  # Gecko registers and repeat/return blocks


class CodeError(Exception):
    """Why a whole code is refused."""


def kind_of(a: int) -> int:
    """The type of a code line: without the ba/po bit and the address bit, which types from F0 don't have."""
    return a >> 24 & (0xFE if a >> 28 == 0xF else 0xEE)


def in_ranges(a: int, ranges) -> bool:
    return any(lo <= a < hi for lo, hi in ranges)


def is_code(a: int) -> bool:
    return in_ranges(a, CODE_RANGES)


def sx(v: int, bits: int) -> int:
    v &= (1 << bits) - 1
    return v - (1 << bits) if v >> (bits - 1) else v


# --- reading the lists ---------------------------------------------------------------------------


@dataclass
class Code:
    name: str
    source: str
    lines: list = field(default_factory=list)  # (word, word)
    problem: str | None = None
    nameless: bool = False  # a piece of a .gct, which holds no names
    remarks: list = field(default_factory=list)  # the list's own text about the code
    shape: list = field(default_factory=list)  # the lines as written, blanks included ("2834XXXX YYYY0000")


HEX8 = re.compile(r"^[0-9A-Fa-f]{8}$")
TOKEN8 = re.compile(r"^[0-9A-Za-z?]{8}$")
GAME_ID_LINE = re.compile(r"^R[A-Z0-9]{2}[A-Z](?=.?\d)[0-9A-Z]{2}$")  # RMCP01, but not README


def code_line(text: str):
    """(words, None) for a code line, (None, text) for one with blanks to fill in, else None."""
    parts = text.split()
    if len(parts) < 2:
        return None
    a, b = parts[0], parts[1]
    if HEX8.match(a) and HEX8.match(b):
        return (int(a, 16), int(b, 16)), None
    # XXXX, YYYY and the like stand for values the player picks. Ordinary words are not code lines:
    # one of the two has to start like a code or be all hex.
    if TOKEN8.match(a) and TOKEN8.match(b):
        hexish = lambda t: HEX8.match(t) or re.match(r"^[0-9A-F]{2}[0-9A-Z?]{6}$", t) and re.search(r"\d", t)
        if hexish(a) and (hexish(b) or b.upper() == b) or HEX8.match(b) and a.upper() == a:
            return None, f"{a} {b}"
    return None


def broken_line(text: str, number: int):
    """Why this is a damaged code line (cut off, a wrong digit), or None for a name or a note."""
    if code_line(text):
        return None
    parts = text.split()
    all_hex = all(re.match(r"^[0-9A-Fa-f]+$", p) for p in parts)
    # "Facade" and "20 000" are no code lines: that takes a part with a digit, about as long as a code word.
    half = all_hex and any(len(p) >= 6 and re.search(r"\d", p) for p in parts)
    typo = len(parts) == 2 and any(HEX8.match(p) for p in parts) and all(
        6 <= len(p) <= 10 and re.search(r"\d", p) and re.match(r"^[0-9A-Za-z?]+$", p) for p in parts)
    if half or typo:
        return f'line {number} ("{text[:40]}") looks like a code line that is cut off or damaged'
    return None


def check_game_id(ident: str, where: str) -> None:
    if ident.upper()[:4] != GAME_ID[:4]:
        raise CodeError(f"{where} is for {ident}, not for the PAL game ({GAME_ID}); codes of another "
                        "region would change the wrong places")


def decode_text(data: bytes) -> str:
    if data[:2] in (b"\xff\xfe", b"\xfe\xff"):
        return data.decode("utf-16", "replace")
    return data.decode("utf-8-sig", "replace")


def parse_text(text: str, source: str) -> list[Code]:
    lines = text.splitlines()
    for line in lines[:3]:
        if GAME_ID_LINE.match(line.strip()):
            check_game_id(line.strip(), f"the list {source}")
    if any(re.match(r"^\s*\[Gecko\]\s*$", line, re.I) for line in lines):
        return parse_ini(lines, source)
    if any(line.lstrip().startswith("$") for line in lines):
        return parse_dollar(lines, source)
    return parse_blocks(lines, source)


def add_line(code: Code, parsed, number: int) -> None:
    words, blank = parsed
    code.shape.append(blank.upper() if blank else "%08X %08X" % words)
    if blank:
        code.problem = code.problem or (f'line {number} ("{blank}") has blanks to fill in: replace the letters '
                                        "with the values the code's notes ask for")
    else:
        code.lines.append(words)


def parse_dollar(lines, source, enabled=None) -> list[Code]:
    """$Name / hex lines / *notes, as Dolphin and most code managers write them."""
    codes: list[Code] = []
    for number, raw in enumerate(lines, 1):
        text = raw.strip()
        if text.startswith("$") or text.startswith("+$"):
            codes.append(Code(text.lstrip("+$").strip() or f"code at line {number}", source))
        elif not text or text[0] in "*#;[" or not codes:
            if codes and text.startswith("*"):
                codes[-1].remarks.append(text.lstrip("* "))
            continue
        elif parsed := code_line(text):
            add_line(codes[-1], parsed, number)
            continue
        elif codes[-1].lines and codes[-1].problem is None:
            codes[-1].problem = broken_line(text, number) or (
                f'line {number} ("{text[:40]}") is neither a code line nor a note (notes start with *)')
        elif codes[-1].problem is None:
            codes[-1].problem = broken_line(text, number)  # before the first good line: a description, or damage
        if codes and text and text[0] not in "$+*#;[":
            codes[-1].remarks.append(text)
    if enabled is not None:
        codes = [c for c in codes if c.name in enabled]
    return [c for c in codes if c.lines or c.problem]


def parse_ini(lines, source) -> list[Code]:
    section, gecko, enabled = "", [], None
    for raw in lines:
        head = re.match(r"^\s*\[([^\]]+)\]\s*$", raw)
        if head:
            section = head.group(1).lower()
            if section == "gecko_enabled":
                enabled = set()
            gecko.append("")
            continue
        gecko.append(raw if section == "gecko" else "")
        if section == "gecko_enabled" and raw.strip().startswith("$"):
            enabled.add(raw.strip()[1:].strip())
    # Dolphin runs only the codes ticked in [Gecko_Enabled]. A file without that section is a plain list.
    return parse_dollar(gecko, source, enabled)


def parse_blocks(lines, source) -> list[Code]:
    """Blocks split by empty lines: a name, the hex lines, then notes."""
    codes: list[Code] = []
    block: list[tuple[int, str]] = []

    def finish() -> None:
        parsed = [(number, text, code_line(text)) for number, text in block]
        first = next((i for i, p in enumerate(parsed) if p[2]), None)
        block.clear()
        damage = next(filter(None, (broken_line(text, number) for number, text, _ in parsed[:first])), None)
        if first is None and damage is None:
            return
        named = parsed[0][2] is None and broken_line(parsed[0][1], parsed[0][0]) is None
        code = Code(parsed[0][1].lstrip("*") if named else f"code at line {parsed[0][0]}", source, problem=damage)
        if first is None:
            codes.append(code)
            return
        ended = False
        for number, text, line in parsed[first:]:
            if line is None:
                if not ended:  # right after the code lines; further down, notes may name an address
                    code.problem = code.problem or broken_line(text, number)
                ended = True
                code.remarks.append(text)
            elif ended:
                # Often "to turn it off use these lines instead": joining them would be wrong.
                code.problem = code.problem or (f"line {number}: more code lines after a note in the same block; "
                                                "split them into separate codes with an empty line and a name")
            else:
                add_line(code, line, number)
        codes.append(code)

    for number, raw in enumerate(lines, 1):
        text = raw.strip()
        if text:
            block.append((number, text))
        else:
            finish()
    finish()
    return codes


def parse_gct(data: bytes, source: str) -> list[Code]:
    if len(data) % 8 or len(data) < 16 or data[:8] != bytes.fromhex("00D0C0DE00D0C0DE"):
        raise CodeError(f"{source} is not a .gct file (no 00D0C0DE header, or cut short)")
    words = struct.unpack(f">{len(data) // 4}I", data)
    pairs = list(zip(words[2::2], words[3::2]))
    # A .gct has no names: cut it where nothing carries over from one line to the next.
    codes: list[Code] = []
    current: list = []
    i, start = 0, 0
    clean, depth = True, 0
    while i < len(pairs):
        a, _ = pairs[i]
        if a >> 24 == 0xF0:
            break
        size = statement_size(pairs, i)
        kind = kind_of(a)
        if a >> 28 in (2, 3) or kind == 0xF6:
            depth += 0 if a >> 28 < 4 and a & 1 and depth else 1
        elif a >> 28 in (4, 5, 6, 7, 8, 9, 0xA, 0xB) or kind in (0xCC, 0xCE):
            clean = False
        current += pairs[i:i + size]
        if kind == 0xE0:
            clean, depth = True, 0
        elif kind == 0xE2:
            depth = max(0, depth - (a & 0x1F))
        i += size
        if clean and depth == 0:
            codes.append(Code(f"code at line {start + 1}", source, current, nameless=True))
            current, start = [], i
    if current:
        codes.append(Code(f"code at line {start + 1}", source, current, nameless=True))
    return codes


def read_codes(paths: list[Path], log) -> list[Code]:
    files: list[Path] = []
    for p in paths:
        files += sorted(f for f in p.iterdir() if f.suffix.lower() in (".txt", ".ini", ".gct")) if p.is_dir() else [p]
    codes: list[Code] = []
    for f in files:
        try:
            if f.stat().st_size > MAX_FILE_BYTES:
                raise CodeError(f"{f.name} is too big for a code list")
            if GAME_ID_LINE.match(f.stem):
                check_game_id(f.stem, f"the file {f.name}")
            data = f.read_bytes()
            codes += parse_gct(data, f.name) if data[:4] == b"\x00\xd0\xc0\xde" or f.suffix.lower() == ".gct" \
                else parse_text(decode_text(data), f.name)
        except CodeError as error:
            log(f"REFUSED the whole file: {error}")
    return codes


# --- the structure of a code ----------------------------------------------------------------------


def statement_size(lines, i: int) -> int:
    """How many 8-byte lines the statement at line i takes, payload included."""
    a, b = lines[i]
    kind = kind_of(a)
    if kind == 0x06:
        size = 1 + (b + 7) // 8
    elif kind == 0x08:
        size = 2
    elif kind in (0xC0, 0xC2, 0xC4):
        size = 1 + b
    elif kind in (0xF2, 0xF4):
        size = 1 + (b & 0xFF)
    elif kind == 0xF6:
        size = 1 + (a & 0xFF)
    else:
        size = 1
    if size > MAX_LINES_PER_CODE or i + size > len(lines):
        raise CodeError(f"line {i + 1} ({a:08X} {b:08X}) announces {size - 1} more line(s) than the code has: "
                        "it is incomplete")
    return size


UNSUPPORTED = {
    0x0A: "write type 0A", 0x0C: "write type 0C", 0x0E: "write type 0E",
    0x6A: "flow type 6A", 0x6C: "flow type 6C", 0x6E: "flow type 6E",
    0x8E: "register type 8E", 0xC8: "type C8", 0xCA: "type CA",
    0xE4: "type E4", 0xE6: "type E6", 0xE8: "type E8", 0xEA: "type EA", 0xEC: "type EC", 0xEE: "type EE",
    0xF8: "type F8", 0xFA: "type FA", 0xFC: "type FC", 0xFE: "type FE",
}


# --- the player's own game files --------------------------------------------------------------------


REL_BASE = 0x805102E0  # projects/mkwii/recomp.yml


class Image:
    """The code and data the disc loads, linked as in the running game (RelFile.cs does the same)."""

    def __init__(self) -> None:
        self.parts: list[tuple[int, bytearray]] = []

    def word(self, a: int) -> int | None:
        for start, data in self.parts:
            if start <= a and a + 4 <= start + len(data):
                return struct.unpack_from(">I", data, a - start)[0]
        return None

    def search(self, start: int, end: int, words: list[int]) -> int | None:
        """The first place from start to end (inclusive) with these words, as type F6 looks for it."""
        needle = struct.pack(f">{len(words)}I", *words)
        for base, data in sorted(self.parts, key=lambda p: p[0]):
            at = data.find(needle, max(0, start - base))
            while at >= 0 and base + at <= end:
                if (base + at) % 4 == 0:
                    return base + at
                at = data.find(needle, at + 1)
        return None


def load_image(dol_path: Path, rel_path: Path) -> Image:
    image = Image()
    dol = dol_path.read_bytes()
    offsets, addresses, sizes = (struct.unpack_from(">18I", dol, k) for k in (0, 0x48, 0x90))
    for offset, address, size in zip(offsets, addresses, sizes):
        if size:
            image.parts.append((address, bytearray(dol[offset:offset + size])))

    rel = bytearray(rel_path.read_bytes())
    u32 = lambda at: struct.unpack_from(">I", rel, at)[0]
    count, table = u32(0x0C), u32(0x10)
    imports, import_size, bss_align = u32(0x28), u32(0x2C), u32(0x44) or 0x20
    sections = [(u32(table + 8 * i) & ~1, u32(table + 8 * i + 4)) for i in range(count)]
    bss = (len(rel) + 0x3F & ~0x1F) + bss_align - 1 & ~(bss_align - 1)
    where = []
    for offset, size in sections:
        if offset == 0 and size:
            where.append(REL_BASE + bss)
            bss += size
        else:
            where.append(REL_BASE + offset)
    raw = bytes(rel)
    module_id = u32(0)
    for at in range(imports, imports + import_size, 8):
        module, entry = struct.unpack_from(">II", raw, at)
        place = 0
        while True:
            skip, kind, section, addend = struct.unpack_from(">HBBI", raw, entry)
            entry += 8
            if kind == 203:
                break
            if kind == 202:
                place = sections[section][0]
                continue
            place += skip
            if kind in (0, 201, 204):
                continue
            to = addend if module == 0 else where[section] + addend & MASK32
            if module not in (0, module_id):
                raise CodeError("StaticR.rel is not the one of the PAL game")
            if kind == 1:
                struct.pack_into(">I", rel, place, to)
            elif kind in (3, 4):
                struct.pack_into(">H", rel, place, to & 0xFFFF)
            elif kind == 5:
                struct.pack_into(">H", rel, place, to >> 16)
            elif kind == 6:
                struct.pack_into(">H", rel, place, to + 0x8000 >> 16 & 0xFFFF)
            elif kind in (2, 10):
                value = to if kind == 2 else to - (REL_BASE + place)
                struct.pack_into(">I", rel, place, u32(place) & ~0x03FFFFFC | value & 0x03FFFFFC)
            elif kind in (7, 8, 9, 11, 12, 13):
                value = to if kind < 10 else to - (REL_BASE + place)
                struct.pack_into(">I", rel, place, u32(place) & ~0xFFFC | value & 0xFFFC)
            else:
                raise CodeError(f"StaticR.rel has a relocation of an unknown kind ({kind})")
    for offset, size in sections:
        if offset and size:
            image.parts.append((REL_BASE + offset, rel[offset:offset + size]))
    return image


def resolve(lines: list, image: Image | None) -> list:
    """The same list with what depends only on the game's own bytes worked out here.

    F6 (search) becomes the form the code handler itself rewrites it to after a hit (0x300 set, the
    address in the second word); F2/F4 (a hook with a checksum over the game's code) becomes C2.
    MKW100's handler knows no other form of F6: at run time the game's code isn't there to search.
    """
    lines = list(lines)
    po = None
    i = 0
    while i < len(lines):
        a, b = lines[i]
        size, kind = statement_size(lines, i), kind_of(a)
        where = f"line {i + 1} ({a:08X} {b:08X})"
        if kind in (0xF2, 0xF4, 0xF6) and image is None:
            raise CodeError(f"{where} looks for a pattern in the game's code, which needs the game files (--dol, --rel)")
        if kind == 0xF6:
            if a & 0x300:
                raise CodeError(f"{where} is a search that has already run on some console")
            words = [w for k in range(i + 1, i + size) for w in lines[k]]
            if not words:
                raise CodeError(f"{where} searches for nothing")
            start, end = b & 0xFFFF0000, (b << 16 & MASK32) - 4 * len(words)
            if start == 0x80000000:
                start = 0x80003000
            found = image.search(start, end, words)
            if found is None:
                raise CodeError(f"{where} looks for code that the PAL game doesn't have there")
            if not is_code(found):
                raise CodeError(f"{where} finds data (0x{found:08X}), which may have changed when the code runs")
            lines[i] = (a | 0x300, found)
            po = found
        elif kind == 0xE0:
            po = (b & 0xFFFF) << 16 or po
        elif kind in (0xF2, 0xF4):
            # F2: ba, F4: po. NN half words, before (negative) or after the hooked instruction.
            base = 0x80000000 if kind == 0xF2 else po
            if base is None:
                raise CodeError(f"{where} hooks a place that is only known while the game runs")
            at = base + (a & 0x01FFFFFC)
            half = sx(b >> 24, 8)
            total = 0
            for k in range(abs(half)):
                place = at + 4 + 2 * k if half > 0 else at + 2 * half + 2 * k
                word = image.word(place & ~3)
                if word is None:
                    raise CodeError(f"{where} checks bytes outside the game's code")
                total ^= word >> (0 if place & 2 else 16) & 0xFFFF
            if total != b >> 8 & 0xFFFF:
                raise CodeError(f"{where} was made for another version of the game (its checksum doesn't match)")
            lines[i] = ((0xC2 if kind == 0xF2 else 0xD2) << 24 | a & 0x01FFFFFF, b & 0xFF)
        i += size
    return lines


# --- PowerPC ---------------------------------------------------------------------------------------

# What translator/src/Translator.Core/Lifting/PpcLifter.cs translates, by primary opcode and, for the
# extended ones, by extended opcode. A word outside this stops the build, so the code is refused here.
PRIMARY = {7, 8, 10, 11, 12, 13, 14, 15, 16, 18, 20, 21, 23, 24, 25, 26, 27, 28, 29,
           *range(32, 56), 56, 57, 60, 61}
XO4 = {0, 32, 40, 64, 72, 96, 136, 264, 528, 560, 592, 624}
XO19 = {0, 16, 33, 129, 150, 193, 225, 257, 289, 417, 449, 528}
XO31 = {0, 4, 8, 10, 11, 19, 20, 23, 24, 26, 28, 32, 40, 54, 55, 60, 75, 86, 87, 104, 119, 124, 136, 138, 144,
        150, 151, 183, 200, 202, 215, 232, 234, 235, 246, 247, 266, 278, 279, 284, 311, 316, 339, 343, 371, 375,
        407, 412, 439, 444, 459, 467, 470, 476, 491, 512, 533, 534, 535, 536, 567, 597, 598, 599, 631, 661, 662,
        663, 695, 725, 727, 759, 790, 792, 824, 854, 918, 922, 954, 982, 983, 1014}
XO59 = {18, 20, 21, 24, 25, 28, 29, 30, 31}
XO63 = {0, 12, 14, 15, 18, 20, 21, 23, 25, 26, 28, 29, 30, 31, 32, 38, 40, 64, 70, 72, 134, 136, 264, 583, 711}
SPR_OK = {1, 8, 9, 268, 269, *range(912, 920)}  # XER, LR, CTR, time base, GQRs


def translatable(w: int) -> bool:
    op, xo = w >> 26, w >> 1 & 0x3FF
    if op == 19:
        return xo in XO19
    if op == 31:
        if xo in (339, 467):
            return (w >> 16 & 31 | (w >> 11 & 31) << 5) in SPR_OK
        return xo in XO31 or xo & 0x1FF in XO31 and xo & 0x1FF in (8, 10, 40, 104, 136, 138, 200, 202, 232, 234, 235,
                                                                   266, 459, 491)
    if op == 59:
        return xo & 31 in XO59
    if op == 63:
        return xo in XO63 or xo & 31 in (18, 20, 21, 23, 25, 28, 29, 30, 31)
    if op == 4:
        return xo in XO4 or xo & 31 in (10, 11, 12, 13, 14, 15, 18, 20, 21, 23, 24, 25, 26, 28, 29, 30, 31) or (
            xo & 63 in (6, 7, 38, 39))
    return op in PRIMARY


def branch_target(w: int, at: int) -> int | None:
    """Where a direct branch goes; None for anything else."""
    if w >> 26 == 18:
        return ((0 if w & 2 else at) + sx(w & 0x03FFFFFC, 26)) & MASK32
    if w >> 26 == 16:
        return ((0 if w & 2 else at) + sx(w & 0xFFFC, 16)) & MASK32
    return None


def always(w: int) -> bool:
    return (w >> 21 & 0x14) == 0x14  # BO: branch always


def encode_branch(at: int, to: int, link: bool = False) -> int:
    delta = to - at
    if delta & 3 or not -0x2000000 <= delta < 0x2000000:
        raise CodeError(f"a branch from 0x{at:08X} to 0x{to:08X} is too far")
    return 0x48000000 | delta & 0x03FFFFFC | int(link)


@dataclass
class Game:
    """What the checks know about the game and MKW100."""
    starts: list = field(default_factory=list)       # function starts, sorted (MAP.txt)
    replaced: dict = field(default_factory=dict)     # function start -> native that replaces it
    wrapped: dict = field(default_factory=dict)      # function start -> native that wraps it
    sites: dict = field(default_factory=dict)        # instruction -> MKW100 table that rewrites it
    image: Image | None = None                       # the player's main.dol and StaticR.rel
    unused: set = field(default_factory=set)         # function starts nothing calls any more (find_unused)

    def function(self, a: int) -> int | None:
        i = bisect.bisect_right(self.starts, a) - 1
        return self.starts[i] if i >= 0 and is_code(a) and a >= FIRST_FUNCTION else None

    def is_start(self, a: int) -> bool:
        i = bisect.bisect_left(self.starts, a)
        return i < len(self.starts) and self.starts[i] == a


def load_game(map_path: Path | None, natives: Path | None, sites: list[Path]) -> Game:
    game = Game()
    if map_path:
        starts = {int(m.group(1), 16) for m in
                  re.finditer(r"^([0-9a-fA-F]{8})\s", map_path.read_text("utf-8", "replace"), re.M)}
        game.starts = sorted(a for a in starts if is_code(a) and a >= FIRST_FUNCTION)
    if natives:
        macro = re.compile(r"^\s*(REGISTER_NATIVE_(?:FUNCTION|FUNCTION_AS|REPLACEMENT_AS|WRAPPER_AS)|PPC_NATIVE_OVERRIDE\w*)"
                           r"\(\s*(?:0x)?([0-9A-Fa-f]{8})\s*,\s*(\w+)", re.M)
        for f in sorted(natives.rglob("*.cpp")):
            for kind, address, name in macro.findall(f.read_text("utf-8", "replace")):
                (game.wrapped if "WRAPPER" in kind else game.replaced)[int(address, 16)] = name
    for path in sites:
        for line in path.read_text("utf-8", "replace").splitlines():
            fields = line.split("#")[0].split()
            # Sites in a pack's own code (profile=...) are not in the base game.
            if fields and fields[0].startswith("0x") and not any(t.startswith("profile=") for t in fields):
                game.sites[int(fields[0], 16)] = path.name
    return game


# PADRead's own helper, which it calls through a pointer in data.
PAD_MAKE_STATUS = {0x801AFBF0}


def find_unused(game: Game) -> set[int]:
    """Functions that only functions MKW100 replaces used to call, so they never run (the console's own
    controller driver, for one): called or pointed to by those alone."""
    starts, users = set(game.starts), {}
    for base, data in game.image.parts:
        words = struct.unpack_from(f">{len(data) // 4}I", data)
        code, regs = is_code(base), {}
        for i, w in enumerate(words):
            if w in starts:
                users.setdefault(w, set()).add(None)  # a pointer in data: anyone may use it
            if not code:
                continue
            op, found = w >> 26, None
            if op == 18:
                found = branch_target(w, base + 4 * i)
            elif op == 15 and not w >> 16 & 31:
                regs[w >> 21 & 31] = (w & 0xFFFF) << 16
            elif op == 14 and w >> 16 & 31 in regs:
                found = regs[w >> 16 & 31] + sx(w & 0xFFFF, 16) & MASK32
            elif op == 24 and w >> 21 & 31 in regs:
                found = regs[w >> 21 & 31] | w & 0xFFFF
            if found in starts:
                users.setdefault(found, set()).add(game.function(base + 4 * i))
    # What can run: everything nobody is known to use (it may be reached some other way), what data points
    # to, and what those use in turn.
    uses: dict = {}
    for f, by in users.items():
        for user in by:
            uses.setdefault(user, set()).add(f)
    todo = [None, *(f for f in game.starts if f not in users)]
    runs = set()
    while todo:
        f = todo.pop()
        if f not in runs and f not in game.replaced and f not in PAD_MAKE_STATUS:
            runs.add(f)
            todo += uses.get(f, ())
    return starts - runs - set(game.replaced)


def check_target(game: Game, a: int, what: str, call: bool) -> None:
    """A place in the game that code jumps to or calls has to exist as translated code."""
    if a & 3 or not is_code(a) or a < FIRST_FUNCTION:
        raise CodeError(f"{what} goes to 0x{a:08X}, which is not game code (code written into free memory "
                        "while the game runs can't be translated)")
    if call and game.starts and not game.is_start(a):
        raise CodeError(f"{what} calls 0x{a:08X}, which is not the start of a function of the PAL game")
    start = game.function(a)
    if start is not None and start != a and start in game.replaced:
        raise CodeError(f"{what} goes into the middle of a function MKW100 replaces ({game.replaced[start]})")


def takes_address(words: list[int], t: int) -> bool:
    """Whether a bl to words[t] is there for its return address: `bl over; data; over: mflr rN`."""
    if words[t] & 0xFC1FFFFF != 0x7C0802A6:
        return False
    after = words[t + 1] if t + 1 < len(words) else 0
    # A real subroutine saves LR on the stack.
    return not (words[t] >> 21 & 31 == 0 and after >> 16 in (0x9001, 0x9421))


def is_routine(words: list[int], first: int, end: int) -> set[int]:
    """The words a routine in words[first:end] runs, or none if that isn't code that returns."""
    seen: set[int] = set()
    todo = [first]
    while todo:
        i = todo.pop()
        while i not in seen:
            if not first <= i < end or words[i] == 0 or not translatable(words[i]):
                return set()
            seen.add(i)
            w = words[i]
            target = branch_target(w, 4 * i)
            if target is not None and not w & 1:
                todo.append(target // 4)
                if w >> 26 == 18 or always(w):
                    break
            elif w >> 26 == 19 and (w >> 1 & 0x3FF) in (16, 528) and not w & 1 and always(w):
                break
            i += 1
    return seen


def prepare_block(words: list[int], base: int, game: Game, back: int | None, what: str,
                  data: list[int] | None = None) -> list[int]:
    """Check one C2/C0 block and return the words to put at `base`.

    data: gets the addresses of the words that are not code.

    back: the address after the hook for C2/C4 (the last word becomes the branch back, as the code
    handler writes it), None for C0, which returns with blr.
    """
    words = list(words)
    if not words:
        raise CodeError(f"{what} is empty")
    if back is not None:
        words[-1] = encode_branch(base + 4 * (len(words) - 1), back)
    end = base + 4 * len(words)
    out = list(words)

    # Follow every path from the first word: only what can run has to be instructions, the rest is data.
    seen: set[int] = set()
    todo = [0]
    while todo:
        i = todo.pop()
        while i not in seen:
            if i >= len(words):
                raise CodeError(f"{what} runs past its own end")
            seen.add(i)
            w, at = words[i], base + 4 * i
            if back is not None and i == len(words) - 1:
                break
            if w == 0 or not translatable(w):
                raise CodeError(f"{what} would run the word {w:08X} (line {i // 2 + 2}), which MKW100 can't translate")
            if w >> 26 == 31 and (w >> 1 & 0x3FF) == 982:
                raise CodeError(f"{what} writes new code while the game runs (icbi)")
            target = branch_target(w, at)
            if target is not None:
                link = bool(w & 1)
                if base <= target < end:
                    todo.append((target - base) // 4)
                    if link and takes_address(words, (target - base) // 4):
                        break
                elif w & 2:
                    check_target(game, target, what, link)
                else:
                    raise CodeError(f"{what} branches outside its own lines, to a place that depends on where the "
                                    "code handler put it")
                if w >> 26 == 18 and not link or w >> 26 == 16 and not link and always(w):
                    break
            elif w >> 26 == 19 and (w >> 1 & 0x3FF) in (16, 528) and not w & 1 and always(w):
                break  # blr, bctr
            i += 1

    check_constants(words, seen, game, what)

    # `bl over; data; over: mflr rN` takes the address of what follows the bl. The translator takes a
    # bl for a call that comes back, so it becomes `b stub; stub: lis rN / ori rN / mtlr rN / b over+4`:
    # the same registers and LR (the block's address is fixed now), as plain control flow.
    code = set(seen)
    for i in sorted(seen):
        w, at = words[i], base + 4 * i
        target = branch_target(w, at) if w >> 26 == 18 and w & 3 == 1 else None
        if target is None or not base <= target < end:
            continue
        t = (target - base) // 4
        if not takes_address(words, t):
            continue
        code |= is_routine(words, i + 1, t)  # a routine whose address is passed on, not data
        rn = words[t] >> 21 & 31
        stub = base + 4 * len(out)
        address = at + 4
        out[i] = encode_branch(at, stub)
        # r0 can't be the source of an addi, so lis/ori.
        out += [0x3C000000 | rn << 21 | address >> 16, 0x60000000 | rn << 21 | rn << 16 | address & 0xFFFF,
                0x7C0803A6 | rn << 21, encode_branch(stub + 12, target + 4)]
    if data is not None:
        data += [base + 4 * i for i in range(len(words)) if i not in code]
    return out


def check_constants(words: list[int], seen: set[int], game: Game, what: str) -> None:
    """Follow lis/ori/addi constants in a straight line: calls through CTR/LR to fixed addresses must land
    on real functions, and a store to a fixed address must not be a store into game code."""
    regs: dict[int, int] = {}
    ctr = lr = None
    for i, w in enumerate(words):
        if i not in seen:
            regs, ctr, lr = {}, None, None
            continue
        op, rd, ra, imm = w >> 26, w >> 21 & 31, w >> 16 & 31, w & 0xFFFF
        if op == 15:
            base = 0 if ra == 0 else regs.get(ra)
            if base is None:
                regs.pop(rd, None)
            else:
                regs[rd] = (base + (imm << 16)) & MASK32
        elif op == 14:
            base = 0 if ra == 0 else regs.get(ra)
            if base is None:
                regs.pop(rd, None)
            else:
                regs[rd] = (base + sx(imm, 16)) & MASK32
        elif op in (24, 25):
            if rd in regs:
                regs[ra] = regs[rd] | (imm << 16 if op == 25 else imm)
            else:
                regs.pop(ra, None)
        elif op in (36, 37, 38, 39, 44, 45, 47, 52, 53, 54, 55):
            if ra and ra in regs:
                address = regs[ra] + sx(imm, 16) & MASK32
                if is_code(address & ~UNCACHED):
                    raise CodeError(f"{what} stores into game code (0x{address:08X}) while the game runs")
            if op in (37, 39, 45, 53, 55):
                regs.pop(ra, None)
        elif op == 31 and (w >> 1 & 0x3FF) == 467:
            spr = w >> 16 & 31 | (w >> 11 & 31) << 5
            if spr == 9:
                ctr = regs.get(rd)
            elif spr == 8:
                lr = regs.get(rd)
        elif op == 19 and (w >> 1 & 0x3FF) in (16, 528):
            target = ctr if (w >> 1 & 0x3FF) == 528 else lr
            if target is not None:
                check_target(game, target & ~3, what, bool(w & 1))
            if w & 1:
                regs = {r: v for r, v in regs.items() if r >= 13}
                ctr = lr = None
        elif op in (18, 16):
            if w & 1:
                regs = {r: v for r, v in regs.items() if r >= 13}
                ctr = lr = None
        elif op in (10, 11):
            pass
        elif op == 31:
            xo = w >> 1 & 0x3FF
            if xo in (0, 32, 151, 183, 215, 247, 407, 439, 54, 86, 246, 278, 470, 598, 854, 982, 1014, 144, 535, 663):
                pass
            elif xo in (24, 26, 28, 60, 124, 284, 316, 412, 444, 476, 536, 792, 824, 922, 954):
                if xo == 444 and rd == (w >> 11 & 31) and rd in regs:
                    regs[ra] = regs[rd]
                else:
                    regs.pop(ra, None)
            else:
                regs.pop(rd, None)
        elif op in (20, 21, 23, 26, 27, 28, 29):
            regs.pop(ra, None)
        elif op == 46:
            for r in range(rd, 32):
                regs.pop(r, None)
        elif op in (7, 8, 12, 13, 32, 33, 34, 35, 40, 41, 42, 43):
            regs.pop(rd, None)
        # Where paths join a register may hold something else.
        if any(branch_target(words[j], 4 * j) == 4 * (i + 1) for j in seen):
            regs, ctr, lr = {}, None, None


# --- walking one code -----------------------------------------------------------------------------


@dataclass
class CodeWrite:
    """One write into game code: 1, 2 or 4 bytes, or a hook/branch."""
    line: int
    address: int
    size: int
    value: int = 0
    kind: str = "write"            # write, hook (C2/C4), branch (C6)
    conditional: bool = False
    block: list | None = None
    target: int = 0
    link: bool = False


@dataclass
class Plan:
    """What one accepted code needs."""
    code: Code
    writes: list = field(default_factory=list)    # CodeWrite
    routines: list = field(default_factory=list)  # (line, words) C0
    data: list = field(default_factory=list)      # (address, size, value) fixed, unconditional, once at boot
    types: set = field(default_factory=set)
    notes: list = field(default_factory=list)
    fits: bool | None = None  # fits_game()


def analyse(code: Code, game: Game) -> Plan:
    """Walk one code as the code handler would, keeping what is certain. Raises CodeError."""
    if code.problem:
        raise CodeError(code.problem)
    code.lines = lines = resolve(code.lines, game.image)
    plan = Plan(code)
    if len(lines) > MAX_LINES_PER_CODE:
        raise CodeError("far too long for one code")
    kinds = []
    i = 0
    while i < len(lines):
        kinds.append((i, statement_size(lines, i)))
        i += kinds[-1][1]
    present = {kind_of(lines[i][0]) for i, _ in kinds}
    for kind in sorted(present):
        if kind in UNSUPPORTED:
            raise CodeError(f"uses {UNSUPPORTED[kind]}, which MKW100's code handler doesn't have")

    jumps = bool(present & {0x64, 0x66, 0x68})
    loops = 0x60 in present
    moves_ba = bool(present & {0x40, 0x42, 0x44, 0x46})
    moves_po = bool(present & {0x48, 0x4A, 0x4C, 0x4E})
    ba: int | None = 0x80000000
    po: int | None = 0x80000000
    if jumps:
        ba, po = None if moves_ba else ba, None if moves_po else po
        # Any line may run at any time, or never.
    depth, switched = 0, False
    sure = []  # depths of F6 searches: resolved, so what follows does run

    def write(line: int, address: int, size: int, value: int, conditional: bool) -> None:
        plan.writes.append(CodeWrite(line, address, size, value, conditional=conditional))

    for i, size in kinds:
        a, b = lines[i]
        kind = kind_of(a)
        plan.types.add(f"{kind:02X}")
        base = po if a & 0x10000000 else (None if ba is None else ba & 0xFE000000)
        offset = a & 0x01FFFFFF
        address = None if base is None else (base + offset) & MASK32
        conditional = depth > len(sure) or switched or jumps
        where = f"line {i + 1} ({a:08X} {b:08X})"

        if kind <= 0x08:
            elements = []  # (address, size, value)
            if kind == 0x00:
                count = (b >> 16) + 1
                if address is not None:
                    elements = [(address + k, 1, b & 0xFF) for k in range(count)]
            elif kind == 0x02:
                count = (b >> 16) + 1
                if address is not None:
                    elements = [(address + 2 * k, 2, b & 0xFFFF) for k in range(count)]
            elif kind == 0x04:
                if address is not None:
                    elements = [(address & ~3, 4, b)]
            elif kind == 0x06:
                payload = b"".join(struct.pack(">II", *lines[k]) for k in range(i + 1, i + size))[:b]
                if address is not None:
                    if address & 3 == 0:
                        whole = len(payload) & ~3
                        elements = [(address + k, 4, int.from_bytes(payload[k:k + 4], "big")) for k in range(0, whole, 4)]
                        elements += [(address + k, 1, payload[k]) for k in range(whole, len(payload))]
                    else:
                        elements = [(address + k, 1, v) for k, v in enumerate(payload)]
            else:
                c, step = lines[i + 1]
                width = {0: 1, 1: 2}.get(c >> 28, 4)
                if address is not None:
                    at, value = address, b
                    for _ in range((c >> 16 & 0xFFF) + 1):
                        elements.append((at, width, value & (1 << 8 * width) - 1))
                        at, value = at + (c & 0xFFFF) & MASK32, value + step & MASK32
            if len(elements) > MAX_WRITES_PER_LINE:
                raise CodeError(f"{where} fills an absurd amount of memory")
            into_code = [is_code(e[0] & ~UNCACHED) for e in elements]
            if any(into_code):
                if not all(into_code):
                    raise CodeError(f"{where} writes across the border between game code and data")
                for at, width, value in elements:
                    write(i, at & ~UNCACHED, width, value, conditional)
            else:
                for at, width, value in elements:
                    check_data(at, width, where)
                if not conditional and not loops and elements and all(in_ranges(e[0], LOADED_DATA) for e in elements):
                    plan.data += elements
        elif kind < 0x30:
            if a & 1 and depth:
                depth -= 1
                sure = [d for d in sure if d <= depth]
            depth += 1
            at = None if address is None else address & (~3 if kind < 0x28 else ~1) & MASK32
            if at is not None:
                check_data(at, 4 if kind < 0x28 else 2, where, reading=True)
        elif 0x40 <= kind <= 0x4E:
            sub = kind >> 1 & 7
            if sub & 3 == 2:
                pass  # stores ba/po: checked while the game runs
            else:
                value = None
                if sub & 3 == 1 and not a & 0x00001000 and not a & 0x00100000:  # plain set, no register, no add
                    value = b if not a & 0x00010000 else (None if base is None else (base + b) & MASK32)
                if conditional or jumps:
                    value = None
                if sub < 4:
                    ba = value
                else:
                    po = value
        elif kind == 0x60:
            # The lines of the loop see what the last lap left behind.
            ba, po = None if moves_ba else ba, None if moves_po else po
        elif kind == 0xC0:
            words = [w for k in range(i + 1, i + size) for w in lines[k]]
            plan.routines.append((i, words))
        elif kind in (0xC2, 0xC4, 0xC6):
            if address is None:
                raise CodeError(f"{where} hooks a place that is only known while the game runs")
            at = address & ~3 & ~UNCACHED
            if not is_code(at):
                raise CodeError(f"{where} hooks 0x{at:08X}, which is not game code")
            if kind == 0xC6:
                target = b & ~3
                plan.writes.append(CodeWrite(i, at, 4, kind="branch", conditional=conditional, target=target, link=bool(a & 1)))
            else:
                words = [w for k in range(i + 1, i + size) for w in lines[k]]
                plan.writes.append(CodeWrite(i, at, 4, kind="hook", conditional=conditional, block=words))
        elif kind == 0xF6:
            depth += 1
            sure.append(depth)
            po = b if not conditional else None
        elif kind == 0xCC:
            switched = True
        elif kind == 0xCE:
            if a & 1 and depth:
                depth -= 1
                sure = [d for d in sure if d <= depth]
            depth += 1
        elif kind in (0xE0, 0xE2):
            if kind == 0xE0:
                depth, switched, sure = 0, False, []
            else:
                # VV conditions end; the "else" bit turns the current one round.
                depth = max(0, depth - (a & 0x1F))
                sure = [d for d in sure if d <= depth]
                switched = switched or bool(a & 0x00100000)
            # ba and po are set here whatever the conditions say.
            if b >> 16 and not (jumps and moves_ba):
                ba = b & 0xFFFF0000
            if b & 0xFFFF and not (jumps and moves_po):
                po = (b & 0xFFFF) << 16
        elif kind == 0xF0:
            if i + size != len(lines):
                raise CodeError(f"{where} ends the list in the middle of the code")

    for w in plan.writes:
        check_code_write(w, game, plan)
    for line, words in plan.routines:
        prepare_block(words, MODULE_BASE + 0x1000, game, None, f"the routine at line {line + 1}")
    plan.notes = sorted(set(plan.notes))
    plan.fits = fits_game(plan, game.image)
    if plan.fits is False:
        plan.notes.insert(0, f"WARNING: this may be a code for another region: {OTHER_REGION}")
    return plan


OTHER_REGION = ("the instructions it hooks or puts back are not the ones the PAL game has there. "
                "Check that your list is for PAL (RMCP01)")


def fits_game(plan: Plan, image: Image | None) -> bool | None:
    """Whether the code knows this game's code: a hook mostly repeats the instruction it replaces, and a
    switch puts it back. None if it does neither. (Of 152 PAL codes and the same codes for the American
    game, this doubts 6 PAL ones and takes none of the American ones for PAL; half give no answer.)"""
    if image is None:
        return None
    seen = None
    for address in {w.address & ~3 for w in plan.writes}:
        here = [w for w in plan.writes if w.address & ~3 == address]
        words = {w.value for w in here if w.size == 4 and w.kind != "hook" and w.block is None}
        hooks = [w.block for w in here if w.kind == "hook"]
        if hooks or len(words) > 1:
            original = image.word(address)
            if original in words or any(original in block for block in hooks):
                return True
            seen = False
    return seen


def doubtful_lists(plans: list[Plan]) -> list[str]:
    """Lists where several codes don't fit the PAL game and none does."""
    by: dict[str, list] = {}
    for p in plans:
        by.setdefault(p.code.source, []).append(p.fits)
    return sorted(s for s, fits in by.items() if fits.count(False) >= 2 and True not in fits)


def check_data(a: int, size: int, where: str, reading: bool = False) -> None:
    if a >> 24 in (0xCC, 0xCD):
        raise CodeError(f"{where} uses a console hardware register (0x{a:08X})")
    a &= ~UNCACHED if a >> 28 in (0xC, 0xD) else MASK32
    if not in_ranges(a, RAM) or not in_ranges(a + size - 1, RAM):
        raise CodeError(f"{where} uses 0x{a:08X}, which is not memory of the game")
    if not reading and in_ranges(a, RESERVED):
        raise CodeError(f"{where} writes to 0x{a:08X}, where MKW100 keeps data of its own")


def check_code_write(w: CodeWrite, game: Game, plan: Plan) -> None:
    where = f"line {w.line + 1}"
    start = game.function(w.address)
    if w.address < FIRST_FUNCTION or game.starts and start is None:
        raise CodeError(f"{where} changes 0x{w.address:08X}, console start-up code that MKW100 doesn't have")
    if start in game.replaced:
        raise CodeError(f"{where} changes 0x{w.address:08X}, inside a function MKW100 replaces with its own "
                        f"({game.replaced[start]}): the change would do nothing")
    if start in game.unused:
        raise CodeError(f"{where} changes 0x{w.address:08X}, console code that MKW100 never runs (it has its own "
                        "in place of what called it): the change would do nothing")
    if w.address & ~3 in game.sites:
        raise CodeError(f"{where} changes 0x{w.address:08X}, an instruction MKW100 itself changes for more than "
                        "12 racers")
    if start in game.wrapped:
        plan.notes.append(f"MKW100 also hooks the function at 0x{start:08X} ({game.wrapped[start]})")
    if w.kind == "hook":
        prepare_block(w.block, MODULE_BASE + 0x1000, game, w.address + 4, f"the hook at {where}")
    elif w.kind == "branch":
        check_target(game, w.target, f"the branch at {where}", w.link)
    elif w.size == 4:
        if not translatable(w.value) or w.value == 0:
            raise CodeError(f"{where} puts {w.value:08X} into game code, which is not an instruction MKW100 can translate")
        target = branch_target(w.value, w.address)
        if target is not None:
            inside = game.starts and game.function(target) == start
            if not inside:
                if w.value >> 26 == 16:
                    raise CodeError(f"{where} puts a conditional branch out of its function into game code")
                check_target(game, target, f"the branch at {where}", bool(w.value & 1))
                w.kind, w.target, w.link = "branch", target, bool(w.value & 1)
    elif w.conditional:
        raise CodeError(f"{where} changes part of an instruction in game code inside a condition")


# --- putting the accepted codes together -----------------------------------------------------------


def cmd(cid: int, address: int, *args: int) -> bytes:
    return struct.pack(">II", cid << 24 | 0x00FFFFFE, address) + b"".join(struct.pack(">I", a & MASK32) for a in args)


WRITE = {4: 32, 2: 33, 1: 34}
BRANCH, BRANCH_LINK = 64, 65
SKIP, HOOK, CALL = 0, 1, 2  # what the runtime does at a line (gecko_codes.cpp)


def words_of(plan: Plan) -> dict[int, list[CodeWrite]]:
    out: dict[int, list[CodeWrite]] = {}
    for w in plan.writes:
        out.setdefault(w.address & ~3, []).append(w)
    return out


def drop_conflicts(plans: list[Plan], refused: list) -> list[Plan]:
    """The first code on an address keeps it; a later one that changes it differently is refused."""
    owner: dict[int, tuple[Plan, list]] = {}
    kept = []
    for plan in plans:
        mine = words_of(plan)
        clash = None
        for address, writes in mine.items():
            other = owner.get(address)
            describe = lambda ws: [(w.address, w.size, w.kind, w.value, w.target, w.link, w.block, w.conditional) for w in ws]
            if other and describe(other[1]) != describe(writes):
                clash = (address, other[0])
                break
        if clash:
            refused.append((plan.code, f'changes the same game code as "{clash[1].code.name}" (0x{clash[0]:08X}); '
                                       "the one listed first is kept"))
            continue
        for address, writes in mine.items():
            owner.setdefault(address, (plan, writes))
        kept.append(plan)
    data: dict[int, tuple[Plan, int]] = {}
    for plan in kept:
        for address, size, value in plan.data:
            other = data.setdefault(address, (plan, value))
            if other[0] is not plan and other[1] != value:
                plan.notes.append(f'sets the same value as "{other[0].code.name}" (0x{address:08X}); the later code wins')
    return kept


def build(plans: list[Plan], game: Game) -> tuple[bytes, dict]:
    module = bytearray()

    def put(words) -> None:
        for w in words:
            module.extend(struct.pack(">I", w & MASK32))

    here = lambda: MODULE_BASE + len(module)
    # Offset 0 is a zero word, so the module base is never taken for a function; the marker names the
    # chunk for the translator (RuntimePatchSites) and the runtime (mod_build.cpp, gecko_codes.cpp).
    # Then, as ASCII hex: where the text part starts.
    module += bytes(4) + MAGIC + b"00000000"
    routines = [(p, line, words) for p in plans for line, words in p.routines]
    # Routines are only reached through the runtime: a branch to each, never run, makes the translator
    # see them.
    seeds_at = len(module)
    module += bytes(8 * len(routines))

    commands: list[bytes] = []
    actions: dict[tuple[int, int], tuple[int, int, int]] = {}  # (code, line) -> (action, address, word)
    sites: dict[int, list[int]] = {}
    hooks: dict[tuple, int] = {}               # (hooked address, words) -> where the block is
    fixed: dict[tuple[int, int], bytes] = {}   # (address, size) -> command; a later write replaces an earlier one

    no_code: list[int] = []  # addresses of the words in blocks that are data

    for n, (plan, line, words) in enumerate(routines):
        at = here()
        put(prepare_block(words, at, game, None, "routine", no_code))
        put([0])
        seed = seeds_at + 8 * n
        struct.pack_into(">I", module, seed, encode_branch(MODULE_BASE + seed, at))
        commands.append(struct.pack(">II", BRANCH << 24 | seed, at))
        actions[plans.index(plan), line] = (CALL, at, 0)

    # An address some code writes only at times is a run-time site for all of them.
    live = {w.address & ~3 for p in plans for w in p.writes if w.conditional}
    for n, plan in enumerate(plans):
        for w in plan.writes:
            word_at = w.address & ~3
            word = w.value
            if w.kind == "hook":
                key = (w.address, tuple(w.block))
                at = hooks.get(key)
                if at is None:
                    at = here()
                    put(prepare_block(w.block, at, game, w.address + 4, "hook", no_code))
                    put([0])
                    hooks[key] = at
                w.target, w.link = at, False
            if w.kind != "write":
                word = encode_branch(w.address, w.target, w.link)
            if word_at in live:
                if w.size != 4:
                    raise CodeError(f'"{plan.code.name}" changes part of an instruction (0x{w.address:08X}) that is '
                                    "also changed inside a condition")
                if word not in sites.setdefault(word_at, []):
                    sites[word_at].append(word)
                if w.kind != "write":
                    actions[n, w.line] = (HOOK, w.address, word)
                continue
            actions[n, w.line] = (SKIP, w.address, 0)
            fixed.pop((w.address, w.size), None)
            fixed[w.address, w.size] = (cmd(BRANCH_LINK if w.link else BRANCH, w.address, w.target) if w.kind != "write"
                                        else cmd(WRITE[w.size], w.address, w.value))
        for address, size, value in plan.data:
            fixed.pop((address, size), None)
            fixed[address, size] = cmd(WRITE[size], address, value)
    commands += fixed.values()
    # A line that writes several words can't be half built in, half live.
    for n, plan in enumerate(plans):
        for line in {w.line for w in plan.writes}:
            mixed = {w.address & ~3 in live for w in plan.writes if w.line == line}
            if len(mixed) > 1:
                raise CodeError(f'"{plan.code.name}" line {line + 1} writes several instructions, only some of them '
                                "changed inside a condition")

    # The run-time part, big-endian words the runtime copies into the module's BSS (gecko_codes.cpp):
    #   0 codes, 1 actions, 2 offset of codes, 3 offset of actions
    #   code: offset of its lines, line count, offset of its name, name bytes
    #   action, sorted by line address: offset of the line, action, address, word
    head = 16
    names = [p.code.name.encode("ascii", "replace")[:120] for p in plans]
    codes_at, actions_at = head, head + 16 * len(plans)
    at = actions_at + 16 * len(actions)
    name_at = []
    for name in names:
        name_at.append(at)
        at += len(name)
    at = (at + 7) & ~7
    lists_at = []
    for p in plans:
        lists_at.append(at)
        at += 8 * len(p.code.lines)
    data = bytearray(at)
    struct.pack_into(">4I", data, 0, len(plans), len(actions), codes_at, actions_at)
    for n, p in enumerate(plans):
        struct.pack_into(">4I", data, codes_at + 16 * n, lists_at[n], len(p.code.lines), name_at[n], len(names[n]))
        data[name_at[n]:name_at[n] + len(names[n])] = names[n]
        for k, (a, b) in enumerate(p.code.lines):
            struct.pack_into(">II", data, lists_at[n] + 8 * k, a, b)
    table = sorted((lists_at[n] + 8 * line, *act) for (n, line), act in actions.items())
    for k, row in enumerate(table):
        struct.pack_into(">4I", data, actions_at + 16 * k, *row)

    # Text part: count, (address, word) pairs of the run-time sites; count, addresses of the data words
    # (the translator guesses functions, and would take some of them for code); size of the data, the data.
    module += bytes(4)
    pairs = [(address, word) for address in sorted(sites) for word in sites[address]]
    text = f"{len(pairs):08X}" + "".join(f"{a:08X}{w:08X}" for a, w in pairs) + (
        f"{len(no_code):08X}" + "".join(f"{a:08X}" for a in no_code)) + f"{len(data):08X}" + data.hex().upper()
    module[4 + len(MAGIC):12 + len(MAGIC)] = f"{len(module):08X}".encode()
    module += text.encode()
    module += bytes(-len(module) % 4)
    bss = len(data) + 31 & ~31
    if len(module) + bss > MAX_MODULE_BYTES:
        raise CodeError("all codes together are too big (1 MB at most)")

    body = b"".join(commands)
    header = struct.pack(">8I", 0x4B616D65, 0x6B000003, bss, len(module), 0, 0, 0x20 + len(module) + len(body), 0)
    summary = {"module_bytes": len(module), "patches": len(commands), "runtime_sites": len(sites),
               "runtime_words": len(pairs), "routines": len(routines)}
    return header + bytes(module) + body, summary


def convert(codes: list[Code], game: Game) -> tuple[list[Plan], list]:
    plans, refused = [], []
    for code in codes:
        try:
            plans.append(analyse(code, game))
        except CodeError as error:
            refused.append((code, str(error)))
    return drop_conflicts(plans, refused), refused


def printable(text: str) -> str:
    return "".join(c if c.isprintable() else "?" for c in text)[:200]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--codes", required=True, type=Path, action="append",
                    help="a .txt, .ini or .gct code list, or a folder of them (repeatable)")
    ap.add_argument("--map", type=Path, help="projects/mkwii/MAP.txt: the game's function starts")
    ap.add_argument("--natives", type=Path, help="runtime/src: the functions MKW100 replaces or hooks")
    ap.add_argument("--dol", type=Path, help="the player's own main.dol")
    ap.add_argument("--rel", type=Path, help="the player's own StaticR.rel")
    ap.add_argument("--sites", type=Path, action="append", default=[],
                    help="array-sites.txt, player-slot-sites.txt: the instructions MKW100 changes")
    ap.add_argument("--out", type=Path, help="output Kamek chunk (Code.pul stand-in); without it only checks")
    ap.add_argument("--report", type=Path, help="JSON report of every code")
    ap.add_argument("--strict", action="store_true", help="fail when any code is refused")
    args = ap.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")

    for p in args.codes:
        if not p.exists():
            print(f"no such code list: {p}")
            return 1
    codes = read_codes(args.codes, print)
    game = load_game(args.map, args.natives, args.sites)
    if args.dol and args.rel:
        game.image = load_image(args.dol, args.rel)
        game.unused = find_unused(game)
    plans, refused = convert(codes, game)

    for p in plans:
        print(f"ok       {printable(p.code.name)}" + "".join(f"\n         note: {printable(n)}" for n in p.notes))
    for code, why in refused:
        print(f"REFUSED  {printable(code.name)}: {printable(why)}")
    print(f"{len(plans)} of {len(codes)} code(s) accepted")
    doubtful = doubtful_lists(plans)
    for source in doubtful:
        print(f"WARNING: the whole list {printable(source)} looks like one for another region: {OTHER_REGION}")
    summary = {}
    status = 0
    if not plans:
        print("no usable code: nothing to build")
        status = 2
    elif args.out:
        try:
            chunk, summary = build(plans, game)
        except CodeError as error:
            print(f"could not put the codes together: {printable(str(error))}")
            return 1
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_bytes(chunk)
        print(f"wrote {args.out} ({len(chunk)} bytes): " + ", ".join(f"{v} {k.replace('_', ' ')}" for k, v in summary.items()))
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps({
            "accepted": [{"name": p.code.name, "source": p.code.source, "types": sorted(p.types), "notes": p.notes,
                          "other_region": p.fits is False} for p in plans],
            "doubtful_lists": doubtful,
            "refused": [{"name": c.name, "source": c.source, "reason": why} for c, why in refused],
            **summary}, indent=1), encoding="utf-8")
    return status or (3 if args.strict and refused else 0)


if __name__ == "__main__":
    sys.exit(main())
