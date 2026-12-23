/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The mosaic of an album: rows of one to three pictures that fill the width exactly. Pure arithmetic, safe from any thread. */
#ifndef TGL_ALBUM_H
#define TGL_ALBUM_H

#define TGL_ALBUM_TILES 10

typedef struct { int x, y, w, h; } tgl_tile;

/* n (1..TGL_ALBUM_TILES) pictures of w[i] x h[i] pixels (0 = unknown: square) laid out in `width` points with `gap` between them.
 * Each row keeps the order; pictures are meant to be drawn filling their tile (cropped a little). out[i] gets the tile of
 * picture i; returns the total height, 0 for arguments out of range. */
int tgl_album_layout(const int *w, const int *h, int n, int width, int gap, tgl_tile *out);
#endif
