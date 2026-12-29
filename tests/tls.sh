#!/bin/sh
# SPDX-License-Identifier: 0BSD
# usage: tls.sh crypto bryBrowser, where crypto is tests/crypto.c built
"${1:?}" && exec python3 "${0%/*}/tls.py" "${2:?}" "${0%/*}/tls"
