/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* tgl_plural.c: CLDR plural rules (cldr.unicode.org, "Language Plural Rules") restricted to integer operands.
 * Differences from full CLDR, on purpose: the "many" category of it/es/fr/pt (exact millions, "1 milione di") and the
 * decimal-only categories are not produced, because a chat count never gets there. */
#include "tgl_plural.h"
#include <string.h>

typedef enum {
    R_OTHER,        /* ja zh ko vi th id ms: no plural forms */
    R_ONE,          /* en de nl sv da nb fi it es ca el hu tr bg ...: one is n = 1 */
    R_ZERO_ONE,     /* fr pt: one is 0 and 1 */
    R_EAST_SLAVIC,  /* ru uk be: one / few / many */
    R_SOUTH_SLAVIC, /* hr sr bs: one / few / other */
    R_PL,           /* pl: one / few / many */
    R_CS,           /* cs sk: one / few / other */
    R_AR,           /* ar: zero one two few many other */
    R_HE,           /* he: one two other */
    R_RO,           /* ro: one few other */
    R_LT,           /* lt: one few other */
    R_LV,           /* lv: zero one other */
    R_SL            /* sl: one two few other */
} rule_t;

static const struct { const char *lang; rule_t rule; } kLang[] = {
    {"ja", R_OTHER}, {"zh", R_OTHER}, {"ko", R_OTHER}, {"vi", R_OTHER}, {"th", R_OTHER}, {"id", R_OTHER}, {"ms", R_OTHER},
    {"en", R_ONE}, {"de", R_ONE}, {"nl", R_ONE}, {"sv", R_ONE}, {"da", R_ONE}, {"nb", R_ONE}, {"no", R_ONE}, {"fi", R_ONE},
    {"it", R_ONE}, {"es", R_ONE}, {"ca", R_ONE}, {"el", R_ONE}, {"hu", R_ONE}, {"tr", R_ONE}, {"bg", R_ONE}, {"et", R_ONE},
    {"fr", R_ZERO_ONE}, {"pt", R_ZERO_ONE},
    {"ru", R_EAST_SLAVIC}, {"uk", R_EAST_SLAVIC}, {"be", R_EAST_SLAVIC},
    {"hr", R_SOUTH_SLAVIC}, {"sr", R_SOUTH_SLAVIC}, {"bs", R_SOUTH_SLAVIC},
    {"pl", R_PL}, {"cs", R_CS}, {"sk", R_CS}, {"ar", R_AR}, {"he", R_HE}, {"ro", R_RO}, {"lt", R_LT}, {"lv", R_LV}, {"sl", R_SL}
};

static rule_t rule_for(const char *lang)
{
    char p[4];
    size_t i, k = 0;
    if (!lang) return R_ONE;
    for (i = 0; lang[i] && lang[i] != '-' && lang[i] != '_' && k < 3; i++) p[k++] = (char)((lang[i] >= 'A' && lang[i] <= 'Z') ? lang[i] + 32 : lang[i]);
    p[k] = 0;
    if (lang[i] && lang[i] != '-' && lang[i] != '_') return R_ONE;     /* a primary subtag longer than 3 letters is not in the table */
    for (i = 0; i < sizeof kLang / sizeof kLang[0]; i++)
        if (strcmp(kLang[i].lang, p) == 0) return kLang[i].rule;
    return R_ONE;
}

tgl_plural_cat tgl_plural_category(const char *lang, long n)
{
    long m10, m100;
    if (n < 0) n = -n;
    m10 = n % 10; m100 = n % 100;
    switch (rule_for(lang)) {
    case R_OTHER: return TGL_PLURAL_OTHER;
    case R_ONE: return n == 1 ? TGL_PLURAL_ONE : TGL_PLURAL_OTHER;
    case R_ZERO_ONE: return n <= 1 ? TGL_PLURAL_ONE : TGL_PLURAL_OTHER;
    case R_EAST_SLAVIC:
        if (m10 == 1 && m100 != 11) return TGL_PLURAL_ONE;
        if (m10 >= 2 && m10 <= 4 && !(m100 >= 12 && m100 <= 14)) return TGL_PLURAL_FEW;
        return TGL_PLURAL_MANY;
    case R_SOUTH_SLAVIC:
        if (m10 == 1 && m100 != 11) return TGL_PLURAL_ONE;
        if (m10 >= 2 && m10 <= 4 && !(m100 >= 12 && m100 <= 14)) return TGL_PLURAL_FEW;
        return TGL_PLURAL_OTHER;
    case R_PL:
        if (n == 1) return TGL_PLURAL_ONE;
        if (m10 >= 2 && m10 <= 4 && !(m100 >= 12 && m100 <= 14)) return TGL_PLURAL_FEW;
        return TGL_PLURAL_MANY;
    case R_CS:
        if (n == 1) return TGL_PLURAL_ONE;
        return (n >= 2 && n <= 4) ? TGL_PLURAL_FEW : TGL_PLURAL_OTHER;
    case R_AR:
        if (n == 0) return TGL_PLURAL_ZERO;
        if (n == 1) return TGL_PLURAL_ONE;
        if (n == 2) return TGL_PLURAL_TWO;
        if (m100 >= 3 && m100 <= 10) return TGL_PLURAL_FEW;
        if (m100 >= 11) return TGL_PLURAL_MANY;
        return TGL_PLURAL_OTHER;
    case R_HE:
        if (n == 1) return TGL_PLURAL_ONE;
        return n == 2 ? TGL_PLURAL_TWO : TGL_PLURAL_OTHER;
    case R_RO:
        if (n == 1) return TGL_PLURAL_ONE;
        return (n == 0 || (m100 >= 2 && m100 <= 19)) ? TGL_PLURAL_FEW : TGL_PLURAL_OTHER;
    case R_LT:
        if (m10 == 1 && !(m100 >= 11 && m100 <= 19)) return TGL_PLURAL_ONE;
        return (m10 >= 2 && !(m100 >= 11 && m100 <= 19)) ? TGL_PLURAL_FEW : TGL_PLURAL_OTHER;
    case R_LV:
        if (m10 == 0 || (m100 >= 11 && m100 <= 19)) return TGL_PLURAL_ZERO;
        return (m10 == 1 && m100 != 11) ? TGL_PLURAL_ONE : TGL_PLURAL_OTHER;
    case R_SL:
        if (m100 == 1) return TGL_PLURAL_ONE;
        if (m100 == 2) return TGL_PLURAL_TWO;
        return (m100 == 3 || m100 == 4) ? TGL_PLURAL_FEW : TGL_PLURAL_OTHER;
    }
    return TGL_PLURAL_OTHER;
}

const char *tgl_plural_name(tgl_plural_cat c)
{
    static const char *const names[] = { "zero", "one", "two", "few", "many", "other" };
    return (unsigned)c < 6 ? names[c] : "other";
}

unsigned tgl_plural_mask(const char *lang)
{
    switch (rule_for(lang)) {
    case R_OTHER: return 1u << TGL_PLURAL_OTHER;
    case R_ONE: case R_ZERO_ONE: return (1u << TGL_PLURAL_ONE) | (1u << TGL_PLURAL_OTHER);
    case R_EAST_SLAVIC: case R_PL: return (1u << TGL_PLURAL_ONE) | (1u << TGL_PLURAL_FEW) | (1u << TGL_PLURAL_MANY) | (1u << TGL_PLURAL_OTHER);
    case R_SOUTH_SLAVIC: case R_CS: case R_RO: case R_LT: return (1u << TGL_PLURAL_ONE) | (1u << TGL_PLURAL_FEW) | (1u << TGL_PLURAL_OTHER);
    case R_AR: return 0x3Fu;
    case R_HE: return (1u << TGL_PLURAL_ONE) | (1u << TGL_PLURAL_TWO) | (1u << TGL_PLURAL_OTHER);
    case R_LV: return (1u << TGL_PLURAL_ZERO) | (1u << TGL_PLURAL_ONE) | (1u << TGL_PLURAL_OTHER);
    case R_SL: return (1u << TGL_PLURAL_ONE) | (1u << TGL_PLURAL_TWO) | (1u << TGL_PLURAL_FEW) | (1u << TGL_PLURAL_OTHER);
    }
    return 1u << TGL_PLURAL_OTHER;
}
