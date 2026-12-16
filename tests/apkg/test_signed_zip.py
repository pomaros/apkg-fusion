# SPDX-License-Identifier: MIT
# Copyright (c) 2026 John Knipper
"""One standard ZIP for manual use, the engine and offline system recovery."""
import hashlib
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import unittest
import zipfile

from support import state
from test_author import author_fixture, build, key_fixture, members
import test_client as clients
from test_client import cli
from test_file_channel import publish, channel_key
from test_channel import seed, CHANNEL
import test_system_staging as staging


class SignedZip(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.d = Path(tmp.name)
        self.src, self.root = self.d / 'Drawer', self.d / 'root'
        self.archive = self.d / 'app.zip'
        self.key = key_fixture(self.d / 'author')
        author_fixture(self.src)
        (self.src / 'blank').write_bytes(b'')
        (self.src / 'copy').write_bytes(b'body')
        (self.src / 'large').write_bytes(random.Random(11).randbytes(131072))
        self.before = state(self.root, policy=seed())
        self.ok(build(self.src, self.archive, self.key, '--format', 'zip'))

    def ok(self, result):
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_exact_descriptor_manual_extract_and_install(self):
        pkg = self.d / 'app.pkg'
        self.ok(build(self.src, pkg, self.key))
        original = members(pkg)
        with zipfile.ZipFile(self.archive) as z:
            self.assertIsNone(z.testzip())
            for name in ('descriptor.json', 'signature.json'):
                self.assertEqual(z.read('.apkg/' + name), original[name])
            z.extractall(self.d / 'manual')
        clients.OperationClients().commit('install', self.root, self.archive)
        installed = self.root / 'demo'
        for f in ('program', '.hidden', 'copy', 'blank', 'large', 'Package.arospkg.toml'):
            self.assertEqual((installed / 'Drawer' / f).read_bytes(),
                             (self.d / 'manual/Drawer' / f).read_bytes())
        self.assertTrue((installed / 'Drawer/Empty').is_dir())
        self.assertFalse((installed / '.apkg').exists())
        self.assertIn('missing 0', cli('verify', self.root, 'demo').stdout)

    def test_upgrade_preserves_edits_and_rolls_back_offline(self):
        ops = clients.OperationClients()
        ops.commit('install', self.root, self.archive)
        installed = self.root / 'demo/Drawer'
        (installed / '.hidden').write_bytes(b'local')
        (installed / 'personal').write_bytes(b'mine')
        manifest = self.d / 'Drawer.arospkg.toml'
        manifest.write_text(manifest.read_text().replace('version = "1.2"', 'version = "2.0"'))
        (self.src / 'program').write_bytes(b'new')
        (self.src / '.hidden').write_bytes(b'new default')
        update = self.d / 'updated.zip'
        self.ok(build(self.src, update, self.key, '--format', 'zip'))
        ops.commit('upgrade', self.root, update)
        self.assertEqual((installed / 'program').read_bytes(), b'new')
        self.assertEqual((installed / '.hidden').read_bytes(), b'local')
        self.assertEqual((installed / 'personal').read_bytes(), b'mine')
        self.archive.unlink()
        update.unlink()
        ops.commit('rollback-last', self.root, 'demo')
        self.assertEqual((installed / 'program').read_bytes(), b'body')
        self.assertEqual((installed / '.hidden').read_bytes(), b'local')
        self.assertEqual((installed / 'personal').read_bytes(), b'mine')

    def test_publication_keeps_original_zip(self):
        channel = self.d / 'channel'
        self.ok(publish(self.archive, channel, channel_key(self.d / 'publisher')))
        data = self.archive.read_bytes()
        cached = channel / 'archives' / (hashlib.sha256(data).hexdigest() + '.pkg')
        self.assertEqual(cached.read_bytes(), data)
        policy = self.d / 'policy'
        policy.write_bytes(seed())
        self.ok(cli('channel-update', self.root, channel, CHANNEL, 'demo',
                    '--policy', policy, '--yes'))
        self.assertEqual((self.root / 'demo/Drawer/program').read_bytes(), b'body')

    def test_wrong_trust_and_bad_members_never_commit_even_with_warm_cache(self):
        other = self.d / 'other'
        state(other)
        self.assertEqual(cli('archive-check', other, self.archive).returncode, 12)
        self.ok(cli('archive-check', self.root, self.archive))
        with zipfile.ZipFile(self.archive) as z:
            rows = [(n, z.read(n)) for n in z.namelist()]
            attrs = {item.filename: item.external_attr for item in z.infolist()}
        def rewrite(path, entries):
            with zipfile.ZipFile(path, 'w') as archive:
                for name, data in entries:
                    entry = zipfile.ZipInfo(name)
                    entry.external_attr = attrs.get(name, 0)
                    archive.writestr(entry, data)
        stored = self.d / 'stored.zip'
        rewrite(stored, rows)
        self.ok(cli('archive-check', self.root, stored))
        def replace(name, data):
            return [(n, data if name == n else b) for n, b in rows]
        bad = self.d / 'bad.zip'
        variants = [rows[2:], rows[:-1], rows + [('extra', b'other')],
                    replace('Drawer/program', b'edit'), replace('Drawer/copy', b'edit'),
                    replace('.apkg/signature.json', b'{}'),
                    replace('.apkg/descriptor.json', rows[0][1].replace(b'demo', b'other')),
                    rows[:-1] + [('SYS:other', b'body')], rows[:-1] + [('../other', b'body')]]
        for number, variant in enumerate(variants):
            with self.subTest(case=number):
                rewrite(bad, variant)
                self.assertNotIn(cli('install', self.root, bad).returncode, (0, 16))
                self.assertNotEqual(cli('archive-check', self.root, bad).returncode, 0)
        data = self.archive.read_bytes()
        for damaged in (data[:-1], data + b'junk', data.replace(b'Drawer/copy', b'Drawer/bad!', 1)):
            bad.write_bytes(damaged)
            self.assertNotEqual(cli('archive-check', self.root, bad).returncode, 0)
        self.assertEqual((self.root / '.apkg/state').read_bytes(), self.before)
        self.assertFalse((self.root / 'demo').exists())

    def test_system_recovery_from_zip_mirror_without_objects_or_network(self):
        s = staging.Staging()
        self.addCleanup(s.doCleanups)
        s.setUp()
        archive = s.d / 'system.zip'
        self.ok(build(s.d / 'sys2.0', archive, s.key, '--format', 'zip'))
        s.channel = s.d / 'zip-channel'
        self.ok(publish(s.d / '1.0.pkg', s.channel, s.channel_key))
        self.ok(publish(archive, s.channel, s.channel_key))
        with staging.serve(s.channel) as (url, server):
            s.ok(s.stage(url), 'staged')
        s.channel.rename(s.d / 'offline')
        script = ('from test_system_staging import fault, lib; import sys; '
                  'lib.ak_register_archive_readers(); fault(*sys.argv[1:], None, 4, 2)')
        result = subprocess.run([sys.executable, '-c', script, s.root, s.work, s.policy],
                                cwd=Path(__file__).parent)
        self.assertEqual(result.returncode, 99)
        for obj in (s.work / 'Store/objects').iterdir():
            obj.unlink()
        s.pending.unlink()
        s.ok(s.boot(), 'recovered')
        s.updated()
        s.ok(s.boot(), 'idle')
