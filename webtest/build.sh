#!/bin/sh
# запускати з кореня проєкту: sh webtest/build.sh
B=system/GUI/browser
gcc -g -O1 -w -rdynamic -I$B -Ikernel/headers -Isystem -o webtest/webtest webtest/Harness.c \
    $B/web_core.c $B/web_css.c $B/web_layout.c $B/web_js.c $B/web_svg.c