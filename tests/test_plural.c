/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* test_plural: CLDR plural categories for the languages the app documents. */
#include "tgl_plural.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(lang, n, want) do { tgl_plural_cat g_ = tgl_plural_category(lang, n); \
    if (g_ != (want)) { printf("FAIL %s %ld: got %s want %s\n", (lang) ? (lang) : "(null)", (long)(n), tgl_plural_name(g_), tgl_plural_name(want)); fails++; } } while (0)

int main(int argc, char **argv)
{
    long i;
    if (argc > 1 && strcmp(argv[1], "--masks") == 0) {        /* consumed by ios/tools/lint_strings.py --check-masks */
        static const char *const langs[] = { "en", "de", "nl", "sv", "da", "nb", "no", "fi", "it", "es", "ca", "el", "hu", "tr", "bg", "et",
            "fr", "pt", "ja", "zh", "ko", "vi", "th", "id", "ms", "ru", "uk", "be", "pl", "hr", "sr", "bs", "cs", "sk", "ro", "lt", "ar",
            "he", "lv", "sl", "xx" };
        for (i = 0; i < (long)(sizeof langs / sizeof langs[0]); i++) printf("%s %u\n", langs[i], tgl_plural_mask(langs[i]));
        return 0;
    }
    CHECK("en", 0, TGL_PLURAL_OTHER); CHECK("en", 1, TGL_PLURAL_ONE); CHECK("en", 2, TGL_PLURAL_OTHER);
    CHECK("it", 1, TGL_PLURAL_ONE); CHECK("it", 5, TGL_PLURAL_OTHER); CHECK("de", 1, TGL_PLURAL_ONE); CHECK("es", 0, TGL_PLURAL_OTHER);
    CHECK("fr", 0, TGL_PLURAL_ONE); CHECK("fr", 1, TGL_PLURAL_ONE); CHECK("fr", 2, TGL_PLURAL_OTHER);
    CHECK("pt-BR", 0, TGL_PLURAL_ONE); CHECK("pt", 2, TGL_PLURAL_OTHER);
    for (i = 0; i < 200; i++) {                      /* Russian and Ukrainian: the same rule */
        long m10 = i % 10, m100 = i % 100;
        tgl_plural_cat w = (m10 == 1 && m100 != 11) ? TGL_PLURAL_ONE
            : (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) ? TGL_PLURAL_FEW : TGL_PLURAL_MANY;
        CHECK("ru", i, w); CHECK("uk-UA", i, w);
    }
    CHECK("ru", 21, TGL_PLURAL_ONE); CHECK("ru", 11, TGL_PLURAL_MANY); CHECK("ru", 22, TGL_PLURAL_FEW); CHECK("ru", 25, TGL_PLURAL_MANY);
    CHECK("pl", 1, TGL_PLURAL_ONE); CHECK("pl", 21, TGL_PLURAL_MANY); CHECK("pl", 22, TGL_PLURAL_FEW); CHECK("pl", 12, TGL_PLURAL_MANY);
    CHECK("pl", 0, TGL_PLURAL_MANY); CHECK("pl", 112, TGL_PLURAL_MANY);
    CHECK("ar", 0, TGL_PLURAL_ZERO); CHECK("ar", 1, TGL_PLURAL_ONE); CHECK("ar", 2, TGL_PLURAL_TWO); CHECK("ar", 3, TGL_PLURAL_FEW);
    CHECK("ar", 10, TGL_PLURAL_FEW); CHECK("ar", 11, TGL_PLURAL_MANY); CHECK("ar", 99, TGL_PLURAL_MANY); CHECK("ar", 100, TGL_PLURAL_OTHER);
    CHECK("ar", 102, TGL_PLURAL_OTHER); CHECK("ar", 103, TGL_PLURAL_FEW); CHECK("ar", 111, TGL_PLURAL_MANY);
    CHECK("cs", 3, TGL_PLURAL_FEW); CHECK("cs", 5, TGL_PLURAL_OTHER); CHECK("ja", 1, TGL_PLURAL_OTHER); CHECK("zh_Hans", 1, TGL_PLURAL_OTHER);
    CHECK("he", 2, TGL_PLURAL_TWO); CHECK("ro", 0, TGL_PLURAL_FEW); CHECK("ro", 20, TGL_PLURAL_OTHER); CHECK("lv", 10, TGL_PLURAL_ZERO);
    CHECK("sl", 101, TGL_PLURAL_ONE); CHECK("sl", 4, TGL_PLURAL_FEW); CHECK("lt", 21, TGL_PLURAL_ONE); CHECK("lt", 5, TGL_PLURAL_FEW);
    CHECK("xx", 1, TGL_PLURAL_ONE); CHECK(NULL, 1, TGL_PLURAL_ONE); CHECK("EN", -1, TGL_PLURAL_ONE); CHECK("english", 1, TGL_PLURAL_ONE);
    if (tgl_plural_mask("ar") != 0x3Fu || tgl_plural_mask("ja") != (1u << TGL_PLURAL_OTHER) || tgl_plural_mask("ru") != 0x3Au ||
        tgl_plural_mask("en") != 0x22u) { printf("FAIL masks\n"); fails++; }
    if (strcmp(tgl_plural_name(TGL_PLURAL_FEW), "few") != 0) { printf("FAIL name\n"); fails++; }
    printf(fails ? "plural: %d failure(s)\n" : "plural ok\n", fails);
    return fails ? 1 : 0;
}
