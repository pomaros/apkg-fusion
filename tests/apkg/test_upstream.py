# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tomasz Staniak
"""A channel without archives: every PKG/1 archive is written again by the
client from the author's own ZIP, downloaded from an address of its own,
and the small parts the channel keeps in upstream/<sha256>/. Installs,
upgrades, refuses a changed or tampered author's archive, and installs
offline from the archive cache. Real catalogue entries are covered by
APKG_UPSTREAM_REAL (see RealCatalogue)."""
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from support import *
import test_client as clients
from test_author import author_fixture, key_fixture, build
from test_channel import CHANNEL, seed
from test_file_channel import channel_key, publish, snapshot_document
from test_http_channel import serve


def cli(*args):
    return subprocess.run([str(clients.CLI), *map(str, args)], capture_output=True, text=True, timeout=300)


def confirmed(*args):
    first = cli(*args)
    match = re.search(r'--confirm ([0-9a-f]{64})', first.stderr)
    return (first, None) if not match else (first, cli(*args, '--confirm', match.group(1)))


def versions(root):
    return {r['descriptor']['body']['name']: r['descriptor']['body']['version']
            for r in json.loads((root / '.apkg/state').read_bytes())['body']['installed']}


def encode(value):
    """Canonical JSON, as every apkg object: sorted keys, no spaces, numbers
    as decimal strings."""
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(',', ':')).encode()


def pkg_members(data):
    assert data[:4] == b'PKG\1' and int.from_bytes(data[4:8], 'big') == len(data)
    at, out = 8, []
    while at < len(data):
        n = int.from_bytes(data[at:at + 4], 'big'); name = data[at + 4:at + 4 + n].decode()
        size = int.from_bytes(data[at + 5 + n:at + 9 + n], 'big')
        out.append((name, data[at + 9 + n:at + 9 + n + size])); at += 9 + n + size
    return out


def upstream_parts(endpoint, archive, author_zip, url):
    """upstream/<sha>/ for `archive`, as a channel publisher writes it; the
    channel's archives/ copy is removed."""
    data = archive.read_bytes(); sha = hashlib.sha256(data).hexdigest()
    have = {}
    with zipfile.ZipFile(author_zip) as z:
        for i in z.infolist():
            if not i.is_dir():
                have.setdefault(hashlib.sha256(z.read(i)).hexdigest(), i.filename)
    up = endpoint / 'upstream' / sha; (up / 'objects').mkdir(parents=True)
    members = pkg_members(data); objects = []
    (up / 'descriptor.json').write_bytes(members[0][1]); (up / 'signature.json').write_bytes(members[1][1])
    for name, body in members[2:]:
        o = name.removeprefix('objects/'); row = {'sha256': o, 'size': str(len(body))}
        if o in have: row['member'] = have[o]
        else: (up / 'objects' / o).write_bytes(body)
        objects.append(row)
    author = author_zip.read_bytes()
    (up / 'upstream.json').write_bytes(encode({
        'format': 'apkg-upstream-1', 'archive': {'sha256': sha, 'size': str(len(data))},
        'source': {'url': url, 'format': 'zip', 'size': str(len(author)), 'sha256': hashlib.sha256(author).hexdigest()},
        'objects': objects}))
    (endpoint / 'archives' / (sha + '.pkg')).unlink()
    return sha, up


def zip_drawer(path, source, readme=b'not installed\n'):
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('ReadMe.txt', readme)
        for p in sorted(source.rglob('*')):
            rel = source.name + '/' + p.relative_to(source).as_posix()
            if p.is_dir(): z.writestr(zipfile.ZipInfo(rel + '/'), b'')
            else: z.write(p, rel)
    return path


def store(root):
    return Path(str(root) + '.apkg-archives')


class UpstreamArchives(unittest.TestCase):
    def release(self, version, program):
        """Version `version` of app: the author's ZIP under authors/, the
        channel's entry with its upstream/ parts and no archive."""
        folder = self.d / ('app-' + version); folder.mkdir()
        source = folder / 'App'
        author_fixture(source, name='app', version=version)
        (source / 'program').write_bytes(program)
        (source / 'Docs').mkdir(); (source / 'Docs/Guide').write_bytes(b'guide ' * 4000)
        archive = folder / 'package.pkg'
        result = build(source, archive, self.d / 'author-key'); self.assertEqual(result.returncode, 0, result.stderr)
        result = publish(archive, self.endpoint, self.d / 'channel-key'); self.assertEqual(result.returncode, 0, result.stderr)
        author = zip_drawer(self.authors / f'app-{version}.zip', source)
        return upstream_parts(self.endpoint, archive, author, f'{self.url}/authors/{author.name}')

    def assert_clean(self, root):
        names = [p.name for p in store(root).iterdir()] if store(root).exists() else []
        self.assertFalse([n for n in names if n.startswith(('.incoming.', '.unpack.'))], names)

    def test_install_upgrade_refusals_and_offline_cache(self):
        with tempfile.TemporaryDirectory() as d:
            self.d = d = Path(d); top = d / 'www'; self.endpoint = top / 'channel'; self.authors = top / 'authors'
            self.authors.mkdir(parents=True)
            key_fixture(d / 'author-key'); channel_key(d / 'channel-key')
            policy = d / 'policy.json'; policy.write_bytes(seed())
            root = d / 'root'; app = root / 'app' / 'App'
            self.assertEqual(cli('init', root, TARGET, policy, '--yes').returncode, 0)
            with serve(top) as (url, server):
                self.url = url
                sha1, up1 = self.release('1.0', b'version one')
                self.assertFalse(list((self.endpoint / 'archives').iterdir()))
                extra = sum(p.stat().st_size for p in (up1 / 'objects').iterdir())
                self.assertLess(extra, 4096)  # the generated TOML only
                _, added = confirmed('source-add', root, 'main', url + '/channel', CHANNEL)
                self.assertEqual(added.returncode, 0, added.stderr)
                server.requests.clear()
                _, installed = confirmed('source-install', root, 'app')
                self.assertEqual(installed.returncode, 0, installed.stdout + installed.stderr)
                self.assertEqual(versions(root), {'app': '1.0'})
                self.assertEqual((app / 'program').read_bytes(), b'version one')
                self.assertFalse((root / 'app' / 'ReadMe.txt').exists())
                self.assertIn('/authors/app-1.0.zip', server.requests)
                self.assertIn(f'/channel/upstream/{sha1}/upstream.json', server.requests)
                self.assertEqual((store(root) / (sha1 + '.pkg')).stat().st_size,
                                 int(json.loads((up1 / 'upstream.json').read_text())['archive']['size']))
                self.assert_clean(root)
                (app / '.hidden').write_bytes(b'personal setting')

                # A new version from a second ZIP; the configuration stays.
                sha2, _ = self.release('2.0', b'version two')
                _, upgraded = confirmed('source-install', root, 'app')
                self.assertEqual(upgraded.returncode, 0, upgraded.stdout + upgraded.stderr)
                self.assertEqual(versions(root), {'app': '2.0'})
                self.assertEqual((app / 'program').read_bytes(), b'version two')
                self.assertEqual((app / '.hidden').read_bytes(), b'personal setting')
                self.assert_clean(root)
                settled = (root / '.apkg/state').read_bytes()

                # 3.0: the author's ZIP is replaced by other bytes.
                sha3, up3 = self.release('3.0', b'version three')
                author = self.authors / 'app-3.0.zip'; original = author.read_bytes()
                author.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
                tampered = cli('source-install', root, 'app')
                self.assertNotEqual(tampered.returncode, 0)
                self.assertNotIn('--confirm', tampered.stderr)
                self.assertIn("author's archive changed", tampered.stdout + tampered.stderr)
                self.assertEqual((root / '.apkg/state').read_bytes(), settled)
                self.assertFalse((store(root) / (sha3 + '.pkg')).exists())
                self.assert_clean(root)

                # A ZIP with one member changed, and upstream.json made to
                # name it: the written archive is not the signed one.
                source = d / 'app-3.0' / 'App'; (source / 'program').write_bytes(b'version 3.0 changed')
                zip_drawer(author, source)
                doc = json.loads((up3 / 'upstream.json').read_text()); changed = author.read_bytes()
                doc['source'].update(size=str(len(changed)), sha256=hashlib.sha256(changed).hexdigest())
                (up3 / 'upstream.json').write_bytes(encode(doc))
                refused = cli('source-install', root, 'app')
                self.assertNotEqual(refused.returncode, 0)
                self.assertNotIn('--confirm', refused.stderr)
                self.assertIn('differs from the published build', refused.stdout + refused.stderr)
                self.assertEqual((root / '.apkg/state').read_bytes(), settled)
                self.assertFalse((store(root) / (sha3 + '.pkg')).exists())
                self.assert_clean(root)

                # The author's archive is gone from its address.
                author.unlink()
                gone = cli('source-install', root, 'app')
                self.assertNotEqual(gone.returncode, 0)
                self.assertIn('no longer at its address', gone.stdout + gone.stderr)
                self.assertEqual((root / '.apkg/state').read_bytes(), settled)

                # The original ZIP back: 3.0 installs.
                author.write_bytes(original)
                (up3 / 'upstream.json').write_bytes(encode({**doc, 'source': {**doc['source'],
                    'size': str(len(original)), 'sha256': hashlib.sha256(original).hexdigest()}}))
                _, third = confirmed('source-install', root, 'app')
                self.assertEqual(third.returncode, 0, third.stdout + third.stderr)
                self.assertEqual((app / 'program').read_bytes(), b'version three')

                # A second root reads a copy of the channel from a drawer; the
                # author's ZIP still comes over HTTP.
                local = d / 'local-channel'; shutil.copytree(self.endpoint, local)
                other = d / 'other'
                self.assertEqual(cli('init', other, TARGET, policy, '--yes').returncode, 0)
                _, added = confirmed('source-add', other, 'copy', local, CHANNEL)
                self.assertEqual(added.returncode, 0, added.stderr)
                _, installed = confirmed('source-install', other, 'app')
                self.assertEqual(installed.returncode, 0, installed.stdout + installed.stderr)
                self.assertEqual((other / 'app' / 'App' / 'program').read_bytes(), b'version three')
                _, removed = confirmed('remove', other, 'app')
                self.assertEqual(removed.returncode, 0, removed.stdout + removed.stderr)
                self.assertEqual(versions(other), {})
            # Offline: no server and no author's archive. The archive cache
            # still holds the archive, checked again before it is used.
            shutil.rmtree(top)
            _, again = confirmed('source-install', other, 'app')
            self.assertEqual(again.returncode, 0, again.stdout + again.stderr)
            self.assertEqual((other / 'app' / 'App' / 'program').read_bytes(), b'version three')
            # A cached archive that is not the signed one is refused offline.
            _, removed = confirmed('remove', other, 'app')
            self.assertEqual(removed.returncode, 0, removed.stdout + removed.stderr)
            cached = store(other) / (sha3 + '.pkg'); data = cached.read_bytes()
            cached.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))
            refused = cli('source-install', other, 'app')
            self.assertNotEqual(refused.returncode, 0)
            self.assertEqual(versions(other), {})


@unittest.skipUnless(os.environ.get('APKG_UPSTREAM_REAL'), 'APKG_UPSTREAM_REAL names a channel made by '
                     "arospkg's mkchannel.py from real catalogue entries")
class RealCatalogue(unittest.TestCase):
    """APKG_UPSTREAM_REAL=CHANNELS DIR [ID ...]: the channels mkchannel.py
    wrote (CHANNELS/policy.json, channels.json, <target>/), DIR the drawer
    whose files are the authors' archives named by their SHA-256. They are
    served at their catalogue path on a local server; every entry (or the
    ids given) is installed into a root of its target."""
    def test_real_entries_install_from_their_authors_archives(self):
        spec = os.environ['APKG_UPSTREAM_REAL'].split()
        channels, inputs, only = Path(spec[0]), Path(spec[1]), set(spec[2:])
        ids = json.loads((channels / 'channels.json').read_text())['channels']
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); www = d / 'www'; results = []
            for target in sorted(ids):
                if not (channels / target / 'upstream').is_dir():
                    continue
                endpoint = www / target; shutil.copytree(channels / target, endpoint)
                for up in (endpoint / 'upstream').iterdir():
                    doc = json.loads((up / 'upstream.json').read_text())
                    path = www / 'authors' / doc['source']['sha256'] / doc['source']['url'].rsplit('/', 1)[-1]
                    path.parent.mkdir(parents=True, exist_ok=True)
                    if not path.exists(): path.symlink_to(inputs / doc['source']['sha256'])
            with serve(www) as (url, server):
                for target in sorted(ids):
                    endpoint = www / target
                    if not endpoint.is_dir():
                        continue
                    for up in (endpoint / 'upstream').iterdir():
                        doc = json.loads((up / 'upstream.json').read_text())
                        doc['source']['url'] = f"{url}/authors/{doc['source']['sha256']}/{doc['source']['url'].rsplit('/', 1)[-1]}"
                        (up / 'upstream.json').write_bytes(encode(doc))
                    head = (endpoint / 'current').read_text().strip()
                    entries = json.loads((endpoint / 'snapshots' / head / 'channel.json').read_bytes())['body']['entries']
                    root = d / ('root-' + target)
                    self.assertEqual(cli('init', root, target, channels / 'policy.json', '--yes').returncode, 0)
                    _, added = confirmed('source-add', root, 'aros-packages', f'{url}/{target}', ids[target])
                    self.assertEqual(added.returncode, 0, added.stdout + added.stderr)
                    for e in entries:
                        name = e['descriptor']['body']['name']
                        if only and name not in only:
                            continue
                        _, done = confirmed('source-install', root, name)
                        ok = done is not None and done.returncode == 0
                        results.append((target, name, ok, '' if ok else (_.stdout + _.stderr + (done.stdout + done.stderr if done else ''))[-400:]))
            for row in results:
                print(*row[:3], row[3].strip().replace('\n', ' | '), file=sys.stderr)
            self.assertTrue(results)
            self.assertEqual([r for r in results if not r[2]], [])


if __name__ == '__main__':
    unittest.main()
