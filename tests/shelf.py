#!/usr/bin/env python3
# SPDX-License-Identifier: 0BSD
"""usage: shelf.py shelf FOLDER, where shelf is tests/shelf.c built, and tls.py
has left its certificates in the folder's place. Is what was loaded once still
there at the next start, and only then?"""
import http.server
import os
import re
import shutil
import ssl
import subprocess
import sys
import tempfile
import threading
import time

program, certs = [os.path.abspath(a) for a in sys.argv[1:3]]
home = tempfile.mkdtemp(prefix='bryBrowser.')
asked, version = [], [1]
folder = home + '/.cache/bryBrowser'


class One(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, *a):
        pass

    def do_GET(self):
        path = self.path.split('?')[0]
        tag, date = self.headers.get('If-None-Match'), self.headers.get(
            'If-Modified-Since')
        asked.append(path + (' tag ' + tag if tag else '') +
                     (' date' if date else ''))
        body, heads, status = b'body of ' + path.encode(), {}, 200
        day = 'Mon, 01 Jan 2024 00:00:00 GMT'
        if path in ('/max', '/font', '/vary', '/open'):
            heads['Cache-Control'] = 'public, max-age=1000'
        if path == '/font':
            heads['Access-Control-Allow-Origin'] = '*'
        if path == '/vary':
            heads['Vary'] = 'Accept-Encoding, Cookie'
        if path in ('/tag', '/changes', '/never', '/both'):
            now = '"%d"' % (version[0] if path == '/changes' else 1)
            heads['ETag'] = now
            heads['Cache-Control'] = {'/never': 'no-store', '/both':
                                      'max-age=1000'}.get(path, 'no-cache')
            body += b' ' + now.encode()
            if tag == now:
                status = 304
        if path == '/date':
            heads['Last-Modified'] = day
            heads['Cache-Control'] = 'max-age=0'
            if date == day:
                status = 304
        if path == '/aged':
            heads['Cache-Control'], heads['Age'] = 'max-age=100', '200'
        if path == '/moved':
            status, heads['Location'] = 302, '/max'
        if path == '/large':
            body = bytes(range(33, 127)) * 40000
            heads['Cache-Control'] = 'max-age=1000'
        self.send_response(status)
        for a in heads.items():
            self.send_header(*a)
        self.send_header('Content-Type', 'text/css')
        if status != 304:
            self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        if status != 304:
            self.wfile.write(body)


def server(tls):
    s = http.server.ThreadingHTTPServer(('127.0.0.1', 0), One)
    s.daemon_threads = True
    s.handle_error = lambda *a: None
    if tls:
        c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        with open(home + '/chain', 'w') as f:
            f.write(open(certs + '/s-good.pem').read() +
                    open(certs + '/m-good.pem').read())
        c.load_cert_chain(home + '/chain', certs + '/rsa3.key')
        s.socket = c.wrap_socket(s.socket, server_side=True,
                                 do_handshake_on_connect=False)
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s.server_address[1]


base = 'https://localhost:%d' % server(True)
open_base = 'http://localhost:%d' % server(False)
env = {k: v for k, v in os.environ.items() if not re.match(
    '(?i).*_proxy$|XDG_', k)}
env.update(HOME=home, SSL_CERT_FILE=certs + '/trust.pem')
count = [0, 0]


def start(line):
    """What came, and what the server was asked for"""
    args = [open_base + a[4:] if a.startswith('open/') else base + a
            if a.startswith('/') else a for a in line.split()]
    del asked[:]
    r = subprocess.run([program] + args, env=env, capture_output=True,
                       timeout=30)
    if r.returncode != 0:
        return [['exit %d %s' % (r.returncode, r.stderr[:3000])], list(asked)]
    if r.stderr and '-v' in sys.argv:
        print(r.stderr.decode()[:3000])
    return r.stdout.decode().strip().split('\n'), list(asked)


def check(what, got, want):
    count[0] += 1
    if got != want:
        count[1] += 1
        print('bad: %s\n     got  %s\n     want %s' % (what, got, want))


def files():
    return sorted(os.listdir(folder))


here = 'from https://one.example/ '
try:
    a = 'get /max font /font get /tag get /date'
    said = ['200 body of /max text/css', '200 body of /font text/css allowed',
            '200 body of /tag "1" text/css', '200 body of /date text/css']
    check('the first time', start(here + a),
          (said, ['/max', '/font', '/tag', '/date']))
    check('kept, and asked if it is the same', start(here + a),
          (said, ['/tag tag "1"', '/date date']))
    check('files are only for the user', [
        oct(os.stat(p).st_mode & 0o777) for p in
        [folder] + [folder + '/' + f for f in files()]],
        ['0o700'] + ['0o600'] * 4)
    check('only its address counts', start(here + 'get /max?2 get /max'),
          (said[:1] * 2, ['/max']))
    check('another site asks for itself', start(
        'from https://two.example/ get /max font /font'),
        (said[:2], ['/max', '/font']))
    check('the same site in another place', start(
        'from https://www.one.example/other get /max'), (said[:1], []))
    check('loaded again', start(here + 'again get /both get /both')[1],
          ['/both'])
    check('loaded again, at the next start', start(
        here + 'get /both again get /both get /both'),
        (['200 body of /both "1" text/css'] * 3, ['/both tag "1"']))
    b = 'get /changes get /never get /vary get /aged get /moved get open/open'
    start(here + b)
    version[0] = 2
    got = start(here + b)
    check('what has changed', got[0][0], '200 body of /changes "2" text/css')
    check('what must not be kept', got[1], [
        '/changes tag "1"', '/never', '/vary', '/aged', '/moved', '/max',
        '/open'])

    # Damage
    n = len(files())
    start(here + 'get /large')
    new = max(files(), key=lambda f: os.stat(folder + '/' + f).st_size)
    check('one more', len(files()), n + 1)
    big = '200 ' + bytes(range(33, 93)).decode() + ' text/css'
    check('a large one', start(here + 'get /large'), ([big], []))
    for what, change in (
            ('a wrong byte', lambda d: d[:900000] + b'\0' + d[900001:]),
            ('cut off', lambda d: d[:900000]), ('empty', lambda d: b''),
            ('short', lambda d: d[:20]),
            ('something else', lambda d: b'\xff' * 5000)):
        with open(folder + '/' + new, 'rb') as f:
            d = f.read()
        with open(folder + '/' + new, 'wb') as f:
            f.write(change(d))
        check(what, start(here + 'get /large'), ([big], ['/large']))

    check('one site is forgotten', start(
        here + 'get /max forget www.one.example get /max forget one.example '
        'from https://two.example/ get /max'), (said[:1] * 3, ['/max']))
    check('and stays so', start(here + 'get /tag'), (said[2:3], ['/tag']))
    check('all of it', (start('forget all'), files()), (([''], []), []))

    # The oldest have to go.
    names = []
    for i in range(6):
        names.append('%016x-%032x' % (i, i))
        with open(folder + '/' + names[-1], 'wb') as f:
            f.truncate(60 << 20)
        t = time.time() - 1000 * (10 - i)
        os.utime(folder + '/' + names[-1], (t, t))
    open(folder + '/new', 'w').close()
    open(folder + '/mine.txt', 'w').close()
    start('again')
    check('too much', files(), sorted(names[3:] + ['mine.txt']))
finally:
    shutil.rmtree(home)
print('what is kept: %d tried, %d bad' % tuple(count))
sys.exit(count[1] > 0)
