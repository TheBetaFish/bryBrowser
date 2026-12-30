#!/usr/bin/env python3
# SPDX-License-Identifier: 0BSD
"""Makes the font that tests/letters.html has: A is a box, B is two of them wide.
usage: letters.py FILE"""
import struct
import sys


def glyph(w):
    p = [(0, 0), (0, 1000), (w, 1000), (w, 0)]
    out = struct.pack('>hhhhh', 1, 0, 0, w, 1000) + struct.pack('>HH', 3, 0)
    out += bytes([1] * 4)
    for i in (0, 1):
        at = 0
        for q in p:
            out += struct.pack('>h', q[i] - at)
            at = q[i]
    return out + bytes(-len(out) % 4)


glyphs = [glyph(500), glyph(1000), glyph(2000)]
loca, at = b'', 0
for g in glyphs + [b'']:
    loca += struct.pack('>H', at // 2)
    at += len(g)
part = struct.pack('>HHHHHHH', 4, 32, 0, 4, 4, 1, 0)
part += struct.pack('>HHHHHhHHH', 66, 0xffff, 0, 65, 0xffff, -64, 1, 0, 0)
tables = {
    b'cmap': struct.pack('>HHHHI', 0, 1, 3, 1, 12) + part,
    b'glyf': b''.join(glyphs),
    b'head': struct.pack('>IIIIHHQQhhhhHHhhh', 0x10000, 0x10000, 0, 0x5f0f3cf5,
                         3, 1000, 0, 0, 0, 0, 2000, 1000, 0, 8, 2, 0, 0),
    b'hhea': struct.pack('>IhhhHhhhhhh8xhH', 0x10000, 1000, -500, 0, 2000, 0, 0,
                         2000, 1, 0, 0, 0, 3),
    b'hmtx': struct.pack('>HhHhHh', 500, 0, 1000, 0, 2000, 0),
    b'loca': loca,
    b'maxp': struct.pack('>IHHHHHHHHHHHHHH', 0x10000, 3, 4, 1, 0, 0, 1, 0, 0, 0,
                         0, 0, 0, 0, 0),
    b'name': struct.pack('>HHHHHHHHH', 0, 1, 18, 3, 1, 0x409, 1, 6, 0) +
    'Box'.encode('utf-16-be'),
    b'OS/2': struct.pack('>HhHHH11h10s4I4sHHHhhhHHII', 1, 1166, 400, 5, 0, 500,
                         500, 0, 0, 500, 500, 0, 0, 100, 500, 0, bytes(10), 1, 0,
                         0, 0, b'BOX ', 64, 65, 66, 1000, -500, 0, 1000, 500, 1,
                         0),
    b'post': struct.pack('>IIhhIIIII', 0x30000, 0, -100, 100, 0, 0, 0, 0, 0),
}
head = struct.pack('>IHHHH', 0x10000, len(tables), 128, 3, len(tables) * 16 - 128)
body, start = b'', len(head) + 16 * len(tables)
for name, t in sorted(tables.items()):
    whole = t + bytes(-len(t) % 4)
    total = sum(struct.unpack('>%dI' % (len(whole) // 4), whole)) & 0xffffffff
    head += struct.pack('>4sIII', name, total, start + len(body), len(t))
    body += whole
with open(sys.argv[1], 'wb') as f:
    f.write(head + body)
