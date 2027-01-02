# bryBrowser

A web browser for [bryairBSD](https://bryairbsd.org), written from scratch in C
and released under the Zero Clause BSD license (0BSD): do what you like with it,
no conditions. It's an app for BDE, bryairBSD's desktop.

It isn't built on WebKit, Chromium or Firefox. All of this is its own code:

- HTTP: 1.1, HTTP/2 and HTTP/3, cookies, compressed answers, and addresses
- reading HTML the way the standard says, broken pages included
- JavaScript: the language itself, and what scripts can do with a page: change
  it, listen to the mouse and keys, load more, keep things, draw on a
  `<canvas>`, and leave long work to workers
- WebAssembly: programs in C, Rust and others that were compiled for pages
- frames: pages in pages. And lasting connections (WebSocket), for chats, games
  and news
- CSS: selectors, variables, `calc()`, media queries, layers, gradients, shadows.
  Newer things, too: container queries, `@scope`, `@starting-style`, subgrid,
  text in columns, anchor positioning, scroll snapping, animations that go along
  with scrolling, text around shapes, relative and mixed colors
- web components: elements that scripts make up, with trees of their own
  (shadow DOM), styles that stay in there, and slots. YouTube is made of them,
  and so are captchas
- menus and dialogs over the page (popovers, `<dialog>`), and XML
- fonts that pages bring along: TrueType, OpenType, WOFF and WOFF2, with ligatures
  and icons that are called by name
- the fonts that are installed on the computer, for pages that ask for them and for
  letters of other scripts and emoji ("Use installed fonts" in the settings turns
  that off)
- small animations in the window itself, which the settings can turn off. Pages
  are told then, too (`prefers-reduced-motion`)
- connections are made a moment before they're needed: when a link is pressed,
  while an address is typed, and where a page says so
- things that move: transitions, animations, turning, scaling, blur and clipping
- SVG with its filters (`<filter>`), masks and clipping, in pictures, on pages and
  for other parts of pages
- layout: blocks, lines, floats, tables, flexbox, grid, things placed freely, and
  things that stick
- pictures: PNG, JPEG, GIF, WebP, AVIF, BMP, ICO and SVG, moving ones too
- films and sound: WebM, MP4, Ogg, MP3, AAC, FLAC and WAV files with AV1, VP8,
  VP9, Opus, Vorbis, MP3, AAC, FLAC or plain sound in them, on pages, from scripts that load
  them in parts, and opened directly
- Web Audio, for games and instruments: all of its nodes, its timelines, worklets,
  and sound made without playing it
- forms, tabs, bookmarks, history, downloads, search on the page, zoom, dark
  pages, selecting and copying
- saved passwords, private windows, blocking ads, and printing, also into PDF
  files
- encryption: TLS 1.3 and 1.2, QUIC, certificates, and all the calculating for
  them

What isn't: the usual letters and the windows come from BDE's library, which is 0BSD too.
There's nothing else to install, and no code from other projects.

## Building it

BDE has to be built first. With both next to each other:

    make BDEINC=../bde/lib BDELIB=../bde/lib/libbde.a
    make install PREFIX=/usr

With BDE installed, `make BDE=/usr` finds it by itself. `PREFIX` has to be the
one that BDE is under, so that the app shows up in its menu.

It also works without a window:

    ./bryBrowser -t bryairbsd.org               print a page's text
    ./bryBrowser -s page.ppm -a bryairbsd.org   draw all of it into a picture
    ./bryBrowser -s page.pdf bryairbsd.org      the same as pages of paper
    ./bryBrowser -c -t page.html                also print what its scripts say

`-w 2000` gives scripts two seconds before that, and `-j` leaves them out. In the
settings (Ctrl+,), scripts can be turned off too, and films and sound with them.

The address bar also searches: your bookmarks, the tabs that are open, where you
were, and the web, with whom you pick in the settings. Tabs can be dragged, and a
right click on one of them, or on *Back*, shows more. Downloads go straight to
`~/Downloads`, whatever their size, and Ctrl+J shows how far they are.

Some sites turn away browsers they don't know. *Compatibility mode*,
behind the lock in front of the address, tells the site you're at that this is
Firefox, until you turn it off there.

Ads and what follows people around are blocked, by a list of our own in
`src/ads.c`: the browser doesn't even ask for them. Where that breaks a site,
or where you'd rather see them, turn *Block ads* off: it's behind the lock, too. `about:ads` shows those sites, and takes more hosts to block.

*Print* in the menu, or Ctrl+P, makes a PDF file in `~/Downloads`, and if CUPS'
`lp` is installed, it also prints. The pages are pictures with 300 dots per inch,
but with their text over it, so that it can be searched and copied.

`make check` runs the tests, and `make fuzz` builds a program that gives broken
pages, pictures and WebAssembly to it. `make fuzztls` does the same for certificates and
encryption, `make fuzzh2` for HTTP/2, `make fuzzh3` and
`make fuzzquic` for HTTP/3, `make fuzzfilm` and `make fuzzplay` for
films and sound, and `make fuzztab` pits hostile pages' processes against the
window. Python 3 and the `openssl` program are needed for the tests, but not for
the browser.

`tests/js tests/speed.js` shows how fast scripts are, and with `-f 0` how fast
they'd be without being compiled.

## Safety

Web pages are written by strangers, and the code that reads them is large. So
each page gets a process of its own, which is locked in before it sees the page:
on bryairBSD with Capsicum, on Linux with seccomp. From in there it can't open
files, connect to anything, start programs or look into other processes. All that
it can do is calculate, draw into a piece of memory, and ask the window.

What scripts and WebAssembly do often is translated into the processor's own
instructions. That needs memory that can be written and run, so each page's
process gets 64 MB for it before it's locked in, and on Linux no more afterwards. A hole in the browser is a
little easier to use with such memory around, but what gets in that way is still
locked in with the page.

Films are read and turned into pictures in there, too. A page can't reach the
speakers: it leaves its sound in a piece of memory, and the window plays that.
On Linux it does so by running `pacat`, `aplay` or `pw-cat`, whichever is there.
Sound only starts by itself after you've done something on the page.

The window doesn't believe what a page's process says. It holds the cookies, talks
to servers, and checks each request against the page's address: a page can't load
files of the computer, and scripts can't read what comes from other sites, unless
those allow it. A page that crashes or hangs takes nothing else with it. That
goes for frames and workers, too: each has a process of its own, and the window
passes on what they say to each other.

The window itself is locked in, too, once it has started. On Linux (with
Landlock and seccomp) it can't open your files, write any, start programs or look
into others; on bryairBSD it's `nobody`, who owns nothing. What's left to do for
it do small helpers that know only that one thing: one opens files to read them,
one starts the program that plays sound, prints or is a private window, one keeps
the files below, and one the copies in `~/.cache`. Each can only do its own part.

Files that you open are strangers' as well, mostly. A page that's a file:

- starts offline. If it wants to use the internet, or to open an address there,
  you're asked
- gets pictures, styles, scripts, fonts and films from its own folder and what's in
  there, but not from elsewhere, also not through links
- can't read any file with a script, not even those
- keeps what it remembers to itself: no other file sees that

Hidden files, like the keys in `~/.ssh`, aren't opened for anyone, and neither are
devices or what's in `/proc`.

Apps on bryairBSD run as root for now, so the browser gives that up before it
loads anything, and goes on as `nobody`, who's only allowed to use the speakers
besides. The helpers that write can't reach anything but their own folder and
`~/Downloads`: Capsicum sees to that.

Encryption is TLS 1.3, or 1.2 with only the ciphers that are still safe. Servers
have to prove who they are with a certificate that the system's own list
(`/etc/ssl/cert.pem`) trusts, and there's no way to skip that. Whether one was
called back early isn't looked up.

It's new code that nobody else has checked, encryption included, so don't use it
for your bank.

## Passwords

When you sign in somewhere, the browser asks whether it should save the password.
The next time, click in the field for your name and pick yourself. Only then does
the page get it, and only a page from the very same address, that came encrypted.
*Passwords* in the settings shows them all.

They're in `~/.config/bryBrowser/passwords`. Only you can read that file, but any
program that you run can, too. So give them a password of their own there: then
the file is encrypted with it (ChaCha20-Poly1305, and 600000 rounds of PBKDF2),
and you're asked for it once each time that the browser was started. If you forget
that one, they're lost.

## What it remembers

Bookmarks, where you were, the tabs that were open, cookies, and what sites keep
with `localStorage` and IndexedDB: so you stay signed in, and find everything as
you left it.
It's all in `~/.config/bryBrowser`, which only you can read, but it isn't
encrypted.

Pictures, fonts, style sheets and scripts are in `~/.cache/bryBrowser`, so that
sites are there sooner the next time. That's only for what came encrypted and for
as long as the site said; after that, the browser asks whether it's still the
same. Each site has its own, so none can find out where else you've been. It takes
up to 256 MB, what wasn't used for the longest time goes first, and you can delete
the folder whenever you like.

Cookies aren't sent along when a page loads something from another site, so those
can't follow you around. Another site's frame gets cookies and `localStorage`
that are only for frames in that page's site. *Sites and sign-ins* in the
settings shows who keeps something and can make them forget it, and `about:forget` clears
everything. If the last tabs shouldn't open again, turn that off in the settings;
cookies that are only meant to last until the browser is closed then do just
that.

A private window (Ctrl+Shift+P) is a browser of its own, that knows your bookmarks
but not your cookies, and writes nothing down but what you download. It's all
gone when you close it. The sites and your network still see that you were there.

## What's missing

- Some fonts: the few WOFF2 files that use more of Brotli's word list than
  `src/brotli.c` has (about one in thirty). Variable fonts only have their usual
  weight. Text in those, and where a font isn't installed either, is in BDE's
  typeface.
- H.264, which most MP4 files have: of those only the sound is played. Of the AAC
  for low bitrates (HE-AAC), the highest notes are missing. Films and
  AVIF pictures with more colors or brightness than usual (HDR) look a bit pale.
- Frames can talk to each other, but not reach into each other, even if they're
  from the same site. *Back* doesn't go back in a frame, only in the whole page.
- For scripts: WebGL, copy-protected films, microphones and cameras, and service
  workers. WebAssembly has no SIMD, threads, exceptions or tail calls yet. In Web
  Audio, what's above or behind you sounds like it's in front (`HRTF`). A `var` that's new in an
  `eval()` is a global one. What scripts do often is compiled only on amd64;
  on other processors everything is interpreted.
- CSS: right-to-left text and lines that go down, `border-image`, view
  transitions, hyphens; in SVG, filters with light. Things in 3D that go through each other aren't cut
- Frames aren't printed, and neither is what has to be scrolled inside of a page
- In what pages let you edit: input methods for other scripts, and dragging text
