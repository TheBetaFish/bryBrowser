# bryBrowser

A web browser for [bryairBSD](https://bryairbsd.org), written from scratch in C
and released under the Zero Clause BSD license (0BSD): do what you like with it,
no conditions. It's an app for BDE, bryairBSD's desktop, where it's called Web.
The program itself is `bweb`.

It isn't built on WebKit, Chromium or Firefox. All of this is its own code:

- HTTP, cookies, compressed answers, and addresses
- reading HTML the way the standard says, broken pages included
- CSS: selectors, variables, `calc()`, media queries, layers, gradients, shadows
- layout: blocks, lines, floats, tables, flexbox, grid, and things placed freely
- pictures: PNG, JPEG, GIF, WebP and SVG, moving ones too
- forms, tabs, bookmarks, history, downloads, search on the page, zoom, dark
  pages, selecting and copying
- encryption: TLS 1.3 and 1.2, certificates, and all the calculating for them

What isn't: the letters and windows come from BDE's library, which is 0BSD too.
There's nothing else to install, and no code from other projects.

## Building it

BDE has to be built first. With both next to each other:

    make BDEINC=../bde/lib BDELIB=../bde/lib/libbde.a
    make install PREFIX=/usr

With BDE installed, `make BDE=/usr` finds it by itself. `PREFIX` has to be the
one that BDE is under, so that the app shows up in its menu.

It also works without a window:

    ./bweb -t bryairbsd.org                   print a page's text
    ./bweb -s page.ppm -a bryairbsd.org       draw all of it into a picture

`make check` runs the tests, and `make fuzz` builds a program that gives broken
pages and pictures to it. `make fuzztls` does the same for certificates and
encryption. Python 3 and the `openssl` program are needed for the tests, but not
for the browser.

## Safety

Apps on bryairBSD run as root for now, and web pages are written by strangers.
So the browser gives up root before it loads anything, and goes on as `nobody`. A
small second process stays behind, which only keeps the bookmarks and opens new
files in `~/Downloads`. Pages can't load files of the computer.

Encryption is TLS 1.3, or 1.2 with only the ciphers that are still safe. Servers
have to prove who they are with a certificate that the system's own list
(`/etc/ssl/cert.pem`) trusts, and there's no way to skip that. Whether one was
called back early isn't looked up.

It's new code that nobody else has checked, encryption included, so don't use it
for your bank.

## What's missing

- **JavaScript.** Pages that need it stay empty or don't react. The browser says
  so when it notices.
- Fonts that pages bring along. Everything is in BDE's typeface.
- Video, sound, AVIF and BMP, `<canvas>`, frames, and HTTP/2
- CSS: animations, turning and scaling, and right-to-left text
- Cookies and history are forgotten when it's closed.
