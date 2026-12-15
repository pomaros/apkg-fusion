# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tomasz Staniak
"""What PkgManager reads from the engine for its pages and plans:
apkg_client_source_details (one exact name over the kept indexes of the
enabled sources; no network, no change) and the plan text apkg prints,
read back by PkgManager's pm_plan.c as the engine writes it today."""
import ctypes as C
import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from support import lib, ROOT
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


def plan_of(*args):
    """The plan apkg shows before --confirm, without carrying it out."""
    result = cli(*args)
    assert 'Confirmation required' in result.stderr, result.stdout + result.stderr
    return result.stdout.split('\nstatus=')[0]


def read_back(text):
    with tempfile.NamedTemporaryFile('w', suffix='.txt', delete=False) as f:
        f.write(text)
    try:
        result = subprocess.run([str(ROOT / 'build/test_pm_present'), '--plan', f.name], capture_output=True, text=True)
    finally:
        Path(f.name).unlink()
    assert result.returncode == 0, result.stdout + result.stderr
    return {line.split()[1]: line for line in result.stdout.splitlines() if line.startswith('package ')}


class PlanText(unittest.TestCase):
    def test_install_upgrade_and_remove_plans_are_read_as_written(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d))
            s.offer(s.main, 'app', '1.0', b'app', depends=['provider >= 1.1'])
            s.offer(s.extra, 'provider', '1.2', b'provider')
            s.add_both(self)
            got = read_back(plan_of('source-install', s.root, 'app'))
            self.assertIn('package app 1.0 3 selected=1 changed=1 verified=1 create=5 replace=0 remove=0', got['app'])
            self.assertIn('selected=1 changed=1 verified=1 create=5', got['provider'])
            self.assertEqual(confirmed('source-install', s.root, 'app').returncode, 0)
            s.offer(s.main, 'app', '2.0', b'new-bytes-here', depends=['provider >= 1.1'])
            self.assertEqual(cli('source-refresh', s.root).returncode, 0)
            got = read_back(plan_of('source-install', s.root, 'app'))
            self.assertIn('package app 2.0 3 selected=1 changed=1 verified=1 create=0 replace=2 remove=0 preserve=3', got['app'])
            self.assertIn('changed=0', got['provider'])
            got = read_back(plan_of('remove', s.root, 'app'))
            self.assertIn('package app - 0 selected=0 changed=1 verified=0 create=0 replace=0 remove=5', got['app'])


if __name__ == '__main__':
    unittest.main()
