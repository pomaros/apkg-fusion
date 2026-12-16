# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tomasz Staniak
"""Packages with thousands of files: no fixed bound below the memory budget.

The verification report once had a fixed 64 KiB bound and the plan text one
line slot of 4.6 KiB per file, so a package of a few thousand files
installed but could not be verified or previewed. The larger synthetic SDK
runs separately (make test-large-package, large_package_scale.py)."""
import re
import tempfile
import unittest
from pathlib import Path
from support import *
import test_client as clients
from test_payload import archive, blob, desc


def confirmed(test, *args):
    preview = clients.cli(*args)
    test.assertEqual(preview.returncode, 16, preview.stdout + preview.stderr)
    digest = re.search(r'Approved plan: ([0-9a-f]{64})', preview.stdout).group(1)
    result = clients.cli(*args, '--confirm', digest)
    test.assertEqual(result.returncode, 0, result.stdout + result.stderr)
    return preview.stdout


class ManyFiles(unittest.TestCase):
    def test_four_thousand_files_install_preview_and_verify(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            seed = d / 'policy'
            seed.write_bytes(policy())
            root = d / 'root'
            self.assertEqual(clients.cli('init', root, TARGET, seed, '--yes').returncode, 0)
            source = d / 'data'
            source.write_bytes(b'contents')
            base = blob('x', source)
            entries = [dict(path='include', type='directory')]
            for i in range(80):
                entries.append(dict(path=f'include/subsystem-{i:03}', type='directory'))
                entries += [dict(base, path=f'include/subsystem-{i:03}/header-file-{k:03}.h')
                            for k in range(50)]
            data = desc(entries)
            package = archive(d / 'many.pkg', data, [('objects/' + base['blob'], source)])
            text = confirmed(self, 'install', root, package)
            self.assertIn('include/subsystem-079/header-file-049.h', text)
            report = clients.cli('verify', root, 'demo')
            self.assertEqual(report.returncode, 0, report.stdout + report.stderr)
            self.assertIn('ok 4081\nchanged 0\nmissing 0\nunknown 0\n', report.stdout)
            self.assertGreater(len(report.stdout), 65536)
            (root / 'demo/include/subsystem-040/header-file-007.h').unlink()
            report = clients.cli('verify', root, 'demo')
            self.assertIn('missing 1\n', report.stdout)
            self.assertIn('missing include/subsystem-040/header-file-007.h\n', report.stdout)

    def test_a_limit_refusal_says_which_limit(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            seed = d / 'policy'
            seed.write_bytes(policy())
            root = d / 'root'
            self.assertEqual(clients.cli('init', root, TARGET, seed, '--yes').returncode, 0)
            source = d / 'data'
            source.write_bytes(b'contents')
            base = blob('x', source)
            entries = [dict(path='include', type='directory')] + [
                dict(base, path=f'include/a-rather-long-header-file-name-{k:05}.h')
                for k in range(10000)]
            data = desc(entries)
            self.assertGreater(len(data), 2 * 1024 * 1024)
            package = archive(d / 'many.pkg', data, [('objects/' + base['blob'], source)])
            confirmed(self, 'install', root, package)
            # 16 MiB holds records of 2 MiB: this descriptor no longer fits,
            # and the refusal says what to change.
            refused = clients.cli('verify', root, 'demo', '--memory', '16')
            self.assertEqual(refused.returncode, 3, refused.stdout + refused.stderr)
            self.assertIn('working-memory budget', refused.stderr)
            self.assertEqual(clients.cli('verify', root, 'demo', '--memory', '8').returncode, 3)
            self.assertEqual(clients.cli('verify', root, 'demo', '--memory', 'x').returncode, 3)
            self.assertEqual(clients.cli('verify', root, 'demo').returncode, 0)


if __name__ == '__main__':
    unittest.main()
