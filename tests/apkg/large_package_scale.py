# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tomasz Staniak
"""A synthetic SDK of 20,000 small files in 1,000 drawers (make
test-large-package; generated, never checked in).

Built with tools/apkg-build as a system package and as a bundle, then
installed, verified, upgraded, interrupted and recovered, and the bundle
removed. A step whose cost grows with the square of the file count shows
as a ratio far above 4 between 20,000 and 5,000 files; the bound below
allows for timing noise and fixed costs, not for quadratic growth."""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from support import *
import test_client as clients
from test_author import key_fixture
from test_system_packages import grant

BUILD = ROOT / 'tools/apkg-build'
FILES, PER_DRAWER = 20000, 20


def generate(base, count, kind, version='1.0'):
    source = base / 'Synth'
    for i in range(count):
        drawer = source / 'Development' / f'lib{i // PER_DRAWER // 50:03}' / f'drawer{i // PER_DRAWER:05}'
        if i % PER_DRAWER == 0:
            drawer.mkdir(parents=True, exist_ok=True)
        (drawer / f'header-file-{i:06}.h').write_text(f'/* synthetic {i} {version} */\n')
    toml = (f'id = "synth"\nversion = "{version}"\nrevision = 1\nsummary = "Synthetic SDK"\n'
            f'category = "Development"\nlicense = "MIT"\nkind = "{kind}"\narch = "x86_64"\n'
            f'abi = "v11"\ndepends_checked = true\nconfig = []\n')
    if kind != 'system':
        toml += 'subdir = "Synth"\n'
    (base / 'Synth.arospkg.toml').write_text(toml)
    return source


def build(source, output, key):
    result = subprocess.run([sys.executable, str(BUILD), str(source), '--output', str(output),
                             '--sign', str(key), '--authority', AUTH, '--runtime', 'native',
                             '--engine', str(clients.CLI)], capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    return output


class LargePackage(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.d = Path(temporary.name)
        self.key = key_fixture(self.d / 'key')
        self.policy = self.d / 'policy'
        self.policy.write_bytes(grant())

    def timed(self, *args):
        start = time.monotonic()
        result = clients.cli(*args)
        return result, time.monotonic() - start

    def commit(self, *args):
        preview, first = self.timed(*args)
        self.assertEqual(preview.returncode, 16, preview.stdout[-2000:] + preview.stderr)
        digest = re.search(r'Approved plan: ([0-9a-f]{64})', preview.stdout).group(1)
        result, second = self.timed(*args, '--confirm', digest)
        self.assertEqual(result.returncode, 0, result.stdout[-2000:] + result.stderr)
        return first + second

    def root(self, name):
        root = self.d / name
        self.assertEqual(clients.cli('init', root, TARGET, self.policy, '--yes').returncode, 0)
        return root

    def install(self, count, kind, memory=()):
        work = self.d / f'{kind}-{count}'
        work.mkdir()
        package = build(generate(work, count, kind), work / 'synth.pkg', self.key)
        root = self.root(f'root-{kind}-{count}')
        seconds = self.commit('install', root, package, *memory)
        verify, checked = self.timed('verify', root, 'synth', *memory)
        self.assertEqual(verify.returncode, 0, verify.stderr)
        self.assertIn('changed 0\n', verify.stdout)
        self.assertIn('missing 0\n', verify.stdout)
        return root, work, seconds, checked

    def test_system_sdk_installs_upgrades_and_recovers(self):
        _, _, small, _ = self.install(FILES // 4, 'system')
        root, work, large, checked = self.install(FILES, 'system')
        self.assertLess(large / small, 8, (small, large))
        state = json.loads((root / '.apkg/state').read_bytes())['body']
        self.assertEqual(len(state['installed'][0]['descriptor']['body']['files']), FILES + 1 + 1000 + 20)
        # Upgrade: a hundred files change, fifty disappear, a drawer arrives.
        source = work / 'Synth'
        changed = sorted(source.rglob('header-file-*.h'))
        for path in changed[:100]:
            path.write_text('/* changed */\n')
        for path in changed[100:150]:
            path.unlink()
        (source / 'Development/New').mkdir()
        (source / 'Development/New/readme').write_text('new\n')
        (work / 'Synth.arospkg.toml').write_text(
            (work / 'Synth.arospkg.toml').read_text().replace('1.0', '1.1'))
        upgrade = build(source, work / 'synth-1.1.pkg', self.key)
        self.commit('upgrade', root, upgrade)
        report = clients.cli('verify', root, 'synth')
        self.assertIn('changed 0\nedited 0\nmissing 0\n', report.stdout)
        self.assertEqual((root / changed[0].relative_to(source)).read_text(), '/* changed */\n')
        self.assertFalse((root / changed[120].relative_to(source)).exists())
        # Interrupted while files are placed: recovery finishes the install.
        again = self.root('interrupted')
        crashed = subprocess.run(
            [sys.executable, '-c',
             'import sys; from large_package_scale import interrupted; interrupted(*sys.argv[1:])',
             str(again), str(work / 'synth.pkg')],
            cwd=Path(__file__).parent)
        self.assertEqual(crashed.returncode, 99)
        self.assertNotEqual(clients.cli('verify', again, 'synth').returncode, 0)
        recovered = clients.cli('recover', again)
        self.assertEqual(recovered.returncode, 0, recovered.stdout + recovered.stderr)
        report = clients.cli('verify', again, 'synth')
        self.assertIn('changed 0\nedited 0\nmissing 0\n', report.stdout)

    def test_bundle_sdk_installs_and_removes(self):
        memory = ('--memory', '128')
        _, _, small, small_check = self.install(FILES // 4, 'data', memory)
        root, _, large, large_check = self.install(FILES, 'data', memory)
        self.assertLess(large / small, 8, (small, large))
        self.commit('remove', root, 'synth', *memory)
        self.assertFalse((root / 'Synth').exists())
        self.assertEqual(json.loads((root / '.apkg/state').read_bytes())['body']['installed'], [])


def interrupted(root, package):
    """Install through the client library, dying after 5,000 placed files."""
    import ctypes as C
    confirm = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_void_p, C.c_char_p)(lambda *a: 1)
    lib.apkg_client_install.argtypes = [C.c_char_p, C.c_char_p, type(confirm), C.c_void_p,
                                        C.c_void_p, C.POINTER(C.c_void_p), C.c_void_p]
    lib.apkg_test_fault_after.argtypes = [C.c_int, C.c_int, C.c_int]
    lib.apkg_test_fault_after(203, 2, 5000)
    result = C.c_void_p()
    lib.apkg_client_install(os.fsencode(root), os.fsencode(package), confirm, None, None,
                            C.byref(result), None)
    os._exit(98)


if __name__ == '__main__':
    unittest.main()
