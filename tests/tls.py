#!/usr/bin/env python3
# SPDX-License-Identifier: 0BSD
# Tries encrypted connections with servers of OpenSSL's, good and bad ones.
# usage: tls.py bryBrowser folder
# The folder gets certificates and logs; it's needed only for this. The openssl
# program is only needed here, too: the browser itself has nothing of it.
import concurrent.futures
import http.server
import os
import re
import shutil
import socket
import ssl
import subprocess
import sys
import threading
import time

bryBrowser = os.path.abspath(sys.argv[1])
home = os.path.abspath(sys.argv[2])
os.makedirs(home, exist_ok=True)
clean = {k: v for k, v in os.environ.items()
         if not k.lower().endswith('_proxy') and not k.startswith('SSL_')}


def at(name):
    return os.path.join(home, name)


def openssl(*args):
    r = subprocess.run(('openssl',) + args, cwd=home, capture_output=True,
                       text=True, env=clean)
    if r.returncode != 0:
        sys.exit('openssl %s: %s' % (' '.join(args), r.stderr))


# ---- Certificates ----

KINDS = {'rsa': ('RSA', 'rsa_keygen_bits:2048'),
         'rsa3': ('RSA', 'rsa_keygen_bits:3072'),
         'small': ('RSA', 'rsa_keygen_bits:1024'),
         'p256': ('EC', 'ec_paramgen_curve:P-256'),
         'p384': ('EC', 'ec_paramgen_curve:P-384')}
CA = ['basicConstraints=critical,CA:TRUE', 'keyUsage=critical,keyCertSign']
SITE = ['basicConstraints=critical,CA:FALSE',
        'keyUsage=critical,digitalSignature', 'extendedKeyUsage=serverAuth',
        'subjectAltName=DNS:localhost']


def key(kind):
    openssl('genpkey', '-algorithm', KINDS[kind][0], '-pkeyopt',
            KINDS[kind][1], '-out', kind + '.key')


def cert(name, kind, by, ext, start='20250101000000Z', stop='20390101000000Z',
         md='sha256', subject=None, more=()):
    """by is (name, kind) of who signs it, or None for itself"""
    os.makedirs(at(name + '.d'), exist_ok=True)
    open(at(name + '.d/index'), 'w').close()
    with open(at(name + '.cnf'), 'w') as f:
        f.write('[ca]\ndefault_ca=c\n[c]\ndatabase=%s.d/index\nnew_certs_dir='
                '%s.d\nrand_serial=yes\npolicy=p\nunique_subject=no\n'
                'copy_extensions=none\n[p]\ncommonName=supplied\n'
                '[req]\ndistinguished_name=n\nprompt=no\n[n]\nCN=%s\n[e]\n%s\n'
                % (name, name, subject or name, '\n'.join(ext)))
    openssl('req', '-new', '-key', kind + '.key', '-config', name + '.cnf',
            '-out', name + '.csr')
    who = ('-selfsign', '-keyfile', kind + '.key') if by is None else \
        ('-cert', by[0] + '.pem', '-keyfile', by[1] + '.key')
    openssl('ca', '-batch', '-notext', '-config', name + '.cnf', '-in',
            name + '.csr', '-out', name + '.pem', '-startdate', start,
            '-enddate', stop, '-md', md, '-extensions', 'e', *who, *more)


def names(text):
    return SITE[:3] + ['subjectAltName=' + text]


def make_certs():
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        list(pool.map(key, KINDS))
    cert('root', 'rsa', None, CA)
    cert('ecroot', 'p384', None, CA, md='sha384')
    cert('stranger', 'rsa3', None, CA)
    root = ('root', 'rsa')
    cert('mid', 'p256', root, CA)
    mid = ('mid', 'p256')
    old, over = '20200101000000Z', '20210101000000Z'
    pss = ('-sigopt', 'rsa_padding_mode:pss', '-sigopt', 'rsa_pss_saltlen:-1')
    todo = [
        ('s-rsa', 'rsa3', root, SITE), ('s-p256', 'p256', root, SITE),
        ('s-p384', 'p384', ('ecroot', 'p384'), SITE),
        ('s-mid', 'rsa3', mid, SITE),
        ('s-old', 'p256', root, SITE, old, over),
        ('s-new', 'p256', root, SITE, '20380101000000Z'),
        ('s-self', 'p256', None, SITE),
        ('s-stranger', 'p256', ('stranger', 'rsa3'), SITE),
        ('s-other', 'p256', root, names('DNS:example.org')),
        ('s-noname', 'p256', root, SITE[:3], None, None, None, 'localhost'),
        ('s-ip', 'p256', root, names('IP:127.0.0.1')),
        ('s-ipname', 'p256', root, names('DNS:127.0.0.1')),
        ('s-star', 'p256', root, names('DNS:*.a.localhost')),
        ('s-startop', 'p256', root, names('DNS:*.localhost')),
        ('s-client', 'p256', root, SITE[:2] + [
            'extendedKeyUsage=clientAuth', SITE[3]]),
        ('s-nosign', 'p256', root, [
            SITE[0], 'keyUsage=critical,keyAgreement'] + SITE[2:]),
        ('s-strange', 'p256', root, SITE + ['1.2.3.4=critical,DER:0500']),
        ('s-curious', 'p256', root, SITE + ['1.2.3.4=DER:0500']),
        ('s-sha1', 'p256', root, SITE, None, None, 'sha1'),
        ('s-small', 'small', root, SITE),
        ('s-pss', 'p256', root, SITE, None, None, 'sha256', None, pss),
        ('m-notca', 'p256', root, SITE),
        ('m-nosign', 'p256', root, [CA[0], 'keyUsage=critical,cRLSign']),
        ('m-old', 'p256', root, CA, old, over, None, 'mid'),
        ('m-short', 'p256', root, [CA[0] + ',pathlen:0', CA[1]]),
        ('m-good', 'p256', root, CA + [
            'nameConstraints=critical,permitted;DNS:localhost,'
            'excluded;DNS:bad.localhost']),
        ('m-limit', 'p256', root, CA + [
            'nameConstraints=critical,permitted;DNS:example.org']),
        ('m-never', 'p256', root, CA + [
            'nameConstraints=critical,excluded;DNS:localhost']),
        ('m-ip', 'p256', root, CA + ['nameConstraints=critical,permitted;'
                                     'IP:10.0.0.0/255.0.0.0']),
    ]

    def one(t):
        t = list(t) + [None] * (9 - len(t))
        cert(t[0], t[1], t[2], t[3], t[4] or '20250101000000Z',
             t[5] or '20390101000000Z', t[6] or 'sha256', t[7], t[8] or ())
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        list(pool.map(one, todo))
        list(pool.map(one, [
            ('m-below', 'p384', ('m-short', 'p256'), CA),
            ('s-notca', 'rsa3', ('m-notca', 'p256'), SITE),
            ('s-mnosign', 'rsa3', ('m-nosign', 'p256'), SITE),
            ('s-short', 'rsa3', ('m-short', 'p256'), SITE),
            ('s-good', 'rsa3', ('m-good', 'p256'), SITE),
            ('s-good2', 'rsa3', ('m-good', 'p256'),
             names('DNS:localhost,DNS:x.bad.localhost')),
            ('s-limit', 'rsa3', ('m-limit', 'p256'), SITE),
            ('s-never', 'rsa3', ('m-never', 'p256'), SITE),
            ('s-mip', 'rsa3', ('m-ip', 'p256'), names('IP:127.0.0.1'))]))
        list(pool.map(one, [('s-below', 'rsa3', ('m-below', 'p384'), SITE)]))
    # One bit of a signature is changed.
    text = ssl.PEM_cert_to_DER_cert(open(at('s-p256.pem')).read())
    with open(at('s-forged.pem'), 'w') as f:
        f.write(ssl.DER_cert_to_PEM_cert(text[:-9] + bytes([text[-9] ^ 1]) +
                                         text[-8:]))
    with open(at('trust.pem'), 'w') as f:
        for n in 'root', 'ecroot':
            f.write(open(at(n + '.pem')).read())


# ---- Servers ----

lock = threading.Lock()
count = [0, 0]
last_port = [20000 + os.getpid() % 20000]


def port():
    while True:
        with lock:
            last_port[0] += 1
            p = last_port[0]
        with socket.socket() as s:
            try:
                s.bind(('127.0.0.1', p))
                return p
            except OSError:
                pass


def result(ok, what, got=''):
    with lock:
        count[0] += 1
        if not ok:
            count[1] += 1
            print('bad: %s\n     %s' % (what, got.strip()[:300]))


def ask(url, proxy=None):
    env = dict(clean, SSL_CERT_FILE=at('trust.pem'))
    if proxy:
        env['https_proxy'] = 'http://127.0.0.1:%d' % proxy
    r = subprocess.run([bryBrowser, '-t', url], capture_output=True, timeout=60,
                       env=env)
    return (r.stdout + r.stderr).decode('utf-8', 'replace')


def s_server(cert_name, chain, options, say=None):
    p = port()
    kinds = {'s-rsa': 'rsa3', 's-p384': 'p384', 's-small': 'small'}
    args = ['openssl', 's_server', '-accept', '127.0.0.1:%d' % p, '-cert',
            cert_name + '.pem', '-key', '%s.key' % kinds.get(
                cert_name, 'rsa3' if chain else 'p256')]
    if chain:
        with open(at('%d.chain' % p), 'w') as f:
            for c in chain:
                f.write(open(at(c + '.pem')).read())
        args += ['-cert_chain', '%d.chain' % p]
    if say is None:
        args.append('-www')
    s = subprocess.Popen(args + options, cwd=home, env=clean,
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT)
    first = b''
    while b'ACCEPT' not in first:
        line = s.stdout.readline()
        if not line:
            sys.exit('s_server %s: %s' % (options, first.decode()))
        first += line
    return s, p


def tried(what, cert_name, chain, options, want, host='localhost'):
    s, p = s_server(cert_name, chain, options)
    try:
        # Names that nobody can look up go through a proxy, which can.
        got = ask('https://%s:%d/' % (host, p), proxy() if
                  host.endswith('.localhost') else None)
    finally:
        s.kill()
        s.wait()
    result(re.search(want, got, re.S) is not None, what, got)


def proxy():
    """For one connection, to this computer wherever it should go"""
    a = socket.create_server(('127.0.0.1', 0))

    def copy(x, y):
        try:
            while d := x.recv(65536):
                y.sendall(d)
            y.shutdown(socket.SHUT_WR)
        except OSError:
            pass

    def run():
        c, _ = a.accept()
        head = b''
        while b'\r\n\r\n' not in head:
            head += c.recv(1000)
        s = socket.create_connection(('127.0.0.1', int(re.match(
            rb'CONNECT [^:]*:(\d+) ', head)[1])))
        c.sendall(b'HTTP/1.1 200 Go on\r\n\r\n')
        threading.Thread(target=copy, args=(c, s), daemon=True).start()
        copy(s, c)
    threading.Thread(target=run, daemon=True).start()
    return a.getsockname()[1]


class Site(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    big = b''.join(b'%07d ' % i for i in range(700000))

    def log_message(self, *a):
        pass

    def do_GET(self):
        body = self.big if self.path == '/big' else b'<p>small page'
        self.send_response(200)
        self.send_header('Content-Type', 'text/plain' if self.path == '/big'
                         else 'text/html')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def big(version, options=0):
    c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    c.load_cert_chain(at('s-p256.pem'), at('p256.key'))
    c.options |= options
    c.minimum_version = c.maximum_version = version
    h = http.server.ThreadingHTTPServer(('127.0.0.1', port()), Site)
    h.socket = c.wrap_socket(h.socket, server_side=True)
    threading.Thread(target=h.serve_forever, daemon=True).start()
    got = ask('https://localhost:%d/big' % h.server_address[1])
    result(got.split() == Site.big.decode().split(), '5 MB with %s %d' % (
        version.name, options), '%d bytes' % len(got))
    h.shutdown()


def between(server_port, change):
    """Passes on what's said, but lets change() see each of the server's
    records first."""
    a = socket.create_server(('127.0.0.1', 0))

    def whole(s, n):
        d = b''
        while len(d) < n:
            k = s.recv(n - len(d))
            if not k:
                raise EOFError
            d += k
        return d

    def up(c, s):
        try:
            while d := c.recv(65536):
                s.sendall(d)
        except OSError:
            pass

    def run():
        c, _ = a.accept()
        s = socket.create_connection(('127.0.0.1', server_port))
        threading.Thread(target=up, args=(c, s), daemon=True).start()
        i = 0
        try:
            while True:
                head = whole(s, 5)
                rec = head + whole(s, head[3] << 8 | head[4])
                rec = change(i, rec)
                i += 1
                if rec is None:
                    break
                c.sendall(rec)
        except (EOFError, OSError):
            pass
        c.close()
        s.close()
        a.close()
    threading.Thread(target=run, daemon=True).start()
    return a.getsockname()[1]


def changed(what, options, change, good=False):
    s, p = s_server('s-p256', [], options)
    try:
        got = ask('https://localhost:%d/' % between(p, change))
    finally:
        s.kill()
        s.wait()
    result(('Ciphers supported' in got) == good, what, got)


def updates():
    """New keys in the middle, and then another request with them"""
    s, p = s_server('s-p256', [], ['-tls1_3', '-ign_eof'], say=True)
    out = []

    def talk():
        asked = 0
        while line := s.stdout.readline():
            out.append(line)
            if line.startswith(b'GET /'):
                asked += 1
            elif line.strip() == b'' and asked == 1:
                asked = 2
                s.stdin.write(b'K\n')
                s.stdin.flush()
                time.sleep(0.3)
                s.stdin.write(b'HTTP/1.1 302 Found\r\nLocation: /two\r\n'
                              b'Content-Length: 0\r\n\r\n')
                s.stdin.flush()
            elif line.strip() == b'' and asked == 3:
                asked = 4
                s.stdin.write(b'k\n')
                s.stdin.flush()
                time.sleep(0.3)
                s.stdin.write(b'HTTP/1.1 200 OK\r\nContent-Type: text/plain'
                              b'\r\nContent-Length: 9\r\n\r\nnew keys\n')
                s.stdin.flush()
    threading.Thread(target=talk, daemon=True).start()
    got = ask('https://localhost:%d/one' % p)
    s.kill()
    s.wait()
    result('new keys' in got and any(b'GET /two' in x for x in out),
           'new keys in the middle', got + b''.join(out[-12:]).decode())


def flip(record, place):
    def change(i, rec):
        if i != record:
            return rec
        k = 5 + int((len(rec) - 6) * place)
        return rec[:k] + bytes([rec[k] ^ 1]) + rec[k + 1:]
    return change


def main():
    make_certs()
    todo = []

    def add(f, *a, **k):
        todo.append((f, a, k))
    fine = 'Ciphers supported'
    for c in 'AES_128_GCM_SHA256', 'AES_256_GCM_SHA384', \
            'CHACHA20_POLY1305_SHA256':
        for n in 's-rsa', 's-p256', 's-p384':
            add(tried, '1.3 %s %s' % (c, n), n, [], [
                '-tls1_3', '-ciphersuites', 'TLS_' + c], fine + '.*TLSv1.3')
    for g in 'P-256', 'P-384', 'X25519':
        for v in '-tls1_3', '-tls1_2':
            add(tried, g + v, 's-rsa', [], [v, '-curves', g], fine)
    for a, n in (('ECDSA', 's-p256'), ('ECDSA', 's-p384'), ('RSA', 's-rsa')):
        for c in 'AES128-GCM-SHA256', 'AES256-GCM-SHA384', \
                'CHACHA20-POLY1305':
            add(tried, '1.2 %s %s' % (c, n), n, [], [
                '-tls1_2', '-cipher', 'ECDHE-%s-%s' % (a, c)],
                fine + '.*TLSv1.2')
    for v in '-tls1_3', '-tls1_2':
        add(tried, 'asks for a certificate ' + v, 's-rsa', [],
            [v, '-verify', '2'], fine)
        add(tried, 'insists on one ' + v, 's-rsa', [], [v, '-Verify', '2'],
            "can't be shown")
        for g in 'RSA-PSS+SHA256', 'RSA-PSS+SHA384', 'RSA-PSS+SHA512':
            add(tried, g + v, 's-rsa', [], [v, '-sigalgs', g], fine)
        add(tried, 'small records ' + v, 's-rsa', [],
            [v, '-split_send_frag', '512', '-max_send_frag', '512'], fine)
    add(tried, 'RSA+SHA256 1.2', 's-rsa', [],
        ['-tls1_2', '-sigalgs', 'RSA+SHA256'], fine)
    add(tried, 'a cookie first', 's-rsa', [], ['-tls1_3', '-stateless'], fine)
    add(tried, 'padding', 's-rsa', [], ['-tls1_3', '-record_padding', '700'],
        fine)
    add(tried, 'only 1.1', 's-rsa', [],
        ['-tls1_1', '-cipher', 'ALL:@SECLEVEL=0'], 'No encrypted connection')
    add(tried, 'only old ciphers', 's-rsa', [],
        ['-tls1_2', '-cipher', 'AES128-SHA:AES128-GCM-SHA256'],
        'No encrypted connection')
    add(big, ssl.TLSVersion.TLSv1_3)
    add(big, ssl.TLSVersion.TLSv1_2)
    add(big, ssl.TLSVersion.TLSv1_2, 1)     # without the extended secret
    add(updates)

    unsafe = "isn't safe.*"
    who, name = unsafe + "doesn't trust", unsafe + 'another name'
    web = unsafe + "isn't for web pages"
    for n, chain, want, host in (
            ('s-mid', ['mid'], fine, 0),
            ('s-mid', ['stranger', 'mid', 's-p256'], fine, 0),
            ('s-mid', ['m-old', 'mid'], fine, 0),
            ('s-mid', ['m-old'], unsafe + "isn't valid at this time", 0),
            ('s-mid', ['s-p256'], who, 0),
            ('s-old', [], unsafe + 'expired', 0),
            ('s-new', [], unsafe + "isn't valid yet", 0),
            ('s-self', [], unsafe + 'made its certificate itself', 0),
            ('s-stranger', [], who, 0), ('s-forged', [], who, 0),
            ('s-other', [], name, 0), ('s-noname', [], name, 0),
            ('s-p256', [], name, '127.0.0.1'),
            ('s-ip', [], fine, '127.0.0.1'), ('s-ip', [], name, 0),
            ('s-ipname', [], name, '127.0.0.1'),
            ('s-star', [], fine, 'b.a.localhost'),
            ('s-star', [], name, 'a.localhost'),
            ('s-star', [], name, 'c.b.a.localhost'),
            ('s-startop', [], name, 'a.localhost'),
            ('s-client', [], web, 0), ('s-nosign', [], web, 0),
            ('s-strange', [], web, 0), ('s-curious', [], fine, 0),
            ('s-sha1', [], who, 0), ('s-pss', [], fine, 0),
            ('s-notca', ['m-notca'], who, 0),
            ('s-mnosign', ['m-nosign'], who, 0),
            ('s-short', ['m-short'], fine, 0),
            ('s-below', ['m-below', 'm-short'], who, 0),
            ('s-good', ['m-good'], fine, 0),
            ('s-good2', ['m-good'], unsafe + 'may not give', 0),
            ('s-limit', ['m-limit'], unsafe + 'may not give', 0),
            ('s-never', ['m-never'], unsafe + 'may not give', 0),
            ('s-mip', ['m-ip'], unsafe + 'may not give', '127.0.0.1')):
        add(tried, '%s %s %s' % (n, '+'.join(chain), host or ''), n, chain,
            ['-cipher', 'ALL:@SECLEVEL=0'], want, host or 'localhost')
    add(tried, 's-small', 's-small', [], [
        '-cipher', 'ALL:@SECLEVEL=0', '-sigalgs', 'RSA+SHA256:RSA-PSS+SHA256',
        '-tls1_2'], unsafe + "can't prove")

    for v, n in ('-tls1_3', 7), ('-tls1_2', 7):
        add(changed, 'nothing changed ' + v, [v], lambda i, r: r, good=True)
        for i in range(n):
            if v == '-tls1_3' and i == 1:
                continue        # only there for show
            for place in 0, 0.5, 1:
                if v == '-tls1_2' and (i, place) == (4, 0.5):
                    continue    # how long a ticket is good, looked at below
                add(changed, 'bit in %d at %s %s' % (i, place, v), [v],
                    flip(i, place))
        add(changed, 'cut off ' + v, [v], lambda i, r: None if i == 5 else r)
        add(changed, 'one twice ' + v, [v],
            lambda i, r: r + r if i == 6 else r)
    with concurrent.futures.ThreadPoolExecutor(6) as pool:
        for f in [pool.submit(f, *a, **k) for f, a, k in todo]:
            f.result()
    print('%d tried, %d bad' % tuple(count))
    sys.exit(count[1] > 0)


if shutil.which('openssl') is None:
    sys.exit('This needs the openssl program.')
main()
