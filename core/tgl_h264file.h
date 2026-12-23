/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The H.264 pictures of an MP4 / MOV file that is still being written: the media data box has no size yet and there is no
 * index, so the NAL units (4-byte lengths) are followed one by one. The file may end anywhere at any moment, and space not yet
 * written may read as zeros; both just mean "not yet". One slice per picture is assumed (what the system writer makes). */
#ifndef TGL_H264FILE_H
#define TGL_H264FILE_H
#include <stddef.h>
#include <stdint.h>

#define TGL_H264FILE_MAX_NAL (300 * 1024)

typedef struct { int in_mdat; uint32_t skip; } tgl_mdat;      /* starts as zeros */

/* p, n: the bytes of the file not yet consumed. *used: how many may be dropped now.
 * 1: *unit is the next picture (its slice with the 4-byte length, pointing into p, counted in *used); 0: more bytes are needed;
 * -1: this is not such a file. SEI and other units that are not pictures are consumed silently. */
int tgl_mdat_next(tgl_mdat *s, const uint8_t *p, size_t n, size_t *used, const uint8_t **unit, size_t *unit_n);
#endif
