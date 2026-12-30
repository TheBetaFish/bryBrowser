#!/bin/sh
# SPDX-License-Identifier: 0BSD
# usage: tls.sh crypto bryBrowser, where crypto is tests/crypto.c built
"${1:?}" && python3 "${0%/*}/tls.py" "${2:?}" "${0%/*}/tls" &&
    exec python3 "${0%/*}/h2.py" "$2" "${0%/*}/tls"
