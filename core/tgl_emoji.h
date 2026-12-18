/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* tgl_emoji.h: splits text into emoji clusters and says how each can be shown on iOS 6.
 *
 * Why: Apple Color Emoji on iOS 6 draws the Unicode 6.0 era set only. Skin tones, ZWJ sequences, newer flags and
 * everything after Unicode 7 show as empty boxes. This module finds the clusters (UTS #51: ZWJ, modifiers, VS16, tags,
 * flags, keycaps) and classifies them; the UI draws the ones that need it from Twemoji atlases.
 * Pure C99, no allocation, no globals: safe on any thread, testable on the host.
 * The tables come from Unicode 17.0.0 data and Twemoji 17.0.3 (see docs/EMOJI.md). */
#ifndef TGL_EMOJI_H
#define TGL_EMOJI_H

#include <stddef.h>
#include <stdint.h>

/* Image atlas geometry: 16 x 16 cells per page; page files are emoji{20,40}_NNN.png. */
#define TGL_EMOJI_ATLAS_COLS 16
#define TGL_EMOJI_ATLAS_ROWS 16

typedef enum {
    TGL_EMOJI_NATIVE = 0,      /* iOS 6 draws it as it is */
    TGL_EMOJI_SIMPLIFIED = 1,  /* no image for the whole cluster: show only the first `keep` units (see below) */
    TGL_EMOJI_IMAGE = 2        /* draw page/cell of the atlas */
} tgl_emoji_class;

enum {
    TGL_EMOJI_F_HAS_IMAGE = 1,      /* page and cell are valid (IMAGE, or SIMPLIFIED whose kept part is an image) */
    TGL_EMOJI_F_PROBE = 2,          /* a single emoji iOS 6 might have: ask the font first, use the image if it has no glyph */
    TGL_EMOJI_F_NATIVE_PREFIX = 4   /* SIMPLIFIED and the kept part is drawn by the system font */
};

typedef struct {
    uint32_t off, len;   /* span of the cluster in the input, in units (bytes for UTF-8, 16 bit units for UTF-16) */
    uint32_t keep;       /* units of the span that are shown: == len, except SIMPLIFIED (a prefix of the span) */
    uint16_t page;       /* atlas page, valid with F_HAS_IMAGE */
    uint8_t cell;        /* cell in the page: column = cell % 16, row = cell / 16 */
    uint8_t cls;         /* tgl_emoji_class */
    uint8_t flags;       /* TGL_EMOJI_F_* */
    uint8_t reserved[3];
} tgl_emoji_cluster;

/* Finds the emoji clusters of the text, in order. Plain text between them is not reported. Writes at most `max`
 * clusters and returns how many; *more (optional) is set to 1 when the text has further clusters.
 * Invalid UTF-8 / lone surrogates are treated as one non-emoji character each; the call never reads outside the
 * buffer and never fails. Cost is linear in the length. */
size_t tgl_emoji_scan_utf8(const char *s, size_t n, tgl_emoji_cluster *out, size_t max, int *more);
size_t tgl_emoji_scan_utf16(const uint16_t *s, size_t n, tgl_emoji_cluster *out, size_t max, int *more);

/* Number of atlas pages and indexed images in the generated tables. */
unsigned tgl_emoji_page_count(void);
unsigned tgl_emoji_image_count(void);

#endif
