#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Checks the localization of the app (standard library only).

Usage: lint_strings.py [APP_SOURCE_DIR] [--strict]      (default dir: TGLApp)
       lint_strings.py --check-masks                    (reads "lang mask" lines on stdin, see `make test`)

English (en.lproj) is the reference; every other *.lproj is a translation. Any number of languages.

ERRORS (exit 1):
  - syntax problems, duplicate keys, a missing en.lproj;
  - a key used in the code (NSLocalizedString, [TGLPlural ...]) but not defined in en;
  - a key defined but never used, in any language;
  - a key that exists only in a translation (a typo, or a key removed from en), except a plural form the language needs;
  - a translation whose placeholders (%@ %ld %d ...) differ from English: same specifiers in the same order, or positional
    ones (%1$@ %2$ld) covering the same set;
  - a language folder not listed in CFBundleLocalizations of Info.plist (or the other way round).

WARNINGS (exit 0, or 1 with --strict): a key missing from a translation (the app falls back to English at runtime);
  a plural form the language needs but lacks; text that looks hardcoded in the UI code.

Plural keys: "<base>.<zero|one|two|few|many|other>". <base> is used with [TGLPlural formatForKey:@"base" ...] or
[TGLPlural stringForKey:@"base" ...]. "other" is always required. Forms per language: see PLURAL_FORMS (kept equal to
core/tgl_plural.c by `make test`).
"""
import glob
import os
import plistlib
import re
import sys

ENTRY = re.compile(r'"((?:[^"\\]|\\.)*)"\s*=\s*"((?:[^"\\]|\\.)*)"\s*;')
COMMENT = re.compile(r'/\*.*?\*/|//[^\n]*', re.S)
USE = re.compile(r'NSLocalizedString\(\s*@"((?:[^"\\]|\\.)*)"')
USE_PLURAL = re.compile(r'\[TGLPlural\s+(?:formatForKey|stringForKey):\s*@"((?:[^"\\]|\\.)*)"')
SPEC = re.compile(r'%(?:(\d+)\$)?[-+ 0#]*(?:\d+|\*)?(?:\.\d+)?(hh|h|ll|l|z|j|t|L)?([@dioxXuUfFeEgGcCsSp])')
CATS = ('zero', 'one', 'two', 'few', 'many', 'other')
# Hardcoded text heuristics: a literal with letters given to a UI text property or call.
HARD = re.compile(r'(?:\.text|\.title|\.placeholder|setTitle:|setText:|initWithTitle:|message:|cancelButtonTitle:|otherButtonTitles:)'
                  r'\s*=?\s*@"([^"\\]*[A-Za-z]{3,}[^"\\]*)"')

# Plural categories needed per language (primary subtag). Keep in sync with tgl_plural_mask() in core/tgl_plural.c.
_ONE_OTHER = {'one', 'other'}
PLURAL_FORMS = {}
for _l in 'en de nl sv da nb no fi it es ca el hu tr bg et fr pt'.split():
    PLURAL_FORMS[_l] = _ONE_OTHER
for _l in 'ja zh ko vi th id ms'.split():
    PLURAL_FORMS[_l] = {'other'}
for _l in 'ru uk be pl'.split():
    PLURAL_FORMS[_l] = {'one', 'few', 'many', 'other'}
for _l in 'hr sr bs cs sk ro lt'.split():
    PLURAL_FORMS[_l] = {'one', 'few', 'other'}
PLURAL_FORMS['ar'] = set(CATS)
PLURAL_FORMS['he'] = {'one', 'two', 'other'}
PLURAL_FORMS['lv'] = {'zero', 'one', 'other'}
PLURAL_FORMS['sl'] = {'one', 'two', 'few', 'other'}


def forms_for(lang):
    return PLURAL_FORMS.get(re.split(r'[-_]', lang)[0].lower(), _ONE_OTHER)


def parse(path, report):
    text = open(path, encoding='utf-8').read()
    body = COMMENT.sub('', text)
    entries = {}
    for k, v in ENTRY.findall(body):
        if k in entries:
            report('error', path, 'duplicate key %s' % k)
        entries[k] = v
    leftover = ENTRY.sub('', body).strip()
    if leftover:
        report('error', path, 'unparsed text: %r' % leftover[:60])
    return entries


def specs(s):
    """List of (position or None, conversion with length modifier), %% ignored."""
    return [(int(m.group(1)) if m.group(1) else None, (m.group(2) or '') + m.group(3))
            for m in SPEC.finditer(s.replace('%%', ''))]


def compatible(ref, got, may_drop_count=False):
    """True if `got` has the specifiers of `ref` (in order, or positional)."""
    def norm(lst):
        if any(p is not None for p, _ in lst):
            return sorted((p if p is not None else i + 1, c) for i, (p, c) in enumerate(lst))
        return [(i + 1, c) for i, (_, c) in enumerate(lst)]
    r, g = specs(ref), specs(got)
    if any(p is None for p, _ in g) and any(p is not None for p, _ in g):
        return False                                  # mixed styles are undefined in printf
    if all(p is None for p, _ in g) and all(p is None for p, _ in r):
        cands = [r]
        if may_drop_count:                            # a "one" form may spell the number out ("1 membro" instead of "%ld membro")
            cands += [r[:i] + r[i + 1:] for i, (_, c) in enumerate(r) if c[-1] in 'dDiuU']
        return g in cands
    rn, gn = norm(r), norm(g)
    if rn == gn:
        return True
    if may_drop_count:
        return any(norm(r[:i] + r[i + 1:]) == gn for i, (_, c) in enumerate(r) if c[-1] in 'dDiuU')
    return False


def check_masks():
    bad = 0
    for line in sys.stdin:
        parts = line.split()
        if len(parts) != 2:
            continue
        lang, mask = parts[0], int(parts[1], 0)
        want = {c for i, c in enumerate(CATS) if mask >> i & 1}
        if want != forms_for(lang) or (lang not in PLURAL_FORMS and lang != 'xx'):
            print('plural table differs for %s: C %s, lint %s' % (lang, sorted(want), sorted(forms_for(lang))))
            bad += 1
    print('plural table ok' if not bad else 'plural table: %d difference(s)' % bad)
    return 1 if bad else 0


def main():
    if '--check-masks' in sys.argv:
        return check_masks()
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    strict = '--strict' in sys.argv
    src = args[0] if args else 'TGLApp'
    res = os.path.join(os.path.dirname(os.path.abspath(src)), 'Resources')
    errors, warnings = [], []

    def report(kind, where, msg):
        (errors if kind == 'error' else warnings).append('%s: %s: %s' % (kind, os.path.relpath(where) if os.path.exists(where) else where, msg))

    dirs = sorted(glob.glob(os.path.join(src, '*.lproj')) + glob.glob(os.path.join(res, '*.lproj')))
    langs = {}
    for d in dirs:
        langs.setdefault(os.path.basename(d)[:-len('.lproj')], []).append(d)
    if 'en' not in langs:
        print('error: en.lproj not found: English is the reference language')
        return 1
    tables = {}
    for lang, ds in langs.items():
        f = [os.path.join(d, 'Localizable.strings') for d in ds if os.path.exists(os.path.join(d, 'Localizable.strings'))]
        if not f:
            report('error', ds[0], 'no Localizable.strings')
            continue
        tables[lang] = parse(f[0], lambda k, w, m: report(k, w, m))
        if len(f) > 1:
            report('error', f[1], 'second Localizable.strings for %s' % lang)
    en = tables.get('en', {})

    used, plural_bases = set(), set()
    for m in glob.glob(os.path.join(src, '*.m')):
        text = open(m, encoding='utf-8').read()
        used.update(USE.findall(text))
        plural_bases.update(USE_PLURAL.findall(text))
        for ln, line in enumerate(text.split('\n'), 1):
            code = line.split('//')[0]
            h = HARD.search(code)
            if h and 'NSLocalizedString' not in code and not re.match(r'^[\w ./:%|\\-]*$', h.group(1)) and not h.group(1).startswith('http'):
                report('warning', m, 'line %d: text that looks hardcoded: "%s"' % (ln, h.group(1)[:40]))

    def is_plural_key(k):
        base, _, cat = k.rpartition('.')
        return cat in CATS and base in plural_bases
    plural_forms_en = {}
    for k in en:
        if is_plural_key(k):
            plural_forms_en.setdefault(k.rpartition('.')[0], set()).add(k.rpartition('.')[2])

    # --- English: the reference
    for k in sorted(en):
        if k not in used and not is_plural_key(k):
            report('error', os.path.join(src, 'en.lproj'), 'key never used: %s' % k)
    for k in sorted(used - set(en)):
        report('error', 'code', 'used but not defined in en: %s' % k)
    for b in sorted(plural_bases):
        if 'other' not in plural_forms_en.get(b, set()):
            report('error', os.path.join(src, 'en.lproj'), 'plural %s has no .other form' % b)
        have = plural_forms_en.get(b, set())
        if have - forms_for('en'):
            report('error', os.path.join(src, 'en.lproj'), 'plural %s: forms not used by English: %s' % (b, sorted(have - forms_for('en'))))
        for k in en:
            if k.rpartition('.')[0] == b and k.rpartition('.')[2] in have:
                ref = en.get(b + '.other')
                if ref is not None and not compatible(ref, en[k], True):
                    report('error', os.path.join(src, 'en.lproj'), 'placeholders of %s differ from %s.other' % (k, b))

    # --- translations
    total = len([k for k in en])
    summary = []
    for lang in sorted(tables):
        if lang == 'en':
            continue
        t, where = tables[lang], os.path.join(src, lang + '.lproj')
        needed = forms_for(lang)
        for k in sorted(set(t) - set(en)):
            base, _, cat = k.rpartition('.')
            if cat in needed and base in plural_forms_en:
                continue                                  # a plural form this language needs and English does not have
            report('error', where, 'key only in this translation (typo, or removed from en): %s' % k)
        for k in sorted(k for k, v in t.items() if v == '' and k in en and en[k] != ''):
            report('warning', where, 'untranslated (empty): %s' % k)
        for k in sorted(set(en) - set(t)):
            base, _, cat = k.rpartition('.')
            if is_plural_key(k) and cat not in needed:
                continue
            report('warning', where, 'missing key %s (falls back to English)' % k)
        for b in sorted(plural_bases):
            for cat in sorted(needed):
                if b + '.' + cat not in t and b + '.' + cat not in en:
                    report('warning', where, 'plural %s needs the .%s form for %s (falls back to .other)' % (b, cat, lang))
            for cat in set(c for c in CATS if b + '.' + c in t) - needed:
                report('warning', where, 'plural %s.%s is not used by %s' % (b, cat, lang))
        for k, v in sorted(t.items()):
            if v == '':
                continue
            if k in en:
                ref, may = en[k], False
            elif is_plural_key(k):
                ref, may = en.get(k.rpartition('.')[0] + '.other', v), True
            else:
                continue
            if is_plural_key(k):
                ref, may = en.get(k.rpartition('.')[0] + '.other', ref), True
            if not compatible(ref, v, may):
                report('error', where, 'placeholders of %s differ from English: %r vs %r' % (k, v, ref))
        done = len([k for k in en if t.get(k)])
        summary.append('%s %d%%' % (lang, 100 * done // max(total, 1)))

    # --- InfoPlist.strings and CFBundleLocalizations
    info = {}
    for lang, ds in langs.items():
        f = os.path.join(ds[0], 'InfoPlist.strings')
        if os.path.exists(f):
            info[lang] = parse(f, lambda k, w, m: report(k, w, m))
        else:
            report('warning', ds[0], 'no InfoPlist.strings (the usage descriptions fall back to English)')
    for lang, t in info.items():
        if lang != 'en' and 'en' in info:
            for k in sorted(set(t) - set(info['en'])):
                report('error', os.path.join(src, lang + '.lproj'), 'InfoPlist key only in this translation: %s' % k)
            for k in sorted(set(info['en']) - set(t)):
                report('warning', os.path.join(src, lang + '.lproj'), 'InfoPlist key missing: %s' % k)
    try:
        plist = plistlib.load(open(os.path.join(src, 'Info.plist'), 'rb'))
        declared = set(plist.get('CFBundleLocalizations', []))
        if declared != set(langs):
            report('error', os.path.join(src, 'Info.plist'), 'CFBundleLocalizations %s does not match the lproj folders %s'
                   % (sorted(declared), sorted(langs)))
        for k in info.get('en', {}):
            if k.startswith('NS') and k.endswith('UsageDescription') and k not in plist:
                report('warning', os.path.join(src, 'Info.plist'), '%s has a localized text but no key in Info.plist' % k)
    except (OSError, ValueError) as e:
        report('error', os.path.join(src, 'Info.plist'), 'cannot read: %s' % e)

    for w in warnings:
        print(w)
    for e in errors:
        print(e)
    bad = len(errors) + (len(warnings) if strict else 0)
    if bad:
        print('lint: %d error(s), %d warning(s)' % (len(errors), len(warnings)))
        return 1
    print('lint ok: %d keys, %d languages (%s)%s' % (len(en), len(langs), ', '.join(summary) if summary else 'en only',
          ', %d warning(s)' % len(warnings) if warnings else ''))
    return 0


if __name__ == '__main__':
    sys.exit(main())
