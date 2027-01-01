#!/bin/sh
# SPDX-License-Identifier: 0BSD
# Lays out small pages, and looks at where things are.
# usage: pages.sh [bryBrowser]
# The page being tried is in tests/page.html.
prog=${1:-./bryBrowser}
here=$(cd "$(dirname "$0")" && pwd)
page=$here/page.html
bad=0 n=0
# at NAME HTML LINE...: each line is the place of an element in <body>, as
# "number x y w h"
at() {
	name=$1
	printf '<!DOCTYPE html><style>body{margin:0;font-size:10px}div{height:20px}%s' \
	    "$2" >"$page"
	shift 2
	tab=$(printf '\t')
	got=$("$prog" -b -g 400x300 "$page" | grep "^[0-9]*<1<0$tab" |
	    sed "s/<1<0//; s/\\.0//g; s/$tab/ /g")
	want=$(printf '%s\n' "$@")
	n=$((n + 1))
	if [ "$got" != "$want" ]; then
		echo "not ok: $name"
		echo "$got" | sed 's/^/  got:    /'
		echo "$want" | sed 's/^/  wanted: /'
		bad=$((bad + 1))
	fi
}
at "blocks" '</style><div></div><div style="width:50%">' \
    "0 0 0 400 20" "1 0 20 200 20"
at "margins that touch become one" \
    'div{margin:10px 0}</style><div></div><div style="margin-top:30px">' \
    "0 0 10 400 20" "1 0 60 400 20"
at "margins on both sides center" \
    '</style><div style="width:100px;margin:0 auto">' "0 150 0 100 20"
at "border-box" '</style><div style="width:100px;padding:5px;border:1px solid">
</div><div style="width:100px;padding:5px;border:1px solid;box-sizing:border-box">' \
    "0 0 0 112 32" "1 0 32 100 20"
at "floats" '</style><div style="float:left;width:50px"></div>
<div style="float:right;width:60px"></div><div style="clear:both">' \
    "0 0 0 50 20" "1 340 0 60 20" "2 0 20 400 20"
at "a long word goes below a float, which stays" '</style>
<div style="width:100px;height:auto"><i style="float:left;width:60px;height:10px">
</i><b style="display:inline-block;vertical-align:top;width:80px;height:30px"></b></div><div>' \
    "0 0 0 100 40" "1 0 40 400 20"
at "calc, min and clamp" '</style><div style="width:calc(100% - 2 * 50px)">
</div><div style="width:min(50%,90px)"></div>
<div style="width:clamp(10px,50%,30px)">' \
    "0 0 0 300 20" "1 0 20 90 20" "2 0 40 30 20"
at "variables, with @property" '@property --a{syntax:"*";inherits:false;
initial-value:7px}:root{--b:9px}</style><div style="width:var(--a)"></div>
<div style="width:var(--b)"></div><div style="width:var(--c,11px)">' \
    "0 0 0 7 20" "1 0 20 9 20" "2 0 40 11 20"
at "flexbox: growing" 'body{display:flex}</style><div style="flex:1"></div>
<div style="flex:3">' "0 0 0 100 20" "1 100 0 300 20"
at "flexbox: space between and centered" 'body{display:flex;height:60px;
justify-content:space-between;align-items:center}div{width:50px}</style>
<div></div><div></div><div>' "0 0 20 50 20" "1 175 20 50 20" "2 350 20 50 20"
at "flexbox: wrapping with a gap" 'body{display:flex;flex-wrap:wrap;gap:10px}
div{width:150px}</style><div></div><div></div><div>' \
    "0 0 0 150 20" "1 160 0 150 20" "2 0 30 150 20"
at "grid: tracks" 'body{display:grid;grid-template-columns:100px 1fr 2fr}</style>
<div></div><div></div><div></div><div>' "0 0 0 100 20" "1 100 0 100 20" \
    "2 200 0 200 20" "3 0 20 100 20"
at "grid: areas without spaces" 'body{display:grid;
grid-template-columns:100px 1fr;grid-template-areas:"a b""c."}</style>
<div style="grid-area:b"></div><div style="grid-area:c">' \
    "0 100 0 300 20" "1 0 20 100 20"
at "absolute" 'body{position:relative;height:100px}div{position:absolute}</style>
<div style="right:10px;bottom:10px;width:30px"></div>
<div style="inset:0;margin:auto;width:40px;height:auto;aspect-ratio:2">' \
    "0 360 70 30 20" "1 180 40 40 20"
at "translate" 'body{height:100px}</style>
<div style="translate:50% -5px;width:20px"></div>
<div style="transform:translate(10px,100%);width:20px">' \
    "0 10 -5 20 20" "1 10 40 20 20"
at "media queries" '@media (min-width:300px){div{width:30px}}
@media (min-width:500px){div{width:50px}}
@media (-webkit-min-device-pixel-ratio:2){div{width:99px}}</style><div>' \
    "0 0 0 30 20"
at "selectors" 'div:nth-child(2n){width:10px}div:not(.a):has(b){width:30px}
.a>.b,.a+.c{width:20px}</style><div class=a></div><div class=c></div>
<div><b></b>' "0 0 0 400 20" "1 0 20 20 20" "2 0 40 30 20"
at "which rule counts more" '#x{width:10px}div.a{width:20px}
div{width:30px!important}</style><div id=x class=a></div>' "0 0 0 30 20"
at "a button is as wide as its text, or as it's told" 'button{display:block;
border:0;padding:0;font:10px/20px monospace}div{height:auto}
b{display:block;width:30px}</style><button><b>x</b></button>
<button style="width:100%">x</button><button style="width:70px">x' \
    "0 0 0 30 20" "1 0 20 400 20" "2 0 40 70 20"
at "a page that moves, and one whose text comes along" \
    '@media (prefers-reduced-motion:reduce){div{width:9px}}
@media (scripting:enabled){div{width:30px}}</style><div>' "0 0 0 30 20"
at "a font given all at once keeps its line height" 'div{height:auto;
font:14px/28px monospace}i{font:inherit}</style><div><i>a</i></div>' \
    "0 0 0 400 28"
at "a table" 'td{width:50px;padding:0}table{border-spacing:0}</style>
<table><tr><td><div></div><td rowspan=2><tr><td><div></div></table>' \
    "0 0 0 100 40"
at "broken HTML" 'p{margin:0}</style><div><p>a<i style="width:5px"></p></div>
</b></div><div>' "0 0 0 400 20" "1 0 20 400 20"
echo "$n tried, $bad bad"
[ "$bad" = 0 ]
