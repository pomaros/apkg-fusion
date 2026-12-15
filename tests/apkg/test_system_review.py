# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tomasz Staniak
"""System packages: content for other processors, the target of the package
itself, paths that change type, and the path named by every in-use refusal."""
import ctypes as C
import fcntl
import hashlib
import json
import os
import tempfile
import unittest
from pathlib import Path
from support import *
from test_operations import op, run_plan
from test_payload import archive, import_package
from test_system_packages import (COMMITTED, NEEDS_RECOVERY, RECOVERY, READY, PENDING, CONFLICT, ErrorView,
                                  system_root, system, plan, apply, tree, root_state, leftovers, execute_error,
                                  folder, verify, BASE, NEXT, drawer, confirmed)
from test_operations import payload
from test_author import key_fixture, build
import test_client as clients

TARGET_ERROR, BUSY = 13, 7
lib.apkg_error_get.restype = C.POINTER(ErrorView)
lib.apkg_test_fault_after.argtypes = [C.c_int, C.c_int, C.c_int]
lib.pkg_fs_test_replace.argtypes = [C.c_int, C.c_int]
lib.apkg_store_prune.argtypes = [C.c_void_p, C.POINTER(C.c_uint64), C.POINTER(C.c_uint64), C.POINTER(C.c_void_p)]
lib.apkg_store_prune.restype = C.c_int

I386_ELF = b'\x7fELF\x01\x01\x01' + bytes(9) + b'\x01\x00\x03\x00' + bytes(44)
AARCH64_ELF = b'\x7fELF\x02\x01\x01' + bytes(9) + b'\x02\x00\xb7\x00' + bytes(44)
HUNK = bytes.fromhex('000003f3 00000000 00000001 00000000 00000000 000000f8 000003e9') + bytes(36)


def inline(path, data, config=False):
    entry = dict(data=data.hex(), mode='420', path=path, sha256=hashlib.sha256(data).hexdigest(),
                 size=str(len(data)), type='file')
    if config:
        entry['config'] = 'preserve'
    return entry


def stored(path, source):
    data = Path(source).read_bytes()
    sha = hashlib.sha256(data).hexdigest()
    return dict(blob=sha, mode='420', path=path, sha256=sha, size=str(len(data)), type='file')


def retarget(data, target):
    obj = json.loads(data)
    obj['body']['target'] = target
    return json.dumps(obj, sort_keys=True, separators=(',', ':')).encode()


def install_archive(test, c, path, action='install'):
    code, pkg = import_package(c, path)
    test.assertEqual(code, 0)
    code, s = snapshot(c)
    p, e = C.c_void_p(), C.c_void_p()
    if action == 'install':
        code = lib.apkg_plan_install(c, s, pkg, None, C.byref(p), C.byref(e))
    else:
        code = lib.apkg_plan_upgrade(c, s, pkg, C.byref(p), C.byref(e))
    lib.apkg_error_free(e)
    test.assertEqual(code, 0)
    test.assertEqual(run_plan(c, p), (0, COMMITTED))
    lib.apkg_plan_free(p)
    lib.apkg_package_free(pkg)
    lib.apkg_snapshot_free(s)


def recover_error(c):
    """(status, outcome, error code, message, subject) of one recovery."""
    r, e = C.c_void_p(), C.c_void_p()
    code = lib.apkg_recover(c, None, C.byref(r), C.byref(e))
    outcome = lib.apkg_result_get(r).contents.outcome if r else None
    view = lib.apkg_error_get(e).contents if e else None
    answer = (code, outcome, view.code if view else 0, raw(view.message).decode() if view else '',
              raw(view.subject).decode() if view else '')
    lib.apkg_result_free(r)
    lib.apkg_error_free(e)
    return answer


def interrupted(test, c, p, arm):
    """Execute p in a child process that dies at the armed point."""
    code, a = approve(c, p)
    test.assertEqual(code, 0)
    pid = os.fork()
    if pid == 0:
        arm()
        execute(c, p, a)
        os._exit(98)
    test.assertEqual(os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]), 99)
    lib.apkg_approval_free(a)


def clear():
    lib.apkg_test_fault(0, 0)
    lib.pkg_fs_test_replace(0, 0)


class ForeignCpu(unittest.TestCase):
    """A system tree holds files for other processors by design. No encoding
    of its content is asked for a CPU; the package itself still is."""

    def tearDown(self):
        clear()

    def test_inline_content_for_other_cpus(self):
        with tempfile.TemporaryDirectory() as d:
            root, c = system_root(d)
            first = [folder('boot'), inline('boot/normal.mod', I386_ELF), folder('Devs'),
                     inline('Devs/pc105_pl', HUNK), inline('Devs/arm.fw', AARCH64_ELF)]
            apply(self, c, system(first))
            self.assertEqual((root / 'boot/normal.mod').read_bytes(), I386_ELF)
            self.assertEqual((root / 'Devs/pc105_pl').read_bytes(), HUNK)
            # The installed state is read again, foreign content and all.
            lib.apkg_close(c)
            code, c = open_ctx(root, 1)
            self.assertEqual(code, 0)
            self.assertEqual(root_state(c), READY)
            second = [folder('boot'), inline('boot/normal.mod', I386_ELF + b'2'), folder('Devs'),
                      inline('Devs/pc105_pl', HUNK), inline('Devs/arm.fw', AARCH64_ELF + b'2')]
            record = apply(self, c, system(second, version='2.0'), 'upgrade')
            self.assertEqual(record['write'], ['Devs/arm.fw', 'boot/normal.mod'])
            (root / 'Devs/pc105_pl').write_bytes(b'damaged')
            code, p = op(c, 'repair', 'aros-system')
            self.assertEqual(code, 0)
            self.assertEqual(run_plan(c, p), (0, COMMITTED))
            lib.apkg_plan_free(p)
            self.assertEqual((root / 'Devs/pc105_pl').read_bytes(), HUNK)
            self.assertIn('\nchanged 0\nedited 0\nmissing 0\n', verify(root)[1])
            lib.apkg_close(c)

    def test_stored_content_for_other_cpus_from_an_archive(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            root, c = system_root(d)
            sources = {}
            for name, data in (('normal.mod', I386_ELF), ('pc105_pl', HUNK), ('arm.fw', AARCH64_ELF)):
                sources[name] = d / name
                sources[name].write_bytes(data)
            files = [folder('boot'), stored('boot/normal.mod', sources['normal.mod']), folder('Devs'),
                     stored('Devs/pc105_pl', sources['pc105_pl']), stored('Devs/arm.fw', sources['arm.fw'])]
            data = system(files)
            objects = [('objects/' + f['blob'], sources[Path(f['path']).name]) for f in files if 'blob' in f]
            install_archive(self, c, archive(d / 'system.pkg', data, objects))
            self.assertEqual((root / 'boot/normal.mod').read_bytes(), I386_ELF)
            self.assertEqual((root / 'Devs/arm.fw').read_bytes(), AARCH64_ELF)
            (d / 'arm2').write_bytes(AARCH64_ELF + b'2')
            files[-1] = stored('Devs/arm.fw', d / 'arm2')
            files.sort(key=lambda f: f['path'])
            data = system(files, version='2.0')
            sources['arm.fw'] = d / 'arm2'
            objects = [('objects/' + f['blob'], sources[Path(f['path']).name]) for f in files if 'blob' in f]
            install_archive(self, c, archive(d / 'system2.pkg', data, objects), 'upgrade')
            self.assertEqual((root / 'Devs/arm.fw').read_bytes(), AARCH64_ELF + b'2')
            self.assertIn('\nchanged 0\nedited 0\nmissing 0\n', verify(root)[1])
            lib.apkg_close(c)

    def test_built_archive_through_the_cli_and_a_channel(self):
        from test_file_channel import channel_key, publish
        from test_channel import CHANNEL
        from test_system_packages import grant
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            key = key_fixture(d / 'key')
            channel_key(d / 'channel-key')
            source = drawer(d, {'C/Copy': 'copy', 'S/Startup': 'startup'})
            (source / 'boot').mkdir()
            (source / 'boot/normal.mod').write_bytes(I386_ELF)
            (source / 'Devs').mkdir()
            (source / 'Devs/pc105_pl').write_bytes(HUNK)
            out = d / 'system.pkg'
            done = build(source, out, key)
            self.assertEqual(done.returncode, 0, done.stderr)
            # The CLI, from the archive.
            root = d / 'root'
            root.mkdir()
            seed = d / 'policy.json'
            seed.write_bytes(grant(channel=True))
            done = clients.cli('init', root, TARGET, seed, '--yes')
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            done, _ = confirmed(self, 'install', root, out)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            self.assertEqual((root / 'boot/normal.mod').read_bytes(), I386_ELF)
            report = clients.cli('verify', root, 'aros-system')
            self.assertIn('\nchanged 0\nedited 0\nmissing 0\n', report.stdout)
            # The unattended updater, from a signed channel.
            done = publish(out, d / 'channel', d / 'channel-key')
            self.assertEqual(done.returncode, 0, done.stderr)
            other = d / 'other'
            done = clients.cli('channel-update', other, d / 'channel', CHANNEL, 'aros-system', '--policy', seed,
                               '--target', TARGET, '--yes')
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            self.assertEqual((other / 'Devs/pc105_pl').read_bytes(), HUNK)

    def test_a_package_for_another_cpu_or_abi_is_still_refused(self):
        with tempfile.TemporaryDirectory() as d:
            root, c = system_root(d)
            apply(self, c, system(BASE))
            for target in ('aarch64-aros-v11-native', 'i386-aros-v1-native', 'x86_64-aros-v1-native'):
                with self.subTest(target=target):
                    other = retarget(system(NEXT, version='2.0'), target)
                    self.assertEqual(plan(c, other, 'upgrade')[0], TARGET_ERROR)
                    self.assertEqual(plan(c, retarget(system(NEXT, name='aros-more'), target))[0], TARGET_ERROR)
            self.assertEqual(root_state(c), READY)
            lib.apkg_close(c)

    def test_a_bundle_still_refuses_content_for_another_cpu(self):
        # The same bytes a system package carries are refused in a bundle,
        # inline and stored alike.
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            root, c = system_root(d)
            for kind in ('application', 'tool', 'data'):
                for content in (I386_ELF, AARCH64_ELF, HUNK):
                    with self.subTest(kind=kind, content=content[:4]):
                        obj = json.loads(descriptor(name='demo'))
                        obj['body']['kind'] = kind
                        obj['body']['files'] = [inline('program', content)]
                        data = json.dumps(obj, sort_keys=True, separators=(',', ':')).encode()
                        self.assertEqual(package(c, data, sign(data))[0], TARGET_ERROR)
                        source = d / 'program'
                        source.write_bytes(content)
                        obj['body']['files'] = [stored('program', source)]
                        data = json.dumps(obj, sort_keys=True, separators=(',', ':')).encode()
                        pkg = archive(d / 'bundle.pkg', data, [('objects/' + obj['body']['files'][0]['blob'], source)])
                        self.assertEqual(import_package(c, pkg)[0], TARGET_ERROR)
            self.assertFalse((root / 'demo').exists())
            lib.apkg_close(c)


class TypeChange(unittest.TestCase):
    """A file that becomes a directory and a directory that becomes a file."""

    OLD = [folder('C'), payload('C/Tool', 't1'), folder('C/Dir'), payload('C/Dir/a', 'a1'),
           payload('C/Dir/c.prefs', 'c1', True), folder('C/Dir/sub'), payload('C/Dir/sub/b', 'b1'), folder('S'), payload('S/Dir.prefs', 'p1', True)]
    NEW = [folder('C'), folder('C/Tool'), payload('C/Tool/bin', 't2'), payload('C/Dir', 'file now'),
           folder('S'), payload('S/Dir.prefs', 'p1', True)]
    DONE = {'C': None, 'C/Dir': 'file now', 'C/Tool': None, 'C/Tool/bin': 't2', 'S': None, 'S/Dir.prefs': 'p1'}

    def tearDown(self):
        clear()

    def started(self, d):
        root, c = system_root(d)
        apply(self, c, system(self.OLD))
        return root, c

    def test_the_plan_names_what_is_in_the_way_and_why(self):
        cases = [
            ('a user file inside', lambda r: (r / 'C/Dir/sub/mine').write_text('mine'), 'C/Dir/sub/mine',
             'does not own'),
            ('a user drawer inside', lambda r: (r / 'C/Dir/Mine').mkdir(), 'C/Dir/Mine', 'does not own'),
            ('an edited file inside', lambda r: (r / 'C/Dir/a').write_text('edited'), 'C/Dir/a', 'modified'),
            ('an edited configuration inside', lambda r: (r / 'C/Dir/c.prefs').write_text('mine'), 'C/Dir/c.prefs',
             'modified'),
            ('an edited file that becomes a drawer', lambda r: (r / 'C/Tool').write_text('edited'), 'C/Tool',
             'something else'),
        ]
        for label, spoil, subject, reason in cases:
            with self.subTest(label), tempfile.TemporaryDirectory() as d:
                root, c = self.started(d)
                spoil(root)
                before = tree(root)
                for takeover in (False, True):
                    lib.apkg_plan_system_takeover(c, int(takeover))
                    code, s = snapshot(c)
                    code, pkg = package(c, system(self.NEW, version='2.0'), sign(system(self.NEW, version='2.0')))
                    p, e = C.c_void_p(), C.c_void_p()
                    code = lib.apkg_plan_upgrade(c, s, pkg, C.byref(p), C.byref(e))
                    view = lib.apkg_error_get(e).contents
                    self.assertEqual((code, raw(view.subject).decode()), (CONFLICT, subject))
                    self.assertIn(reason, raw(view.message).decode())
                    lib.apkg_error_free(e)
                    lib.apkg_package_free(pkg)
                    lib.apkg_snapshot_free(s)
                lib.apkg_plan_system_takeover(c, 0)
                self.assertEqual(tree(root), before)
                lib.apkg_close(c)

    def pending(self, d):
        """An upgrade stopped right after its decision, nothing placed."""
        root, c = self.started(d)
        code, p, subject = plan(c, system(self.NEW, version='2.0'), 'upgrade')
        self.assertEqual(code, 0, subject)
        interrupted(self, c, p, lambda: lib.apkg_test_fault(4, 2))
        lib.apkg_plan_free(p)
        self.assertEqual(root_state(c), PENDING)
        return root, c

    def test_a_user_file_added_while_pending_is_never_lost(self):
        with tempfile.TemporaryDirectory() as d:
            root, c = self.pending(d)
            (root / 'C/Dir/sub/mine').write_text('mine')
            before = tree(root)
            code, outcome, error, message, subject = recover_error(c)
            self.assertEqual((code, outcome, error, subject), (RECOVERY, NEEDS_RECOVERY, CONFLICT, 'C/Dir/sub/mine'))
            self.assertIn('Move it elsewhere', message)
            self.assertEqual(tree(root), before)                # nothing of the drawer was removed
            self.assertEqual(root_state(c), PENDING)
            (root / 'C/Dir/sub/mine').rename(root / 'mine')
            self.assertEqual(recover_error(c)[:2], (0, COMMITTED))
            self.assertEqual(tree(root), {**self.DONE, 'mine': 'mine'})
            lib.apkg_close(c)

    def test_a_file_edited_while_pending_is_never_lost(self):
        for path in ('C/Tool', 'C/Dir/a', 'C/Dir/c.prefs'):
            with self.subTest(path=path), tempfile.TemporaryDirectory() as d:
                root, c = self.pending(d)
                (root / path).write_text('edited')
                before = tree(root)
                code, outcome, error, message, subject = recover_error(c)
                self.assertEqual((code, outcome, error, subject), (RECOVERY, NEEDS_RECOVERY, CONFLICT, path))
                self.assertIn('Move it elsewhere', message)
                self.assertEqual(tree(root), before)
                (root / path).rename(root / 'kept')
                self.assertEqual(recover_error(c)[:2], (0, COMMITTED))
                self.assertEqual(tree(root), {**self.DONE, 'kept': 'edited'})
                lib.apkg_close(c)

    def test_a_held_drawer_that_becomes_a_file_is_named(self):
        with tempfile.TemporaryDirectory() as d:
            root, c = self.pending(d)
            lib.apkg_test_fault(213, 1)
            code, outcome, error, message, subject = recover_error(c)
            self.assertEqual((code, outcome, error, subject), (RECOVERY, NEEDS_RECOVERY, BUSY, 'C/Dir'))
            self.assertIn('in use', message)
            clear()
            self.assertEqual(recover_error(c)[:2], (0, COMMITTED))
            self.assertEqual(tree(root), self.DONE)
            lib.apkg_close(c)

    def test_interrupted_at_every_step_with_and_without_one_step_replacement(self):
        for aside in (0, 1):
            for point, skip in ((207, 0), (207, 1), (207, 3), (201, 0), (202, 0), (203, 0), (203, 1), (204, 0), (206, 0)):
                with self.subTest(aside=aside, point=point, skip=skip), tempfile.TemporaryDirectory() as d:
                    root, c = self.started(d)
                    (root / 'C/Neighbour').write_text('not listed')
                    code, p, subject = plan(c, system(self.NEW, version='2.0'), 'upgrade')
                    self.assertEqual(code, 0, subject)
                    interrupted(self, c, p, lambda: (lib.pkg_fs_test_replace(aside, 0),
                                                     lib.apkg_test_fault_after(point, 2, skip)))
                    lib.apkg_plan_free(p)
                    self.assertEqual(root_state(c), PENDING)
                    lib.pkg_fs_test_replace(aside, 0)
                    self.assertEqual(recover_error(c)[:2], (0, COMMITTED))
                    self.assertEqual(tree(root), {**self.DONE, 'C/Neighbour': 'not listed'})
                    self.assertEqual(leftovers(root), [])
                    clear()
                    lib.apkg_close(c)


class BusyNamesThePath(unittest.TestCase):
    """Every refusal for something in use says what is in use."""

    def tearDown(self):
        clear()

    def test_another_operation_holding_the_root_is_named(self):
        with tempfile.TemporaryDirectory() as d:
            root, c = system_root(d)
            code, p, subject = plan(c, system(BASE))
            self.assertEqual(code, 0, subject)
            held = os.open(os.path.dirname(os.path.realpath(root)), os.O_RDONLY)
            fcntl.flock(held, fcntl.LOCK_EX)
            try:
                code, outcome, message, subject = execute_error(c, p)
                self.assertEqual((code, subject), (BUSY, os.path.realpath(root)))
                self.assertIn('another operation', message)
                code, outcome, error, message, subject = recover_error(c)
                self.assertEqual((code, error, subject), (BUSY, BUSY, os.path.realpath(root)))
                e = C.c_void_p()
                self.assertEqual(lib.apkg_store_prune(c, None, None, C.byref(e)), BUSY)
                self.assertEqual(raw(lib.apkg_error_get(e).contents.subject).decode(), os.path.realpath(root))
                lib.apkg_error_free(e)
            finally:
                fcntl.flock(held, fcntl.LOCK_UN)
                os.close(held)
            self.assertEqual(root_state(c), READY)
            self.assertFalse((root / 'C').exists())
            lib.apkg_plan_free(p)
            lib.apkg_close(c)

    def test_a_replacement_refused_for_a_held_file_names_it(self):
        # ReplaceObject, or the first rename of the aside path, answers that
        # the destination is in use: nothing was replaced, the file is named
        # and recovery finishes once it is free.
        for aside in (0, 1):
            with self.subTest(aside=aside), tempfile.TemporaryDirectory() as d:
                root, c = system_root(d)
                apply(self, c, system(BASE))
                code, p, subject = plan(c, system(NEXT, version='2.0'), 'upgrade')
                self.assertEqual(code, 0, subject)
                lib.pkg_fs_test_replace(aside, 0)
                lib.apkg_test_fault(212, 1)
                code, outcome, message, subject = execute_error(c, p)
                self.assertEqual((code, outcome, subject), (RECOVERY, NEEDS_RECOVERY, 'C/Copy'))
                self.assertIn('in use', message)
                self.assertEqual((root / 'C/Copy').read_text(), 'copy-1')
                self.assertEqual(leftovers(root), [])
                lib.apkg_test_fault(212, 1)
                code, outcome, error, message, subject = recover_error(c)
                self.assertEqual((code, error, subject), (RECOVERY, BUSY, 'C/Copy'))
                lib.apkg_test_fault(0, 0)
                self.assertEqual(recover_error(c)[:2], (0, COMMITTED))
                self.assertEqual((root / 'C/Copy').read_text(), 'copy-2')
                self.assertEqual(leftovers(root), [])
                clear()
                lib.apkg_plan_free(p)
                lib.apkg_close(c)


if __name__ == '__main__':
    unittest.main()
