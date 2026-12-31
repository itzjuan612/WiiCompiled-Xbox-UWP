#!/usr/bin/env python3
"""The bundled shader list has to fit the code: the game skips entries of another version without a word."""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import pipeline_seed as seed  # noqa: E402


class PipelineSeedTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.version = seed.code_version()
        cls.rows = seed.read_rows(seed.SEED)
        cls.shaders = [row for row in cls.rows if row[0] == seed.GX]

    def test_version_is_the_codes(self):
        other = sorted({row[2] for row in self.shaders} - {self.version})
        self.assertEqual(other, [], f"the code reads version {self.version}: run pipeline_seed.py merge with new caches")
        self.assertGreater(len(self.shaders), 1000)

    def test_entries_are_whole(self):
        for _, key, version, config, _ in self.shaders:
            self.assertEqual(len(config), seed.CONFIG_SIZE)
            self.assertEqual(struct.unpack_from("<I", config)[0], version)
            self.assertEqual(seed.xxh3(config, seed.GX), key)

    def test_nothing_else_is_in_it(self):
        self.assertEqual({row[0] for row in self.rows}, {seed.CLEAR, seed.GX})


if __name__ == "__main__":
    unittest.main()
