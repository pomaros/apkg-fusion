# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tomasz Staniak
"""apkg flush PATH: an installer script asks for what it wrote to reach the
disk before its next step; a path that cannot be written back fails."""
import tempfile
import unittest
from test_sources import cli

IO = 6


class Flush(unittest.TestCase):
    def test_flush_an_existing_drawer_and_refuse_a_missing_one(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(cli('flush', d).returncode, 0)
            self.assertEqual(cli('flush', d + '/absent').returncode, IO)
            self.assertNotEqual(cli('flush').returncode, 0)


if __name__ == '__main__':
    unittest.main()
