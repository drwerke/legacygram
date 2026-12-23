/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Unit tests of the parts of core/tgl_groups.c that need no server (the rest: tests/test_groups.py). */
#include "tgl_groups.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

int main(void)
{
    char h[80], big[200];
    tgl_group_rights r;
    tgl_peer p;
    int av = 1;
    p.type = TGL_PEER_GROUP; p.id = 1;
    CHECK(tgl_groups_parse_invite("  https://t.me/+abcDEF_-9", h, sizeof h) && !strcmp(h, "abcDEF_-9"));
    CHECK(tgl_groups_parse_invite("tg:join?invite=zz", h, sizeof h) && !strcmp(h, "zz"));
    CHECK(tgl_groups_parse_invite("t.me/%2Babc", h, sizeof h) && !strcmp(h, "abc"));
    CHECK(!tgl_groups_parse_invite("t.me/+12345", h, sizeof h));            /* a phone number */
    CHECK(!tgl_groups_parse_invite("t.me/joinchat/", h, sizeof h));
    CHECK(!tgl_groups_parse_invite("t.me/+abc<", h, sizeof h));
    CHECK(!tgl_groups_parse_invite("t.me/+abc", h, 3));                     /* does not fit */
    CHECK(!tgl_groups_parse_invite(NULL, h, sizeof h));
    memset(big, 'a', sizeof big);
    memcpy(big, "t.me/+", 6);
    big[sizeof big - 1] = 0;
    CHECK(!tgl_groups_parse_invite(big, h, sizeof h));
    /* no store: nothing is done, nothing crashes */
    CHECK(!tgl_groups_rights(NULL, p, &r));
    CHECK(tgl_groups_check_username(NULL, p, "abcdef", &av) == TGL_ERR_ARG);
    CHECK(tgl_groups_set_title(NULL, p, "x") == TGL_ERR_ARG);
    CHECK(tgl_groups_remove(NULL, p, 5) == TGL_ERR_ARG);
    CHECK(tgl_groups_leave(NULL, p) == TGL_ERR_ARG);
    printf("groups: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
