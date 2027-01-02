# SPDX-License-Identifier: 0BSD
# Works with both BSD make and GNU make.
PREFIX	?= /usr/local
CFLAGS	?= -O2 -g
# Where BDE's library is: installed, or its source next to this one
BDE	?= $(PREFIX)
BDEINC	?= $(BDE)/include
BDELIB	?= $(BDE)/lib/libbde.a
WARN	= -Wall -Wextra
FLAGS	= -std=c11 -D_GNU_SOURCE -I$(BDEINC) $(WARN) $(CFLAGS)
LIBS	= $(BDELIB) -lm -lpthread
# JavaScript, which needs only base.o
JS	= src/jsheap.o src/jsparse.o src/jscode.o src/jsrun.o src/jslib.o \
	  src/jsnum.o src/jstext.o src/jsregexp.o src/jsmore.o src/jsasync.o \
	  src/jsdate.o src/jsfast.o src/zone.o
# Films and sound
MEDIA	= src/box.o src/webm.o src/mp4.o src/sound.o src/wave.o src/flac.o \
	  src/mp3.o src/vorbis.o src/opus.o src/silk.o src/celt.o src/aac.o \
	  src/film.o src/av1.o src/av1read.o src/av1move.o \
	  src/av1make.o src/av1tx.o src/av1after.o src/av1grain.o src/crew.o src/vp8.o src/vp9.o src/vp9pix.o src/player.o src/tone.o \
	  src/spectrum.o src/graph.o src/sounds.o src/soundfile.o src/speaker.o
OBJS	= src/base.o src/url.o src/inflate.o src/ahead.o src/net.o src/shelf.o src/h2.o src/h3.o src/quic.o src/qpack.o src/lane.o src/sock.o \
	  src/tls.o src/cert.o \
	  src/hash.o src/cipher.o src/public.o src/picture.o src/jpeg.o \
	  src/webp.o src/avif.o src/bmp.o src/shape.o src/blend.o src/svg.o src/effect.o src/brotli.o src/typeface.o src/cff.o src/letters.o src/html.o src/css.o src/style.o src/boxes.o \
	  src/layout.o src/lines.o src/flex.o src/columns.o src/grid.o src/table.o src/font.o \
	  src/edit.o src/paint.o src/seen.o src/page.o src/scroll.o src/choose.o src/jsdom.o src/world.o src/motion.o src/canvas.o src/jsmedia.o src/jsaudio.o \
	  src/policy.o src/keeper.o src/hands.o src/fence.o src/wire.o src/cell.o src/trace.o src/cookies.o src/fetch.o \
	  src/recall.o src/wasm.o src/wasmrun.o src/wasmfast.o src/jswasm.o src/ads.o src/logins.o src/pack.o src/pdf.o src/print.o src/own.o src/view.o src/fonts.o src/reel.o src/tab.o src/downs.o src/kin.o src/vault.o src/inner.o $(MEDIA) $(JS)
HDRS	= src/base.h src/blend.h src/cert.h src/colors.h src/crypto.h src/css.h src/cssint.h \
	  src/curves.h src/dom.h src/edit.h src/entities.h src/font.h src/keeper.h src/hands.h src/fence.h src/letters.h src/typeface.h src/layout.h src/layoutint.h \
	  src/net.h src/shelf.h src/h2.h src/h3.h src/quic.h src/qpack.h src/lane.h src/page.h src/paint.h src/seen.h src/picture.h src/roots.h src/shape.h \
	  src/js.h src/jsint.h src/wasm.h src/x86.h src/tls.h src/unicode.h src/usual.h src/webptab.h \
	  src/canvas.h src/policy.h src/choose.h src/jsdom.h src/motion.h src/web.h src/world.h src/wire.h src/cell.h src/trace.h src/zone.h \
	  src/cookies.h src/fetch.h src/recall.h src/ads.h src/logins.h src/pack.h src/pdf.h src/print.h src/own.h src/tab.h src/downs.h src/view.h \
	  src/kin.h src/vault.h src/inner.h src/netint.h src/sock.h \
	  src/bools.h src/box.h src/film.h src/filmint.h src/crew.h src/av1int.h src/av1pix.h src/av1tab.h src/av1maketab.h src/av1turn.h src/mp3tab.h src/aactab.h \
	  src/opus.h src/opustab.h src/sound.h src/vp9tab.h src/player.h src/tone.h \
	  src/speaker.h src/jsmedia.h src/jsaudio.h src/graph.h src/graphint.h \
	  src/spectrum.h src/soundfile.h src/spring.h src/reel.h src/fonts.h

all: bryBrowser

# The window
UI	= src/main.o src/strip.o src/offer.o src/panel.o src/ease.o

bryBrowser: src/bde.ok $(OBJS) $(UI) $(BDELIB)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(UI) $(OBJS) $(LIBS)

.SUFFIXES: .c .o
.c.o:
	$(CC) $(FLAGS) -c -o $@ $<

# All of it's built anew when there's another BDE.
$(OBJS) $(UI): $(HDRS) src/ui.h $(BDEINC)/bde.h

# An old BDE would only give errors that nobody understands.
src/bde.ok: $(BDEINC)/bde.h
	@grep -q 'round;' $(BDEINC)/bde.h || { echo; echo "The BDE in" \
	    "$(BDEINC) is too old for bryBrowser. Update BDE there first:"; \
	    echo "    make install PREFIX=$(PREFIX)"; echo "in its folder."; \
	    echo; exit 1; } >&2
	@touch $@

# A script as a piece of text in C, without the space in front of its lines
src/web.h: src/web.js
	{ echo 'static const char web_js[] ='; sed -e 's/^[	]*//' \
	    -e '/^\/\//d' -e '/^$$/d' -e 's/\\/\\\\/g' -e 's/"/\\"/g' \
	    -e 's/??/?\\?/g' \
	    -e 's/^/"/' -e 's/$$/\\n"/' src/web.js; echo ';'; } > $@

# Python 3 and the openssl program are only needed for the tests.
check: bryBrowser tests/fence/try tests/try tests/js tests/lock tests/keep tests/shelf \
	    tests/ads tests/pack tests/quic tests/seen
	tests/lock
	tests/fence/try
	tests/near.sh ./bryBrowser
	tests/keep
	tests/ads
	tests/seen 1 60 tests/look.html tests/chat.html tests/moving.html \
	    tests/letters.html tests/edit.html tests/print.html
	tests/seen 1 500 tests/seen.html
	tests/seen 1 300 tests/layers.html
	tests/pack
	tests/quic
	tests/print.py ./bryBrowser
	tests/js -f 0 tests/engine.js
	tests/js -f 1 tests/engine.js
	tests/js -f 3 tests/engine.js
	tests/js tests/engine.js
	sh tests/speed.sh tests/js
	sh tests/pages.sh ./bryBrowser
	sh tests/scripts.sh ./bryBrowser
	sh tests/net.sh ./bryBrowser
	sh tests/tls.sh tests/try ./bryBrowser
	python3 tests/shelf.py tests/shelf tests/tls

tests/try: tests/crypto.c src/hash.o src/cipher.o src/public.o
	$(CC) $(FLAGS) -o $@ tests/crypto.c src/hash.o src/cipher.o \
	    src/public.o

tests/js: tests/js.c $(JS) src/base.o src/crew.o
	$(CC) $(FLAGS) -Isrc -o $@ tests/js.c $(JS) src/base.o src/crew.o -lm \
	    -lpthread

tests/lock: tests/lock.c src/crew.o src/cell.o src/trace.o src/wire.o src/keeper.o src/hands.o src/fence.o src/base.o src/url.o
	$(CC) $(FLAGS) -o $@ tests/lock.c src/crew.o src/cell.o src/trace.o src/wire.o src/keeper.o src/hands.o src/fence.o \
	    src/base.o src/url.o -lpthread

tests/fence/try: tests/fence.c $(OBJS)
	$(CC) $(FLAGS) -o $@ tests/fence.c $(OBJS) $(LIBS)

tests/keep: tests/keep.c $(OBJS)
	$(CC) $(FLAGS) -o $@ tests/keep.c $(OBJS) $(LIBS)

tests/ads: tests/ads.c $(OBJS)
	$(CC) $(FLAGS) -o $@ tests/ads.c $(OBJS) $(LIBS)

tests/seen: tests/seen.c $(OBJS)
	$(CC) $(FLAGS) -o $@ tests/seen.c $(OBJS) $(LIBS)

tests/play: tests/play.c $(MEDIA) src/base.o
	$(CC) $(FLAGS) -o $@ tests/play.c $(MEDIA) src/base.o -lm -lpthread

tests/pack: tests/pack.c $(OBJS)
	$(CC) $(FLAGS) -o $@ tests/pack.c $(OBJS) $(LIBS)

tests/quic: tests/quic.c $(OBJS)
	$(CC) $(FLAGS) -Isrc -o $@ tests/quic.c $(OBJS:src/quic.o=) $(LIBS)

tests/shelf: tests/shelf.c $(OBJS)
	$(CC) $(FLAGS) -o $@ tests/shelf.c $(OBJS) $(LIBS)

# Gives it broken things, to find bytes used that shouldn't be. For a minute:
# timeout 60 ./fuzz 1 1000000 tests/look.html data/*.svg data/*.png
fuzz: tests/fuzz.c $(HDRS)
	$(CC) $(FLAGS) -fsanitize=address,undefined -o $@ tests/fuzz.c \
	    $(OBJS:.o=.c) $(LIBS)

# Hostile processes against the window: ./fuzztab 1 60
fuzztab: tests/fuzztab.c $(HDRS)
	$(CC) $(FLAGS) -fsanitize=address,undefined -o $@ tests/fuzztab.c \
	    $(OBJS:.o=.c) $(LIBS)

# And films and sound: ./fuzzfilm 1 1000 FILE...
fuzzfilm: tests/fuzzfilm.c $(HDRS)
	$(CC) $(FLAGS) -fsanitize=address,undefined -o $@ tests/fuzzfilm.c \
	    $(MEDIA:.o=.c) src/base.c -lm -lpthread

# make fuzzplay && ./fuzzplay 1 60 FILE...
SAN	= address,undefined
fuzzplay: tests/fuzzplay.c $(HDRS)
	$(CC) $(FLAGS) -g -fsanitize=$(SAN) -o $@ tests/fuzzplay.c \
	    $(MEDIA:.o=.c) src/base.c -lm -lpthread

# The same for encryption: ./fuzztls 1 100000 certificate.pem...
REAL	= -Dsignature_fits=real_signature_fits -Daead_open=real_aead_open \
	  -Daead_seal=real_aead_seal -Dsame_secret=real_same_secret \
	  -Drandom_bytes=real_random_bytes
fuzztls: tests/fuzztls.c $(HDRS)
	$(CC) $(FLAGS) $(REAL) -fsanitize=address,undefined -o $@ \
	    tests/fuzztls.c src/hash.c src/cipher.c src/public.c src/base.c \
	    -lpthread

# And for HTTP/2: ./fuzzh2 1 100000
fuzzh2: tests/fuzzh2.c $(HDRS)
	$(CC) $(FLAGS) -fsanitize=address,undefined -o $@ tests/fuzzh2.c \
	    src/lane.c src/base.c -lpthread

# And for HTTP/3 and what's below it
fuzzquic: tests/fuzzquic.c $(HDRS)
	$(CC) $(FLAGS) -fsanitize=address,undefined -o $@ tests/fuzzquic.c \
	    src/hash.c src/cipher.c src/public.c src/base.c -lpthread

fuzzh3: tests/fuzzh3.c $(HDRS)
	$(CC) $(FLAGS) -fsanitize=address,undefined -o $@ tests/fuzzh3.c \
	    src/h2.c src/qpack.c src/lane.c src/base.c -lpthread

install: bryBrowser
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/share/bde/apps
	install -m 755 bryBrowser $(DESTDIR)$(PREFIX)/bin/
	install -m 644 data/bryBrowser.app data/bryBrowser.png \
	    $(DESTDIR)$(PREFIX)/share/bde/apps/

clean:
	rm -f bryBrowser $(OBJS) $(UI) src/web.h src/bde.ok

.PHONY: all check install clean
