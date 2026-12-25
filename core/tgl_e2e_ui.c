/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See tgl_e2e_ui.h. */
#include "tgl_e2e_ui.h"
#include <stdio.h>

int tgl_key_cell(const uint8_t vis[36], int cell)
{
    if (cell < 0 || cell >= TGL_KEY_SIDE * TGL_KEY_SIDE)
        return 0;
    return (vis[cell / 4] >> (2 * (cell % 4))) & 3;
}

uint32_t tgl_key_color(int value)
{
    static const uint32_t c[4] = { 0xFFFFFF, 0xD5E6F3, 0x2D5775, 0x2F99C9 };
    return c[value & 3];
}

void tgl_key_hex(const uint8_t vis[36], char out[TGL_KEY_HEX])
{
    int i, n = 0;
    for (i = 0; i < 32; i++)
        n += snprintf(out + n, (size_t)(TGL_KEY_HEX - n), "%02X%s", vis[i], i == 31 ? "" : i % 8 == 7 ? "\n" : " ");
}

int tgl_secret_time(int64_t s, char *unit)
{
    static const struct { char u; int len, upto; } step[4] = { { 's', 1, 60 }, { 'm', 60, 60 }, { 'h', 3600, 24 }, { 'd', 86400, 7 } };
    int i;
    if (s < 1)
        s = 1;
    if (s > 1000000000)
        s = 1000000000;
    for (i = 0; i < 4; i++) {
        int64_t v = (s + step[i].len - 1) / step[i].len;
        if (v < step[i].upto) {
            *unit = step[i].u;
            return (int)v;
        }
    }
    *unit = 'w';
    return (int)((s + 7 * 86400 - 1) / (7 * 86400));
}

void tgl_merge_rows(const int64_t *a_date, const uint8_t *a_pinned, size_t na, const int64_t *b_date, size_t nb, int32_t *out)
{
    size_t i = 0, j = 0, k = 0;
    while (i < na || j < nb) {
        if (i < na && (j >= nb || a_pinned[i] || a_date[i] >= b_date[j]))
            out[k++] = (int32_t)i++;
        else
            out[k++] = -(int32_t)(j++) - 1;
    }
}
