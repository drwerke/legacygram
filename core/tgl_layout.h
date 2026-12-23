/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* tgl_layout: the screen arithmetic of the iPad interface, kept out of UIKit so that it can be tested on the host.
 * All values are points. No allocation, no state. */
#ifndef TGL_LAYOUT_H
#define TGL_LAYOUT_H

#define TGL_LAYOUT_MASTER_WIDTH 320       /* the lists keep the width of a phone: their cells are drawn for it */
#define TGL_LAYOUT_DIVIDER 1
#define TGL_LAYOUT_STATUS_HEIGHT 20

typedef struct {
    int master_w;                         /* left column, from x = 0 */
    int divider_x, divider_w;
    int detail_x, detail_w;               /* right column, to the right edge */
} tgl_split;

/* The two columns for a container `width` points wide. */
tgl_split tgl_layout_split(int width);

/* How much of a view `view_h` high the keyboard covers from below, given the keyboard's top and bottom in that view's
 * coordinates. An iPad keyboard that is floating or split (its bottom does not reach the view's) covers nothing that
 * the input bar should move for. */
int tgl_layout_keyboard_overlap(int view_h, int kb_top, int kb_bottom);

/* Where a strip along the visual top of the screen lies for a view attached straight to the window, whose coordinates do
 * not rotate with the interface (iOS 6). orientation: the UIInterfaceOrientation value (1 portrait, 2 upside down,
 * 3 landscape right, 4 landscape left); screen_w, screen_h: the portrait screen. The view gets bounds length x
 * TGL_LAYOUT_STATUS_HEIGHT, the given centre, and a rotation of `quarters` quarter turns clockwise. */
typedef struct {
    int center_x, center_y, length, quarters;
} tgl_strip;

tgl_strip tgl_layout_top_strip(int orientation, int screen_w, int screen_h);

#endif
