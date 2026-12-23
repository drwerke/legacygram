/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* tgl_wallpaper: the choice and geometry logic of the chat background, kept out of UIKit so that it can be tested on the host.
 * The table of built-in backgrounds is also read by ios/tools/make_preview.py: keep one entry per line. No allocation, no state. */
#ifndef TGL_WALLPAPER_H
#define TGL_WALLPAPER_H

#define TGL_WALLPAPER_PHOTO "photo"       /* the id of the user's own picture; not in the table */

typedef enum { TGL_WALL_COLOR = 0, TGL_WALL_GRADIENT, TGL_WALL_PATTERN } tgl_wall_kind;

typedef struct {
    const char *id;                       /* what is stored in the preferences: never rename one */
    tgl_wall_kind kind;
    unsigned top, bottom;                 /* 0xRRGGBB; a pattern carries its average colour in both */
    const char *tile;                     /* bundle image of a pattern, else NULL */
} tgl_wall;

int tgl_wallpaper_count(void);
const tgl_wall *tgl_wallpaper_at(int index);                 /* index 0 is the default; out of range gives it too */
int tgl_wallpaper_find(const char *id);                      /* -1: unknown (also NULL and the photo) */

/* Average lightness 0..1, and whether text and spinners drawn on it must be light. */
double tgl_wallpaper_luma(unsigned rgb);
int tgl_wallpaper_is_dark(double luma);
/* Opacity of the dark pill behind the dates and service lines. The default background keeps the original one; anything the
 * user picked (which may be white or busy) gets a denser pill, so that the white text stays readable. */
double tgl_wallpaper_pill_alpha(const char *id);

typedef struct { int w, h; } tgl_wall_size;
typedef struct { double x, y, w, h; } tgl_wall_rect;

/* The area of a conversation in points (below status and navigation bar, input bar included). short_side and long_side are
 * the sides of the screen; on the iPad it is the right column, in the given orientation. */
tgl_wall_size tgl_wallpaper_view_size(int short_side, int long_side, int pad, int landscape);
/* The stored picture: it covers the view in every orientation the device has, so showing it is a centred cut, never a scaling. */
tgl_wall_size tgl_wallpaper_canvas(int short_side, int long_side, int pad);
/* Where to draw a src picture so that it covers dst completely, centred, keeping its proportions (aspect fill). */
tgl_wall_rect tgl_wallpaper_fill(double src_w, double src_h, double dst_w, double dst_h);
/* The longest side to ask the decoder for, so that the picture still covers dst. exif is the stored orientation (5..8 swap
 * the sides). Never above the original, and bounded for panoramas (which are then enlarged a little). 0: not a picture. */
int tgl_wallpaper_decode_max(int src_w, int src_h, int exif, int dst_w, int dst_h);

#endif
