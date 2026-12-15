# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tomasz Staniak
"""Software Sources: enabled state, kept indexes, search, limits,
distribution defaults and the separate system source."""
import json
import re
import shutil
import tempfile
import unittest
from pathlib import Path
from support import *
import test_client as clients
from test_author import author_fixture, key_fixture, build
from test_channel import CHANNEL
from test_file_channel import channel_key, publish
from test_sources import Sources, cli, confirmed, body, OTHER

LIMIT, NOT_FOUND, CONFLICT, POLICY, NETWORK = 3, 5, 14, 17, 18


def rows(result):
    return [line.split('\t') for line in result.stdout.splitlines() if '\t' in line]


def by_name(result):
    return {r[0]: r for r in rows(result)}


def as_json(result):
    """The JSON line of a command, which must be canonical: the engine's own
    strict reader takes only sorted keys, string numbers and no spaces."""
    text = result.stdout.split('\nstatus=')[0]
    value = json.loads(text)
    assert text == json.dumps(value, sort_keys=True, separators=(',', ':'), ensure_ascii=False), text
    assert not re.search(r'\d', re.sub(r'"(?:[^"\\]|\\.)*"', '""', text)), text
    return value


def listing(root):
    result = cli('source-list', root, '--json')
    assert result.returncode == 0, result.stdout + result.stderr
    return as_json(result)


def kept(root):
    return Path(str(root) + '.apkg-sources')


class EnabledState(unittest.TestCase):
    def test_disabled_source_is_listed_but_not_searched_refreshed_or_installed(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d)); s.offer(s.main, 'client', '1.2', b'old'); s.offer(s.extra, 'client', '2.0', b'new')
            s.add_both(self)
            state = (s.root / '.apkg/state').read_bytes()
            self.assertEqual(cli('source-disable', s.root, 'extra').returncode, 0)
            self.assertEqual((s.root / '.apkg/state').read_bytes(), state)
            self.assertEqual([r[4] for r in rows(cli('source-list', s.root))], ['enabled', 'disabled'])
            self.assertEqual([x['enabled'] for x in listing(s.root)['sources']], [True, False])
            found = by_name(cli('source-search', s.root, 'client'))
            self.assertEqual(found['client'][1:4], ['1.2-r3', 'main', 'install'])
            refreshed = rows(cli('source-refresh', s.root))
            self.assertEqual([r[0] for r in refreshed], ['main'])
            result = confirmed('source-install', s.root, 'client')
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual((s.root / 'client/Drawer/program').read_bytes(), b'old')
            self.assertEqual(cli('source-enable', s.root, 'extra').returncode, 0)
            found = by_name(cli('source-search', s.root, 'client'))
            self.assertEqual(found['client'][1:5], ['2.0-r3', 'extra', 'upgrade', 'main=1.2-r3'])
            result = confirmed('source-install', s.root, 'client')
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual((s.root / 'client/Drawer/program').read_bytes(), b'new')
            self.assertEqual(cli('source-disable', s.root, 'absent').returncode, NOT_FOUND)
            for name in ('main', 'extra'):
                self.assertEqual(cli('source-disable', s.root, name).returncode, 0)
            refused = cli('source-install', s.root, 'client')
            self.assertEqual(refused.returncode, NOT_FOUND)
            self.assertIn('every listed source is disabled', refused.stderr)

    def test_removed_and_added_again_starts_enabled_without_its_old_index(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d)); s.offer(s.main, 'client', '1.0', b'one'); s.offer(s.extra, 'tool', '1.0', b't')
            s.add_both(self)
            self.assertEqual(cli('source-disable', s.root, 'main').returncode, 0)
            self.assertEqual(confirmed('source-remove', s.root, 'main').returncode, 0)
            self.assertEqual(len(list(kept(s.root).glob('*.idx'))), 1)  # extra's only
            self.assertEqual(confirmed('source-add', s.root, 'main', s.main, CHANNEL).returncode, 0)
            self.assertEqual([x['enabled'] for x in listing(s.root)['sources']], [True, True])


class KeptIndexes(unittest.TestCase):
    def test_list_reports_the_kept_index_and_its_age(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d)); s.offer(s.main, 'client', '1.0', b'one'); s.offer(s.extra, 'tool', '1.0', b't')
            s.add_both(self)
            row = rows(cli('source-list', s.root))[0]
            self.assertEqual(row[:6], ['1', 'main', CHANNEL, str(s.main), 'enabled', 'kept'])
            self.assertRegex(row[6], r'^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$')
            self.assertEqual(row[8], '1')
            first = listing(s.root)['sources'][0]
            self.assertEqual((first['index'], first['sequence'], first['order']), ('kept', '1', '1'))
            self.assertGreaterEqual(int(first['age_seconds']), 0)
            self.assertIsNone(listing(s.root)['system'])
            # Only short names beside the root, readable by FFS.
            self.assertTrue(all(len(p.name) <= 30 for p in kept(s.root).iterdir()))

    def test_unreachable_source_keeps_and_uses_its_last_verified_index(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d)); s.offer(s.main, 'client', '1.0', b'one'); s.offer(s.extra, 'tool', '1.0', b't')
            s.add_both(self)
            s.offer(s.extra, 'tool', '1.1', b't2')
            refreshed = by_name(cli('source-refresh', s.root))
            self.assertEqual((refreshed['main'][1], refreshed['extra'][1]), ('unchanged', 'updated'))
            self.assertEqual(refreshed['extra'][4], '2')
            hidden = s.d / 'main-offline'; s.main.rename(hidden)
            result = cli('source-refresh', s.root, '--json')
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            report = {x['name']: x for x in as_json(result)['sources']}
            self.assertEqual(report['main']['result'], 'offline')
            self.assertEqual(report['main']['sequence'], '1')
            self.assertIsNotNone(report['main']['fetched'])
            self.assertEqual(by_name(cli('source-search', s.root, ''))['client'][2], 'main')
            # The choice needs the unreachable source: refused, and named.
            refused = cli('source-install', s.root, 'client')
            self.assertEqual(refused.returncode, NETWORK, refused.stdout + refused.stderr)
            self.assertIn('main', refused.stderr)
            # Another source's package still installs.
            result = confirmed('source-install', s.root, 'tool')
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual((s.root / 'tool/Drawer/program').read_bytes(), b't2')
            hidden.rename(s.main)
            result = confirmed('source-install', s.root, 'client')
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_a_source_without_a_kept_index_and_no_server_is_reported(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d)); s.offer(s.main, 'client', '1.0', b'one'); s.offer(s.extra, 'tool', '1.0', b't')
            s.add_both(self)
            for path in kept(s.root).glob('*.idx'):
                data = bytearray(path.read_bytes()); data[-10] ^= 1; path.write_bytes(bytes(data))
            shutil.rmtree(s.main)
            result = cli('source-refresh', s.root, 'main')
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(rows(result)[0][1], 'none')
            self.assertNotIn('client', by_name(cli('source-search', s.root, 'client')))
            refused = cli('source-install', s.root, 'client')
            self.assertNotEqual(refused.returncode, 0)
            self.assertIn('no kept index', refused.stderr)

    def test_older_or_forked_snapshots_never_replace_the_kept_one(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d)); s.offer(s.main, 'client', '1.0', b'one'); s.offer(s.extra, 'tool', '1.0', b't')
            s.add_both(self)
            older = s.d / 'older'; shutil.copytree(s.main, older)
            s.offer(s.main, 'client', '1.1', b'two')
            fork = s.d / 'fork'; shutil.copytree(older, fork)
            main, s.main = s.main, fork            # offer() signs for s.main's channel
            s.offer(fork, 'client', '9.9', b'fork')   # sequence 2 as well, other content
            s.main = main
            self.assertEqual(rows(cli('source-refresh', s.root, 'main'))[0][1], 'updated')
            current = s.d / 'current'; s.main.rename(current)
            for replacement in (older, fork):
                shutil.copytree(replacement, s.main)
                result = cli('source-refresh', s.root, 'main')
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                row = rows(result)[0]
                self.assertEqual((row[1], row[4]), ('refused', '2'), row)
                self.assertEqual(listing(s.root)['sources'][0]['sequence'], '2')
                self.assertEqual(by_name(cli('source-search', s.root, 'client'))['client'][1], '1.1-r3')
                shutil.rmtree(s.main)
            self.assertIn('other content', rows(result)[0][5])


class Search(unittest.TestCase):
    def test_one_row_per_name_with_the_install_choice_and_the_other_sources(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d))
            s.offer(s.main, 'client', '1.2', b'a'); s.offer(s.extra, 'client', '1.2', b'b')
            s.offer(s.extra, 'tool', '2.0', b't'); s.offer(s.main, 'tool', '1.0', b'u')
            s.add_both(self)
            found = by_name(cli('source-search', s.root, 'CLIENT'))
            self.assertEqual(list(found), ['client'])
            self.assertEqual(found['client'][1:5], ['1.2-r3', 'main', 'install', 'extra=1.2-r3'])
            self.assertEqual(found['client'][5], 'Author test')
            everything = as_json(cli('source-search', s.root, 'author test', '--json'))
            results = {x['name']: x for x in everything['results']}
            self.assertEqual(sorted(results), ['client', 'tool'])
            self.assertEqual((results['tool']['source'], results['tool']['version']), ('extra', '2.0'))
            self.assertEqual(results['tool']['also'], [dict(source='main', version='1.0', revision='3')])
            self.assertEqual([x['name'] for x in everything['sources']], ['main', 'extra'])
            self.assertEqual(confirmed('source-install', s.root, 'tool').returncode, 0)
            self.assertEqual(by_name(cli('source-search', s.root, 'tool'))['tool'][3], 'current')

    def test_another_authority_never_replaces_an_installed_package(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d), second_author=True); s.offer(s.main, 'client', '1.0', b'one')
            s.offer(s.extra, 'tool', '1.0', b't'); s.add_both(self)
            self.assertEqual(confirmed('source-install', s.root, 'client').returncode, 0)
            s.offer(s.extra, 'client', '2.0', b'other author', author=True)
            self.assertEqual(cli('source-disable', s.root, 'main').returncode, 0)
            self.assertEqual(rows(cli('source-refresh', s.root))[0][1], 'updated')
            self.assertEqual(by_name(cli('source-search', s.root, 'client'))['client'][3], 'other-authority')
            before = (s.root / '.apkg/state').read_bytes()
            refused = cli('source-install', s.root, 'client')
            self.assertEqual(refused.returncode, CONFLICT, refused.stdout + refused.stderr)
            self.assertIn('another authority', refused.stderr)
            self.assertEqual((s.root / '.apkg/state').read_bytes(), before)
            self.assertEqual((s.root / 'client/Drawer/program').read_bytes(), b'one')


class Limits(unittest.TestCase):
    def test_more_than_sixteen_sources_and_the_bounds(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d)); s.offer(s.main, 'client', '1.0', b'one')
            entries = []
            for n in range(20):
                copy = s.d / ('mirror%02d' % n); shutil.copytree(s.main, copy)
                entries.append(dict(name='m%02d' % n, endpoint=str(copy), channel=CHANNEL))
            defaults = s.d / 'sources.json'
            defaults.write_text(json.dumps(dict(sources=entries), indent=2))
            result = confirmed('source-import', s.root, defaults)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(len(body(s.root)['sources']), 20)
            self.assertEqual(len(rows(cli('source-list', s.root))), 20)
            # 257 sources, or a list over 64 KiB, refuse before any is read.
            many = [dict(name='x%03d' % n, endpoint='/absent/%d' % n, channel=CHANNEL) for n in range(257)]
            defaults.write_text(json.dumps(dict(sources=many)))
            refused = cli('source-import', s.root, defaults)
            self.assertEqual(refused.returncode, LIMIT, refused.stdout + refused.stderr)
            self.assertIn('at most 256 sources', refused.stderr)
            long = [dict(name='y%03d' % n, endpoint='/absent/' + 'e' * 300 + str(n), channel=CHANNEL) for n in range(200)]
            defaults.write_text(json.dumps(dict(sources=long)))
            refused = cli('source-import', s.root, defaults)
            self.assertEqual(refused.returncode, LIMIT, refused.stdout + refused.stderr)
            self.assertEqual(len(body(s.root)['sources']), 20)


class DistributionDefaults(unittest.TestCase):
    def test_import_adds_new_sources_once_with_their_enabled_state(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d)); s.offer(s.main, 'client', '1.0', b'one'); s.offer(s.extra, 'tool', '1.0', b't')
            defaults = s.d / 'defaults.json'
            defaults.write_text(json.dumps({
                'system': {'source': 'main'},
                'sources': [{'enabled': True, 'name': 'main', 'endpoint': str(s.main), 'channel': CHANNEL},
                            {'name': 'extra', 'channel': OTHER, 'endpoint': str(s.extra), 'enabled': False}]}, indent=1))
            before = (s.root / '.apkg/state').read_bytes()
            preview = cli('source-import', s.root, defaults)
            self.assertNotEqual(preview.returncode, 0)
            self.assertIn('Add source main', preview.stdout); self.assertIn('Add source extra', preview.stdout)
            self.assertEqual((s.root / '.apkg/state').read_bytes(), before)
            result = confirmed('source-import', s.root, defaults)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual([(x['name'], x['enabled'], x['index']) for x in listing(s.root)['sources']],
                             [('main', True, 'kept'), ('extra', False, 'kept')])
            system = as_json(cli('system-source', s.root, '--json'))
            self.assertEqual(system, dict(name='main', endpoint=str(s.main), channel=CHANNEL, package='aros-base'))
            # Again: nothing new, the user's own choices stay.
            self.assertEqual(cli('source-enable', s.root, 'extra').returncode, 0)
            again = cli('source-import', s.root, defaults)
            self.assertEqual(again.returncode, 0, again.stdout + again.stderr)
            self.assertIn('outcome=0', again.stdout)
            self.assertEqual([x['enabled'] for x in listing(s.root)['sources']], [True, True])
            # A listed name for another place, and broken files, refuse.
            defaults.write_text(json.dumps({'sources': [{'name': 'main', 'endpoint': str(s.extra), 'channel': OTHER}]}))
            self.assertEqual(cli('source-import', s.root, defaults).returncode, CONFLICT)
            for bad in ('{"sources":[{"name":"x"}]}', '{"sources":[], "other":1}', '[1]',
                        '{"sources":[{"name":"a","endpoint":"/e","channel":"%s","enabled":"yes"}]}' % CHANNEL):
                defaults.write_text(bad)
                self.assertEqual(cli('source-import', s.root, defaults).returncode, 1, bad)


TARGET = 'x86_64-aros-v1-native'


class SystemSource(unittest.TestCase):
    """An application source never supplies aros-base; the system source is
    chosen separately and grants nothing."""

    def test_application_source_cannot_deliver_a_system_package(self):
        from test_system_staging import Staging
        # The staging fixture: aros-base 1.0 installed, 2.0 published.
        f = Staging('test_signed_http_then_boot_offline'); f.setUp(); self.addCleanup(f.doCleanups)
        root, server = f.root, f.channel
        result = confirmed('source-add', root, 'apps', server, CHANNEL)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        before = f.state.read_bytes()
        refused = cli('source-install', root, 'aros-base')
        self.assertEqual(refused.returncode, POLICY, refused.stdout + refused.stderr)
        self.assertIn('system package', refused.stderr)
        self.assertEqual(by_name(cli('source-search', root, 'aros'))['aros-base'][3], 'system')
        # Not as a dependency either.
        app = f.d / 'App'; author_fixture(app, name='needs-base', depends=['aros-base >= 2.0'])
        manifest = app.with_name('App.arospkg.toml'); manifest.write_text(manifest.read_text().replace('v11', 'v1'))
        archive = f.d / 'app.pkg'; f.ok(build(app, archive, f.key)); f.ok(publish(archive, server, f.channel_key))
        refused = cli('source-install', root, 'needs-base')
        self.assertNotEqual(refused.returncode, 0, refused.stdout + refused.stderr)
        self.assertEqual(f.state.read_bytes(), before)
        self.assertEqual((root / 'C/Copy').read_text(), '1.0')
        # The system source is a separate, explicit choice for staging.
        self.assertEqual(cli('system-source', root).returncode, NOT_FOUND)
        self.assertEqual(cli('system-stage', root, f.work).returncode, NOT_FOUND)
        self.assertEqual(cli('system-source', root, 'apps').returncode, 0)
        shown = rows(cli('system-source', root))[0]
        self.assertEqual(shown, ['apps', str(server), CHANNEL, 'aros-base'])
        self.assertEqual(f.state.read_bytes(), before)
        f.ok(cli('system-stage', root, f.work), 'staged')
        f.ok(cli('system-boot', root, f.work, '--policy', f.policy, '--yes'), 'applied')
        self.assertEqual((root / 'C/Copy').read_text(), '2.0')
        # Removing the application source leaves the system source as chosen.
        self.assertEqual(confirmed('source-remove', root, 'apps').returncode, 0)
        self.assertEqual(rows(cli('system-source', root))[0][1], str(server))
        self.assertEqual(cli('system-source', root, str(server), CHANNEL, '--package', 'aros-base').returncode, 0)
        self.assertEqual(rows(cli('system-source', root))[0][0], '-')


if __name__ == '__main__':
    unittest.main()


class Yes(unittest.TestCase):
    def test_yes_approves_the_printed_plan_without_a_digest(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d)); s.offer(s.main, 'client', '1.2', b'old')
            add = cli('source-add', s.root, 'main', s.main, CHANNEL, '--yes')
            self.assertEqual(add.returncode, 0, add.stdout + add.stderr)
            self.assertIn('main', [r[1] for r in rows(cli('source-list', s.root))])
            got = cli('source-install', s.root, 'client', '--yes')
            self.assertEqual(got.returncode, 0, got.stdout + got.stderr)
            self.assertEqual((s.root / 'client/Drawer/program').read_bytes(), b'old')
            both = cli('source-install', s.root, 'client', '--yes', '--confirm', '0' * 64)
            self.assertNotEqual(both.returncode, 0)
            gone = cli('source-remove', s.root, 'main', '--yes')
            self.assertEqual(gone.returncode, 0, gone.stdout + gone.stderr)
            self.assertEqual(rows(cli('source-list', s.root)), [])

    def test_a_name_may_hold_single_spaces_and_a_bad_one_is_explained(self):
        with tempfile.TemporaryDirectory() as d:
            s = Sources(Path(d)); s.offer(s.main, 'client', '1.2', b'old')
            add = cli('source-add', s.root, 'AROS Packages', s.main, CHANNEL, '--yes')
            self.assertEqual(add.returncode, 0, add.stdout + add.stderr)
            self.assertEqual([r[1] for r in rows(cli('source-list', s.root))], ['AROS Packages'])
            self.assertEqual(cli('source-disable', s.root, 'AROS Packages').returncode, 0)
            for bad in (' lead', 'trail ', 'two  spaces', 'x' * 64):
                refused = cli('source-add', s.root, bad, s.extra, OTHER, '--yes')
                self.assertNotEqual(refused.returncode, 0, bad)
                self.assertIn('a source name has', refused.stderr, bad)
