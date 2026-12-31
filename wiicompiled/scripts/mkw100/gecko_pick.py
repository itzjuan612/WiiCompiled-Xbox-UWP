#!/usr/bin/env python3
"""List the codes of a player's own Gecko code files, and write the picked ones as a new list.

pick-gecko-codes.ps1 shows the list. Every code is checked by gecko_to_kamek.py, as when the game is
built. Nothing is downloaded, and nothing of a list goes into MKW100's repository.

    python -I gecko_pick.py list  --codes MyCodes.txt --map MAP.txt --natives runtime/src --out list.json
    python -I gecko_pick.py write --codes MyCodes.txt --pick ids.txt --out GeckoCodes/picked/my-codes.txt
"""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gecko_to_kamek as gecko  # noqa: E402


def code_id(lines) -> str:
    """Names a code by what it does, so a pick survives a newer or reordered list."""
    return hashlib.sha256(b"".join(a.to_bytes(4, "big") + b.to_bytes(4, "big") for a, b in lines)).hexdigest()[:16]


def read(paths: list[Path], log) -> list[gecko.Code]:
    """The codes of the lists; one that comes twice is kept once."""
    codes, seen = [], set()
    for code in gecko.read_codes(paths, log):
        key = code_id(code.lines) if not code.problem else (code.name, code.problem)
        if key not in seen:
            seen.add(key)
            codes.append(code)
    return codes


def describe(codes: list[gecko.Code], game: gecko.Game) -> list[dict]:
    rows, plans = [], []
    for code in codes:
        row = {"id": code_id(code.lines), "name": gecko.printable(code.name), "source": gecko.printable(code.source),
               "works": True, "why": "", "notes": [], "other_region": False, "clash": ""}
        try:
            plan = gecko.analyse(gecko.Code(code.name, code.source, list(code.lines), code.problem), game)
            row["notes"] = [gecko.printable(n) for n in plan.notes]
            row["other_region"] = plan.fits is False
            plans.append((plan, row))
        except gecko.CodeError as error:
            row["works"], row["why"] = False, gecko.printable(str(error))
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
        name = gecko.printable(code.name).lstrip("$+ ").strip() or f"code {number}"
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
    codes = read(args.codes, lambda text: messages.append(gecko.printable(str(text))))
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
    rows = describe(codes, game)
    before = set()
    if args.picked and args.picked.exists():
        before = {code_id(c.lines) for c in gecko.read_codes([args.picked], lambda _: None)}
    for row in rows:
        row["picked"] = row["works"] and row["id"] in before
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps({"codes": rows, "messages": messages}, indent=1), encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
