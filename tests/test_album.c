/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The album mosaic: every count and many shapes. */
#include "tgl_album.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static void check(const int *w, const int *h, int n, int width)
{
    tgl_tile t[TGL_ALBUM_TILES];
    int total = tgl_album_layout(w, h, n, width, 2, t), i, row = 0;
    CHECK(total > 0 && total <= width * 3 / 2 + 2 * TGL_ALBUM_TILES);
    for (i = 0; i < n; i++) {
        CHECK(t[i].w > 0 && t[i].h > 0 && t[i].x >= 0 && t[i].x + t[i].w <= width && t[i].y >= 0 && t[i].y + t[i].h <= total);
        if (i == 0) CHECK(t[i].x == 0 && t[i].y == 0);
        else if (t[i].x == 0) {                              /* a new row: the one before filled the width */
            CHECK(t[i - 1].x + t[i - 1].w == width && t[i].y == t[i - 1].y + t[i - 1].h + 2 && row <= 3);
            row = 0;
        } else {
            CHECK(t[i].y == t[i - 1].y && t[i].h == t[i - 1].h && t[i].x == t[i - 1].x + t[i - 1].w + 2);
        }
        row++;
    }
    CHECK(t[n - 1].x + t[n - 1].w == width && t[n - 1].y + t[n - 1].h == total && row <= 3);
}

int main(void)
{
    static const int sides[] = { 0, 1, 90, 320, 1280, 4000, 100000 };
    int w[TGL_ALBUM_TILES], h[TGL_ALBUM_TILES], n, round, i;
    tgl_tile t[TGL_ALBUM_TILES];
    unsigned seed = 1;
    for (n = 1; n <= TGL_ALBUM_TILES; n++)
        for (round = 0; round < 400; round++) {
            for (i = 0; i < n; i++) {
                seed = seed * 1103515245u + 12345u; w[i] = sides[(seed >> 8) % 7];
                seed = seed * 1103515245u + 12345u; h[i] = sides[(seed >> 8) % 7];
            }
            check(w, h, n, round & 1 ? 250 : 120 + round);
        }
    CHECK(tgl_album_layout(w, h, 0, 250, 2, t) == 0 && tgl_album_layout(w, h, 11, 250, 2, t) == 0);
    CHECK(tgl_album_layout(w, h, 2, 10, 2, t) == 0 && tgl_album_layout(NULL, h, 2, 250, 2, t) == 0);
    for (i = 0; i < 2; i++) w[i] = h[i] = 100;
    CHECK(tgl_album_layout(w, h, 2, 250, 2, t) == 124 && t[0].w == 124 && t[1].x == 126);
    printf("album: ok\n");
    return 0;
}
