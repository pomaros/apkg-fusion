# SPDX-License-Identifier: MIT
# Copyright (c) 2026 John Knipper
"""Retirement of old builds from a signed file channel (tools/apkg-channel
--keep): the newest builds of each package and target stay, the snapshot
moves one sequence on, and clients still select the newest build."""
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from test_author import build, key_fixture
from test_channel import CHANNEL
from test_file_channel import PUBLISH, channel_key, head, snapshot_document
from test_system_packages import drawer, fields, grant
import test_client as clients

TARGET = 'x86_64-aros-v11-native'


def tool(*args, keep=None, day=None):
    command = [sys.executable, str(PUBLISH), *map(str, args), '--engine', str(clients.CLI)]
    if keep is not None:
        command += ['--keep', str(keep)]
    if day:
        command += ['--published-on', day]
    return subprocess.run(command, capture_output=True, text=True)


def builds(document, name='aros-system'):
    return sorted((e['descriptor']['body']['target'], e['descriptor']['body']['version'])
                  for e in document['body']['entries'] if e['descriptor']['body']['name'] == name)


class Retirement(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.d = Path(tmp.name)
        self.key = key_fixture(self.d / 'author.key')
        self.channel_key = channel_key(self.d / 'channel.key')
        self.channel = self.d / 'channel'
        self.archives = {}

    def archive(self, version, abi='v11', name='aros-system'):
        """A system package build; abi v1 is a second target of the same package."""
        label = f'{name}-{version}-{abi}'
        base = self.d / label
        base.mkdir()
        source = drawer(base, {'C/Copy': f'copy {version}', 'S/Startup': 'startup'}, version=version)
        manifest = source.with_name(source.name + '.arospkg.toml')
        manifest.write_text(manifest.read_text().replace('abi = "v11"', f'abi = "{abi}"')
                            .replace('id = "aros-system"', f'id = "{name}"'))
        path = self.d / (label + '.pkg')
        done = build(source, path, self.key)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.archives[label] = path
        return path

    def publish(self, archive, keep=None, day=None):
        done = tool(archive, '--directory', self.channel, '--id', CHANNEL, '--sign', self.channel_key, keep=keep, day=day)
        self.assertEqual(done.returncode, 0, done.stderr)
        return json.loads(done.stdout)

    def retire(self, keep, day=None):
        return tool('--directory', self.channel, '--id', CHANNEL, '--sign', self.channel_key, keep=keep, day=day)

    def verified(self):
        """The current snapshot verifies under the channel key."""
        snapshot = self.channel / 'snapshots' / head(self.channel)
        check = clients.cli('verify-object', 'channel', snapshot / 'channel.json', snapshot / 'channel.signature.json')
        self.assertEqual(check.returncode, 0, check.stderr)
        self.assertEqual(json.loads(check.stdout)['sha256'], head(self.channel))
        return snapshot_document(self.channel)

    def archive_names(self):
        return sorted(p.name for p in (self.channel / 'archives').iterdir())

    def entry(self, version, target=TARGET):
        return next(e for e in snapshot_document(self.channel)['body']['entries']
                    if (e['descriptor']['body']['version'], e['descriptor']['body']['target']) == (version, target))

    def test_keep_retires_the_oldest_builds_of_each_package_and_target(self):
        self.publish(self.archive('1.0'), day='2026-01-01')
        self.publish(self.archive('1.1'), day='2026-02-01')
        self.publish(self.archive('1.0', abi='v1'), day='2026-03-01')
        self.publish(self.archive('1.0', name='other-system'), day='2026-03-01')
        root = self.d / 'root'
        root.mkdir()
        policy = self.d / 'policy.json'
        policy.write_bytes(grant(channel=True))
        update = ('channel-update', root, self.channel, CHANNEL, 'aros-system', '--policy', policy, '--yes')
        done = clients.cli(*update, '--target', TARGET)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertEqual((root / 'C/Copy').read_text(), 'copy 1.1')
        before = len(self.archive_names())

        # One publication: 1.2 arrives and 1.0 of that target leaves.
        answer = self.publish(self.archive('1.2'), keep=2, day='2026-04-01')
        self.assertEqual((answer['changed'], answer['sequence'], answer['archives_removed']), (True, '5', 1))
        self.assertEqual(answer['retired'], [dict(name='aros-system', revision='1', target=TARGET, version='1.0')])
        document = self.verified()
        self.assertEqual(builds(document), [('x86_64-aros-v1-native', '1.0'), (TARGET, '1.1'), (TARGET, '1.2')])
        self.assertEqual(builds(document, 'other-system'), [(TARGET, '1.0')])
        self.assertEqual(len(self.archive_names()), before)              # one in, one out
        self.assertEqual(sorted(e['archive']['sha256'] + '.pkg' for e in document['body']['entries']), self.archive_names())
        # The first days survive the build they were first recorded on.
        self.assertEqual(self.entry('1.2')['publication'], dict(app_first_added='2026-01-01', first_added='2026-01-01'))

        # Unchanged: the same archive again under the same rule.
        reference = (self.channel / 'current').read_bytes()
        again = self.publish(self.archives['aros-system-1.2-v11'], keep=2, day='2026-04-02')
        self.assertEqual((again['changed'], again['sequence'], again['retired'], again['archives_removed']), (False, '5', [], 0))
        self.assertEqual((self.channel / 'current').read_bytes(), reference)

        # Retirement alone, one sequence on.
        done = self.retire(1, day='2026-04-02')
        self.assertEqual(done.returncode, 0, done.stderr)
        answer = json.loads(done.stdout)
        self.assertEqual((answer['changed'], answer['sequence'], [r['version'] for r in answer['retired']]), (True, '6', ['1.1']))
        self.assertEqual(builds(self.verified()), [('x86_64-aros-v1-native', '1.0'), (TARGET, '1.2')])
        again = json.loads(self.retire(1, day='2026-04-02').stdout)
        self.assertEqual((again['changed'], again['sequence']), (False, '6'))

        # The client still selects the newest build, and the root's replay
        # floor accepts the later sequences.
        mirror = self.d / 'mirror'
        mirrored = fields(clients.cli('channel-mirror', root, self.channel, CHANNEL, 'aros-system', mirror).stdout)
        self.assertEqual((mirrored['version'], mirrored['update']), ('1.2', 'ready'))
        done = clients.cli(*update)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertEqual((root / 'C/Copy').read_text(), 'copy 1.2')
        mirrored = fields(clients.cli('channel-mirror', root, self.channel, CHANNEL, 'aros-system', mirror).stdout)
        self.assertEqual(mirrored['update'], 'current')

        # A later build keeps the first days although 1.0 is gone.
        self.publish(self.archive('1.3'), keep=1, day='2026-05-01')
        self.assertEqual(self.entry('1.3')['publication'], dict(app_first_added='2026-01-01', first_added='2026-01-01'))
        # A build older than those kept is refused, not published and retired.
        reference = (self.channel / 'current').read_bytes()
        refused = tool(self.archives['aros-system-1.0-v11'], '--directory', self.channel, '--id', CHANNEL,
                       '--sign', self.channel_key, keep=1, day='2026-05-01')
        self.assertNotEqual(refused.returncode, 0)
        self.assertIn('older than the 1 newest', refused.stderr)
        self.assertEqual((self.channel / 'current').read_bytes(), reference)

    def test_builds_without_an_order_are_not_retired(self):
        self.publish(self.archive('2.0-test1'), day='2026-01-01')
        self.publish(self.archive('2.0-rc1'), day='2026-01-01')
        reference = (self.channel / 'current').read_bytes()
        refused = self.retire(1, day='2026-01-02')
        self.assertNotEqual(refused.returncode, 0)
        self.assertIn('no defined order', refused.stderr)
        self.assertEqual((self.channel / 'current').read_bytes(), reference)
        # Numbers compare as numbers; a pre-release precedes its release.
        for version in ('2.0', '10.0-preview2', '9.0', '10.0'):
            self.publish(self.archive(version, name='other-system'), day='2026-01-02')
        done = self.retire(2, day='2026-01-02')
        self.assertEqual(done.returncode, 0, done.stderr)
        document = self.verified()
        self.assertEqual(builds(document, 'other-system'), [(TARGET, '10.0'), (TARGET, '10.0-preview2')])
        self.assertEqual(builds(document), [(TARGET, '2.0-rc1'), (TARGET, '2.0-test1')])   # two kept: nothing to order

    def test_archives_an_interrupted_retirement_left_are_removed(self):
        self.publish(self.archive('1.0'), day='2026-01-01')
        orphan = self.channel / 'archives' / ('ab' * 32 + '.pkg')
        orphan.write_bytes(b'left by a retirement that stopped after its commit')
        foreign = self.channel / 'archives' / 'README'
        foreign.write_text('not an archive name')
        done = self.retire(1, day='2026-01-01')
        self.assertEqual(done.returncode, 0, done.stderr)
        answer = json.loads(done.stdout)
        self.assertEqual((answer['changed'], answer['sequence'], answer['archives_removed']), (False, '1', 1))
        self.assertFalse(orphan.exists())
        self.assertTrue(foreign.exists())
        # Without --keep a publication never removes an archive.
        orphan.write_bytes(b'x')
        self.publish(self.archive('1.1'), day='2026-01-02')
        self.assertTrue(orphan.exists())

    def test_retirement_needs_a_rule_and_an_existing_channel(self):
        self.assertIn('--keep N', self.retire(None).stderr)
        self.assertIn('no current snapshot', self.retire(1).stderr)
        self.publish(self.archive('1.0'), day='2026-01-01')
        self.publish(self.archive('1.1'), day='2026-01-02')
        reference = (self.channel / 'current').read_bytes()
        self.assertIn('at least 1', self.retire(0).stderr)
        self.assertIn('precedes the previous', self.retire(1, day='2026-01-01').stderr)
        self.assertEqual((self.channel / 'current').read_bytes(), reference)


if __name__ == '__main__':
    unittest.main()
