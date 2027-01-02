"""Exercise URL installs against a loopback server with an isolated mod registry."""

import json
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import subprocess
import sys
import tempfile
import threading


class Handler(BaseHTTPRequestHandler):
    files = {
        '/v1/mod.json': json.dumps({
            'id': 'demo', 'styles': ['ui/a b.css'], 'scripts': ['mod.js'],
            'assets': ['ui/icon.png'], 'author': 'ignored',
        }).encode(),
        '/v1/ui/a%20b.css': b'body {}',
        '/v1/mod.js': b'export default () => {};',
        '/v1/ui/icon.png': b'\x89PNG\x00\xff',
        '/v1/defaults.json': b'{"id":"demo"}',
        '/v1/missing.json': b'{"id":"demo","scripts":["mod.js","missing.js"]}',
        '/v1/unsafe.json': b'{"id":"demo","assets":["../outside"]}',
        '/v1/overwrite.json': b'{"id":"demo","styles":["mod.json"]}',
        '/v1/large.json': b'{"id":"demo","scripts":["large.js"]}',
        '/v1/large.js': b'x' * (2 * 1024 * 1024 + 1),
    }

    def do_GET(self):
        if self.path == '/latest':
            self.send_response(302)
            self.send_header('Location', '/v1/mod.json')
            self.end_headers()
            return
        if self.path not in self.files:
            self.send_error(404)
            return
        body = self.files[self.path]
        self.send_response(200)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def test_install(exe, tmp, url):
    def mod(*args, success=True):
        result = subprocess.run(
            [exe, 'mod', *args], cwd=tmp, capture_output=True, timeout=10,
            env=dict(os.environ, XDG_CONFIG_HOME=tmp, NO_PROXY='127.0.0.1', no_proxy='127.0.0.1'),
        )
        assert (result.returncode == 0) == success, result
        return result.stdout

    root = Path(tmp) / 'colosseum' / 'web-mods'
    target = root / 'demo'
    mod('install', url + '/latest')
    assert b'author:' not in mod('info', 'demo')
    assert (target / 'ui/a b.css').read_bytes() == b'body {}'
    assert (target / 'ui/icon.png').read_bytes() == Handler.files['/v1/ui/icon.png']
    for failure in ('missing', 'unsafe', 'overwrite', 'large'):
        mod('install', url + '/v1/' + failure + '.json', success=False)
        assert list(root.iterdir()) == [target]
        assert (target / 'mod.json').read_bytes() == Handler.files['/v1/mod.json']
    mod('install', url + '/v1/defaults.json')
    assert (target / 'mod.js').read_bytes() == Handler.files['/v1/mod.js']
    assert not (target / 'ui').exists()


if __name__ == '__main__':
    with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server, tempfile.TemporaryDirectory() as tmp:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            test_install(Path(sys.argv[1]).resolve(), tmp, f'http://127.0.0.1:{server.server_port}')
        finally:
            server.shutdown()
