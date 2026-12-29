#!/usr/bin/env python3
# SPDX-License-Identifier: 0BSD
# Makes lines for tests/crypto.c out of the test vectors of the Wycheproof project
# (github.com/C2SP/wycheproof), which has to be there already.
# usage: wycheproof.py wycheproof/testvectors_v1 > lines
import json,sys,os
d=sys.argv[1]
def g(n): return json.load(open(d+'/'+n+'.json'))
def h(x): return x if x else '-'
def out(*a): print(*a)
for t in g('x25519_test')['testGroups']:
    for c in t['tests']: out('X', c['result'][0], c['tcId'], h(c['private']), h(c['public']), h(c['shared']))
for n in ('secp256r1','secp384r1'):
    for t in g('ecdh_%s_ecpoint_test'%n)['testGroups']:
        for c in t['tests']: out('D'+n[4], c['result'][0], c['tcId'], h(c['private']), h(c['public']), h(c['shared']))
for n in ('aes_gcm','chacha20_poly1305'):
    for t in g(n+'_test')['testGroups']:
        if t['ivSize']!=96 or t['tagSize']!=128 or t['keySize']==192: continue
        for c in t['tests']: out('A%d'%(2 if n[0]=='c' else t['keySize']//256), c['result'][0], c['tcId'], h(c['key']), h(c['iv']), h(c['aad']), h(c['msg']), h(c['ct']), h(c['tag']))
for n,k in (('ecdsa_secp256r1_sha256','E2 32'),('ecdsa_secp384r1_sha384','E3 48')):
    for t in g(n+'_test')['testGroups']:
        for c in t['tests']: out(k.split()[0], c['result'][0], c['tcId'], k.split()[1], h(t['publicKey']['uncompressed']), '-', h(c['msg']), h(c['sig']))
for n,k,hs in (('rsa_signature_2048_sha256','R0',32),('rsa_signature_4096_sha512','R0',64),('rsa_pss_2048_sha256_mgf1_32','R1',32),('rsa_pss_4096_sha512_mgf1_64','R1',64)):
    for t in g(n+'_test')['testGroups']:
        for c in t['tests']: out(k, c['result'][0], c['tcId'], hs, h(t['publicKey']['modulus']), h(t['publicKey']['publicExponent']), h(c['msg']), h(c['sig']))
for t in g('hkdf_sha256_test')['testGroups']:
    for c in t['tests']:
        if c['size']<=255*32: out('K', c['result'][0], c['tcId'], h(c['ikm']), h(c['salt']), h(c['info']), h(c['okm']))
for t in g('hmac_sha384_test')['testGroups']:
    if t['tagSize']==384:
        for c in t['tests']: out('H', c['result'][0], c['tcId'], h(c['key']), h(c['msg']), h(c['tag']))
