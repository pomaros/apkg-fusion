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
