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
import test_client as clients
from test_sources import Sources, cli, confirmed, body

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


class UpdateAll(unittest.TestCase):
    """PkgManager's Update all: every plan made and shown once, then each
    name carried out; a name with no plan is reported and the others go on."""

    def worker(self, s, names, choice):
        result = subprocess.run([str(clients.WORKER), str(s.root), names, '57', str(choice)],
                                capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    def versions(self, s):
        return {r['descriptor']['body']['name']: r['descriptor']['body']['version'] for r in body(s.root)['installed']}

    def test_same_revision_from_new_source_needs_new_approval(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d))
            for name in ('tool', 'client'):
                s.offer(s.main, name, '1.0', b'one')
            s.offer(s.extra, 'other', '1.0', b'x')
            s.add_both(self)
            for name in ('tool', 'client'):
                self.assertEqual(confirmed('source-install', s.root, name).returncode, 0)
            s.offer(s.extra, 'tool', '2.0', b'two')
            s.offer(s.extra, 'client', '2.0', b'preview')
            with subprocess.Popen([clients.WORKER, s.root, 'tool,client', '57', '58'],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as proc:
                try:
                    for line in proc.stdout:
                        if line.startswith('Waiting for batch confirmation'):
                            break
                    else:
                        self.fail('missing confirmation')
                    s.offer(s.main, 'client', '2.0', b'new build')
                    out, _ = proc.communicate('y', timeout=60)
                finally:
                    if proc.poll() is None:
                        proc.kill()
            self.assertIn('status 8 previews 1 n 2 done 1 failed 1 stopped 0 first client', out)
            self.assertEqual((s.root / 'client/Drawer/program').read_bytes(), b'one')
            self.assertEqual((s.root / 'tool/Drawer/program').read_bytes(), b'two')

    def test_one_confirmation_for_every_update(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d))
            s.offer(s.main, 'app', '1.0', b'app', depends=['provider >= 1.1'])
            s.offer(s.extra, 'provider', '1.2', b'provider')
            s.offer(s.main, 'tool', '1.0', b'tool')
            s.add_both(self)
            for name in ('app', 'tool'):
                self.assertEqual(confirmed('source-install', s.root, name).returncode, 0)
            s.offer(s.main, 'app', '2.0', b'app2', depends=['provider >= 1.3'])
            s.offer(s.extra, 'provider', '1.3', b'provider13')
            s.offer(s.main, 'tool', '1.1', b'tool11')
            self.assertEqual(cli('source-refresh', s.root).returncode, 0)
            before = (s.root / '.apkg/state').read_bytes()
            self.assertIn('status 16 previews 1 n 3 done 0 failed 1 stopped 1', self.worker(s, 'app,tool,absent', 0))
            self.assertEqual((s.root / '.apkg/state').read_bytes(), before)
            out = self.worker(s, 'app,tool,absent', 1)
            self.assertIn('status 5 previews 1 n 3 done 2 failed 1 stopped 0 first absent', out)
            self.assertEqual(self.versions(s), {'app': '2.0', 'provider': '1.3', 'tool': '1.1'})
            self.assertIn('status 0 previews 0 n 2 done 0 failed 0', self.worker(s, 'app,tool', 1))

    def paused(self, s, names, between):
        """Update all with a pause after the preview: `between` runs while
        the user reads the plan; then the user proceeds."""
        with subprocess.Popen([clients.WORKER, s.root, names, '57', '58'],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as proc:
            try:
                for line in proc.stdout:
                    if line.startswith('Waiting for batch confirmation'):
                        break
                else:
                    self.fail('missing confirmation')
                between()
                out, _ = proc.communicate('y', timeout=120)
            finally:
                if proc.poll() is None:
                    proc.kill()
        return out

    def three_apps(self, d):
        s = Sources(Path(d))
        s.offer(s.main, 'app', '1.0', b'app1')
        s.offer(s.main, 'tool', '1.0', b'tool1')
        s.offer(s.extra, 'client', '1.0', b'client1')
        s.add_both(self)
        for name in ('app', 'tool', 'client'):
            self.assertEqual(confirmed('source-install', s.root, name).returncode, 0)
        s.offer(s.main, 'app', '2.0', b'app2')
        s.offer(s.main, 'tool', '2.0', b'tool2')
        s.offer(s.extra, 'client', '2.0', b'client2')
        self.assertEqual(cli('source-refresh', s.root).returncode, 0)
        return s

    def test_newer_version_after_approval_is_not_installed_unshown(self):
        with tempfile.TemporaryDirectory() as d:
            s = self.three_apps(d)
            # The source republished after the plan was shown: what comes from
            # it is shown again before it is installed, even app 2.0, whose
            # bytes did not change. client, from the other source, goes on.
            out = self.paused(s, 'app,tool,client', lambda: s.offer(s.main, 'tool', '3.0', b'tool3'))
            self.assertIn('n 3 done 1 failed 2', out)
            self.assertIn('updated: client', out)
            self.assertIn('changed since it was shown, run Update all again to confirm: app, tool', out)
            self.assertEqual(self.versions(s), {'app': '1.0', 'tool': '1.0', 'client': '2.0'})
            out = self.worker(s, 'app,tool,client', 1)
            self.assertIn('updated: app, tool', out)
            self.assertEqual(self.versions(s), {'app': '2.0', 'tool': '3.0', 'client': '2.0'})

    def test_unreachable_source_after_approval_leaves_the_others_updated(self):
        with tempfile.TemporaryDirectory() as d:
            s = self.three_apps(d)
            moved = Path(d) / 'extra-away'
            out = self.paused(s, 'app,tool,client', lambda: s.extra.rename(moved))
            self.assertIn('n 3 done 2 failed 1', out)
            self.assertIn('updated: app, tool', out)
            self.assertIn('not updated, try again: client (', out)
            self.assertEqual(self.versions(s), {'app': '2.0', 'tool': '2.0', 'client': '1.0'})
            moved.rename(s.extra)
            out = self.worker(s, 'app,tool,client', 1)
            self.assertIn('done 1 failed 0', out)
            self.assertIn('updated: client', out)
            self.assertEqual(self.versions(s), {'app': '2.0', 'tool': '2.0', 'client': '2.0'})

    def test_download_cut_off_leaves_that_one_to_try_again(self):
        from test_http_channel import serve
        from test_sources import OTHER
        from test_channel import CHANNEL
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d))
            s.offer(s.main, 'app', '1.0', b'app1')
            s.offer(s.extra, 'client', '1.0', b'client1')
            with serve(s.extra) as (url, server):
                self.assertEqual(confirmed('source-add', s.root, 'main', s.main, CHANNEL).returncode, 0)
                result = confirmed('source-add', s.root, 'extra', url, OTHER)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                for name in ('app', 'client'):
                    self.assertEqual(confirmed('source-install', s.root, name).returncode, 0)
                s.offer(s.main, 'app', '2.0', b'app2')
                s.offer(s.extra, 'client', '2.0', b'client2' * 4096)
                self.assertEqual(cli('source-refresh', s.root).returncode, 0)
                # The connection drops halfway through client's archive.
                server.mode = 'short'
                out = self.worker(s, 'app,client', 1)
                self.assertIn('done 1 failed 1', out)
                self.assertIn('updated: app', out)
                self.assertIn('not updated, try again: client (', out)
                self.assertEqual(self.versions(s), {'app': '2.0', 'client': '1.0'})
                server.mode = 'normal'
                out = self.worker(s, 'app,client', 1)
                self.assertIn('updated: client', out)
                self.assertEqual(self.versions(s), {'app': '2.0', 'client': '2.0'})

    def test_declined_update_all_changes_nothing_and_reports_nothing(self):
        with tempfile.TemporaryDirectory() as d:
            s = self.three_apps(d)
            before = (s.root / '.apkg/state').read_bytes()
            out = self.worker(s, 'app,tool,client', 0)
            self.assertIn('done 0 failed 0', out)
            self.assertIn('report \n', out)
            self.assertEqual((s.root / '.apkg/state').read_bytes(), before)

    def test_shared_dependency_upgraded_once_for_two_updates(self):
        """Both updates need the same newer provider: the first item
        upgrades it, the second must still be carried out, not refused
        as a changed plan."""
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d))
            s.offer(s.extra, 'provider', '1.2', b'provider')
            s.offer(s.main, 'app', '1.0', b'app', depends=['provider >= 1.1'])
            s.offer(s.main, 'tool', '1.0', b'tool', depends=['provider >= 1.1'])
            s.add_both(self)
            for name in ('app', 'tool'):
                self.assertEqual(confirmed('source-install', s.root, name).returncode, 0)
            s.offer(s.extra, 'provider', '1.3', b'provider13')
            s.offer(s.main, 'app', '2.0', b'app2', depends=['provider >= 1.3'])
            s.offer(s.main, 'tool', '2.0', b'tool2', depends=['provider >= 1.3'])
            self.assertEqual(cli('source-refresh', s.root).returncode, 0)
            out = self.worker(s, 'app,tool', 1)
            self.assertIn('status 0 previews 1 n 2 done 2 failed 0', out)
            self.assertEqual(self.versions(s), {'app': '2.0', 'provider': '1.3', 'tool': '2.0'})


if __name__ == '__main__':
    unittest.main()
