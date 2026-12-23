/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* tgl_layout.c: see tgl_layout.h. */
#include "tgl_layout.h"

tgl_split tgl_layout_split(int width)
{
    tgl_split s;
    if (width < 0) width = 0;
    s.master_w = width < TGL_LAYOUT_MASTER_WIDTH ? width : TGL_LAYOUT_MASTER_WIDTH;
    s.divider_x = s.master_w;
    s.divider_w = width > s.master_w ? TGL_LAYOUT_DIVIDER : 0;
    s.detail_x = s.divider_x + s.divider_w;
    s.detail_w = width - s.detail_x;
    return s;
}

int tgl_layout_keyboard_overlap(int view_h, int kb_top, int kb_bottom)
{
    int overlap;
    if (kb_bottom <= kb_top || kb_bottom < view_h - 1) return 0;       /* empty (while dragged) or floating */
    overlap = view_h - kb_top;
    if (overlap < 0) return 0;
    return overlap > view_h ? view_h : overlap;
}

tgl_strip tgl_layout_top_strip(int orientation, int screen_w, int screen_h)
{
    const int half = TGL_LAYOUT_STATUS_HEIGHT / 2;
    tgl_strip s;
    switch (orientation) {
    case 2:                                                      /* upside down */
        s.center_x = screen_w / 2; s.center_y = screen_h - half; s.length = screen_w; s.quarters = 2;
        break;
    case 3:                                                      /* landscape right: the visual top is the right edge */
        s.center_x = screen_w - half; s.center_y = screen_h / 2; s.length = screen_h; s.quarters = 1;
        break;
    case 4:                                                      /* landscape left: the left edge */
        s.center_x = half; s.center_y = screen_h / 2; s.length = screen_h; s.quarters = 3;
        break;
    default:
        s.center_x = screen_w / 2; s.center_y = half; s.length = screen_w; s.quarters = 0;
        break;
    }
    return s;
}
