/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests of the iPad layout arithmetic (core/tgl_layout.c) at the two iPad sizes: 768x1024 and 1024x768. */
#include <stdio.h>

#include "tgl_layout.h"

static int failures;

#define CHECK(x) do { if (!(x)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)

static void split_at(int width, int detail_w)
{
    tgl_split s = tgl_layout_split(width);
    CHECK(s.master_w == 320);
    CHECK(s.divider_x == 320 && s.divider_w == 1);
    CHECK(s.detail_x == 321 && s.detail_w == detail_w);
    CHECK(s.detail_x + s.detail_w == width);
}

static void strip_inside(int orientation, int length)
{
    tgl_strip s = tgl_layout_top_strip(orientation, 768, 1024);
    int turned = s.quarters & 1, w = turned ? 20 : s.length, h = turned ? s.length : 20;
    CHECK(s.length == length);
    CHECK(s.center_x - w / 2 >= 0 && s.center_x + w / 2 <= 768);
    CHECK(s.center_y - h / 2 >= 0 && s.center_y + h / 2 <= 1024);
}

int main(void)
{
    tgl_split narrow;
    tgl_strip s;

    split_at(768, 447);                                   /* portrait: both columns, the chat still wider than a phone */
    split_at(1024, 703);                                  /* landscape */
    narrow = tgl_layout_split(300);
    CHECK(narrow.master_w == 300 && narrow.detail_w == 0 && narrow.divider_w == 0);
    CHECK(tgl_layout_split(-1).detail_w == 0);

    /* portrait, the status bar taken off: keyboard 264 high docked at the bottom */
    CHECK(tgl_layout_keyboard_overlap(960, 696, 960) == 264);
    /* landscape: 352 high */
    CHECK(tgl_layout_keyboard_overlap(704, 352, 704) == 352);
    CHECK(tgl_layout_keyboard_overlap(960, 960, 1224) == 0);        /* hidden below the screen */
    CHECK(tgl_layout_keyboard_overlap(960, 300, 564) == 0);         /* floating */
    CHECK(tgl_layout_keyboard_overlap(960, 0, 0) == 0);             /* no frame while dragged */
    CHECK(tgl_layout_keyboard_overlap(300, -40, 300) == 300);       /* never more than the view */

    s = tgl_layout_top_strip(1, 768, 1024);
    CHECK(s.center_x == 384 && s.center_y == 10 && s.quarters == 0);
    s = tgl_layout_top_strip(2, 768, 1024);
    CHECK(s.center_x == 384 && s.center_y == 1014 && s.quarters == 2);
    s = tgl_layout_top_strip(3, 768, 1024);
    CHECK(s.center_x == 758 && s.center_y == 512 && s.quarters == 1);
    s = tgl_layout_top_strip(4, 768, 1024);
    CHECK(s.center_x == 10 && s.center_y == 512 && s.quarters == 3);
    strip_inside(1, 768);
    strip_inside(2, 768);
    strip_inside(3, 1024);
    strip_inside(4, 1024);

    if (failures) return 1;
    printf("layout: all tests passed\n");
    return 0;
}
