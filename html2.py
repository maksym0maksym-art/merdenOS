#!/usr/bin/env python3
"""Генерує system/GUI/browser/browser_pages.c з system/GUI/browser/pages/*.html (CP1251-байти як вісімкові \\NNN).
Запуск:  python3 kernel/tools/html2c.py"""
import os, glob
base = os.path.join(os.path.dirname(__file__), '..', '..', 'system', 'GUI', 'browser')
out = ['/* Згенеровано kernel/tools/html2c.py з pages/*.html — не редагуйте вручну. */',
       '#include <stddef.h>', '#include "browser.h"', '']
names = []
for path in sorted(glob.glob(os.path.join(base, 'pages', '*.html'))):
    name = os.path.splitext(os.path.basename(path))[0]
    data = open(path, encoding='utf-8').read().encode('cp1251', errors='replace')
    names.append(name)
    out.append('static const char page_%s[] =' % name)
    for line in data.split(b'\n'):
        s = ''.join(chr(b) if 32 <= b < 127 and chr(b) not in '"\\?' else '\\%03o' % b for b in line)
        s = s.replace('\\x', '\\x')
        out.append('    "%s\\n"' % s)
    out[-1] += ';'
    out.append('')
out.append('const char *browser_builtin_page(const char *name) {')
for n in names:
    out.append('    if (!br_streq(name, "%s")) return page_%s;' % (n, n))
out.append('    return NULL;')
out.append('}')
txt = '\n'.join(out) + '\n'
# br_streq: маленька функція порівняння
txt = txt.replace('const char *browser_builtin_page', 'static int br_streq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a != *b; }\n\nconst char *browser_builtin_page', 1)
open(os.path.join(base, 'browser_pages.c'), 'w').write(txt)
print('ok', names)
