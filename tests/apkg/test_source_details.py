# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tomasz Staniak
"""apkg_client_source_details: one exact name over the kept indexes of the
enabled sources, for PkgManager's page of a package; no network, no change."""
import ctypes as C
import json
import tempfile
import unittest
from pathlib import Path
from support import lib
from test_sources import Sources, cli, confirmed

NOT_FOUND = 5
lib.apkg_client_source_details.argtypes = [C.c_char_p, C.c_char_p, C.POINTER(C.c_void_p), C.c_void_p]
lib.apkg_client_source_details.restype = C.c_int
lib.apkg_client_text_free.argtypes = [C.c_void_p]


def details(root, name):
    out = C.c_void_p()
    code = lib.apkg_client_source_details(str(root).encode(), name.encode(), C.byref(out), None)
    text = C.string_at(out).decode() if out else None
    lib.apkg_client_text_free(out)
    if text is not None:
        value = json.loads(text)
        # Canonical: sorted keys, no spaces, numbers as strings.
        assert text == json.dumps(value, sort_keys=True, separators=(',', ':'), ensure_ascii=False), text
    return code, (json.loads(text) if text else None)


class Details(unittest.TestCase):
    def test_every_offer_of_the_exact_name_with_the_chosen_build(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d))
            s.offer(s.main, 'client', '1.2', b'old'); s.offer(s.extra, 'client', '2.0', b'new')
            s.offer(s.main, 'client-tools', '1.0', b'tools')
            s.add_both(self)
            state = (s.root / '.apkg/state').read_bytes()
            code, value = details(s.root, 'client')
            self.assertEqual(code, 0)
            self.assertEqual(value['name'], 'client')
            self.assertEqual(value['state'], 'install')
            self.assertEqual([(o['source'], o['version'], o['chosen']) for o in value['offers']],
                             [('main', '1.2', False), ('extra', '2.0', True)])
            chosen = value['offers'][1]
            self.assertEqual((chosen['signature'], chosen['trust'], chosen['target_matches'], chosen['system']),
                             ('valid', 'accepted', True, False))
            self.assertEqual(chosen['revision'], '3')
            self.assertGreater(int(chosen['archive_bytes']), 0)
            self.assertEqual(chosen['target'], 'x86_64-aros-v11-native')
            self.assertEqual((s.root / '.apkg/state').read_bytes(), state)
            result = confirmed('source-install', s.root, 'client')
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(details(s.root, 'client')[1]['state'], 'current')

    def test_unknown_or_disabled_names_are_not_found(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d)); s.offer(s.main, 'client', '1.2', b'old'); s.offer(s.extra, 'other', '1.0', b'x'); s.add_both(self)
            self.assertEqual(details(s.root, 'nothing')[0], NOT_FOUND)
            self.assertEqual(details(s.root, 'clie')[0], NOT_FOUND)
            self.assertEqual(cli('source-disable', s.root, 'main').returncode, 0)
            self.assertEqual(details(s.root, 'client')[0], NOT_FOUND)


if __name__ == '__main__':
    unittest.main()
