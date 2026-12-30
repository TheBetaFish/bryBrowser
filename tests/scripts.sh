#!/bin/sh
# SPDX-License-Identifier: 0BSD
# Pages that test themselves: their last lines must be those of the .txt file.
# usage: sh tests/scripts.sh ./bryBrowser
b=$1; d=$(dirname "$0"); bad=0; n=0
for f in scripts moving paths canvas letters edit; do
	out=$("$b" -w 1500 -t "$d/$f.html" 2>/dev/null | sed -n '/^1 [^ ]* /,$p')
	want=$(cat "$d/$f.txt")
	n=$((n + $(wc -l < "$d/$f.txt")))
	# What's after it on the page doesn't matter.
	case $out in
	"$want"*) ;;
	*)	bad=$((bad + 1))
		echo "not ok: $f"
		t=$(mktemp)
		printf '%s\n' "$out" > "$t"
		diff "$d/$f.txt" "$t" | head -20
		;;
	esac
done
echo "$n answers of scripts, $bad pages bad"
[ $bad = 0 ]
