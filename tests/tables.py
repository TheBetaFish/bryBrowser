#!/usr/bin/env python3
# SPDX-License-Identifier: 0BSD
# Calculates src/roots.h and src/curves.h from what the standards say the numbers
# are. usage: tables.py roots > src/roots.h; tables.py curves > src/curves.h
import sys


def root(v, k):
    """The whole part of the k-th root of v"""
    lo, hi = 0, 1 << (v.bit_length() // k + 1)
    while lo < hi:
        mid = (lo + hi + 1) // 2
        lo, hi = (mid, hi) if mid ** k <= v else (lo, mid - 1)
    return lo


def fraction(p, k):
    """The first 64 bits after the point of the k-th root of p"""
    return root(p << (64 * k), k) & ((1 << 64) - 1)


def out(name, v):
    print('static const uint64_t %s[%d] = {' % (name, len(v)))
    for i in range(0, len(v), 3):
        print('\t' + ' '.join('0x%016x,' % x for x in v[i:i + 3]))
    print('};')


primes = [p for p in range(2, 500) if all(p % d for d in range(2, p))]
print('/* SPDX-License-Identifier: 0BSD */')
print('/* Made by tests/tables.py */')
if sys.argv[1] == 'roots':
    print('/* Cube roots of the first primes (FIPS 180-4). SHA-256 has the upper '
          'halves. */')
    out('cube_roots', [fraction(p, 3) for p in primes[:80]])
    print('/* Square roots: the first 8 for SHA-256 and SHA-512, then SHA-384 '
          '*/')
    out('square_roots', [fraction(p, 2) for p in primes[:16]])
    sys.exit()

# The curves of FIPS 186 and SEC 2: y^2 = x^3 - 3x + b
CURVES = [
    ('p256', 4, 2**256 - 2**224 + 2**192 + 2**96 - 1,
     0xffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551,
     0x5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b,
     0x6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296,
     0x4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5),
    ('p384', 6, 2**384 - 2**128 - 2**96 + 2**32 - 1,
     0xffffffffffffffffffffffffffffffffffffffffffffffffc7634d81f4372ddf
     << 128 | 0x581a0db248b0a77aecec196accc52973,
     0xb3312fa7e23ee7e4988e056be3f82d19181d9c6efe8141120314088f5013875a
     << 128 | 0xc656398d8a2ed19d2a85c8edd3ec2aef,
     0xaa87ca22be8b05378eb1c71ef320ad746e1d3b628ba79b9859f741e082542a38
     << 128 | 0x5502f25dbf55296c3a545e3872760ab7,
     0x3617de4a96262c6f5d9e98bf9292dc29f8f41dbd289a147ce9da3113b5f0b8c0
     << 128 | 0x0a60b1ce1d7e819d7a431d7c90ea0e5f),
]


def limbs(v):
    return '{ ' + ', '.join('0x%x' % (v >> 64 * i & (1 << 64) - 1)
                            for i in range(6)) + ' }'


for name, n, p, q, b, x, y in CURVES:
    assert (y * y - x * x * x + 3 * x - b) % p == 0
    assert pow(2, p - 1, p) == 1 and pow(2, q - 1, q) == 1
    r = 1 << 64 * n
    print('/* All but p and q are times 2^%d, as mont_mul() wants it. */'
          % (64 * n))
    print('static const struct curve %s = { .n = %d,' % (name, n))
    for key, v in (('p.m', p), ('p.rr', r * r % p), ('p.one', r % p),
                   ('q.m', q), ('q.rr', r * r % q), ('q.one', r % q),
                   ('b', b * r % p), ('x', x * r % p), ('y', y * r % p)):
        print('\t.%s = %s,' % (key, limbs(v)))
    print('\t.p.k = 0x%x, .q.k = 0x%x };' % (-pow(p, -1, 1 << 64) % (1 << 64),
                                             -pow(q, -1, 1 << 64) % (1 << 64)))
