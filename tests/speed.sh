#!/bin/sh
# SPDX-License-Identifier: 0BSD
# speed.sh JS: what's compiled has to come to the same answers as what isn't.
answers()
{
	"$js" -f "$1" "$(dirname "$0")/speed.js" | awk '$1 != "all" { print $1, $3 }'
}

js=$1
want=$(answers 0)
[ -n "$want" ] || exit 1
for often in 1 7 400; do
	if [ "$(answers $often)" != "$want" ]; then
		echo "not ok: other answers when compiled after $often times"
		exit 1
	fi
done
echo "$(echo "$want" | wc -l) answers are the same when compiled"
