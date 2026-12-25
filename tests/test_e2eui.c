/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* core/tgl_e2e_ui.c: the key picture, the time left and the order of the chat list. */
#include "tgl_e2e_ui.h"
#include <stdio.h>
#include <string.h>

static int bad, ran;
#define CHECK(x) do { ran++; if (!(x)) { bad++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static int is(int64_t s, int v, char u)
{
    char got = 0;
    return tgl_secret_time(s, &got) == v && got == u;
}

int main(void)
{
    uint8_t vis[36];
    char hex[TGL_KEY_HEX];
    int32_t out[8];
    int i;

    memset(vis, 0, sizeof vis);
    vis[0] = 0xE4;                                        /* 11 10 01 00: values 0, 1, 2, 3 from the low bits */
    vis[35] = 0xC0;
    for (i = 0; i < 4; i++)
        CHECK(tgl_key_cell(vis, i) == i);
    CHECK(tgl_key_cell(vis, 143) == 3 && tgl_key_cell(vis, 142) == 0);
    CHECK(tgl_key_cell(vis, -1) == 0 && tgl_key_cell(vis, 144) == 0);
    CHECK(tgl_key_color(0) == 0xFFFFFF && tgl_key_color(1) == 0xD5E6F3 && tgl_key_color(2) == 0x2D5775 && tgl_key_color(3) == 0x2F99C9);

    for (i = 0; i < 36; i++)
        vis[i] = (uint8_t)i;
    tgl_key_hex(vis, hex);
    CHECK(strcmp(hex, "00 01 02 03 04 05 06 07\n08 09 0A 0B 0C 0D 0E 0F\n10 11 12 13 14 15 16 17\n18 19 1A 1B 1C 1D 1E 1F") == 0);

    CHECK(is(-5, 1, 's') && is(0, 1, 's') && is(1, 1, 's') && is(59, 59, 's'));
    CHECK(is(60, 1, 'm') && is(61, 2, 'm') && is(3540, 59, 'm') && is(3541, 1, 'h') && is(3600, 1, 'h'));
    CHECK(is(86400, 1, 'd') && is(6 * 86400, 6, 'd') && is(7 * 86400, 1, 'w') && is(7 * 86400 + 1, 2, 'w'));

    {
        const int64_t a[3] = { 10, 50, 20 }, b[2] = { 30, 5 };
        const uint8_t pin[3] = { 1, 0, 0 };
        tgl_merge_rows(a, pin, 3, b, 2, out);             /* the pinned row stays on top although it is older */
        CHECK(out[0] == 0 && out[1] == 1 && out[2] == -1 && out[3] == 2 && out[4] == -2);
        tgl_merge_rows(a, pin, 0, b, 2, out);
        CHECK(out[0] == -1 && out[1] == -2);
        tgl_merge_rows(a, pin, 3, b, 0, out);
        CHECK(out[0] == 0 && out[1] == 1 && out[2] == 2);
    }
    printf("e2eui: %d checks, %d failed\n", ran, bad);
    return bad ? 1 : 0;
}
