#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
B=system/GUI/browser
OUT=$(mktemp)
trap 'rm -f "$OUT"' EXIT
gcc -std=gnu11 -g -O1 -I"$B" -Ikernel/headers -Isystem ${WEBTEST_CFLAGS:-} -o "$OUT" webtest/Compat.c "$B"/web_core.c "$B"/web_css.c "$B"/web_layout.c "$B"/web_js.c "$B"/web_svg.c
"$OUT"
