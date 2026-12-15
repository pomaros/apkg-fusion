# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tomasz Staniak
"""A copied root receives a new identity: state kept, history usable, once per copy."""
import ctypes as C
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from support import *
import test_client as clients
import test_operations as operations

lib.apkg_plan_root_renew.argtypes = [C.c_void_p, C.c_void_p, C.POINTER(C.c_void_p), C.c_void_p]
lib.apkg_plan_root_renew.restype = C.c_int
lib.apkg_plan_sources.argtypes = [C.c_void_p, C.c_void_p, Text, C.POINTER(C.c_void_p), C.c_void_p]
lib.apkg_plan_sources.restype = C.c_int
RENEW = 11


def body(root):
    return json.loads((root / '.apkg/state').read_bytes())['body']


def copy(root, to):
    """A distribution copy: the root and everything kept beside it."""
    shutil.copytree(root, to, symlinks=True)
    for sibling in root.parent.glob(root.name + '.apkg-*'):
        target = to.parent / (to.name + sibling.name[len(root.name):])
        if sibling.is_dir():
            shutil.copytree(sibling, target, symlinks=True)
        else:
            shutil.copy2(sibling, target)


def renew(root, *options):
    return clients.cli('root-renew', root, *options)


def value(result, key):
    for line in result.stdout.splitlines():
        if line.startswith(key + '='):
            return line[len(key) + 1:]
    return None


def crash(root, point):
    # A separate process: recovery must not depend on anything in memory.
    program = ('import sys; from test_root_renew import renew_with_fault; '
               'renew_with_fault(sys.argv[1], %d)' % point)
    return subprocess.run([sys.executable, '-c', program, str(root)],
                          cwd=Path(__file__).parent).returncode


def renew_with_fault(root, point):
    code, c = open_ctx(Path(root), 1)
    assert code == 0
    code, s = snapshot(c)
    assert code == 0
    p = C.c_void_p()
    assert lib.apkg_plan_root_renew(c, s, C.byref(p), None) == 0
    code, a = approve(c, p)
    assert code == 0
    lib.apkg_test_fault(point, 2)
    execute(c, p, a)


class RootRenewal(unittest.TestCase):
    def tearDown(self):
        lib.apkg_test_fault(0, 0)

    def ok(self, result):
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result

    def prepared(self, d):
        root = Path(d) / 'medium'
        c = init(root)
        operations.install(c, descriptor())
        code, s = snapshot(c)
        self.assertEqual(code, 0)
        raw = json.dumps([dict(endpoint='http://example.invalid/channel',
                               id='cd' * 16, name='main')],
                         sort_keys=True, separators=(',', ':')).encode()
        data = C.create_string_buffer(raw)
        plan = C.c_void_p()
        self.assertEqual(lib.apkg_plan_sources(c, s, Text(C.cast(data, C.c_void_p), len(raw)),
                                               C.byref(plan), None), 0)
        self.assertEqual(operations.run_plan(c, plan), (0, 1))
        lib.apkg_plan_free(plan)
        lib.apkg_snapshot_free(s)
        lib.apkg_close(c)
        return root

    def test_copy_renews_once_and_keeps_state_and_sources(self):
        with tempfile.TemporaryDirectory() as d:
            medium = self.prepared(d)
            installed = Path(d) / 'installed'
            copy(medium, installed)
            before = body(installed)
            preview = renew(installed)
            self.assertEqual(preview.returncode, 16, preview.stdout + preview.stderr)
            self.assertIn('Renew root identity', preview.stdout)
            self.assertIn('Root identity: ' + before['root_id'], preview.stdout)
            self.assertEqual(body(installed), before)
            self.assertFalse(Path(str(installed) + '.apkg-identity').exists())
            first = self.ok(renew(installed, '--if-copied', '--yes'))
            self.assertEqual(value(first, 'renewed'), 'yes')
            after = body(installed)
            self.assertEqual(after['root_id'], value(first, 'root_id'))
            self.assertNotEqual(after['root_id'], before['root_id'])
            self.assertEqual(body(medium)['root_id'], before['root_id'])
            self.assertEqual(int(after['generation']), int(before['generation']) + 1)
            for key in ('installed', 'policy', 'sources', 'channel_heads',
                        'qualification_records', 'package_generation', 'target'):
                self.assertEqual(after[key], before[key], key)
            self.assertEqual((installed / 'demo/hello').read_bytes(), b'hello\n')
            self.assertEqual(clients.cli('source-list', installed).stdout,
                             clients.cli('source-list', medium).stdout)
            # Every later boot: nothing to do, nothing written.
            state = (installed / '.apkg/state').read_bytes()
            again = self.ok(renew(installed, '--if-copied', '--yes'))
            self.assertEqual(value(again, 'renewed'), 'no')
            self.assertEqual(value(again, 'root_id'), after['root_id'])
            self.assertEqual((installed / '.apkg/state').read_bytes(), state)
            # A copy of the renewed root is another root again.
            clone = Path(d) / 'clone'
            copy(installed, clone)
            third = self.ok(renew(clone, '--if-copied', '--yes'))
            self.assertEqual(value(third, 'renewed'), 'yes')
            self.assertNotIn(body(clone)['root_id'], (before['root_id'], after['root_id']))
            # An explicit request renews even an already renewed root.
            explicit = self.ok(renew(installed, '--yes'))
            self.assertEqual(value(explicit, 'renewed'), 'yes')
            self.assertNotEqual(body(installed)['root_id'], after['root_id'])

    def test_confirm_digest_and_refusals(self):
        with tempfile.TemporaryDirectory() as d:
            root = self.prepared(d)
            preview = renew(root)
            digest = preview.stderr.split('--confirm ')[1].split()[0]
            self.assertEqual(renew(root, '--confirm', '0' * 64).returncode, 16)
            # The identity is new each time: a digest never approves twice.
            self.assertEqual(renew(root, '--confirm', digest).returncode, 16)
            self.assertEqual(renew(root, '--yes', '--confirm', digest).returncode, 1)
            self.assertEqual(renew(Path(d) / 'absent', '--yes').returncode, 5)
            journal = Path(str(root) + '.apkg-transaction')
            journal.mkdir()
            before = (root / '.apkg/state').read_bytes()
            pending = renew(root, '--if-copied', '--yes')
            self.assertEqual(pending.returncode, 9, pending.stdout + pending.stderr)
            self.assertIn('recover', pending.stderr)
            self.assertEqual((root / '.apkg/state').read_bytes(), before)
            journal.rmdir()

    def test_rollback_crosses_renewal_but_not_the_renewal_itself(self):
        with tempfile.TemporaryDirectory() as d:
            medium = self.prepared(d)
            installed = Path(d) / 'installed'
            copy(medium, installed)
            self.ok(renew(installed, '--if-copied', '--yes'))
            renewed = body(installed)['root_id']
            record = next(p for p in installed.parent.glob('installed.apkg-history.*')
                          if json.loads((p / 'plan').read_bytes())['body'].get('kind') == str(RENEW))
            self.assertEqual(clients.cli('rollback', installed, record).returncode, 17)
            # Only the renewal links the earlier identity to this root.
            aside = Path(d) / 'aside'
            record.rename(aside)
            self.assertEqual(clients.cli('rollback-last', installed, 'demo').returncode, 5)
            aside.rename(record)
            preview = clients.cli('rollback-last', installed, 'demo')
            self.assertEqual(preview.returncode, 16, preview.stdout + preview.stderr)
            clients.OperationClients().commit('rollback-last', installed, 'demo')
            self.assertFalse((installed / 'demo').exists())
            self.assertEqual(body(installed)['installed'], [])
            self.assertEqual(body(installed)['root_id'], renewed)
            self.assertTrue((medium / 'demo/hello').exists())

    def test_interrupted_renewal_finishes_or_restores(self):
        with tempfile.TemporaryDirectory() as d:
            root = self.prepared(d)
            before = body(root)
            self.assertEqual(crash(root, 2), 99)  # before the decision
            self.assertEqual(renew(root, '--yes').returncode, 9)
            self.ok(clients.cli('recover', root))
            self.assertEqual(body(root), before)
            self.assertEqual(crash(root, 4), 99)  # after the decision
            self.ok(clients.cli('recover', root))
            after = body(root)
            self.assertNotEqual(after['root_id'], before['root_id'])
            self.assertEqual(after['installed'], before['installed'])
            # The record of the renewal is written by the command only, so
            # the boot-time call renews once more and then stays put.
            self.assertEqual(value(self.ok(renew(root, '--if-copied', '--yes')), 'renewed'), 'yes')
            self.assertEqual(value(self.ok(renew(root, '--if-copied', '--yes')), 'renewed'), 'no')

    def test_stage_work_follows_the_root(self):
        with tempfile.TemporaryDirectory() as d:
            root = self.prepared(d)
            work = Path(d) / 'work'
            work.mkdir()
            owner = work / '.apkg-stage-root'
            owner.write_text(body(root)['root_id'])
            (work / 'Pending').write_text('apkg-system-1\n')
            refused = renew(root, '--stage-work', work, '--yes')
            self.assertEqual(refused.returncode, 14, refused.stdout + refused.stderr)
            self.assertEqual(owner.read_text(), body(root)['root_id'])
            (work / 'Pending').unlink()
            result = self.ok(renew(root, '--stage-work', work, '--yes'))
            self.assertEqual(owner.read_text(), value(result, 'root_id'))
            owner.write_text('ab' * 16)
            self.assertEqual(renew(root, '--stage-work', work, '--yes').returncode, 14)
            self.assertEqual(owner.read_text(), 'ab' * 16)


if __name__ == '__main__':
    unittest.main()
