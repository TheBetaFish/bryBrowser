#!/bin/sh
# SPDX-License-Identifier: 0BSD
# What the browser makes of a server's answers. usage: net.sh [bryBrowser]
prog=${1:-./bryBrowser}
here=$(cd "$(dirname "$0")" && pwd)
port=${PORT:-8123}
unset http_proxy https_proxy HTTP_PROXY HTTPS_PROXY
python3 "$here/server.py" "$port" &
server=$!
trap 'kill $server' EXIT
sleep 0.5
bad=0 n=0
try() {
	got=$("$prog" -t "http://127.0.0.1:$port$1" 2>&1)
	n=$((n + 1))
	case $got in
	*"$2"*) ;;
	*) echo "not ok: $1: wanted \"$2\", got: $got"; bad=$((bad + 1));;
	esac
}
try / "Words to look for"
try /two "Second page"
try /redirect "After a redirect"
try /loop "can't be shown"
try /cookie "Sent: none"
try /gzip "gzip works"
try /deflate "deflate works"
try /chunked "chunks work"
try /latin "café works"
try /plain "<b>plain</b> text"
try /refresh "After a redirect"
try /until-close "ended by closing"
try /cut "only a part"
try /slow "slow works"
# What a page needs is asked for while the rest of it is on its way, and once.
try /early "early: early.css early.js?a=1&b=2 ran 1/2"
try /early-zip "early: early.css early.js?a=1&b=2 ran 1/2"
try /sneaky "sneaky"
try /nothing "Nothing here"
# Fonts of other sites have to be meant for everyone.
try /fonts "wide: true,false,true,true"
# Frames, workers and WebSocket: the page says what isn't right.
got=$("$prog" -w 1500 -t "http://127.0.0.1:$port/kin/main.html" 2>/dev/null |
    grep -e "^not ok" -e " tried, ")
n=$((n + 1))
case $got in
"9"[0-9]" tried, 0 bad") ;;
*) echo "not ok: frames and workers: $got"; bad=$((bad + 1));;
esac
# Nothing from hosts that only have ads
got=$(http_proxy=http://127.0.0.1:$port "$prog" -w 600 -t \
    "http://site.test/ads" 2>/dev/null)
n=$((n + 1))
for want in refused "site.test<cdn.test" no-fetch loaded:0,true; do
	case $got in
	*"an ad"*) echo "not ok: an ad is shown"; bad=$((bad + 1)); break;;
	*"$want"*) ;;
	*) echo "not ok: ads: no $want in $got"; bad=$((bad + 1)); break;;
	esac
done
# So does this one, about answers that come bit by bit.
got=$("$prog" -w 3500 -t "http://127.0.0.1:$port/flow/main.html" 2>/dev/null |
    grep -e "^not ok" -e " tried, ")
n=$((n + 1))
case $got in
"4"[0-9]" tried, 0 bad") ;;
*) echo "not ok: bit by bit: $got"; bad=$((bad + 1));;
esac
# Films and sound work on pages without a script, too.
"$prog" -w 500 -t "http://127.0.0.1:$port/plays" > /dev/null 2>&1
try /plays/asked True
# Of a long sound only the part that's played comes.
got=$("$prog" -w 2500 -t "http://127.0.0.1:$port/hour" 2>&1)
n=$((n + 1))
case $got in
*"3600 s, at 3000, a part of it loaded"*) ;;
*) echo "not ok: /hour: $got"; bad=$((bad + 1));;
esac
# A picture's text has to go when the picture comes, even if nothing moves.
got=$("$prog" -t "http://127.0.0.1:$port/late" 2>&1)
n=$((n + 1))
case $got in
*"Not here yet"*) echo "not ok: /late: the text stayed"; bad=$((bad + 1));;
esac
got=$("$prog" -t "http://127.0.0.1:1/" 2>&1)
n=$((n + 1))
case $got in *"can't be shown"*) ;; *) echo "not ok: $got"; bad=$((bad + 1));; esac
echo "$n tried, $bad bad"
[ "$bad" = 0 ]
