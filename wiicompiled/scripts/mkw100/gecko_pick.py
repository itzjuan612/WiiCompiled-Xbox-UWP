#!/usr/bin/env python3
"""List the codes of a player's own Gecko code files, and write the picked ones as a new list.

pick-gecko-codes.ps1 shows the list. Every code is checked by gecko_to_kamek.py, as when the game is
built. Nothing is downloaded, and nothing of a list goes into MKW100's repository.

    python -I gecko_pick.py list  --codes MyCodes.txt --map MAP.txt --natives runtime/src --out list.json
    python -I gecko_pick.py write --codes MyCodes.txt --pick ids.txt --out GeckoCodes/picked/my-codes.txt

A .gct holds the lines of all its codes and no names. gecko_to_kamek.py cuts it wherever nothing carries
over, so one code can come out as several pieces. join() puts the pieces together again with the names of a
text list of the same codes (--names, or a text list in the same folder): it looks for the lines of each
named code in the file. What no name fits stays a nameless piece.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from bisect import bisect_right
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gecko_to_kamek as gecko  # noqa: E402

# Names this tool or the converter made up for a piece.
MADE_UP = re.compile(r"^(code at line \d+|part \d+ of .+)$")
ENDS = {0xE0, 0xE2}


def code_id(lines) -> str:
    """Names a code by what it does, so a pick survives a newer or reordered list."""
    return hashlib.sha256(b"".join(a.to_bytes(4, "big") + b.to_bytes(4, "big") for a, b in lines)).hexdigest()[:16]


# --- names for a .gct -------------------------------------------------------------------------------


def patterns(named: list[gecko.Code]) -> list[tuple[str, list[str], int]]:
    """(name, lines, blanks) of the codes whose lines can be looked for. A letter that is no hex digit is a
    blank the player filled in, and fits any digit."""
    result, seen = [], set()
    for code in named:
        shape = code.shape or ["%08X %08X" % line for line in code.lines]
        if code.nameless or MADE_UP.match(code.name) or not shape:
            continue
        if code.problem and "blanks to fill in" not in code.problem:
            continue  # damaged: its lines are not the whole code
        digits = sum(c in "0123456789ABCDEF" for line in shape for c in line)
        # Too few digits would fit anything; but a write to a whole address ("048A5500 XXXXXXXX") tells enough.
        enough = digits >= 12 or re.match(r"^0[0-5][0-9A-F]{6} ", shape[0])
        if not enough or tuple(shape) in seen:
            continue
        seen.add(tuple(shape))
        blanks = 16 * len(shape) - digits
        result.append((code.name, shape, blanks))
        # Some programs leave out the end mark when they write a .gct.
        if len(shape) > 1 and shape[-1].startswith("E0") and digits >= 28:
            result.append((code.name, shape[:-1], blanks + 1))
    return result


def fits(shape: list[str], lines: list[str], at: int) -> bool:
    if at + len(shape) > len(lines):
        return False
    return all(a == b or all(x == y or x not in "0123456789ABCDEF " for x, y in zip(a, b))
               for a, b in zip(shape, lines[at:]))


def join(pieces: list[gecko.Code], named: list[gecko.Code]) -> list[gecko.Code]:
    """The codes of one .gct: named and whole where the lines of a named code are found.

    A code starts and ends where a piece does, or next to another named code within a piece (a code
    without a terminator runs on into the next one). Of all ways to lay the names over the file, the one
    that leaves the fewest lines without a name is taken, then the one with the fewest codes.
    """
    source = pieces[0].source
    stream = [line for piece in pieces for line in piece.lines]
    text = ["%08X %08X" % line for line in stream]
    end_of, number, at = {}, {}, 0
    for n, piece in enumerate(pieces, 1):
        end_of[at], number[at] = at + len(piece.lines), n
        at += len(piece.lines)
    known = patterns(named)
    by_first: dict[str, list] = {}
    for entry in known:
        by_first.setdefault(entry[1][0], []).append(entry)
    loose = [e for key, entries in by_first.items() if not re.match(r"^[0-9A-F]{8} [0-9A-F]{8}$", key) for e in entries]
    borders, at = {len(stream)}, 0
    while at < len(stream):
        borders.add(at)
        at += gecko.statement_size(stream, at)
    # best[i]: (cost, how the code at i goes on) for the lines from i to the end
    best: dict[int, tuple] = {len(stream): ((0, 0, 0), None)}
    for at in sorted(borders - {len(stream)}, reverse=True):
        choices = []
        if at in end_of:
            cost = best[end_of[at]][0]
            choices.append(((cost[0] + end_of[at] - at, cost[1] + 1, cost[2]), (end_of[at], None)))
        for name, shape, blanks in by_first.get(text[at], []) + loose:
            end = at + len(shape)
            if end in best and fits(shape, text, at):
                cost = best[end][0]
                choices.append(((cost[0], cost[1] + 1, cost[2] + blanks), (end, name)))
        if choices:
            best[at] = min(choices, key=lambda c: c[0])
    codes, at = [], 0
    while at < len(stream):
        end, name = best[at][1]
        if name is None and all(gecko.kind_of(a) in ENDS for a, _ in stream[at:end]):
            at = end  # an end mark between two codes: every code starts afresh here, so it does nothing
            continue
        codes.append(gecko.Code(name or f"part {number[at]} of {source}", source, stream[at:end], nameless=name is None))
        at = end
    return codes


def read(paths: list[Path], log, names: list[gecko.Code] = ()) -> list[gecko.Code]:
    """The codes of the lists; one that comes twice is kept once. `names`: more codes to take names from."""
    found = gecko.read_codes(paths, log)
    named = [c for c in found if not c.nameless] + list(names)
    joined, files = [], {}
    for code in found:
        if not code.nameless:
            joined.append(code)
        elif code.source in files:
            files[code.source].append(code)
        else:
            files[code.source] = [code]
            joined.append(files[code.source])
    codes, seen = [], set()
    for entry in joined:
        for code in join(entry, named) if isinstance(entry, list) else [entry]:
            key = code_id(code.lines) if not code.problem else (code.name, code.problem)
            if key not in seen:
                seen.add(key)
                codes.append(code)
    return codes


def give_own_names(codes: list[gecko.Code], own: dict) -> None:
    for code in codes:
        name = own.get(code_id(code.lines)) if not code.problem else None
        code.listed_name = code.name
        if isinstance(name, str) and gecko.printable(name).strip():
            code.name, code.nameless = gecko.printable(name).strip(), False


# --- the codes ticked last time -----------------------------------------------------------------------


def inside(small: list, big: list) -> bool:
    return any(big[k:k + len(small)] == small for k in range(len(big) - len(small) + 1))


def made_of(lines: list, parts: list[list]) -> bool:
    """Whether `lines` is some of the parts, one after the other."""
    reached = {0}
    for at in range(len(lines)):
        if at in reached:
            reached |= {at + len(p) for p in parts if p and lines[at:at + len(p)] == p}
    return len(lines) in reached


def ticked(codes: list[gecko.Code], before: list[gecko.Code]) -> dict[int, str]:
    """{index: "yes" or "part"}: the codes ticked last time, also where a .gct is cut differently now."""
    ids = {code_id(c.lines) for c in before}
    marks = {n: "yes" for n, c in enumerate(codes) if not c.problem and code_id(c.lines) in ids}
    here = {code_id(codes[n].lines) for n in marks}
    left = [c.lines for c in before if code_id(c.lines) not in here]
    pieces = [c.lines for c in before if (c.nameless or MADE_UP.match(c.name)) and c.lines in left
              and any(gecko.kind_of(a) not in ENDS for a, _ in c.lines)]
    for n, code in enumerate(codes):
        if n in marks or code.problem or not left:
            continue
        if made_of(code.lines, [c.lines for c in before]) or any(
                inside(code.lines, b) for b in (left if code.nameless else pieces)):
            marks[n] = "yes"
    whole = [codes[n].lines for n in marks]
    for piece in pieces:
        if not any(inside(piece, lines) for lines in whole):
            n = next((n for n, c in enumerate(codes) if not c.problem and inside(piece, c.lines)), None)
            if n is not None:
                marks[n] = "part"
                whole.append(codes[n].lines)
    return marks


# --- what a piece without a name does -------------------------------------------------------------------

TOPICS = (
    (r"^(Kart|TriggerPtmf|ModelTransformator)", "karts and driving"),
    (r"^(Item|ObjectItem)", "items"),
    (r"^AI|^Enemy", "computer racers"),
    (r"Camera", "the camera"),
    (r"^(Audio|nw4r::snd)|Sound", "sound"),
    (r"^(RKNet|NWC24|DWC|FriendList)|Online", "online play"),
    (r"^(RKSYS|RKSYSRequester|NAND|NandUtils)", "the saved game"),
    (r"^(Raceinfo|Racedata|RaceEnd|CtrlRace)", "the race and its display"),
    (r"^(Pages?|Section\w*|Ctrl\w*|\w*Control\w*|\w*Button|Text|UI\w*|Layout\w*)(::|$)", "menus"),
    (r"^(KMP|Objects?|Lakitu|KartObjectCollision|Object\w*)(::|$)", "the course and its objects"),
    (r"^(Effects?|nw4r|EGG|GX|THP|Scn\w*|ModelDirector)", "graphics"),
    (r"^(Input|WPAD|PAD|KPAD)", "the controller"),
)
BUTTONS = ((0x80345000, 0x80346000), (0x80348200, 0x80348230))


def load_names(map_path: Path | None) -> tuple[list[int], list[str]]:
    if not map_path:
        return [], []
    rows = sorted((int(m[1], 16), m[2]) for m in
                  re.finditer(r"^([0-9a-fA-F]{8})\s+(\S+)", map_path.read_text("utf-8", "replace"), re.M))
    return [a for a, _ in rows], [n for _, n in rows]


def what_it_changes(plan: gecko.Plan, functions: tuple[list[int], list[str]]) -> str:
    """A few words on a piece, as far as its lines tell."""
    starts, names = functions
    topics, unknown = [], None
    for write in plan.writes:
        k = bisect_right(starts, write.address) - 1
        name = names[k] if k >= 0 else ""
        topic = next((t for pattern, t in TOPICS if re.search(pattern, name)), None)
        if topic is None:
            unknown = unknown or write.address
        elif topic not in topics:
            topics.append(topic)
    if topics:
        text = "changes " + ", ".join(topics[:3])
    elif unknown:
        text = f"changes the game's code (at {unknown:08X})"
    elif plan.routines:
        text = "runs an own routine every frame"
    elif plan.data:
        text = f"sets a value (at {plan.data[0][0]:08X})"
    else:
        text = "changes values while the game runs"
    reads = [0x80000000 + (a & 0x01FFFFFF) for a, _ in plan.code.lines if 0x20 <= gecko.kind_of(a) < 0x30 and a >> 28 == 2]
    if any(lo <= at < hi for at in reads for lo, hi in BUTTONS):
        text += ", with a button"
    return text


# --- why a code can't be used, for players ----------------------------------------------------------------

# The converter's exact reason -> a few words that fit the window's column. The first match counts.
# test_gecko_pick.py checks that every reason of gecko_to_kamek.py has one.
PLAIN = (
    ("blanks to fill in", "has blanks to fill in first"),
    ("neither a code line nor a note|more code lines after a note", "has a line that can't be read"),
    ("cut off or damaged|incomplete|is empty|searches for nothing|past its own end|in the middle of the code"
     "|already run on some console|far too long|absurd amount", "is damaged or incomplete"),
    ("another version of the game|the PAL game doesn't have|not the start of a function",
     "is made for another version of the game"),
    ("needs the game files", "can't be checked without your game files"),
    ("an instruction MKW100 itself changes", "clashes with more than 12 racers"),
    ("function MKW100 replaces", "changes a part that MKW100 replaced"),
    ("MKW100 never runs", "changes a part that MKW100 doesn't use"),
    ("hardware register|start-up code|code handler doesn't have", "needs a part of the console that's missing"),
    ("keeps data of its own", "uses memory that MKW100 needs itself"),
    ("not memory of the game", "uses memory the game doesn't have"),
    ("stores into game code|writes new code", "rewrites the game while it runs"),
    ("not game code", "needs code from outside the game"),
    ("can't translate|can translate", "changes something MKW100 can't change"),
    ("only known while|may have changed|bytes outside|is too far|depends on where|across the border"
     "|conditional branch|inside a condition", "works in a way MKW100 can't follow"),
)


def plain_reason(why: str) -> str:
    return next((text for pattern, text in PLAIN if re.search(pattern, why)), "can't be used by MKW100")


def about_blanks(code: gecko.Code) -> list[str]:
    """What the list says about the letters of a code with blanks: the lines that name them, and the values
    listed under such a line. If none does, the start of what the list says about the code."""
    words = {w for line in code.shape for w in line.split() if re.search("[^0-9A-F]", w)}
    letters = {c for w in words for c in w if c not in "0123456789ABCDEF"}

    def names_a_blank(token: str) -> bool:
        token = token.upper() if len(token) > 1 else token
        return bool(set(token) & letters) and (set(token) <= letters or any(token in w for w in words))

    found, under = [], False
    for remark in code.remarks:
        if any(names_a_blank(t) for t in re.findall("[0-9A-Za-z]+", remark)):
            under = True
        elif not (under and re.match(r"^(0x)?[0-9A-Fa-f]{1,8}\s*[-=:]", remark)):
            under = False
            continue
        found.append(remark)
    return [gecko.printable(r) for r in (found or code.remarks)[:12]]


def describe(codes: list[gecko.Code], game: gecko.Game, functions=((), ())) -> list[dict]:
    rows, plans = [], []
    for code in codes:
        row = {"id": code_id(code.lines), "name": gecko.printable(code.name), "source": gecko.printable(code.source),
               "listed_name": gecko.printable(getattr(code, "listed_name", code.name)), "nameless": code.nameless,
               "piece": bool(MADE_UP.match(getattr(code, "listed_name", code.name))),
               "works": True, "why": "", "plain": "", "blanks": [], "does": "", "does_short": "", "notes": [], "other_region": False, "clash": ""}
        try:
            plan = gecko.analyse(gecko.Code(code.name, code.source, list(code.lines), code.problem), game)
            row["notes"] = [gecko.printable(n) for n in plan.notes]
            row["other_region"] = plan.fits is False
            if code.nameless:
                row["does"] = what_it_changes(plan, functions)
                row["does_short"] = re.sub(r" \(at \w+\)|, with a button$", "", row["does"])
                if "," in row["does_short"]:
                    row["does_short"] = row["does_short"].split(",")[0] + " and more"
            plans.append((plan, row))
        except gecko.CodeError as error:
            row["works"], row["why"] = False, gecko.printable(str(error))
            row["plain"] = plain_reason(row["why"])
            if "blanks to fill in" in row["why"]:
                row["blanks"] = about_blanks(code)
        rows.append(row)
    # Codes that exclude each other can both be shown; the build keeps the first of the picked ones.
    clashes: list = []
    gecko.drop_conflicts([plan for plan, _ in plans], clashes)
    by_code = {id(plan.code): row for plan, row in plans}
    for code, why in clashes:
        by_code[id(code)]["clash"] = gecko.printable(why)
    return rows


def write_list(codes: list[gecko.Code], picked: set[str], out: Path) -> int:
    chosen = [c for c in codes if not c.problem and code_id(c.lines) in picked]
    text = ["; Picked with Pick-GeckoCodes.cmd, which writes this file anew each time."]
    for number, code in enumerate(chosen, 1):
        # A part of a .gct with the player's own name keeps its made-up one here, or the next listing would take the own name for the list's.
        listed = getattr(code, "listed_name", code.name)
        name = gecko.printable(listed if MADE_UP.match(listed) else code.name).lstrip("$+ ").strip() or f"code {number}"
        text += ["", f"${name}", *(f"{a:08X} {b:08X}" for a, b in code.lines)]
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("\n".join(text) + "\n", encoding="utf-8")
    return len(chosen)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("action", choices=("list", "write"))
    ap.add_argument("--codes", required=True, type=Path, action="append")
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--pick", type=Path, help="a file with the ids to write, one a line")
    ap.add_argument("--picked", type=Path, help="the list picked last time: its codes are marked")
    ap.add_argument("--names", type=Path, action="append", default=[], help="a text list to name a .gct's codes with")
    ap.add_argument("--own-names", type=Path, help="JSON, {\"names\": {code id: the player's own name}}")
    ap.add_argument("--map", type=Path)
    ap.add_argument("--natives", type=Path)
    ap.add_argument("--dol", type=Path)
    ap.add_argument("--rel", type=Path)
    ap.add_argument("--sites", type=Path, action="append", default=[])
    args = ap.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")
    for path in args.codes:
        if not path.exists():
            print(f"no such code list: {path}")
            return 1
    messages: list[str] = []
    log = lambda text: messages.append(gecko.printable(str(text)))
    before = []
    if args.picked and args.picked.exists():
        before = gecko.read_codes([args.picked], lambda _: None)
    lists = [c for path in args.names if path.exists() for c in gecko.read_codes([path], log)]
    # The names of last time come last: a list the player opens now knows better.
    codes = read(args.codes, log, lists + before)
    own = {}
    if args.own_names and args.own_names.exists():
        try:
            own = json.loads(args.own_names.read_text(encoding="utf-8-sig")).get("names") or {}
        except (ValueError, AttributeError):
            log(f"{args.own_names.name} is damaged: your own names are not shown")
    give_own_names(codes, own)
    for code in before:  # a piece the player named is still a piece
        code.nameless = code_id(code.lines) in own
    if args.action == "write":
        if not args.pick:
            ap.error("write needs --pick")
        count = write_list(codes, set(args.pick.read_text(encoding="utf-8-sig").split()), args.out)
        print(f"{count} code(s) written to {args.out}")
        return 0 if count else 2
    game = gecko.load_game(args.map, args.natives, args.sites)
    if args.dol and args.rel:
        game.image = gecko.load_image(args.dol, args.rel)
        game.unused = gecko.find_unused(game)
    rows = describe(codes, game, load_names(args.map))
    marks = ticked(codes, before)
    for n, row in enumerate(rows):
        row["picked"] = row["works"] and n in marks
        if row["picked"] and marks[n] == "part":
            row["notes"].append("last time only a part of this code was ticked; it is taken whole now")
    gct = sorted({gecko.printable(c.source) for c in gecko.read_codes(args.codes, lambda _: None) if c.nameless})
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps({"codes": rows, "messages": messages, "gct": gct}, indent=1), encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
