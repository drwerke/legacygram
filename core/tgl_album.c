/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The mosaic of an album, see tgl_album.h. */
#include "tgl_album.h"

/* Width over height in thousandths, kept inside what a tile can show without cropping most of the picture. */
static long aspect(int w, int h)
{
    long long a = w > 0 && h > 0 ? (long long)w * 1000 / h : 1000;
    return a < 500 ? 500 : a > 2200 ? 2200 : (long)a;
}

int tgl_album_layout(const int *w, const int *h, int n, int width, int gap, tgl_tile *out)
{
    long a[TGL_ALBUM_TILES];
    long best = -1;
    unsigned cut, chosen = 0;
    int i, target, max_h, min_row, y, total, done;
    if (!w || !h || !out || n < 1 || n > TGL_ALBUM_TILES || width < 60 || width > 4096 || gap < 0 || gap > 16)
        return 0;
    for (i = 0; i < n; i++)
        a[i] = aspect(w[i], h[i]);
    target = n == 1 ? width : n == 2 ? width * 3 / 5 : n <= 4 ? width : width * 6 / 5;
    max_h = width * 3 / 2;
    min_row = width / 4;
    /* bit i of cut: a row ends after picture i. Ten pictures are 512 choices, cheap even for the oldest device. */
    for (cut = 0; cut < (1u << (n - 1)); cut++) {
        long score = 0, sum = 0;
        int k = 0, height = -gap, bad = 0;
        for (i = 0; i < n; i++) {
            sum += a[i];
            k++;
            if (i == n - 1 || (cut >> i & 1)) {
                int row = (int)((long)(width - gap * (k - 1)) * 1000 / sum);
                if (k > 3) { bad = 1; break; }
                if (row < min_row) score += (long)(min_row - row) * 8;
                height += row + gap;
                sum = 0;
                k = 0;
            }
        }
        if (bad)
            continue;
        score += height > target ? height - target : target - height;
        if (best < 0 || score < best) {
            best = score;
            chosen = cut;
        }
    }
    /* the natural height of the chosen rows; a mosaic that would be too tall is squeezed */
    total = -gap;
    {
        long sum = 0;
        int k = 0;
        for (i = 0; i < n; i++) {
            sum += a[i];
            k++;
            if (i == n - 1 || (chosen >> i & 1)) {
                total += (int)((long)(width - gap * (k - 1)) * 1000 / sum) + gap;
                sum = 0;
                k = 0;
            }
        }
    }
    y = 0;
    done = 0;
    while (done < n) {
        long sum = 0;
        int k = 0, row, x = 0, j;
        for (j = done; j < n; j++) {
            sum += a[j];
            k++;
            if (j == n - 1 || (chosen >> j & 1))
                break;
        }
        row = (int)((long)(width - gap * (k - 1)) * 1000 / sum);
        if (total > max_h)
            row = (int)((long)row * max_h / total);
        if (row > max_h) row = max_h;
        if (row < 1) row = 1;
        for (j = done; j < done + k; j++) {
            int tw = j == done + k - 1 ? width - x : (int)((long)(width - gap * (k - 1)) * a[j] / sum);
            out[j].x = x; out[j].y = y; out[j].w = tw; out[j].h = row;
            x += tw + gap;
        }
        y += row + gap;
        done += k;
    }
    return y - gap;
}
