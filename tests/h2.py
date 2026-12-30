#!/usr/bin/env python3
# SPDX-License-Identifier: 0BSD
# HTTP/2 with a server that can do strange things. tls.py has to come first: it
# makes the certificates. usage: h2.py bryBrowser folder
import concurrent.futures
import os
import re
import socket
import ssl
import struct
import subprocess
import sys
import threading
import time

bryBrowser = os.path.abspath(sys.argv[1])
home = os.path.abspath(sys.argv[2])
source = open(os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           '../src/h2.c')).read()
clean = {k: v for k, v in os.environ.items()
         if not k.lower().endswith('_proxy') and not k.startswith('SSL_')}
(DATA, HEADERS, PRIORITY, RST, SETTINGS, PUSH, PING, GOAWAY, WINDOW,
 CONTINUATION) = range(10)
count = [0, 0]


# ---- Packed headers ----

FIXED = [(b':authority', b'')] + [
    (a.encode(), b.encode()) for a, b in re.findall(
        r'\{ "([^"]+)", "([^"]*)" \}', source.split('fixed[] = {')[1].split(
            '};')[0])[1:]]
LENGTHS = [int(x) for x in re.findall(r'\d+', source.split(
    'bits_of[257] = {')[1].split('}')[0])]
assert len(FIXED) == 61 and len(LENGTHS) == 257
CODES, code, before = {}, 0, 0
for length, c in sorted((n, i) for i, n in enumerate(LENGTHS)):
    code <<= length - before
    before = length
    CODES[c] = format(code, '0%db' % length)
    code += 1
assert code == 1 << 30 and CODES[256] == '1' * 30
LETTERS = {v: k for k, v in CODES.items()}


def packed(s):
    bits = ''.join(CODES[c] for c in s)
    bits += '1' * (-len(bits) % 8)
    return bytes(int(bits[i:i + 8], 2) for i in range(0, len(bits), 8))


def number(first, bits, v):
    most = (1 << bits) - 1
    if v < most:
        return bytes([first | v])
    r, v = bytes([first | most]), v - most
    while v > 127:
        r, v = r + bytes([128 | v & 127]), v >> 7
    return r + bytes([v])


def text(s, pack=True):
    p = packed(s) if pack else s
    return number(128 if pack else 0, 7, len(p)) + p


class Unpacker:
    def __init__(self):
        self.more, self.most = [], 4096

    def number(self, bits):
        most = (1 << bits) - 1
        v = self.p[0] & most
        self.p = self.p[1:]
        shift = 0
        while v >= most:
            c, self.p = self.p[0], self.p[1:]
            v += (c & 127) << shift
            shift += 7
            if c < 128:
                break
        return v

    def text(self):
        pack = self.p[0] & 128
        n = self.number(7)
        s, self.p = self.p[:n], self.p[n:]
        if not pack:
            return s
        r, have = b'', ''
        for bit in ''.join(format(c, '08b') for c in s):
            have += bit
            if have in LETTERS:
                r, have = r + bytes([LETTERS[have]]), ''
        assert len(have) < 8 and '0' not in have
        return r

    def __call__(self, p):
        self.p, r = p, []
        while self.p:
            c = self.p[0]
            all = FIXED + self.more
            if c & 128:
                r.append(all[self.number(7) - 1])
                continue
            if c & 224 == 32:
                self.most = self.number(5)
                self.trim()
                continue
            i = self.number(6 if c & 64 else 4)
            name = all[i - 1][0] if i else self.text()
            r.append((name, self.text()))
            if c & 64:
                self.more.insert(0, r[-1])
                self.trim()
        return r

    def trim(self):
        while sum(len(a) + len(b) + 32 for a, b in self.more) > self.most:
            self.more.pop()


# ---- The server ----

def plain(fields, pack=True):
    """Each one written out, and none remembered"""
    return b''.join(b'\0' + text(a, pack) + text(b, pack) for a, b in fields)


OK = [(b':status', b'200'), (b'content-type', b'text/plain')]


class Server:
    def __init__(self, way):
        self.way, self.conns, self.old = way, 0, 0
        self.asked = []
        self.lock = threading.Lock()
        self.tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        with open(home + '/h2.chain', 'w') as f:
            f.write(open(home + '/s-good.pem').read() +
                    open(home + '/m-good.pem').read())
        self.tls.load_cert_chain(home + '/h2.chain', home + '/rsa3.key')
        self.tls.set_alpn_protocols(['h2', 'http/1.1'])
        self.s = socket.create_server(('127.0.0.1', 0))
        self.port = self.s.getsockname()[1]
        threading.Thread(target=self.listen, daemon=True).start()

    def listen(self):
        while True:
            c = self.s.accept()[0]
            c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            threading.Thread(target=self.serve, args=(c,), daemon=True).start()

    def serve(self, c):
        try:
            c = self.tls.wrap_socket(c, server_side=True)
            if c.selected_alpn_protocol() == 'h2':
                with self.lock:
                    self.conns += 1
                Talk(self, c).run()
            else:
                self.old += 1
                c.recv(65536)
                c.sendall(b'HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n'
                          b'Content-Length: 7\r\n\r\nold way')
        except (OSError, EOFError):
            pass
        finally:
            c.close()


class Talk:
    def __init__(self, server, c):
        self.server, self.c = server, c
        self.unpack, self.kept = Unpacker(), []
        self.bodies, self.asks = {}, {}
        self.waiting = []

    def frame(self, kind, flags, id, p=b''):
        self.c.sendall(struct.pack('>I', len(p))[1:] + bytes([kind, flags]) +
                       struct.pack('>I', id) + p)

    def get(self, n):
        r = b''
        while len(r) < n:
            p = self.c.recv(n - len(r))
            if not p:
                raise EOFError
            r += p
        return r

    def run(self):
        way = self.server.way
        assert self.get(24) == b'PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n'
        s = b''
        if way == 'narrow':
            s = struct.pack('>HI', 4, 1000)
        if way == 'one':
            s = struct.pack('>HI', 3, 1)
        if way == 'forgetful':
            s = struct.pack('>HI', 1, 0)
        self.frame(SETTINGS, 0, 0, s)
        block = b''
        while True:
            head = self.get(9)
            n, kind, flags = head[0] << 16 | head[1] << 8 | head[2], head[3], \
                head[4]
            id = struct.unpack('>I', head[5:])[0]
            p = self.get(n)
            if kind in (HEADERS, CONTINUATION):
                block += p
                if kind == HEADERS:
                    ends = flags & 1
                if flags & 4:
                    self.asks[id] = dict(self.unpack(block))
                    self.bodies[id] = b''
                    block = b''
                    if ends:
                        self.answer(id)
            elif kind == DATA:
                self.bodies[id] += p
                if n:
                    self.frame(WINDOW, 0, 0, struct.pack('>I', n))
                    self.frame(WINDOW, 0, id, struct.pack('>I', n))
                if flags & 1:
                    self.answer(id)
            elif kind == PING and flags & 1 and self.waiting:
                assert p == b'are you '
                self.say(self.waiting.pop(), b'it did')
            elif kind == PING and not flags & 1:
                self.frame(PING, 1, 0, p)
            elif kind == SETTINGS and not flags & 1:
                self.frame(SETTINGS, 1, 0)

    def say(self, id, s, fields=()):
        self.frame(HEADERS, 4, id, plain(OK + list(fields)))
        self.frame(DATA, 1, id, s)

    def answer(self, id):
        ask, body, way = self.asks[id], self.bodies[id], self.server.way
        path = ask[b':path'].decode()
        with self.server.lock:
            self.server.asked.append(path)
            first = self.server.asked.count(path) == 1
        if path == '/page':
            self.frame(HEADERS, 4, id, plain([
                OK[0], (b'content-type', b'text/html')], False))
            self.frame(DATA, 1, id, open(os.path.join(os.path.dirname(
                os.path.abspath(__file__)), 'h2.html'), 'rb').read())
        elif path.startswith('/n'):
            if way == 'one':        # It must not have asked for more.
                assert len(self.asks) - len(self.bodies) == 0
            self.say(id, path[1:].encode())
        elif path == '/up':
            self.say(id, b'%d %d' % (len(body), sum(body)))
        elif way == 'pieces':
            p = plain(OK + [(b'x-long', b'z' * 300)])
            self.frame(HEADERS, 8 | 32, id, b'\x05' + bytes(5) + p[:3] +
                       bytes(5))
            for i in range(3, len(p), 20):
                self.frame(CONTINUATION, 4 if i + 20 >= len(p) else 0, id,
                           p[i:i + 20])
            for c in b'padded':
                self.frame(DATA, 8, id, b'\x09' + bytes([c]) + bytes(9))
            self.frame(99, 255, id, b'nobody knows this')
            self.frame(DATA, 1, id)
        elif way == 'early':
            self.frame(HEADERS, 4, id, plain([
                (b':status', b'103'), (b'link', b'</a.css>')]))
            self.frame(HEADERS, 4, id, plain(OK))
            self.frame(DATA, 0, id, b'after all')
            self.frame(HEADERS, 5, id, plain([(b'x-end', b'1')]))
        elif way == 'remembers':
            # 200 from the list, the type new and kept, then by its number
            if first and path == '/':
                self.frame(HEADERS, 4, id, b'\x3f\xe1\x1f\x88\x5f' +
                           text(b'text/html') + b'\x40' + text(b'x-kept') +
                           text(b'seven'))
                self.frame(DATA, 1, id, b'<script>fetch("/2").then(r => { '
                           b'document.write(r.headers.get("x-kept") + " " + '
                           b'r.headers.get("content-type")) })</script>')
            else:
                self.frame(HEADERS, 5, id, b'\x88\xbf\xbe')
        elif way == 'refuses' and first:
            self.frame(RST, 0, id, struct.pack('>I', 7))
        elif way == 'leaves' and first:
            self.frame(GOAWAY, 0, 0, struct.pack('>II', 0, 0))
        elif way == 'old':
            self.frame(RST, 0, id, struct.pack('>I', 13))
        elif way == 'ping':
            self.waiting.append(id)
            self.frame(PING, 0, 0, b'are you ')
        elif way == 'long':
            self.c.sendall(b'\xff\xff\xff\0\0' + struct.pack('>I', id) +
                           bytes(100000))
        elif way == 'pushes':
            self.frame(PUSH, 4, id, struct.pack('>I', 2) + plain(OK))
            self.say(id, b'it was fine')
        elif way == 'unpackable':
            self.frame(HEADERS, 5, id, b'\xff\xff\xff\xff\xff\xff\xff')
        elif way == 'line':
            self.frame(HEADERS, 5, id, plain(OK + [
                (b'x-a', b'b\r\nContent-Length: 1')]))
        elif way == 'headless':
            self.frame(DATA, 1, id, b'hello')
        elif way == 'other':
            self.frame(HEADERS, 5, 2, plain(OK))
        elif way == 'endless':
            self.frame(HEADERS, 0, id, plain(OK))
            while True:
                self.frame(CONTINUATION, 0, id, plain([(b'a', b'b' * 16000)],
                                                      False))
        else:
            self.say(id, b' '.join([ask[b':method'], ask[b':scheme'], path.
                                    encode(), ask[b':authority'], b'%d' % sum(
                                        k in (b'host', b'connection')
                                        for k in ask)]))


# ---- What comes out ----

def tried(way, want, path='/', check=None, wait=1500):
    s, began = Server(way), time.time()
    r = subprocess.run([bryBrowser, '-c', '-w', str(wait), '-t',
                        'https://localhost:%d%s' % (s.port, path)],
                       capture_output=True, timeout=60,
                       env=dict(clean, SSL_CERT_FILE=home + '/trust.pem'))
    got = (r.stdout + r.stderr).decode('utf-8', 'replace')
    ok = re.search(want.replace('PORT', str(s.port)), got) is not None and (
        check is None or check(s))
    count[0] += 1
    if '-v' in sys.argv:
        print(way, '%.1f s' % (time.time() - began))
    if not ok:
        count[1] += 1
        print('bad: %s, %d connections, asked %s\n     %s' % (
            way, s.conns, s.asked[:9], got.strip()[:400]))


broken = 'broke off|without an answer|broken|closed'
tests = [
    ('plain', r'GET https / localhost:PORT 0', '/', lambda s: s.conns == 1),
    ('pieces', 'padded'),
    ('early', 'after all'),
    ('remembers', 'seven text/html'),
    ('many', r'right 60, 200000 25493856', '/page', lambda s: s.conns == 1),
    ('narrow', r'right 60, 200000 25493856', '/page'),
    ('one', r'right 60, 200000 25493856', '/page', lambda s: s.conns == 1),
    ('forgetful', r'right 60, 200000 25493856', '/page'),
    ('refuses', 'GET https / ', '/', lambda s: len(s.asked) == 2),
    ('leaves', 'GET https / ', '/', lambda s: s.conns == 2),
    ('old', 'old way', '/', lambda s: s.old == 1),
    ('ping', 'it did'),
    ('long', broken), ('pushes', broken), ('unpackable', broken),
    ('line', broken), ('headless', broken), ('other', broken),
    ('endless', broken),
]
with concurrent.futures.ThreadPoolExecutor(4) as pool:
    for f in [pool.submit(tried, *t) for t in tests]:
        f.result()
print('HTTP/2: %d tried, %d bad' % tuple(count))
sys.exit(count[1] > 0)
