#!/usr/bin/env python3
"""The shader list a new install starts with: runtime/assets/pipeline/initial_pipeline_cache.db.

  pipeline_seed.py show [file.db ...]        what is in a list
  pipeline_seed.py merge <cache.db> ...      add the shaders of these caches (UserData/Cache/pipeline_cache.db) to the list

The game reads only entries of its own config version. Version 16 (patches/aurora/0008-racer-instances.patch) changed the shader
that is built from an entry, not the entry: the same 2,772 bytes behind the version number. merge therefore carries version 14 over,
with the new number and its hash. When a later version changes the entry itself, take 14 and 16 out of SAME_LAYOUT.
"""
import re
import shutil
import sqlite3
import struct
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SEED = REPO / "runtime" / "assets" / "pipeline" / "initial_pipeline_cache.db"
CLEAR, GX = 0, 1
CONFIG_SIZE = 2772
SAME_LAYOUT = {14, 16}
MASK = (1 << 64) - 1

# XXH3's default secret, from xxHash. Copyright (c) 2012-2023 Yann Collet, BSD 2-Clause (THIRD-PARTY-NOTICES.md)
SECRET = bytes.fromhex(
    "b8fe6c3923a44bbe7c01812cf721ad1cded46de9839097db7240a4a4b7b3671fcb79e64eccc0e578825ad07dccff7221"
    "b8084674f743248ee03590e6813a264c3c2852bb91c300cb88d0658b1b532ea371644897a20df94e3819ef46a9deacd8"
    "a8fa763fe39c343ff9dcbbc7c70b4f1d8a51e04bcdb45931c89f7ec9d9787364eac5ac8334d3ebc3c581a0fffa1363eb"
    "170ddd51b7f0da49d316552629d4689e2b16be587d47a1fc8ff8b8d17ad031ce45cb3a8f95160428afd7fbcabb4b407e"
)


def xxh3(data, seed):
    """XXH3_64bits_withSeed for more than 240 bytes, as aurora hashes a pipeline config (the seed is the shader type)."""
    if len(data) <= 240 or seed == 0:
        raise ValueError("only for long inputs with a seed")
    p32 = (0x9E3779B1, 0x85EBCA77, 0xC2B2AE3D)
    p64 = (0x9E3779B185EBCA87, 0xC2B2AE3D27D4EB4F, 0x165667B19E3779F9, 0x85EBCA77C2B2AE63, 0x27D4EB2F165667C5)
    secret = bytearray(192)
    for i in range(12):
        a, b = struct.unpack_from("<QQ", SECRET, 16 * i)
        struct.pack_into("<QQ", secret, 16 * i, (a + seed) & MASK, (b - seed) & MASK)
    acc = [p32[2], p64[0], p64[1], p64[2], p64[3], p32[1], p64[4], p32[0]]

    def stripe(at, key_at):
        values, keys = struct.unpack_from("<8Q", data, at), struct.unpack_from("<8Q", secret, key_at)
        for i in range(8):
            mixed = values[i] ^ keys[i]
            acc[i ^ 1] = (acc[i ^ 1] + values[i]) & MASK
            acc[i] = (acc[i] + (mixed & 0xFFFFFFFF) * (mixed >> 32)) & MASK

    stripes = (192 - 64) // 8
    blocks = (len(data) - 1) // (64 * stripes)
    for block in range(blocks):
        for i in range(stripes):
            stripe((block * stripes + i) * 64, 8 * i)
        keys = struct.unpack_from("<8Q", secret, 192 - 64)
        for i in range(8):
            acc[i] = ((acc[i] ^ (acc[i] >> 47) ^ keys[i]) * p32[0]) & MASK
    done = blocks * stripes
    for i in range((len(data) - 1) // 64 - done):
        stripe((done + i) * 64, 8 * i)
    stripe(len(data) - 64, 192 - 64 - 7)

    result = len(data) * p64[0] & MASK
    keys = struct.unpack_from("<8Q", secret, 11)
    for i in range(0, 8, 2):
        product = (acc[i] ^ keys[i]) * (acc[i + 1] ^ keys[i + 1])
        result = (result + ((product ^ (product >> 64)) & MASK)) & MASK
    result ^= result >> 37
    result = result * 0x165667919E3779F9 & MASK
    return result ^ (result >> 32)


def code_version():
    """GXPipelineConfigVersion of the code we build: the last patch that sets it, else aurora itself."""
    found = None
    for patch in sorted((REPO / "patches" / "aurora").glob("*.patch")):
        for match in re.finditer(r"^\+constexpr uint32_t GXPipelineConfigVersion = (\d+);", patch.read_text(encoding="utf-8"), re.M):
            found = int(match[1])
    header = REPO / "aurora-main" / "lib" / "gx" / "pipeline.hpp"
    if found is None and header.is_file():
        found = int(re.search(r"GXPipelineConfigVersion = (\d+);", header.read_text(encoding="utf-8"))[1])
    if found is None:
        raise RuntimeError("no patch sets GXPipelineConfigVersion and aurora-main is not checked out")
    return found


def read_rows(path):
    """(type, hash, version, config, first frame) of every entry; reads a copy, so a cache in use stays as it is."""
    with tempfile.TemporaryDirectory() as folder:
        copy = Path(folder) / "cache.db"
        for ending in ("", "-wal"):
            source = Path(str(path) + ending)
            if source.is_file():
                shutil.copy(source, str(copy) + ending)
        db = sqlite3.connect(copy)
        try:
            return [(t, h & MASK, v, bytes(c), f) for t, h, v, c, f in
                    db.execute("SELECT type, hash, config_version, config, first_frame_used FROM pipeline_cache")]
        finally:
            db.close()


def carried_over(row, version):
    """The entry as the game of this version reads it, or None."""
    kind, key, old, config, frame = row
    if kind == CLEAR:
        return row
    if kind != GX or len(config) != CONFIG_SIZE or struct.unpack_from("<I", config)[0] != old:
        return None
    if old != version:
        if not {old, version} <= SAME_LAYOUT:
            return None
        config = struct.pack("<I", version) + config[4:]
        key = xxh3(config, GX)
    return (kind, key, version, config, frame)


def merge(paths, version):
    rows, left_out = {}, 0
    for path in paths:
        for row in read_rows(path):
            new = carried_over(row, version)
            if new is None:
                left_out += 1
                continue
            known = rows.get(new[:2])
            rows[new[:2]] = new if known is None else known[:4] + (min(known[4], new[4]),)
    return rows, left_out


def write(rows):
    signed = lambda key: key - (1 << 64) if key >> 63 else key  # noqa: E731
    db = sqlite3.connect(SEED)
    with db:
        db.execute("DELETE FROM pipeline_cache")
        db.executemany("INSERT INTO pipeline_cache (type, hash, config_version, config_size, config, first_frame_used) "
                       "VALUES (?, ?, ?, ?, ?, ?)",
                       [(t, signed(k), v, len(c), c, f) for t, k, v, c, f in sorted(rows.values(), key=lambda r: (r[0], r[4], r[1]))])
    db.execute("VACUUM")
    db.close()


def show(path):
    count = {}
    for row in read_rows(path):
        count[row[0], row[2]] = count.get((row[0], row[2]), 0) + 1
    print(path, ", ".join(f"type {t} version {v}: {n}" for (t, v), n in sorted(count.items())))


def main(arguments):
    if arguments[:1] == ["merge"] and len(arguments) > 1:
        before = len(read_rows(SEED))
        rows, left_out = merge([SEED, *arguments[1:]], code_version())
        write(rows)
        print(f"{before} entries before, {len(rows)} now, {left_out} could not be used")
    elif arguments[:1] == ["show"]:
        print("the code reads version", code_version())
        for path in arguments[1:] or [SEED]:
            show(path)
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
