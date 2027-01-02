#!/bin/sh
# SPDX-License-Identifier: 0BSD
# Pages that test themselves: their last lines must be those of the .txt file.
# usage: sh tests/scripts.sh ./bryBrowser
b=$1; d=$(dirname "$0"); n=0
all="scripts moving deep paths canvas letters edit idb extra chat svg wasm media"
all="$all shadow xml popover declared newer audio av1 changes again policy player"
all="$all apart"
t=$(mktemp -d)
one() {
	"$b" -w 4500 -t "$d/$1.html" 2>/dev/null | sed -n '/^1 [^ ]* /,$p' > "$t/$1"
	# What's after it on the page doesn't matter.
	case $(cat "$t/$1") in
	"$(cat "$d/$1.txt")"*) ;;
	*)	echo "not ok: $1"
		diff "$d/$1.txt" "$t/$1" | head -20
		: > "$t/$1.bad"
		;;
	esac
}
for f in $all; do
	n=$((n + $(wc -l < "$d/$f.txt")))
	one "$f" &
done
wait
bad=0
for f in $all; do
	[ ! -e "$t/$f.bad" ] || bad=$((bad + 1))
	rm -f "$t/$f" "$t/$f.bad"
done
rmdir "$t"
echo "$n answers of scripts, $bad pages bad"
[ $bad = 0 ]
