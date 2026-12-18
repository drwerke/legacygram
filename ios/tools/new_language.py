#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Creates the skeleton of a new translation (standard library only).

Usage: new_language.py LANG [APP_SOURCE_DIR]        e.g. new_language.py de        or   new_language.py pt-BR

Writes TGLApp/LANG.lproj/Localizable.strings and InfoPlist.strings with every key of English, in the same order and with
the same section comments. Each entry has the English text as a comment and an EMPTY value: an empty value shows the
English text in the app and is reported by `make lint` as untranslated, so the lint output is your progress list.
Plural messages get exactly the forms the language needs (CLDR), with the English text of "one" / "other" as the hint.
Also adds LANG to CFBundleLocalizations in Info.plist. Refuses to overwrite an existing language.
"""
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lint_strings as L  # noqa: E402

ORDER = {c: i for i, c in enumerate(L.CATS)}


def main():
    if len(sys.argv) < 2 or sys.argv[1].startswith('-'):
        print(__doc__)
        return 2
    lang = sys.argv[1]
    src = sys.argv[2] if len(sys.argv) > 2 else 'TGLApp'
    if not re.match(r'^[a-z]{2,3}(-[A-Za-z0-9]{2,8})?$', lang):
        print('error: LANG must look like "de", "pt-BR" or "zh-Hans"')
        return 1
    out = os.path.join(src, lang + '.lproj')
    if os.path.exists(out):
        print('error: %s already exists' % out)
        return 1
    bases = set()
    for m in glob.glob(os.path.join(src, '*.m')):
        bases.update(L.USE_PLURAL.findall(open(m, encoding='utf-8').read()))
    needed = sorted(L.forms_for(lang), key=ORDER.get)
    os.makedirs(out)
    for name in ('Localizable.strings', 'InfoPlist.strings'):
        text = open(os.path.join(src, 'en.lproj', name), encoding='utf-8').read()
        entries = dict(L.ENTRY.findall(L.COMMENT.sub('', text)))
        done = set()

        def block(m):
            k, v = m.group(1), m.group(2)
            base, _, cat = k.rpartition('.')
            if name == 'Localizable.strings' and base in bases and cat in L.CATS:
                if base in done:
                    return ''
                done.add(base)
                lines = []
                for c in needed:
                    hint = entries.get('%s.%s' % (base, c)) or entries.get(base + '.one' if c in ('one', 'two', 'zero') else base + '.other') \
                        or entries.get(base + '.other', '')
                    lines.append('/* English (%s): %s */\n"%s.%s" = "";' % (c, hint, base, c))
                return '\n'.join(lines) + '\n'
            return '/* English: %s */\n"%s" = "";\n' % (v, k)
        body = L.ENTRY.sub(lambda m: block(m).rstrip('\n'), text)
        body = re.sub(r'\n\n\n+', '\n\n', body)
        header = ('/* %s: %s. Fill in every "" with the translation of the English comment above it.\n'
                  ' * Keep every %%@ %%ld %%d (same order, or positional %%1$@ %%2$ld); \\" and \\n as in English. See docs/TRANSLATING.md. */\n\n'
                  % (lang, name))
        open(os.path.join(out, name), 'w', encoding='utf-8').write(header + body)
    plist = os.path.join(src, 'Info.plist')
    t = open(plist, encoding='utf-8').read()
    m = re.search(r'(<key>CFBundleLocalizations</key>\s*<array>)(.*?)(</array>)', t, re.S)
    if m and ('<string>%s</string>' % lang) not in m.group(2):
        indent = re.search(r'\n(\s*)<string>', m.group(2))
        add = '\n%s<string>%s</string>' % (indent.group(1) if indent else '\t\t', lang)
        last = m.group(2).rstrip()
        t = t[:m.start(2)] + last + add + m.group(2)[len(last):] + t[m.end(2):]
        open(plist, 'w', encoding='utf-8').write(t)
    print('created %s (plural forms: %s) and updated CFBundleLocalizations' % (out, ', '.join(needed)))
    print('next: fill in the "" values, then `make -C ios lint` (empty values are listed as warnings)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
