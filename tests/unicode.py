#!/usr/bin/env python3
# SPDX-License-Identifier: 0BSD
"""Makes src/unicode.h: what kind of character each one is, which one is its
capital, and what those with accents are made of."""
import sys
import unicodedata as u

out = ['/* SPDX-License-Identifier: 0BSD */',
       '/* Made by tests/unicode.py: about the characters of Unicode ' +
       u.unidata_version + ' */', '']


def table(name, kind, items):
    out.append('static const %s %s[] = {' % (kind, name))
    line = '\t'
    for i in items:
        if len(line) + len(i) + 2 > 74:
            out.append(line.rstrip())
            line = '\t'
        line += i + ','
    out.append(line.rstrip())
    out.append('};')
    out.append('')


cats = sorted({u.category(chr(c)) for c in range(0x110000)})
out.append('static const char category_names[][3] = { %s };' %
           ', '.join('"%s"' % c for c in cats))
out.append('/* Where one begins (above 5 bits), and which it is */')
runs, last = [], None
for c in range(0x110000):
    k = cats.index(u.category(chr(c)))
    # Every other one, as with letters and their capitals: as it comes
    if k != last:
        runs.append('%d' % (c << 5 | k))
        last = k
table('categories', 'uint32_t', runs)

out.append('/* From, up to, how much to add, every so many */')


def maps(f):
    pairs = []
    for c in range(0x110000):
        t = f(chr(c))
        if len(t) == 1 and t != chr(c):
            pairs.append((c, ord(t) - c))
    runs = []
    for c, d in pairs:
        if runs and runs[-1][2] == d:
            a, b, _, step = runs[-1]
            if a == b and c - b <= 2:
                runs[-1] = (a, c, d, c - b)
                continue
            if a != b and c - b == step:
                runs[-1] = (a, c, d, step)
                continue
        runs.append((c, c, d, 1))
    return ['{ 0x%x, 0x%x, %d, %d }' % r for r in runs]


out.append('struct case_run { uint32_t from, to; int32_t add, step; };')
table('to_lower', 'struct case_run', maps(str.lower))
table('to_upper', 'struct case_run', maps(str.upper))

more = []
for c in range(0x110000):
    t = chr(c).upper()
    if len(t) > 1:
        t = [ord(x) for x in t] + [0]
        more.append('{ %d, { %d, %d, %d } }' % (c, t[0], t[1], t[2]))
out.append('/* Capitals that are several */')
out.append('struct case_more { uint16_t c, to[3]; };')
table('to_upper_more', 'struct case_more', more)

out.append('/* Which script a letter is of, as its name says */')
names = '''Latin Greek Cyrillic Armenian Hebrew Arabic Syriac Thaana Devanagari
Bengali Gurmukhi Gujarati Oriya Tamil Telugu Kannada Malayalam Sinhala Thai Lao
Tibetan Myanmar Georgian Hangul Ethiopic Cherokee Ogham Runic Khmer Mongolian
Hiragana Katakana Bopomofo Han Yi Gothic Coptic Tifinagh Glagolitic Javanese
Balinese Vai Nko Samaritan Mandaic Braille'''.split()
runs = {n: [] for n in names}
for c in range(0x110000):
    w = u.name(chr(c), '').split(' ')
    n = 'Han' if w[0] == 'CJK' and u.category(chr(c)) == 'Lo' or \
        c in (0x3005, 0x3007) else w[0].capitalize()
    if w[0] in ('HALFWIDTH', 'FULLWIDTH') and len(w) > 1:
        n = w[1].capitalize()
    if n == 'Mathematical' or n not in runs:
        continue
    r = runs[n]
    if r and r[-1][1] == c - 1:
        r[-1][1] = c
    else:
        r.append([c, c])
out.append('static const struct { const char *name; int from, n; } scripts[] '
           '= {')
at = 0
for n in names:
    out.append('\t{ "%s", %d, %d },' % (n, at, len(runs[n])))
    at += len(runs[n])
out.append('};')
table('script_runs', 'uint32_t',
      ['%d,%d' % tuple(r) for n in names for r in runs[n]])

out.append('/* Two that are the same as one: in the order of that one */')
pairs = []
for c in range(0x10000):
    d = u.decomposition(chr(c))
    if d and '<' not in d and not 0xac00 <= c < 0xd7a4:
        p = [int(x, 16) for x in d.split()]
        if p[0] > 0xffff:
            continue
        back = u.normalize('NFC', chr(c)) == chr(c)
        pairs.append('{ %d, %d, %d, %d }' %
                     (c, p[0], p[1] if len(p) > 1 else 0, back))
out.append('struct made_of { uint16_t c, a, b, back; };')
table('made_of', 'struct made_of', pairs)
runs, last = [], 0
for c in range(0x10000):
    k = u.combining(chr(c))
    if k != last:
        runs.append('%d' % (c << 8 | k))
        last = k
out.append('/* In which order accents come: where one begins (above 8 bits) '
           '*/')
table('orders', 'uint32_t', runs)
sys.stdout.write('\n'.join(out[:-1]) + '\n')
