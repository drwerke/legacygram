/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests of the chat background logic (core/tgl_wallpaper.c). */
#include <stdio.h>
#include <string.h>

#include "tgl_wallpaper.h"

static int failures;

#define CHECK(x) do { if (!(x)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

static void table(void)
{
    int i, j;
    CHECK(tgl_wallpaper_count() >= 8);
    CHECK(strcmp(tgl_wallpaper_at(0)->id, "default") == 0);
    CHECK(tgl_wallpaper_at(-1) == tgl_wallpaper_at(0));
    CHECK(tgl_wallpaper_at(1000) == tgl_wallpaper_at(0));
    for (i = 0; i < tgl_wallpaper_count(); i++) {
        const tgl_wall *w = tgl_wallpaper_at(i);
        CHECK(tgl_wallpaper_find(w->id) == i);
        CHECK((w->kind == TGL_WALL_PATTERN) == (w->tile != NULL));
        CHECK(strcmp(w->id, TGL_WALLPAPER_PHOTO) != 0);
        for (j = 0; j < i; j++) CHECK(strcmp(w->id, tgl_wallpaper_at(j)->id) != 0);
    }
    CHECK(tgl_wallpaper_find(NULL) == -1);
    CHECK(tgl_wallpaper_find("nope") == -1);
    CHECK(tgl_wallpaper_find(TGL_WALLPAPER_PHOTO) == -1);
}

static void looks(void)
{
    CHECK(tgl_wallpaper_is_dark(tgl_wallpaper_luma(0x000000)));
    CHECK(!tgl_wallpaper_is_dark(tgl_wallpaper_luma(0xFFFFFF)));
    CHECK(tgl_wallpaper_pill_alpha("default") < tgl_wallpaper_pill_alpha("sand"));
    CHECK(tgl_wallpaper_pill_alpha(TGL_WALLPAPER_PHOTO) == tgl_wallpaper_pill_alpha("sand"));
}

static void sizes(void)
{
    tgl_wall_size s = tgl_wallpaper_canvas(320, 480, 0);
    CHECK(s.w == 320 && s.h == 416);
    s = tgl_wallpaper_canvas(320, 568, 0);
    CHECK(s.w == 320 && s.h == 504);
    s = tgl_wallpaper_view_size(768, 1024, 1, 0);
    CHECK(s.w == 447 && s.h == 960);
    s = tgl_wallpaper_view_size(768, 1024, 1, 1);
    CHECK(s.w == 703 && s.h == 704);
    s = tgl_wallpaper_canvas(768, 1024, 1);
    CHECK(s.w == 703 && s.h == 960);
}

static int covers(tgl_wall_rect r, double w, double h)
{
    return r.x <= 1e-9 && r.y <= 1e-9 && r.x + r.w >= w - 1e-9 && r.y + r.h >= h - 1e-9;
}

static void geometry(void)
{
    static const int src[][2] = { { 2448, 3264 }, { 3264, 2448 }, { 640, 832 }, { 100, 100 }, { 10800, 2332 }, { 1, 5000 } };
    tgl_wall_rect r = tgl_wallpaper_fill(200, 100, 100, 100);
    unsigned i;
    CHECK(r.w == 200 && r.h == 100 && r.x == -50 && r.y == 0);
    CHECK(tgl_wallpaper_fill(0, 1, 1, 1).w == 0);
    for (i = 0; i < sizeof src / sizeof src[0]; i++) {
        int w = src[i][0], h = src[i][1], longest = w > h ? w : h;
        int m = tgl_wallpaper_decode_max(w, h, 1, 640, 832);
        CHECK(covers(tgl_wallpaper_fill(w, h, 640, 832), 640, 832));
        CHECK(m > 0 && m <= longest && m <= 1664);
    }
    CHECK(tgl_wallpaper_decode_max(3264, 2448, 1, 640, 832) == 1110);       /* 832 high: 1109.3 wide */
    CHECK(tgl_wallpaper_decode_max(3264, 2448, 6, 640, 832) == 854);        /* turned upright: 640 wide, 853.3 high */
    CHECK(tgl_wallpaper_decode_max(100, 100, 1, 640, 832) == 100);          /* never above the original */
    CHECK(tgl_wallpaper_decode_max(10800, 2332, 1, 640, 832) == 1664);      /* panorama: bounded */
    CHECK(tgl_wallpaper_decode_max(0, 10, 1, 640, 832) == 0);
}

int main(void)
{
    table();
    looks();
    sizes();
    geometry();
    if (failures) { printf("%d failures\n", failures); return 1; }
    printf("test_wallpaper: ok\n");
    return 0;
}
