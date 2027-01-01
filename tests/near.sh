#!/bin/sh
# SPDX-License-Identifier: 0BSD
# A page that's a file: it gets what's next to it, and nothing else.
# usage: near.sh [bryBrowser]
prog=${1:-./bryBrowser}
here=$(cd "$(dirname "$0")" && pwd)/fence
got=$("$prog" -c -w 1500 -t "$here/near.html" 2>&1 | grep -v "^fetch: \|^not there" |
    sort)
if [ "$got" != "$(cat "$here/near.txt")" ]; then
	echo "not ok: near.html"
	echo "$got" | diff - "$here/near.txt"
	exit 1
fi
echo "a file gets only what's next to it"
