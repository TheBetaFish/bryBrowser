#!/usr/bin/env python3
# SPDX-License-Identifier: 0BSD
# print.py ./bryBrowser: is the PDF file as it should be?
import os
import re
import subprocess
import sys
import tempfile
import zlib

bad = tried = 0


def check(what, fine):
    global bad, tried
    tried += 1
    if not fine:
        bad += 1
        print('not ok:', what)


def words(objects, page):
    """What can be copied from a page: its letters by the font's own list"""
    fonts = {}
    n = int(re.search(rb'/Font (\d+) 0 R', page).group(1))
    for name, which in re.findall(rb'/(F\d+) (\d+) 0 R', objects[n]):
        n = int(re.search(rb'/ToUnicode (\d+)', objects[int(which)]).group(1))
        fonts[name] = {int(a, 16): bytes.fromhex(b.decode()).decode('utf-16-be')
                       for a, b in re.findall(rb'<(..)><([0-9A-F]{4,})>\n',
                                              stream(objects[n]))}
    text, font = '', None
    draw = stream(objects[int(re.search(rb'/Contents (\d+)', page).group(1))])
    for name, codes in re.findall(rb'/(F\d+) [\d.]+ Tf|<([0-9a-f]+)>Tj', draw):
        if name:
            font = fonts[name]
        else:
            text += ''.join(font[c] for c in bytes.fromhex(codes.decode()))
    return text


def stream(o):
    n = int(re.search(rb'/Length (\d+)', o).group(1))
    data = o[o.index(b'>>stream\n') + 9:][:n]
    return zlib.decompress(data) if b'/FlateDecode' in o else data


folder = tempfile.mkdtemp()
out = os.path.join(folder, 'x.pdf')
here = os.path.dirname(os.path.abspath(__file__))
subprocess.run([sys.argv[1], '-s', out, os.path.join(here, 'print.html')],
               timeout=60, check=True)
with open(out, 'rb') as f:
    pdf = f.read()
os.unlink(out)
os.rmdir(folder)

check('it begins and ends', pdf.startswith(b'%PDF-1.') and
      pdf.endswith(b'%%EOF\n'))
table = int(re.search(rb'startxref\n(\d+)', pdf).group(1))
check('the table is where it says', pdf[table:table + 5] == b'xref\n')
places = [int(a) for a in re.findall(rb'(\d{10}) 00000 n', pdf[table:])]
objects = {}
for i, at in enumerate(places, 1):
    start = b'%d 0 obj\n' % i
    check('object %d' % i, pdf[at:at + len(start)] == start)
    objects[i] = pdf[at + len(start):pdf.index(b'endobj\n', at)]
kids = re.search(rb'/Kids\[([^]]*)', objects[2]).group(1)
pages = [words(objects, objects[int(n)])
         for n in re.findall(rb'(\d+) 0 R', kids)]
text = ''.join(pages)
check('the title', 'On paper – é'.encode('utf-16-be').hex().upper().encode()
      in objects[3])
check('for paper', 'Onlyonpaper' in text and 'Notonpaper' not in text)
check('beforeprint', 'Before' in text and 'No event' not in text)
check('all paragraphs, once each, in order', re.findall(r'Paragraph(\d+)', text)
      == [str(i) for i in range(1, 60)])
check('what is fixed is only on the first page', [i for i, p in
      enumerate(pages) if 'Header' in p] == [0])
check('new pages', pages[-2].startswith('Newpage') and
      pages[-1].startswith('Another'))
check('other letters', 'Größe “ok” 漢字 😀' in pages[-2])
check('kept together', any('Top' in p and 'Bottom' in p for p in pages))
check('no heading at the end', not any(re.search(r'Heading\d+\s*$', p)
      for p in pages[:-2]))
check('links', b'/URI(file:' not in pdf and pdf.count(b'/Annots[') ==
      len(pages))
pictures = [o for o in objects.values() if b'/Subtype/Image' in o]
check('a picture on each page', len(pictures) == len(pages))
for o in pictures:
    w, h = (int(re.search(rb'/%s (\d+)' % k, o).group(1))
            for k in (b'Width', b'Height'))
    deep = 1 if b'DeviceGray' in o else 3
    if b'/DCTDecode' not in o:
        check('the size of a picture', len(stream(o)) == (w * deep + 1) * h)
check('letters are black', b'DeviceGray' in pictures[-2])
print('on paper: %d tried, %d bad' % (tried, bad))
sys.exit(bad > 0)
