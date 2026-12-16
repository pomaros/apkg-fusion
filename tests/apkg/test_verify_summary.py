# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tomasz Staniak
"""apkg_client_verify_summary and `apkg verify --strict`: the decision is
made on the engine's counts, never on the report text, so a file whose name
is a number, has spaces or ends with " [configuration]" is classified by the
signed list, not by how its report line reads."""
import ctypes as C
import json
import tempfile
import unittest
from pathlib import Path
from support import lib
import test_client as clients
from test_author import author_fixture, build
from test_file_channel import publish
from test_channel import CHANNEL
from test_sources import Sources, cli, confirmed

CONFLICT = 14


class Summary(C.Structure):
    _fields_ = [(n, C.c_uint64) for n in ('ok', 'changed', 'edited', 'missing', 'unknown')]


lib.apkg_client_verify_summary.argtypes = [C.c_char_p, C.c_char_p, C.c_void_p, C.POINTER(C.c_void_p),
                                           C.POINTER(Summary), C.c_void_p]
lib.apkg_client_verify_summary.restype = C.c_int
lib.apkg_client_text_free.argtypes = [C.c_void_p]

FILES = {'7': b'seven', '12 34': b'numbers with a space', 'two words': b'spaces',
         'notes [configuration]': b'not configuration', 'my settings': b'configuration with a space'}


def summary(root, name):
    out, s = C.c_void_p(), Summary()
    code = lib.apkg_client_verify_summary(str(root).encode(), name.encode(), None, C.byref(out), C.byref(s), None)
    text = C.string_at(out).decode() if out else None
    lib.apkg_client_text_free(out)
    return code, {n: getattr(s, n) for n, _ in Summary._fields_}, text


class VerifySummary(unittest.TestCase):
    def install(self, d):
        s = Sources(d)
        source = d / 'Drawer'
        manifest = author_fixture(source, name='app', version='1.0', kind='app')
        for name, data in FILES.items():
            (source / name).write_bytes(data)
        manifest.write_text(manifest.read_text().replace('config = [".hidden"]', 'config = [".hidden", "my settings"]'))
        archive = d / 'app.pkg'
        result = build(source, archive, d / 'author-key')
        self.assertEqual(result.returncode, 0, result.stderr)
        result = publish(archive, s.main, d / 'channel-key', CHANNEL)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(confirmed('source-add', s.root, 'main', s.main, CHANNEL).returncode, 0)
        result = confirmed('source-install', s.root, 'app')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return s.root, s.root / 'app' / 'Drawer'

    def strict(self, root):
        return cli('verify', root, 'app', '--strict').returncode

    def test_counts_decide_not_report_lines(self):
        with tempfile.TemporaryDirectory() as t:
            root, drawer = self.install(Path(t))
            code, s, text = summary(root, 'app')
            self.assertEqual(code, 0)
            self.assertEqual((s['changed'], s['edited'], s['missing'], s['unknown']), (0, 0, 0, 0))
            self.assertEqual(self.strict(root), 0)

            # Edited configuration, also one whose name has a space: reported, not a failure.
            (drawer / '.hidden').write_bytes(b'mine')
            (drawer / 'my settings').write_bytes(b'mine too')
            # A user's own file in the drawer: unknown, not a failure.
            (drawer / 'my notes').write_bytes(b'user data')
            code, s, text = summary(root, 'app')
            self.assertEqual((code, s['changed'], s['edited'], s['missing'], s['unknown']), (0, 0, 2, 0, 1))
            self.assertIn('changed Drawer/my settings [configuration]', text.splitlines())
            self.assertIn('unknown Drawer/my notes', text.splitlines())
            self.assertEqual(self.strict(root), 0)

            # A program file named like a configuration line is still a program file.
            (drawer / 'notes [configuration]').write_bytes(b'damaged')
            code, s, text = summary(root, 'app')
            self.assertEqual((s['changed'], s['edited']), (1, 2))
            self.assertIn('changed Drawer/notes [configuration]', text.splitlines())
            self.assertEqual(self.strict(root), CONFLICT)
            self.assertEqual(confirmed('repair', root, 'app').returncode, 0)

            # A file named only by digits reads like a count line; it still fails.
            (drawer / '7').unlink()
            code, s, text = summary(root, 'app')
            self.assertEqual((s['missing'], s['changed']), (1, 0))
            self.assertIn('missing Drawer/7', text.splitlines())
            self.assertEqual(self.strict(root), CONFLICT)
            self.assertEqual(confirmed('repair', root, 'app').returncode, 0)
            (drawer / '12 34').write_bytes(b'x')
            self.assertEqual(self.strict(root), CONFLICT)
            self.assertEqual(cli('repair', root, 'app', '--yes').returncode, 0)

            # Repair put the program files back and left the user's files alone.
            code, s, _ = summary(root, 'app')
            self.assertEqual((s['changed'], s['missing'], s['edited'], s['unknown']), (0, 0, 2, 1))
            self.assertEqual((drawer / '.hidden').read_bytes(), b'mine')
            self.assertEqual((drawer / 'my settings').read_bytes(), b'mine too')
            self.assertEqual((drawer / 'my notes').read_bytes(), b'user data')
            for name, data in FILES.items():
                if name != 'my settings':
                    self.assertEqual((drawer / name).read_bytes(), data, name)
            self.assertEqual(self.strict(root), 0)

    def test_a_check_that_did_not_complete_is_not_a_result(self):
        with tempfile.TemporaryDirectory() as t:
            root, _ = self.install(Path(t))
            code, s, text = summary(root, 'absent')
            self.assertNotEqual(code, 0)
            self.assertIsNone(text)
            self.assertEqual(sum(s.values()), 0)
            result = cli('verify', root, 'absent', '--strict')
            self.assertNotIn(result.returncode, (0, CONFLICT))


if __name__ == '__main__':
    unittest.main()
