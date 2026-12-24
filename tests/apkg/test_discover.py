# SPDX-License-Identifier: MIT
# Copyright (c) 2026 John Knipper
"""apkg discover: ask a project index, named by a URL template, which
projects resemble some words. Nothing it answers is trusted or installed."""
import json
import os
import subprocess
import threading
import unittest
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit
from test_client import CLI, ROOT

ROWS = [
    {"score": 0.887, "shared": ["python"], "full_name": "one/cpython-port", "name": "cpython-port",
     "description": "CPython \u2014 a \u201cport\u201d", "platforms": "aros morphos", "stars": 3,
     "url": "https://example.org/one/cpython-port"},
    {"score": 1, "name": "only-name", "description": None, "platforms": "", "url": "http://example.org/two"},
    {"score": 0.004, "full_name": "three/hostile", "description": "line one\nline\ttwo \x1b[2Jcleared \u00e9",
     "platforms": "aros", "url": "javascript:alert(1)"},
]


@contextmanager
def index(answer, status=200):
    """A project index on localhost. Yields (template, queries seen)."""
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            seen.append(parse_qs(urlsplit(self.path).query, keep_blank_values=True))
            body = answer if isinstance(answer, bytes) else json.dumps(answer).encode()
            self.send_response(status); self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(body))); self.end_headers(); self.wfile.write(body)
        def log_message(self, *args): pass

    server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
    try:
        yield 'http://127.0.0.1:%d/api/check?description={searchTerms}&v=1' % server.server_address[1], seen
    finally:
        server.shutdown(); server.server_close(); thread.join()


def discover(*args, service=None):
    env = {k: v for k, v in os.environ.items() if k != 'APKG_DISCOVER'}
    if service is not None:
        env['APKG_DISCOVER'] = service
    return subprocess.run([str(CLI), 'discover', *args], capture_output=True, timeout=120, env=env)


class Discover(unittest.TestCase):
    def test_words_are_sent_encoded_and_rows_are_listed(self):
        with index(ROWS) as (template, seen):
            done = discover('c python', '&', 'more=1', '--service', template)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(seen, [{'description': ['c python & more=1'], 'v': ['1']}])
        out = done.stdout.decode('ascii')
        self.assertIn('  89% one/cpython-port  [aros morphos]\n      CPython - a "port"\n'
                      '      https://example.org/one/cpython-port\n', out)
        self.assertIn(' 100% only-name\n      http://example.org/two\n', out)

    def test_answer_text_cannot_reach_the_terminal_or_a_browser(self):
        with index(ROWS) as (template, _):
            done = discover('x', '--service', template)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertTrue(all(byte == 10 or 32 <= byte < 127 for byte in done.stdout))
        self.assertIn(b'   0% three/hostile  [aros]\n      line one line two [2Jcleared ?\n', done.stdout)
        self.assertNotIn(b'javascript', done.stdout)

    def test_the_service_comes_from_the_variable_and_none_is_built_in(self):
        with index({"total": 1, "items": ROWS[:1]}) as (template, seen):
            named = discover('python', service=template)
            self.assertEqual(named.returncode, 0, named.stderr)
            self.assertIn(b'one/cpython-port', named.stdout)
            unset = discover('python')
            self.assertEqual(unset.returncode, 5, unset.stderr)
            self.assertIn(b'no project index is set', unset.stderr)
            self.assertEqual(len(seen), 1)

    def test_json_rows_are_canonical(self):
        with index(ROWS) as (template, _):
            done = discover('x', '--json', '--service', template)
        self.assertEqual(done.returncode, 0, done.stderr)
        rows = json.loads(done.stdout)
        self.assertEqual(done.stdout, json.dumps(rows, separators=(',', ':'), sort_keys=True).encode() + b'\n')
        self.assertEqual(rows[0], {"description": 'CPython - a "port"', "name": "one/cpython-port",
                                   "platforms": "aros morphos", "score": "89",
                                   "url": "https://example.org/one/cpython-port"})
        self.assertEqual(rows[2]["url"], "")

    def test_rows_beyond_fifty_are_counted_not_shown(self):
        many = [{"full_name": "p/%d" % i, "url": "https://example.org/%d" % i} for i in range(57)]
        with index(many) as (template, _):
            done = discover('x', '--service', template)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn(b'      p/49\n', done.stdout); self.assertNotIn(b'p/50', done.stdout)
        self.assertTrue(done.stdout.endswith(b'7 more not shown.\n'))

    def test_empty_answer(self):
        with index([]) as (template, _):
            done = discover('x', '--service', template)
        self.assertEqual((done.returncode, done.stdout), (0, b'No project found.\n'))

    def test_refusals(self):
        with index(b'<html>not a list</html>') as (template, seen):
            page = discover('x', '--service', template)
            self.assertEqual(page.returncode, 1, page.stderr)
            self.assertIn(b'did not answer with a list of projects', page.stderr)
            for bad in (template.replace('{searchTerms}', ''), template + '{searchTerms}',
                        'ftp://example.org/{searchTerms}', template + '#top'):
                refused = discover('x', '--service', bad)
                self.assertEqual(refused.returncode, 1, bad)
            self.assertEqual(len(seen), 1)
            self.assertEqual(discover('--service', template).returncode, 1)
            self.assertEqual(discover('x' * 401, '--service', template).returncode, 3)
        with index({"items": "none"}) as (template, _):
            self.assertEqual(discover('x', '--service', template).returncode, 1)
        with index([], status=404) as (template, _):
            self.assertEqual(discover('x', '--service', template).returncode, 5)
        gone = discover('x', '--service', 'http://127.0.0.1:9/?q={searchTerms}')
        self.assertEqual(gone.returncode, 18, gone.stderr); self.assertEqual(gone.stdout, b'')


SIMILAR = ROOT / 'build/test_pm_similar'


def similar(service, words):
    return subprocess.run([str(SIMILAR), service, words], capture_output=True, timeout=120)


class PkgManagerSimilar(unittest.TestCase):
    """The window's job (pm_similar.c): the same request, made as the worker
    makes it, and the answer as the window reads it."""

    def test_the_reader_and_the_host_shown(self):
        done = subprocess.run([str(SIMILAR)], capture_output=True, timeout=120)
        self.assertEqual((done.returncode, done.stdout), (0, b'ok\n'), done.stderr)

    def test_rows_reach_the_window_one_line_each(self):
        with index(ROWS) as (template, seen):
            done = similar(template, 'c python & more=1')
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(seen, [{'description': ['c python & more=1'], 'v': ['1']}])
        self.assertEqual(done.stdout.decode('ascii').splitlines(), [
            'status 0', 'rows 3 more 0',
            '89|one/cpython-port|aros morphos|CPython - a "port"|https://example.org/one/cpython-port',
            '100|only-name|||http://example.org/two',
            '0|three/hostile|aros|line one line two [2Jcleared ?|'])

    def test_rows_beyond_fifty_are_counted(self):
        many = [{"full_name": "p/%d" % i, "url": "https://example.org/%d" % i} for i in range(57)]
        with index(many) as (template, _):
            done = similar(template, 'x')
        self.assertEqual(done.returncode, 0, done.stderr)
        lines = done.stdout.decode('ascii').splitlines()
        self.assertEqual(lines[:2], ['status 0', 'rows 50 more 7'])
        self.assertEqual((len(lines), lines[-1]), (52, '-1|p/49|||https://example.org/49'))

    def test_empty_answer(self):
        with index([]) as (template, _):
            done = similar(template, 'x')
        self.assertEqual((done.returncode, done.stdout), (0, b'status 0\nrows 0 more 0\n'), done.stderr)

    def test_refusals_carry_the_reason_and_no_answer(self):
        with index(b'<html>not a list</html>') as (template, seen):
            page = similar(template, 'x')
            self.assertEqual(page.returncode, 0, page.stderr)
            self.assertTrue(page.stdout.startswith(b'status 1\nrefused '), page.stdout)
            self.assertIn(b'did not answer with a list of projects', page.stdout)
            unset = similar('', 'x')
            self.assertEqual(unset.returncode, 0, unset.stderr)
            self.assertTrue(unset.stdout.startswith(b'status 5\nrefused no project index is set'), unset.stdout)
            self.assertTrue(similar(template.replace('{searchTerms}', ''), 'x').stdout.startswith(b'status 1\n'))
            self.assertEqual(len(seen), 1)
        gone = similar('http://127.0.0.1:9/?q={searchTerms}', 'x')
        self.assertEqual(gone.returncode, 0, gone.stderr)
        self.assertTrue(gone.stdout.startswith(b'status 18\nrefused '), gone.stdout)


if __name__ == '__main__':
    unittest.main()
