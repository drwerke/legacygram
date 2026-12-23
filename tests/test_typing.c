/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_typing.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

int main(void)
{
    static tgl_typing_table t;
    tgl_typing_out o;
    tgl_typing_entry e[4];
    int i;
    memset(&o, 0, sizeof o);
    /* expiry after 6 s, a repetition moves it */
    tgl_typing_set(&t, 1, 10, 10, TGL_TYPING_TEXT, 1000);
    CHECK(tgl_typing_get(&t, 1, 10, 6999, e, 4) == 1 && tgl_typing_get(&t, 1, 10, 7000, e, 4) == 0);
    tgl_typing_set(&t, 1, 10, 10, TGL_TYPING_TEXT, 4000);
    CHECK(tgl_typing_get(&t, 1, 10, 9999, e, 4) == 1 && e[0].until == 10000 && t.n == 1);
    tgl_typing_message(&t, 1, 10, 10);
    CHECK(t.n == 0);
    /* the table is bounded */
    for (i = 0; i < 100; i++)
        tgl_typing_set(&t, 2, 5, 100 + i, TGL_TYPING_TEXT, 20000 + i);
    CHECK(t.n == TGL_TYPING_MAX && tgl_typing_get(&t, 2, 5, 20100, e, 4) == TGL_TYPING_MAX && e[0].user == 199);
    /* ours: at most once in 5 s, a cancel only while something is shown */
    CHECK(!tgl_typing_due(&o, 1, 10, TGL_TYPING_NONE, 0));
    CHECK(tgl_typing_due(&o, 1, 10, TGL_TYPING_TEXT, 100));
    CHECK(!tgl_typing_due(&o, 1, 10, TGL_TYPING_TEXT, 5099));
    CHECK(tgl_typing_due(&o, 1, 10, TGL_TYPING_TEXT, 5100));
    CHECK(tgl_typing_due(&o, 1, 10, TGL_TYPING_REC_VOICE, 5200));       /* another action is news */
    CHECK(tgl_typing_due(&o, 1, 10, TGL_TYPING_NONE, 5300));
    CHECK(!tgl_typing_due(&o, 1, 10, TGL_TYPING_NONE, 5400));
    CHECK(tgl_typing_due(&o, 1, 10, TGL_TYPING_TEXT, 5500));
    CHECK(!tgl_typing_due(&o, 1, 10, TGL_TYPING_NONE, 20000));          /* already expired on the other side */
    CHECK(tgl_typing_due(&o, 1, 11, TGL_TYPING_TEXT, 20001));           /* another chat */
    tgl_typing_out_reset(&o);
    CHECK(tgl_typing_due(&o, 1, 11, TGL_TYPING_TEXT, 20002));
    printf("typing tests passed\n");
    return 0;
}
