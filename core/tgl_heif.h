/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The part of the HEIF container (ISO/IEC 23008-12) needed to show a HEIC picture: the primary item, its tiles when it is a grid,
 * the HEVC configuration of each, size, rotation, mirror and colour. Everything read here comes from a stranger: every length and
 * offset is checked against the file, counts are capped, nothing is allocated from an announced size.
 * Pure C, no decoder: tgl_heic.h turns the result into pixels. */
#ifndef TGL_HEIF_H
#define TGL_HEIF_H
#include <stddef.h>
#include <stdint.h>

#define TGL_HEIF_MAX_TILES     256
#define TGL_HEIF_MAX_SIDE      16384
#define TGL_HEIF_MAX_PIXELS    (64 * 1000 * 1000)     /* a grid: 48 MP cameras fit */
#define TGL_HEIF_MAX_SINGLE    (4096 * 3072 + 65536)  /* one coded picture is held whole by the decoder: 12.6 MP at most */
#define TGL_HEIF_MAX_TILE      (2048 * 2048)

typedef struct { const uint8_t *p; size_t n; } tgl_heif_span;   /* points into the caller's file */

typedef struct {
    int width, height;              /* of the assembled picture BEFORE rotation and mirror */
    int crop_x, crop_y, crop_w, crop_h;     /* the part of it that is shown (clap), else all of it */
    int tile_w, tile_h, cols, rows; /* a single picture: 1 x 1 with tile = picture */
    int ntiles;
    tgl_heif_span data[TGL_HEIF_MAX_TILES];     /* raster order: the length-prefixed HEVC NAL units of each tile */
    tgl_heif_span config;                       /* the hvcC record, the same for every tile */
    /* To show the picture: first mirror (if mirror_first), else rotate then mirror. rotation: 0..3 quarter turns ANTICLOCKWISE
     * (irot). mirror: 0 none, 1 left-right (imir axis bit 1), 2 top-bottom (axis bit 0). Both as libheif reads these boxes. A clap
     * that comes before them (the usual order) is applied to the assembled picture. */
    int rotation, mirror, mirror_first;
    int has_nclx, matrix, full_range;           /* from the colr box, when it is of type nclx */
} tgl_heif;

/* 1 when the bytes start like a HEIF file with HEVC pictures (ftyp brand); says nothing about the rest. */
int tgl_heif_sniff(const uint8_t *file, size_t n);
/* TGL_OK; TGL_ERR_PROTO: not a well formed file; TGL_ERR_UNSUPPORTED: a kind of picture we do not show (another codec, overlay,
 * too large). `out` points into `file`. */
int tgl_heif_parse(const uint8_t *file, size_t n, tgl_heif *out);
#endif
