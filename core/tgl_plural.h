/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* tgl_plural.h: CLDR plural categories for integer counts, no locale database needed (iOS 6 has no stringsdict).
 * Pure C, testable on the host. Only integers: a count of messages or members is never fractional. Stateless: safe from any thread. */
#ifndef TGL_PLURAL_H
#define TGL_PLURAL_H

typedef enum { TGL_PLURAL_ZERO = 0, TGL_PLURAL_ONE, TGL_PLURAL_TWO, TGL_PLURAL_FEW, TGL_PLURAL_MANY, TGL_PLURAL_OTHER } tgl_plural_cat;

/* Category of n (negative values use |n|) in language `lang`: a BCP 47 / lproj name such as "en", "pt-BR", "zh-Hans", "ru_RU".
 * Only the primary subtag counts, case-insensitively. An unknown language gets the English rule (one / other). */
tgl_plural_cat tgl_plural_category(const char *lang, long n);

/* "zero", "one", "two", "few", "many", "other": the suffix of the Localizable.strings keys (x.count.one ...). */
const char *tgl_plural_name(tgl_plural_cat c);

/* The categories a language really uses, in CLDR order, as a bit mask (1 << tgl_plural_cat). Used by the lint tool's
 * documentation and by tests: a translation needs exactly these forms (OTHER is always required). */
unsigned tgl_plural_mask(const char *lang);

#endif
