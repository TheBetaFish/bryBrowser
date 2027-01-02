#!/usr/bin/env python3
# SPDX-License-Identifier: 0BSD
# A small web server for the tests, with the odd things that real ones do.
# usage: server.py PORT [log]
import base64
import gzip
import hashlib
import http.server
import os
import re
import struct
import subprocess
import sys
import time
import urllib.parse
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
EARLY = []     # what was asked for while /early was on its way
LOG = open(sys.argv[2], 'w') if len(sys.argv) > 2 else None
HOME = '''<!DOCTYPE html><title>Test home</title>
<style>body{font:16px sans-serif;margin:20px}.box{border:1px solid #99a;
padding:12px;margin:12px 0;border-radius:8px}</style>
<h1>Test home</h1>
<p><a href="/two">Page two</a> <a href="/redirect">Redirect</a>
<a href="/file.bin">Download</a> <a href="/cookie">Cookie</a>
<a href="/long#end">The end of a long page</a>
<a href="/two" target="_blank">New tab</a></p>
<form class=box action="/form"><p><label>Name <input name=name value=""></label>
<label><input type=checkbox name=ok value=yes> OK</label>
<label><input type=radio name=size value=s checked> small</label>
<label><input type=radio name=size value=l> large</label></p>
<p><select name=color><option>red<option value=g>green<option>blue</select>
<textarea name=text rows=3 cols=30>two
lines</textarea></p>
<p><button name=do value=get>Send</button>
<button formmethod=post name=do value=post>Post</button></p></form>
<form class=box method=post enctype="multipart/form-data" action="/form">
<input name=a value="x&amp;y"><input type=password name=secret value=pw>
<input type=hidden name=h value=1><input type=submit value=Upload></form>
<details class=box><summary>More</summary>It was hidden.</details>
<p>Words to look for: needle, and another needle.'''


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, *args):
        pass

    def answer(self, body, kind='text/html; charset=utf-8', code=200, **more):
        if isinstance(body, str):
            body = body.encode()
        self.send_response(code)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        for k, v in more.items():
            self.send_header(k.replace('_', '-'), v)
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        self.do_GET()

    def do_GET(self):
        n = int(self.headers.get('Content-Length') or 0)
        body = self.rfile.read(n).decode('latin-1') if n else ''
        at = urllib.parse.urlsplit(self.path)
        if LOG:
            print(self.command, self.path, repr(self.headers.get('Cookie')),
                  repr(self.headers.get('Referer')), repr(body),
                  file=LOG, flush=True)
        p = at.path
        if p == '/':
            self.answer(HOME)
        elif p == '/two':
            self.answer('<title>Two</title><p>Second page. <a href="/">Home</a>')
        elif p == '/redirect':
            self.answer('', code=302, Location='/three')
        elif p == '/three':
            self.answer('<title>Three</title><p>After a redirect.')
        elif p == '/loop':
            self.answer('', code=302, Location='/loop')
        elif p == '/cookie':
            self.answer('<title>Cookie</title><p>Sent: ' +
                        (self.headers.get('Cookie') or 'none') +
                        '<p><a href="/cookie">Again</a>',
                        Set_Cookie='taste=sweet; Path=/; HttpOnly')
        elif p == '/hour.wav':
            # An hour of silence: 28 MB that nobody should have to load
            most = 3600 * 8000
            head = (b'RIFF' + struct.pack('<I', most + 36) + b'WAVEfmt ' +
                    struct.pack('<IHHIIHH', 16, 1, 1, 8000, 8000, 1, 8) +
                    b'data' + struct.pack('<I', most))
            size = most + len(head)
            how = re.fullmatch(r'bytes=(\d+)-(\d*)',
                               self.headers.get('Range') or '')
            a = int(how[1]) if how else 0
            b = min(int(how[2]) if how and how[2] else size, size - 1)
            self.send_response(206 if how else 200)
            self.send_header('Content-Type', 'audio/wav')
            self.send_header('Content-Length', str(b + 1 - a))
            if how:
                self.send_header('Content-Range', f'bytes {a}-{b}/{size}')
            self.end_headers()
            Handler.sent = getattr(Handler, 'sent', 0)
            while a <= b:
                part = (head[a:] if a < len(head) else
                        bytes([128]) * 65536)[:b + 1 - a]
                try:
                    self.wfile.write(part)
                except ConnectionError:      # it has enough
                    return
                a += len(part)
                Handler.sent += len(part)
        elif p == '/plays':
            # Without a script
            self.answer('<p>Listen<audio src=/plays.wav></audio>')
        elif p == '/plays.wav':
            Handler.heard = True
            self.answer('', code=404)
        elif p == '/plays/asked':
            self.answer(str(getattr(Handler, 'heard', False)), 'text/plain')
        elif p == '/hour':
            self.answer('''<p id=o>Waiting<script>
const a = new Audio('/hour.wav');
a.onloadedmetadata = () => { a.currentTime = 3000; };
a.onseeked = async () => {
    const n = await (await fetch('/hour/sent')).text();
    o.textContent = `${a.duration} s, at ${a.currentTime}, ` + (n < 2e7 ?
        'a part' : 'all') + ' of it loaded';
};
</script>''')
        elif p == '/hour/sent':
            self.answer(str(Handler.sent), 'text/plain')
        elif p == '/file.bin':
            self.answer(bytes(range(256)) * 300, 'application/octet-stream',
                        Content_Disposition='attachment; filename="../a b.bin"')
        elif p == '/form':
            q = body if self.command == 'POST' else at.query
            q = q.replace('&', '&amp;').replace('<', '&lt;')
            self.answer('<title>Form</title><h1>%s</h1><pre>%s</pre>' %
                        (self.command, q))
        elif p == '/long':
            self.answer('<title>Long</title>' + '<p>A line' * 300 +
                        '<p id=end>The very end')
        elif p == '/gzip':
            self.answer(gzip.compress(b'<title>G</title>gzip works'),
                        Content_Encoding='gzip')
        elif p == '/deflate':
            self.answer(zlib.compress(b'<title>D</title>deflate works'),
                        Content_Encoding='deflate')
        elif p == '/chunked':
            self.send_response(200)
            self.send_header('Content-Type', 'text/html')
            self.send_header('Transfer-Encoding', 'chunked')
            self.end_headers()
            for part in (b'<title>C</title>', b'chunks ', b'work'):
                self.wfile.write(b'%x;x=y\r\n%s\r\n' % (len(part), part))
            self.wfile.write(b'0\r\nTrailer: yes\r\n\r\n')
        elif p == '/latin':
            self.answer('caf\xe9 works'.encode('latin-1'),
                        'text/html; charset=iso-8859-1')
        elif p == '/plain':
            self.answer('<b>plain</b> text', 'text/plain')
        elif p == '/refresh':
            self.answer('<meta http-equiv=refresh content="0; url=/three">')
        elif p == '/until-close':
            self.wfile.write(b'HTTP/1.0 200 OK\r\nContent-Type: text/html\r\n'
                             b'\r\nended by closing')
            self.close_connection = True
        elif p == '/cut':
            self.wfile.write(b'HTTP/1.1 200 OK\r\nContent-Length: 9999\r\n'
                             b'Content-Type: text/html\r\n\r\nonly a part')
            self.close_connection = True
        elif p == '/slow':
            time.sleep(1)
            self.answer('slow works')
        elif p in ('/early', '/early-zip'):
            # The rest comes only once its scripts have been asked for: '&'
            # and another one in a comment aren't to be mixed up.
            EARLY.clear()
            head = (b'<title>Early</title><!-- <script src="/early.js?no">'
                    b'</script> --><base href="/early-base/"><script src='
                    b'"early.js?a=1&amp;b=2"></script><script src=early.js?c '
                    b'nomodule></script>' + b'<p>' * 40 + b'<link rel='
                    b'stylesheet href="early.css">' + b' ' * 20)
            zipped = zlib.compressobj(wbits=31) if p[-1] == 'p' else None
            self.send_response(200)
            self.send_header('Content-Type', 'text/html')
            if zipped:
                self.send_header('Content-Encoding', 'gzip')
            self.end_headers()
            self.close_connection = True

            def more(text, last):
                if zipped:
                    text = zipped.compress(text) + zipped.flush(
                        zlib.Z_FINISH if last else zlib.Z_SYNC_FLUSH)
                self.wfile.write(text)
                self.wfile.flush()
            more(head, False)
            until = time.time() + 3
            while len(EARLY) < 2 and time.time() < until:
                time.sleep(0.01)
            more(b'<p>early: %s<script>document.write(" ran " + ran)'
                 b'</script>' % ' '.join(sorted(EARLY)).encode(), True)
        elif p.startswith('/early-base/'):
            EARLY.append(self.path[12:])
            if p.endswith('.js'):
                time.sleep(0.3)
                self.answer('var ran = (window.ran || 0) + 1 + "/%d"' %
                            len(EARLY), 'text/javascript',
                            Cache_Control='no-store')
            else:
                self.answer('p{color:red}', 'text/css')
        elif p == '/late':
            self.answer('<title>Late</title><style>body{margin:0}img{display:'
                        'block;width:100px;height:auto}</style>'
                        '<img src="/late.svg" width=200 height=100 alt="Not '
                        'here yet">')
        elif p == '/late.svg':
            time.sleep(1)
            self.answer('<svg xmlns="http://www.w3.org/2000/svg" width="200" '
                        'height="100"><rect width="200" height="100"/></svg>',
                        'image/svg+xml')
        elif p == '/ads':       # the server is a proxy for these hosts, too
            self.answer('''<title>Ads</title><p id=a>own </p><ins
class=adsbygoogle>an ad</ins><script>said = () =>
a.textContent += 'loaded:' + f.offsetWidth + ',' + (g.offsetWidth > 0) + ' '
</script><iframe id=f onload="setTimeout(said, 300)" src="http://x.doubleclick.net/f"
></iframe><iframe id=g src="/two"></iframe><script
src="http://x.doubleclick.net/ad.js" onerror="a.textContent+='refused '"
></script><script src="http://cdn.test/ad.js"></script><script>
fetch('http://www.google-analytics.com/collect').catch(e =>
a.textContent += 'no-fetch ')</script>''')
        elif p == '/ad.js':
            self.answer('a.textContent += location.host + "<" + '
                        '"%s" + " "' % self.headers.get('Host'),
                        'text/javascript')
        elif p == '/fonts':     # one from here, and three from another site
            far = 'http://localhost:%d/font' % self.server.server_port
            self.answer('<title>F</title><style>' + ''.join(
                '@font-face{font-family:f%d;src:url(%s)}' % (i, u) for i, u in
                enumerate(('/font', far, far + '?allow', far + '?allow&page'))
                ) + '</style>' +
                ''.join('<span style="font:20px f%d">AB</span><br>' % i
                        for i in range(4)) + '<p id=o></p><script>'
                'document.fonts.ready.then(()=>o.textContent="wide: "+[...'
                'document.querySelectorAll("span")].map(e=>e.offsetWidth==60))'
                '</script>')
        elif p == '/font':
            make = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                'letters.py')
            font = subprocess.run([sys.executable, make, '/dev/stdout'],
                                  stdout=subprocess.PIPE, check=True).stdout
            more = {'Access_Control_Allow_Origin': '*'} if at.query else {}
            self.answer(font, 'text/html' if 'page' in at.query else
                        'font/ttf', **more)
        elif p == '/sneaky':
            self.answer('<title>S</title><img src="file:///etc/passwd">'
                        '<link rel=stylesheet href="file:///etc/passwd">'
                        '<a href="file:///etc/passwd">read</a> sneaky')
        elif p == '/flow/say':
            self.flow(at.query)
        elif p == '/kin/live':
            self.live()
        elif p == '/kin/not':   # not for just any page
            self.answer('<title>N</title><script src="child.js"></script>',
                        **{'deny': {'X_Frame_Options': 'DENY'},
                           'same': {'X_Frame_Options': 'SAMEORIGIN'},
                           'csp': {'Content_Security_Policy':
                                   "img-src *; frame-ancestors 'self'"}
                           }[at.query])
        elif p[:5] in ('/kin/', '/flow') and '..' not in p and os.path.exists(
                os.path.join(HERE, p[1:])):
            with open(os.path.join(HERE, p[1:]), 'rb') as f:
                self.answer(f.read(), 'text/javascript' if p.endswith('.js')
                            else 'text/html; charset=utf-8')
        else:
            self.answer('<title>404</title><p>Nothing here', code=404)

    # An answer that comes bit by bit. What's asked for: what kind it is, and
    # how it ends
    def flow(self, how):
        self.send_response(200)
        self.send_header('Content-Type', 'text/event-stream' if 'events' in how
                         else 'text/plain; charset=utf-8')
        self.send_header('Access-Control-Allow-Origin',
                         '*' if 'far' in how else 'http://nobody.test')
        zipped = zlib.compressobj(6, 8, 31) if 'gzip' in how else None
        if zipped:
            self.send_header('Content-Encoding', 'gzip')
        self.send_header('Transfer-Encoding', 'chunked')
        self.end_headers()

        def say(part):
            if zipped:
                part = zipped.compress(part) + zipped.flush(zlib.Z_SYNC_FLUSH)
            self.wfile.write(b'%x\r\n%s\r\n' % (len(part), part))

        try:
            if 'much' in how:
                for i in range(300):
                    say(b'%07d ' % i * 8192)
            elif 'events' in how:
                last = self.headers.get('Last-Event-ID') or 'none'
                for part in ('retry: 50\n: a remark\ndata: last ' + last,
                             '\n\nid: 7\r', '\nevent: other\r\ndata:a\r\n',
                             'data: b\r\n\r\nid: 8\ndata: \u20ac\n\ndata: cut'):
                    say(part.encode())
                    time.sleep(.05)
            else:
                for part in (b'one ', b'\xe2\x82', b'\xac two ', b'three'):
                    say(part)
                    time.sleep(3 if 'long' in how else .15)
            if 'broken' in how:
                self.close_connection = True
                return
            if zipped:
                part = zipped.flush()
                self.wfile.write(b'%x\r\n%s\r\n' % (len(part), part))
            self.wfile.write(b'0\r\n\r\n')
        except OSError:         # It was enough.
            self.close_connection = True

    # A WebSocket that says what it hears, and some odd things
    def live(self):
        key = self.headers.get('Sec-WebSocket-Key')
        if not key:
            self.answer('Only for WebSocket', code=400)
            return
        self.close_connection = True
        self.send_response(101)
        self.send_header('Upgrade', 'websocket')
        self.send_header('Connection', 'keep-alive, Upgrade')
        self.send_header('Sec-WebSocket-Accept', base64.b64encode(
            hashlib.sha1(key.encode() + b'258EAFA5-E914-47DA-95CA-C5AB0DC85B11'
                         ).digest()).decode())
        if 'echo' in (self.headers.get('Sec-WebSocket-Protocol') or ''):
            self.send_header('Sec-WebSocket-Protocol', 'echo')
        self.end_headers()

        def say(kind, data, last=True):
            n = len(data)
            self.wfile.write(bytes([kind | (128 if last else 0)]) + (
                bytes([n]) if n < 126 else b'\x7e' + n.to_bytes(2, 'big')
                if n < 65536 else b'\x7f' + n.to_bytes(8, 'big')) + data)

        whole = b''
        what = 0
        while True:
            head = self.rfile.read(2)
            if len(head) < 2:
                return
            a, b = head
            n = b & 127
            if n > 125:
                n = int.from_bytes(self.rfile.read(2 if n == 126 else 8),
                                   'big')
            if not b & 128:
                return          # it has to be masked
            mask = self.rfile.read(4)
            data = bytes(c ^ mask[i % 4] for i, c in enumerate(
                self.rfile.read(n)))
            kind = a & 15
            if kind == 8:
                say(8, data)
                return
            if kind == 10:
                if data:
                    say(1, b'pong: ' + data)
                continue
            what = kind or what
            whole = whole + data if kind == 0 else data
            if not a & 128:
                continue
            if whole == b'parts':
                say(1, b'in ', False)
                say(9, b'')
                say(0, b'three', False)
                say(0, b' parts')
            elif whole == b'ping':
                say(9, b'hey')
            elif whole in (b'origin', b'cookie'):
                say(1, (self.headers.get(whole.decode()) or 'none').encode())
            elif whole == b'end':
                say(8, (4000).to_bytes(2, 'big') + b'bye')
                self.rfile.read(1)
                return
            else:
                say(what, whole)


http.server.ThreadingHTTPServer(('127.0.0.1', int(sys.argv[1])),
                                Handler).serve_forever()
