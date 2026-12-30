# bryBrowser

A web browser for [bryairBSD](https://bryairbsd.org), written from scratch in C
and released under the Zero Clause BSD license (0BSD): do what you like with it,
no conditions. It's an app for BDE, bryairBSD's desktop.

It isn't built on WebKit, Chromium or Firefox. All of this is its own code:

- HTTP, cookies, compressed answers, and addresses
- reading HTML the way the standard says, broken pages included
- JavaScript: the language itself, and what scripts can do with a page: change
  it, listen to the mouse and keys, load more, keep things, draw on a `<canvas>`
- CSS: selectors, variables, `calc()`, media queries, layers, gradients, shadows
- things that move: transitions, animations, turning, scaling, blur and clipping
- layout: blocks, lines, floats, tables, flexbox, grid, things placed freely, and
  things that stick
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

    ./bryBrowser -t bryairbsd.org               print a page's text
    ./bryBrowser -s page.ppm -a bryairbsd.org   draw all of it into a picture
    ./bryBrowser -c -t page.html                also print what its scripts say

`-w 2000` gives scripts two seconds before that, and `-j` leaves them out. In the
app's menu, scripts can be turned off too.

`make check` runs the tests, and `make fuzz` builds a program that gives broken
pages and pictures to it. `make fuzztls` does the same for certificates and
encryption. Python 3 and the `openssl` program are needed for the tests, but not
for the browser.

## Safety

Apps on bryairBSD run as root for now, and web pages are written by strangers.
So the browser gives up root before it loads anything, and goes on as `nobody`. A
small second process stays behind, which only keeps the bookmarks and opens new
files in `~/Downloads`. Pages can't load files of the computer. Their scripts
can't read what comes from other sites, unless those allow it.

Encryption is TLS 1.3, or 1.2 with only the ciphers that are still safe. Servers
have to prove who they are with a certificate that the system's own list
(`/etc/ssl/cert.pem`) trusts, and there's no way to skip that. Whether one was
called back early isn't looked up.

It's new code that nobody else has checked, encryption included, so don't use it
for your bank.

## What's missing

- Fonts that pages bring along. Everything is in BDE's typeface.
- Video, sound, AVIF and BMP, frames, and HTTP/2
- For scripts: WebGL, WebAssembly, workers, and lasting connections (WebSocket).
  Scripts are interpreted and not compiled, so heavy ones take their time.
- CSS: turning in 3D, blend modes, and right-to-left text
- Cookies, history and what pages keep are forgotten when it's closed.
