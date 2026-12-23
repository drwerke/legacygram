/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_model.h"
#include <stdio.h>
#include <string.h>

int main(void)
{
    static const char *t[][2] = { { "iPhone2,1", "iPhone 3GS" }, { "iPhone3,1", "iPhone 4" }, { "iPhone4,1", "iPhone 4S" }, { "iPhone5,2", "iPhone 5" },
        { "iPad2,4", "iPad 2" }, { "iPad2,5", "iPad mini" }, { "iPad3,3", "iPad 3" }, { "iPad3,6", "iPad 4" }, { "iPod5,1", "iPod touch 5" } };
    size_t i;
    int bad = 0;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        const char *n = tgl_model_name(t[i][0]);
        if (!n || strcmp(n, t[i][1]) != 0) { printf("wrong: %s\n", t[i][0]); bad = 1; }
    }
    if (tgl_model_name(NULL) || tgl_model_name("") || tgl_model_name("iPhone2,10") || tgl_model_name("i386")) { puts("wrong: unknown device"); bad = 1; }
    puts(bad ? "test_model: FAILED" : "test_model: ok");
    return bad;
}
