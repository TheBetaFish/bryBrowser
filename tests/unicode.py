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
# Its short name, its long one, and how the names of its characters begin
names = '''Latn Latin,Grek Greek,Cyrl Cyrillic,Armn Armenian,Hebr Hebrew,
Arab Arabic,Syrc Syriac,Thaa Thaana,Deva Devanagari,Beng Bengali,Guru Gurmukhi,
Gujr Gujarati,Orya Oriya,Taml Tamil,Telu Telugu,Knda Kannada,Mlym Malayalam,
Sinh Sinhala,Thai Thai,Laoo Lao,Tibt Tibetan,Mymr Myanmar,Geor Georgian,
Hang Hangul,Ethi Ethiopic,Cher Cherokee,Ogam Ogham,Runr Runic,Khmr Khmer,
Mong Mongolian,Hira Hiragana,Kana Katakana,Bopo Bopomofo,Hani Han,Yiii Yi,
Goth Gothic,Copt Coptic,Tfng Tifinagh,Glag Glagolitic,Java Javanese,
Bali Balinese,Vaii Vai,Nkoo Nko,Samr Samaritan,Mand Mandaic,Brai Braille,
Adlm Adlam,Aghb Caucasian_Albanian,Ahom Ahom,Armi Imperial_Aramaic,
Avst Avestan,Bamu Bamum,Bass Bassa_Vah,Batk Batak,Bhks Bhaiksuki,Brah Brahmi,
Bugi Buginese,Buhd Buhid,Cakm Chakma,
Cans Canadian_Aboriginal CANADIAN SYLLABICS,Cari Carian,Cham Cham,
Chrs Chorasmian,Cpmn Cypro_Minoan CYPRO-MINOAN,Cprt Cypriot,Diak Dives_Akuru,
Dogr Dogra,Dsrt Deseret,Dupl Duployan,Egyp Egyptian_Hieroglyphs EGYPTIAN,
Elba Elbasan,Elym Elymaic,Gara Garay,Gong Gunjala_Gondi,Gonm Masaram_Gondi,
Gran Grantha,Gukh Gurung_Khema,Hano Hanunoo,Hatr Hatran,
Hluw Anatolian_Hieroglyphs ANATOLIAN,Hmng Pahawh_Hmong,
Hmnp Nyiakeng_Puachue_Hmong,Hung Old_Hungarian,Ital Old_Italic,Kali Kayah_Li,
Kawi Kawi,Khar Kharoshthi,Khoj Khojki,Kits Khitan_Small_Script,Krai Kirat_Rai,
Kthi Kaithi,Lana Tai_Tham,Lepc Lepcha,Limb Limbu,Lina Linear_A,Linb Linear_B,
Lisu Lisu,Lyci Lycian,Lydi Lydian,Mahj Mahajani,Maka Makasar,Mani Manichaean,
Marc Marchen,Medf Medefaidrin,Mend Mende_Kikakui,Merc Meroitic_Cursive,
Mero Meroitic_Hieroglyphs MEROITIC HIEROGLYPHIC,Modi Modi,Mroo Mro,
Mtei Meetei_Mayek,Mult Multani,Nagm Nag_Mundari,Nand Nandinagari,
Narb Old_North_Arabian,Nbat Nabataean,Newa Newa,Nshu Nushu,Olck Ol_Chiki,
Onao Ol_Onal,Orkh Old_Turkic,Osge Osage,Osma Osmanya,Ougr Old_Uyghur,
Palm Palmyrene,Pauc Pau_Cin_Hau,Perm Old_Permic,Phag Phags_Pa PHAGS-PA,
Phli Inscriptional_Pahlavi,Phlp Psalter_Pahlavi,Phnx Phoenician,Plrd Miao,
Prti Inscriptional_Parthian,Rjng Rejang,Rohg Hanifi_Rohingya,
Sarb Old_South_Arabian,Saur Saurashtra,Sgnw SignWriting,Shaw Shavian,
Shrd Sharada,Sidd Siddham,Sind Khudawadi,Sogd Sogdian,Sogo Old_Sogdian,
Sora Sora_Sompeng,Soyo Soyombo,Sund Sundanese,Sunu Sunuwar,Sylo Syloti_Nagri,
Tagb Tagbanwa,Takr Takri,Tale Tai_Le,Talu New_Tai_Lue,Tang Tangut,
Tavt Tai_Viet,Tglg Tagalog,Tirh Tirhuta,Tnsa Tangsa,Todr Todhri,Toto Toto,
Tutg Tulu_Tigalari,Ugar Ugaritic,Vith Vithkuqi,Wara Warang_Citi,Wcho Wancho,
Xpeo Old_Persian,Xsux Cuneiform,Yezi Yezidi,Zanb Zanabazar_Square'''
names = [(n + ' ').split(' ', 2)
         for n in names.replace('\n', '').split(',')]
begins = {}
for _, n, b in names:
    b = tuple(b.split() or n.upper().split('_'))
    begins.setdefault(len(b), {})[b] = n
runs = {n: [] for _, n, _ in names}
for c in range(0x110000):
    w = u.name(chr(c), '').split(' ')
    n = 'Han' if w[0] == 'CJK' and u.category(chr(c)) == 'Lo' or \
        c in (0x3005, 0x3007) else ''
    if w[0] in ('HALFWIDTH', 'FULLWIDTH', 'COMBINING') and len(w) > 1:
        w = w[1:]
    elif w[:2] == ['MODIFIER', 'LETTER']:
        w = w[2:]
    if 0x17000 <= c < 0x187f8 or 0x18d00 <= c < 0x18d09:
        n = 'Tangut'        # these have no names
    elif w[:1] == ['HENTAIGANA']:
        n = 'Hiragana'
    for k in begins:
        n = n or begins[k].get(tuple(w[:k]))
    if not n:
        continue
    r = runs[n]
    if r and r[-1][1] == c - 1:
        r[-1][1] = c
    else:
        r.append([c, c])
out.append('static const struct { const char *code, *name; int from, n; } '
           'scripts[] = {')
at = 0
for code, n, _ in names:
    out.append('\t{ "%s", "%s", %d, %d },' % (code, n, at, len(runs[n])))
    at += len(runs[n])
out.append('};')
table('script_runs', 'uint32_t',
      ['%d,%d' % tuple(r) for _, n, _ in names for r in runs[n]])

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
