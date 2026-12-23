#!/usr/bin/env python3
"""Exercise the real Rust HTTP service and C engine without network downloads."""
import argparse
import concurrent.futures
import hashlib
import json
import pathlib
import queue
import threading
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

class Service:
    def __init__(self, binary, library, database, cwd):
        command = [str(binary), '--listen', '127.0.0.1:0']
        if library is not None:
            command += ['--lib', str(library)]
        if database is not None:
            command += ['--file', str(database)]
        self.process = subprocess.Popen(command, cwd=cwd, text=True,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        output = queue.Queue()
        def read_lines():
            for line in self.process.stdout:
                output.put(line)
        self.reader = threading.Thread(target=read_lines, daemon=True)
        self.reader.start()
        deadline = time.monotonic() + 20
        self.url = None
        while time.monotonic() < deadline:
            if self.process.poll() is not None:
                raise AssertionError(self.process.stderr.read())
            try:
                line = output.get(timeout=0.2).strip()
            except queue.Empty:
                continue
            if 'listening on ' in line:
                self.url = line.split('listening on ', 1)[1]
                break
        if self.url is None:
            self.close()
            raise AssertionError('server did not become ready')

    def close(self):
        self.process.terminate()
        try:
            self.process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()
        self.reader.join(timeout=2)
        self.process.stdout.close()
        self.process.stderr.close()

    def request(self, path, *, method='GET', body=None, headers=None):
        req = urllib.request.Request(self.url + path, data=body, method=method, headers=headers or {})
        try:
            with urllib.request.urlopen(req, timeout=15) as response:
                return response.status, response.headers, response.read()
        except urllib.error.HTTPError as response:
            return response.code, response.headers, response.read()

    def json(self, path, expected=200, **kwargs):
        status, _, body = self.request(path, **kwargs)
        assert status == expected, (path, status, body[:500])
        return json.loads(body)

def main():
    p = argparse.ArgumentParser()
    p.add_argument('--binary', type=pathlib.Path, required=True)
    p.add_argument('--lib', type=pathlib.Path, required=True)
    p.add_argument('--fixtures', type=pathlib.Path, required=True)
    args = p.parse_args()
    binary, library, fixtures = args.binary.resolve(), args.lib.resolve(), args.fixtures.resolve()
    checks = 0
    with tempfile.TemporaryDirectory(prefix='web-api-', dir=fixtures) as folder:
        folder = pathlib.Path(folder)
        database = folder / '数据库.dat'
        shutil.copy2(fixtures / 'cli.dat', database)
        before = hashlib.sha256(database.read_bytes()).hexdigest()
        service = Service(binary, library, database, folder)
        try:
            status = service.json('/api/status')
            assert status['readonly'] and status['database']['group_count'] == 2
            assert status['database']['rule_count'] == 5
            assert status['database']['source']['filename'] == '数据库.dat'
            checks += 1
            for route, mime in [('/', 'text/html'), ('/app.css', 'text/css'), ('/app.js', 'text/javascript'), ('/favicon.svg', 'image/svg+xml')]:
                code, headers, body = service.request(route)
                assert code == 200 and mime in headers['Content-Type'] and body
                assert 'frame-ancestors' in headers['Content-Security-Policy']
                checks += 1
            page = service.json('/api/groups?filter=GFW&limit=1')
            assert page['total'] == 1 and page['results'][0]['rule_count'] == 4
            assert page['results'][0]['attributes'] == ['cn']
            checks += 1
            cases = [
                ('google.com', 'all', 'gfw', 1, 'groups'),
                ('GOOGLE', 'keyword', 'gfw', 3, 'rules'),
                ('^google[.]com$', 'regexp', 'gfw@cn', 1, 'rules'),
                ('accounts.google.com', 'full', 'gfw', 1, 'groups'),
                ('sub.google.com', 'domain', 'gfw', 1, 'groups'),
                ('absent.invalid', 'all', '', 0, 'groups'),
            ]
            for query, mode, tag, count, kind in cases:
                q = urllib.parse.urlencode({'query': query, 'mode': mode, 'tag': tag})
                data = service.json('/api/search?' + q)
                assert data['kind'] == kind and len(data['results']) == count, data
                checks += 1
            data = service.json('/api/search?query=google&mode=keyword&tag=gfw&limit=2')
            assert data['has_more'] and len(data['results']) == 2 and data['total'] is None
            data = service.json('/api/search?query=google&mode=keyword&tag=gfw&limit=2&offset=2')
            assert not data['has_more'] and len(data['results']) == 1
            checks += 2
            data = service.json('/api/rules?tag=gfw&rule_type=full')
            assert len(data['results']) == 1 and data['results'][0]['value'] == 'accounts.google.com'
            checks += 1
            for path in ['/api/search?query=%5B&mode=regexp', '/api/search?query=x&mode=unknown',
                         '/api/search?query=https%3A%2F%2Fgoogle.com', '/api/rules?tag=unknown',
                         '/api/groups?limit=0', '/api/groups?limit=1000',
                         '/api/search?query=%00', '/api/groups?offset=2000001', '/api/rules?mode=unknown']:
                service.json(path, expected=400)
                checks += 1
            # No endpoint accepts files, source URLs, server paths, or configuration changes.
            for method, path in [('POST', '/api/database/upload'), ('POST', '/api/database/source'),
                                 ('PUT', '/api/database/upload'), ('DELETE', '/api/database'),
                                 ('POST', '/api/search'), ('PATCH', '/api/status')]:
                service.json(path, expected=405, method=method, body=b'not a database')
                checks += 1
            for path in ['/api/database/upload', '/api/database/source?url=http://127.0.0.1', '/api/database/open?path=/etc/passwd']:
                assert service.request(path)[0] == 404
                checks += 1
            service.json('/api/status', expected=403, headers={'Origin': 'https://untrusted.example'})
            checks += 1
            service.json('/api/status', expected=403, headers={'Sec-Fetch-Site': 'cross-site'})
            checks += 1
            def parallel(i):
                q = urllib.parse.urlencode({'query': 'google.com' if i % 2 else 'google', 'mode': 'all' if i % 2 else 'keyword'})
                return service.json('/api/search?' + q)
            with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
                pages = list(pool.map(parallel, range(40)))
            assert all(p['revision'] == 1 for p in pages)
            checks += 1
            assert hashlib.sha256(database.read_bytes()).hexdigest() == before
            assert list(folder.iterdir()) == [database], list(folder.iterdir())
            checks += 1
            # The service reads at startup, not per query or through a hidden reload API.
            database.write_bytes(b'corrupt file replaced outside the service')
            data = service.json('/api/search?query=google.com&tag=gfw')
            assert len(data['results']) == 1
            checks += 1
        finally:
            service.close()
        for path in [database, folder / 'missing.dat']:
            failed = subprocess.run([str(binary), '--lib', str(library), '--file', str(path), '--listen', '127.0.0.1:0'], cwd=folder, text=True, capture_output=True, timeout=15)
            assert failed.returncode != 0 and 'listening on' not in failed.stdout
            checks += 1
        # Default data/library lookup uses the executable directory, not CWD.
        commands = folder / 'commands'
        commands.mkdir()
        copied = commands / binary.name
        shutil.copy2(binary, copied)
        if sys.platform == 'win32':
            library_name = 'geosite.dll'
        elif sys.platform == 'darwin':
            library_name = 'libgeosite.dylib'
        else:
            library_name = 'libgeosite.so'
        shutil.copy2(library, commands / library_name)
        shutil.copy2(fixtures / 'cli.dat', commands / 'geosite.dat')
        default_service = Service(copied, None, None, folder)
        try:
            metadata = default_service.json('/api/status')['database']
            assert metadata['source']['filename'] == 'geosite.dat' and metadata['rule_count'] == 5
            checks += 1
        finally:
            default_service.close()
        (commands / 'geosite.dat').unlink()
        failure = subprocess.run([str(copied), '--lib', str(library), '--listen', '127.0.0.1:0'], cwd=folder, capture_output=True, text=True, timeout=15)
        assert failure.returncode != 0 and 'listening on' not in failure.stdout
        checks += 1
        limited = Service(binary, library, fixtures / 'regex-limit.dat', folder)
        try:
            query = urllib.parse.urlencode({'query': '(*NO_AUTO_POSSESS)(*NO_START_OPT)^(a|aa)+$', 'mode': 'regexp'})
            limited.json('/api/search?' + query, expected=422)
            checks += 1
            assert len(limited.json('/api/search?query=a&mode=keyword')['results']) == 1
            checks += 1
        finally:
            limited.close()
    print(f'{checks} web/API checks passed (C-backed queries, startup-only files, no mutation endpoints)')

if __name__ == '__main__':
    main()
