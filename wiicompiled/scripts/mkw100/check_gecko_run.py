#!/usr/bin/env python3
"""Compare a game log with what gecko-test-codes.txt expects.

    python -I check_gecko_run.py <stderr log of a game built with gecko-test-codes.txt and run with
                                 MKW100_TEST_GECKO_DUMP=80001600:32>
"""

import re
import sys
from pathlib import Path


def main() -> int:
    log = Path(sys.argv[1]).read_text("utf-8", "replace")
    memory: dict[int, int] = {}
    first: dict[int, int] = {}
    if "damaged" in log:
        print("the runtime could not read the built-in lists")
    for address, words in re.findall(r"\[gecko\] test ([0-9A-F]{8}):((?: [0-9A-F]{8})+)", log):
        for i, word in enumerate(words.split()):
            memory[int(address, 16) + 4 * i] = int(word, 16)
            first.setdefault(int(address, 16) + 4 * i, int(word, 16))
    bad = 0 if memory else 1
    if bad:
        print("the log has no [gecko] test lines")
    for line in (Path(__file__).parent / "gecko-test-codes.txt").read_text("utf-8").splitlines():
        if m := re.match(r"\*([0-9A-F]{8}) = (.*)", line):
            for i, word in enumerate(m.group(2).split()):
                address, want = int(m.group(1), 16) + 4 * i, int(word, 16)
                if memory.get(address) != want:
                    bad += 1
                    print(f"0x{address:08X}: expected {want:08X}, got {memory.get(address, 0):08X}")
        elif m := re.match(r"\*([0-9A-F]{8}) counts", line):
            address = int(m.group(1), 16)
            if memory.get(address, 0) <= first.get(address, 0):
                bad += 1
                print(f"0x{address:08X}: the hook did not count")
    off = re.findall(r"\[gecko\] switched off: (.*?):", log)
    if off != ["Switched off by itself"]:
        bad += 1
        print(f"switched off: {off}")
    print("FAILED" if bad else "all test codes gave the expected results")
    return bool(bad)


if __name__ == "__main__":
    sys.exit(main())
