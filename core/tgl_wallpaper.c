/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* tgl_wallpaper.c (see tgl_wallpaper.h). Colours and patterns are our own. */
#include "tgl_wallpaper.h"

#include <stddef.h>
#include <string.h>

#include "tgl_layout.h"

#define TGL_WALL_NAV_HEIGHT 44

static const tgl_wall walls[] = {
    { "default",  TGL_WALL_PATTERN,  0xC5D4E5, 0xC5D4E5, "TGLWallpaper" },
    { "sky",      TGL_WALL_COLOR,    0xCBDDEF, 0xCBDDEF, NULL },
    { "sand",     TGL_WALL_COLOR,    0xE9DFC9, 0xE9DFC9, NULL },
    { "mint",     TGL_WALL_COLOR,    0xCDE5D5, 0xCDE5D5, NULL },
    { "graphite", TGL_WALL_COLOR,    0x2F343D, 0x2F343D, NULL },
    { "dawn",     TGL_WALL_GRADIENT, 0xF7D9C4, 0xB9B4DA, NULL },
    { "lagoon",   TGL_WALL_GRADIENT, 0xBFE6E4, 0x4F8FB8, NULL },
    { "dusk",     TGL_WALL_GRADIENT, 0x233158, 0x6E4468, NULL },
    { "waves",    TGL_WALL_PATTERN,  0x9CC3DA, 0x9CC3DA, "TGLPatternWaves" },
    { "honey",    TGL_WALL_PATTERN,  0xEBD7A4, 0xEBD7A4, "TGLPatternHoney" },
    { "linen",    TGL_WALL_PATTERN,  0xC3C9BB, 0xC3C9BB, "TGLPatternLinen" },
    { "night",    TGL_WALL_PATTERN,  0x1C2438, 0x1C2438, "TGLPatternNight" },
};

int tgl_wallpaper_count(void) { return (int)(sizeof walls / sizeof walls[0]); }

const tgl_wall *tgl_wallpaper_at(int index)
{
    return &walls[index >= 0 && index < tgl_wallpaper_count() ? index : 0];
}

int tgl_wallpaper_find(const char *id)
{
    int i;
    if (!id) return -1;
    for (i = 0; i < tgl_wallpaper_count(); i++)
        if (strcmp(walls[i].id, id) == 0) return i;
    return -1;
}

double tgl_wallpaper_luma(unsigned rgb)
{
    return (0.299 * ((rgb >> 16) & 255) + 0.587 * ((rgb >> 8) & 255) + 0.114 * (rgb & 255)) / 255.0;
}

int tgl_wallpaper_is_dark(double luma) { return luma < 0.45; }

double tgl_wallpaper_pill_alpha(const char *id) { return tgl_wallpaper_find(id) == 0 ? 0.42 : 0.62; }

tgl_wall_size tgl_wallpaper_view_size(int short_side, int long_side, int pad, int landscape)
{
    tgl_wall_size s;
    int screen_w = landscape ? long_side : short_side, screen_h = landscape ? short_side : long_side;
    s.w = pad ? tgl_layout_split(screen_w).detail_w : screen_w;
    s.h = screen_h - TGL_LAYOUT_STATUS_HEIGHT - TGL_WALL_NAV_HEIGHT;
    if (s.w < 1) s.w = 1;
    if (s.h < 1) s.h = 1;
    return s;
}

tgl_wall_size tgl_wallpaper_canvas(int short_side, int long_side, int pad)
{
    tgl_wall_size a = tgl_wallpaper_view_size(short_side, long_side, pad, 0);
    if (pad) {                                                /* the phone interface is portrait only */
        tgl_wall_size b = tgl_wallpaper_view_size(short_side, long_side, pad, 1);
        if (b.w > a.w) a.w = b.w;
        if (b.h > a.h) a.h = b.h;
    }
    return a;
}

tgl_wall_rect tgl_wallpaper_fill(double src_w, double src_h, double dst_w, double dst_h)
{
    tgl_wall_rect r = { 0, 0, 0, 0 };
    double kx, ky, k;
    if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return r;
    kx = dst_w / src_w;
    ky = dst_h / src_h;
    k = kx > ky ? kx : ky;
    r.w = src_w * k;
    r.h = src_h * k;
    r.x = (dst_w - r.w) / 2;
    r.y = (dst_h - r.h) / 2;
    return r;
}

int tgl_wallpaper_decode_max(int src_w, int src_h, int exif, int dst_w, int dst_h)
{
    int longest, cap, want;
    tgl_wall_rect r;
    double side;
    if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return 0;
    if (exif >= 5 && exif <= 8) { int t = src_w; src_w = src_h; src_h = t; }
    longest = src_w > src_h ? src_w : src_h;
    cap = 2 * (dst_w > dst_h ? dst_w : dst_h);
    r = tgl_wallpaper_fill(src_w, src_h, dst_w, dst_h);
    side = r.w > r.h ? r.w : r.h;
    if (side > cap) side = cap;
    want = (int)side;
    if (want < side) want++;                                  /* round up: a pixel short would leave an edge uncovered */
    return want < longest ? want : longest;
}
