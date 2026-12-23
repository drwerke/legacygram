#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Legacygram image assets, drawn from scratch with PIL (our own artwork, nothing from Telegram).

Look: iOS 6 (2013): glossy blue navigation bar, pointed back button, glossy buttons, grouped field panel.
Nav bar colours were measured on a reference screenshot of the 2013 client (see NAV_* below).
Shapes are drawn 4x supersampled and box-downscaled; output is deterministic.
Usage: make_assets.py [OUTPUT_DIR]   (default: ios/Resources next to this script's parent)
Naming: TGLxxx.png (1x) + TGLxxx@2x.png; Icon*/Emblem/Default* follow the iOS conventions.
Stretchable images are only ever stretched by TGLTheme.m with the cap insets documented there.
Needs: Python 3, Pillow, numpy (builders of the app do NOT need them: the PNGs are committed)."""
import math
import os
import sys

import numpy as np
from PIL import Image, ImageChops, ImageDraw

SS = 4  # supersampling factor

# Measured on the reference nav bar (44 pt): highlight row, gradient top -> bottom, bottom edge row.
NAV_HIGHLIGHT = (128, 150, 173)
NAV_TOP = (110, 144, 177)
NAV_BOTTOM = (65, 103, 141)
NAV_EDGE = (58, 88, 120)
NAV_BORDER = (34, 62, 98)      # dark outline of bar buttons
BG = (220, 227, 236)           # light blue-grey screen background


# ---------------------------------------------------------------- helpers
def vgrad(w, h, stops):
    """RGBA image of size w x h with a vertical gradient; stops = [(pos 0..1, (r, g, b[, a]))]."""
    ys = (np.arange(h) + 0.5) / h
    cols = [tuple(c) + (255,) * (4 - len(c)) for _, c in stops]
    pos = [p for p, _ in stops]
    arr = np.stack([np.interp(ys, pos, [c[i] for c in cols]) for i in range(4)], axis=1)
    arr = np.repeat(arr[:, None, :], w, axis=1)
    return Image.fromarray(np.round(arr).astype('uint8'), 'RGBA').copy()


def solid(w, h, rgba):
    return Image.new('RGBA', (w, h), tuple(rgba) + (255,) * (4 - len(rgba)))


def lmask(W, H):
    return Image.new('L', (W, H), 0)


def paint(dst, color, mask, alpha=1.0):
    """Composite a flat colour (or an RGBA image) through an L mask onto dst (RGBA), in place."""
    if alpha != 1.0:
        mask = mask.point(lambda v: int(v * alpha + 0.5))
    src = color if isinstance(color, Image.Image) else solid(dst.width, dst.height, color)
    layer = Image.new('RGBA', dst.size, (0, 0, 0, 0))
    layer.paste(src, (0, 0), mask)
    dst.alpha_composite(layer)


def shift(mask, dx, dy):
    out = lmask(*mask.size)
    out.paste(mask, (dx, dy))
    return out


def down(img, w, h):
    """Box-downscale (premultiplied internally by PIL for RGBA)."""
    return img.resize((w, h), Image.BOX)


def mul(c, f):
    return tuple(max(0, min(255, int(round(v * f)))) for v in c)


def mix(a, b, t):
    return tuple(int(round(a[i] * (1 - t) + b[i] * t)) for i in range(3))


def save(img, outdir, name, scale, ext=''):
    suffix = '@2x' if scale == 2 else ''
    path = os.path.join(outdir, name + suffix + ext + '.png')
    img.save(path, optimize=True)


# ---------------------------------------------------------------- navigation bar
def navbar(h_pt, scale):
    """44 pt (or 32 pt landscape) bar background, 4 pt wide, tileable/stretchable horizontally."""
    h = h_pt * scale
    stops = [(0, NAV_TOP), (1, NAV_BOTTOM)]
    img = vgrad(4 * scale, h, stops)
    px = img.load()
    for x in range(img.width):
        px[x, 0] = NAV_HIGHLIGHT + (255,)
        px[x, h - 1] = NAV_EDGE + (255,)
    return img


def navshadow(scale):
    """3 pt soft shadow below the bar (UINavigationBar shadowImage), 2 pt wide."""
    h = 3 * scale
    ys = (np.arange(h) + 0.5) / h
    a = (0.38 * (1 - ys) ** 1.6) * 255
    arr = np.zeros((h, 2 * scale, 4), 'uint8')
    arr[..., 3] = np.round(a)[:, None]
    return Image.fromarray(arr, 'RGBA')


# ---------------------------------------------------------------- glossy shapes
def body_mask(W, H, K, w, h, inset, radius, kind, tip):
    """Mask of the button body inset by `inset` pt. kind 'rr' rounded rect or 'back' (pointed left)."""
    m = lmask(W, H)
    d = ImageDraw.Draw(m)
    x0, y0, x1, y1 = inset, inset, w - inset, h - inset
    r = max(radius - inset, 0.5)
    if kind == 'rr':
        d.rounded_rectangle([x0 * K, y0 * K, x1 * K - 1, y1 * K - 1], r * K, fill=255)
    else:
        p = tip - 2
        d.rounded_rectangle([p * K, y0 * K, x1 * K - 1, y1 * K - 1], r * K, fill=255)
        d.rectangle([p * K, y0 * K, (p + r + 1) * K, y1 * K - 1], fill=255)   # square left corners
        mid = (h - 0) / 2.0
        k = inset * 1.5
        d.polygon([(k * K, mid * K), ((p + 0.5) * K, y0 * K), ((p + 0.5) * K, y1 * K)], fill=255)
    return m


def glossy(w, h, scale, stops, border, radius, hl_alpha=0.35, shadow=True, kind='rr', tip=0.0,
           inner_shadow=None):
    """Draw a button image of w x h pt. If shadow, the bottom 1 pt carries a white drop shadow."""
    K = scale * SS
    W, H = int(w * K), int(h * K)
    hb = h - 1 if shadow else h          # body height in pt
    img = Image.new('RGBA', (W, H), (0, 0, 0, 0))
    if shadow:
        sh = body_mask(W, H, K, w, hb, 0, radius, kind, tip)
        paint(img, (255, 255, 255), shift(sh, 0, K), 0.55)
    outer = body_mask(W, H, K, w, hb, 0, radius, kind, tip)
    inner = body_mask(W, H, K, w, hb, 1, radius, kind, tip)
    paint(img, border, outer)
    grad = vgrad(W, int(hb * K), stops)
    full = Image.new('RGBA', (W, H), (0, 0, 0, 0))
    full.paste(grad, (0, 0))
    paint(img, full, inner)
    if hl_alpha > 0:        # 1 pt inner top highlight
        hl = ImageChops.subtract(inner, shift(inner, 0, K))
        paint(img, (255, 255, 255), hl, hl_alpha)
    if inner_shadow:        # pressed: dark inner top shadow
        sd = ImageChops.subtract(inner, shift(inner, 0, 3 * K))
        paint(img, (0, 0, 0), sd, inner_shadow)
    return down(img, w * scale, h * scale)


BAR_BTN = dict(top=(80, 120, 164), mid=(62, 102, 150), bot=(48, 88, 134))
DONE_BTN = dict(top=(112, 164, 226), mid=(54, 118, 207), bot=(30, 92, 190))


def bar_button_stops(colors, pressed):
    t, m, b = colors['top'], colors['mid'], colors['bot']
    if pressed:
        t, m, b = mul(t, 0.85), mul(m, 0.85), mul(b, 0.87)
    return [(0, t), (0.5, m), (1, b)]


def bar_buttons(outdir):
    for scale in (1, 2):
        for land, h in ((False, 30), (True, 24)):
            suf = 'Landscape' if land else ''
            r = 5 if not land else 4
            for pressed in (False, True):
                p = 'Pressed' if pressed else ''
                for style, colors, border in (('', BAR_BTN, NAV_BORDER), ('Done', DONE_BTN, (20, 52, 110))):
                    # plain bar button: width 2*cap+1 with cap 6
                    img = glossy(13, h, scale, bar_button_stops(colors, pressed), border, r,
                                 hl_alpha=0.22 if not pressed else 0.0,
                                 inner_shadow=0.35 if pressed else None)
                    save(img, outdir, 'TGLBarButton%s%s%s' % (style, suf, p), scale)
                # back button: tip p=13 (portrait) 11 (landscape), cap left = p + 4, right 6
                tip = 11 if land else 13
                for pressed in (False, True):
                    p = 'Pressed' if pressed else ''
                    img = glossy(tip + 4 + 1 + 6, h, scale, bar_button_stops(BAR_BTN, pressed), NAV_BORDER, r,
                                 hl_alpha=0.22 if not pressed else 0.0, kind='back', tip=tip,
                                 inner_shadow=0.35 if pressed else None)
                    save(img, outdir, 'TGLBackButton%s%s' % (suf, p), scale)


# ---------------------------------------------------------------- big glossy buttons (45 pt)
BTN = {
    'Blue': ((124, 170, 232), (66, 126, 212), (38, 100, 202), (62, 138, 228), (24, 58, 120)),
    'Green': ((152, 216, 92), (102, 186, 52), (72, 166, 26), (102, 196, 56), (48, 112, 20)),
    'Red': ((238, 134, 128), (212, 72, 66), (192, 38, 36), (218, 68, 62), (126, 24, 24)),
    'Grey': ((252, 252, 252), (228, 229, 233), (207, 209, 215), (234, 236, 240), (146, 152, 162)),
}


def big_buttons(outdir):
    for scale in (1, 2):
        for name, (a, b, c, d, border) in BTN.items():
            for state in ('', 'Pressed', 'Disabled'):
                cols = [a, b, c, d]
                bd = border
                if state == 'Pressed':
                    cols = [mul(x, 0.78) for x in cols]
                    bd = mul(border, 0.85)
                elif state == 'Disabled':
                    ref = (236, 238, 242) if name == 'Grey' else (205, 210, 220)
                    cols = [mix(x, ref, 0.62) for x in cols]
                    bd = mix(border, ref, 0.55)
                stops = [(0, cols[0]), (0.49, cols[1]), (0.5, cols[2]), (1, cols[3])]
                img = glossy(21, 45, scale, stops, bd, 8, hl_alpha=0.0 if state == 'Pressed' else 0.45,
                             inner_shadow=0.3 if state == 'Pressed' else None)
                save(img, outdir, 'TGLButton%s%s' % (name, state), scale)


# ---------------------------------------------------------------- field panel
def field_panel(outdir):
    """21x21 pt, caps 9: white rounded panel, thin grey border, inner top shadow."""
    for scale in (1, 2):
        K = scale * SS
        w = h = 21
        W = H = w * K
        img = Image.new('RGBA', (W, H), (0, 0, 0, 0))
        outer = body_mask(W, H, K, w, h, 0.0, 9, 'rr', 0)
        inner = body_mask(W, H, K, w, h, 1.0 / scale, 9, 'rr', 0)
        paint(img, (172, 178, 190), outer)
        paint(img, (255, 255, 255), inner)
        top = ImageChops.subtract(inner, shift(inner, 0, 2 * K))
        paint(img, (0, 0, 0), top, 0.06)
        top1 = ImageChops.subtract(inner, shift(inner, 0, K // 2 if scale == 1 else K))
        paint(img, (0, 0, 0), top1, 0.05)
        save(down(img, w * scale, h * scale), outdir, 'TGLFieldPanel', scale)


# ---------------------------------------------------------------- tab bar icons (alpha masks, 30x30 pt)
def tab_icons(outdir):
    for scale in (1, 2):
        K = scale * SS
        W = 30 * K

        def new():
            return lmask(W, W)

        def finish(m, name):
            img = Image.new('RGBA', (W, W), (0, 0, 0, 0))
            img.paste(solid(W, W, (0, 0, 0)), (0, 0), m)
            save(down(img, 30 * scale, 30 * scale), outdir, 'TGLTab' + name, scale)

        # contacts: head + shoulders
        m = new()
        d = ImageDraw.Draw(m)
        d.ellipse([9.5 * K, 3 * K, 20.5 * K, 14 * K], fill=255)
        body = lmask(W, W)
        ImageDraw.Draw(body).ellipse([3.5 * K, 15.5 * K, 26.5 * K, 41 * K], fill=255)
        clip = lmask(W, W)
        ImageDraw.Draw(clip).rectangle([0, 0, W, 27 * K], fill=255)
        m.paste(255, (0, 0), ImageChops.multiply(body, clip))
        finish(m, 'Contacts')

        # chats: speech bubble with tail and two text lines cut out
        m = new()
        d = ImageDraw.Draw(m)
        d.rounded_rectangle([2.5 * K, 4 * K, 27.5 * K, 22 * K], 7 * K, fill=255)
        d.polygon([(7 * K, 19 * K), (6 * K, 27.5 * K), (15 * K, 21 * K)], fill=255)
        d.rounded_rectangle([8 * K, 9 * K, 22 * K, 11 * K], 1 * K, fill=0)
        d.rounded_rectangle([8 * K, 14 * K, 18 * K, 16 * K], 1 * K, fill=0)
        finish(m, 'Chats')

        # settings: gear with 8 teeth
        m = new()
        d = ImageDraw.Draw(m)
        c = 15 * K
        d.ellipse([c - 9.2 * K, c - 9.2 * K, c + 9.2 * K, c + 9.2 * K], fill=255)
        for i in range(8):
            a = math.radians(i * 45)
            ca, sa = math.cos(a), math.sin(a)
            pts = []
            for rad, off in ((7.5, -2.6), (13.2, -2.0), (13.2, 2.0), (7.5, 2.6)):
                pts.append((c + (ca * rad - sa * off) * K, c + (sa * rad + ca * off) * K))
            d.polygon(pts, fill=255)
        d.ellipse([c - 3.8 * K, c - 3.8 * K, c + 3.8 * K, c + 3.8 * K], fill=0)
        finish(m, 'Settings')

        # calls: a telephone handset: an arch with a pad at each end, drawn flat and turned so it reads as a receiver
        m = new()
        d = ImageDraw.Draw(m)
        d.arc([3 * K, 5 * K, 27 * K, 25 * K], 180, 360, fill=255, width=int(6 * K))        # the arch
        d.rounded_rectangle([2.5 * K, 13 * K, 10.5 * K, 21 * K], 2.5 * K, fill=255)       # earpiece
        d.rounded_rectangle([19.5 * K, 13 * K, 27.5 * K, 21 * K], 2.5 * K, fill=255)      # mouthpiece
        m = m.rotate(135, resample=Image.BICUBIC)
        finish(m, 'Calls')


# ---------------------------------------------------------------- app icon and emblem
def bubble_mask(S, x0, y0, x1, y1, r, tail):
    """Speech bubble (rounded rect + tail at bottom left) on an S x S canvas; coordinates in 0..1."""
    m = lmask(S, S)
    d = ImageDraw.Draw(m)
    d.rounded_rectangle([x0 * S, y0 * S, x1 * S, y1 * S], r * S, fill=255)
    tx = x0 + (x1 - x0) * 0.17
    d.polygon([((tx - 0.02) * S, (y1 - r * 0.9) * S), ((tx - 0.05) * S, (y1 + tail) * S),
               ((tx + (x1 - x0) * 0.22) * S, (y1 - r * 0.5) * S)], fill=255)
    return m


def letter_l(S, x0, y0, x1, y1, t):
    """Chunky rounded 'L' plus a dot, as mask; box (x0,y0)-(x1,y1), stroke t (0..1 units)."""
    m = lmask(S, S)
    d = ImageDraw.Draw(m)
    rr = t * 0.45
    d.rounded_rectangle([x0 * S, y0 * S, (x0 + t) * S, y1 * S], rr * S, fill=255)
    d.rounded_rectangle([x0 * S, (y1 - t) * S, x1 * S, y1 * S], rr * S, fill=255)
    return m


def icon_master():
    S = 1024
    base = vgrad(S, S, [(0, (52, 190, 186)), (1, (14, 108, 128))])
    # soft retro sunburst: faint diagonal rays from bottom-left
    rays = lmask(S, S)
    d = ImageDraw.Draw(rays)
    cx, cy = 0.1 * S, 1.05 * S
    for i in range(0, 14):
        a0 = math.radians(-70 + i * 8)
        a1 = a0 + math.radians(4)
        R = 2 * S
        d.polygon([(cx, cy), (cx + R * math.cos(a0), cy + R * math.sin(a0)),
                   (cx + R * math.cos(a1), cy + R * math.sin(a1))], fill=255)
    paint(base, (255, 255, 255), rays, 0.04)
    bub = bubble_mask(S, 0.17, 0.19, 0.83, 0.68, 0.2, 0.11)
    # drop shadow
    sh = shift(bub, 0, int(0.025 * S))
    from PIL import ImageFilter
    sh = sh.filter(ImageFilter.GaussianBlur(0.02 * S))
    paint(base, (4, 60, 76), sh, 0.55)
    paint(base, vgrad(S, S, [(0.19, (255, 250, 236)), (0.72, (255, 238, 205))]), bub)
    L = letter_l(S, 0.34, 0.30, 0.6, 0.57, 0.105)
    paint(base, vgrad(S, S, [(0.3, (250, 150, 60)), (0.57, (228, 96, 34))]), L)
    dot = lmask(S, S)
    ImageDraw.Draw(dot).ellipse([0.665 * S, 0.475 * S, 0.735 * S, 0.545 * S], fill=255)
    paint(base, (232, 104, 40), dot)
    return base.convert('RGB')


def round_corners(img):
    """iOS 6 icon shape: radius 10 px on a 57 px icon, transparent outside.

    SpringBoard masks only the icons of apps installed from an .ipa; apps copied into /Applications
    (jailbreak) are shown as they are, so the corners must already be in the file.
    """
    K = 8
    n = img.size[0]
    big = Image.new('L', (n * K, n * K), 0)
    ImageDraw.Draw(big).rounded_rectangle([0, 0, n * K - 1, n * K - 1], radius=n * K * 10 / 57.0, fill=255)
    out = img.convert('RGBA')
    out.putalpha(big.resize((n, n), Image.LANCZOS))
    return out


def icons(outdir):
    m = icon_master()
    for name, px in (('Icon', 57), ('Icon@2x', 114), ('Icon-72', 72), ('Icon-72@2x', 144),
                     ('Icon-Small', 29), ('Icon-Small@2x', 58), ('Icon-Small-50', 50), ('Icon-Small-50@2x', 100)):
        round_corners(m.resize((px, px), Image.LANCZOS)).save(os.path.join(outdir, name + '.png'), optimize=True)


def emblem(outdir):
    """120 pt welcome-screen emblem: glossy teal bubble with a cream L, transparent background."""
    from PIL import ImageFilter
    for scale in (1, 2):
        S = 120 * scale * SS
        img = Image.new('RGBA', (S, S), (0, 0, 0, 0))
        bub = bubble_mask(S, 0.08, 0.08, 0.92, 0.72, 0.24, 0.13)
        sh = shift(bub, 0, int(0.025 * S)).filter(ImageFilter.GaussianBlur(0.018 * S))
        paint(img, (10, 50, 70), sh, 0.45)
        edge = bubble_mask(S, 0.08, 0.08, 0.92, 0.72, 0.24, 0.13)
        paint(img, (10, 92, 112), edge)
        inner = bubble_mask(S, 0.08 + 0.008, 0.08 + 0.008, 0.92 - 0.008, 0.72 - 0.008, 0.24, 0.13)
        # keep inner within the outer: intersect
        inner = ImageChops.multiply(inner, edge)
        paint(img, vgrad(S, S, [(0.08, (84, 214, 206)), (0.4, (28, 170, 170)), (0.41, (14, 140, 152)),
                                (0.78, (38, 176, 176))]), inner)
        # gloss on the upper half
        gloss = lmask(S, S)
        gd = ImageDraw.Draw(gloss)
        gd.ellipse([-0.25 * S, -0.55 * S, 1.25 * S, 0.43 * S], fill=255)
        gloss = ImageChops.multiply(gloss, inner)
        paint(img, vgrad(S, S, [(0.08, (255, 255, 255, 120)), (0.43, (255, 255, 255, 25))]), gloss)
        L = letter_l(S, 0.33, 0.22, 0.62, 0.55, 0.115)
        paint(img, (6, 70, 84), shift(L, 0, int(0.01 * S)), 0.5)
        paint(img, vgrad(S, S, [(0.22, (255, 252, 240)), (0.55, (255, 232, 190))]), L)
        dot = lmask(S, S)
        ImageDraw.Draw(dot).ellipse([0.685 * S, 0.43 * S, 0.77 * S, 0.515 * S], fill=255)
        paint(img, (255, 150, 60), dot)
        save(down(img, 120 * scale, 120 * scale), outdir, 'Emblem', scale)


# ---------------------------------------------------------------- launch images
LAUNCH = {
    'Default.png': (320, 480, 20), 'Default@2x.png': (640, 960, 40), 'Default-568h@2x.png': (640, 1136, 40),
    'Default-Portrait~ipad.png': (768, 1004, 0), 'Default-Portrait@2x~ipad.png': (1536, 2008, 0),
    'Default-Landscape~ipad.png': (1024, 748, 0), 'Default-Landscape@2x~ipad.png': (2048, 1496, 0),
}


def launch_images(outdir):
    """Plain background (the status bar is black-opaque on iPhone, so its 20 pt strip is black)."""
    for name, (w, h, sb) in LAUNCH.items():
        img = Image.new('RGB', (w, h), BG)
        if sb:
            ImageDraw.Draw(img).rectangle([0, 0, w, sb - 1], fill=(0, 0, 0))
        img.save(os.path.join(outdir, name), optimize=True)


# ---------------------------------------------------------------- chat screens (dialog list and conversation)
def _mirror(img):
    from PIL import ImageOps
    return ImageOps.mirror(img)


def _qbez(p0, c, p1, n=14):
    return [((1 - t) ** 2 * p0[0] + 2 * (1 - t) * t * c[0] + t * t * p1[0],
             (1 - t) ** 2 * p0[1] + 2 * (1 - t) * t * c[1] + t * t * p1[1]) for t in [i / n for i in range(n + 1)]]


def _erode(mask, px):
    from PIL import ImageFilter
    if px <= 0:
        return mask
    pad = px + 1                     # erode on a padded canvas: shapes that touch the border must still shrink there
    big = lmask(mask.width + 2 * pad, mask.height + 2 * pad)
    big.paste(mask, (pad, pad))
    return big.filter(ImageFilter.MinFilter(2 * px + 1)).crop((pad, pad, pad + mask.width, pad + mask.height))


def bubble_shape(K, w, h, tail_w, radius):
    """Mask of a chat bubble with its tail at the bottom left: body from x=tail_w, height h pt (tail tip at the corner)."""
    W, H = int(w * K), int((h + 1) * K)
    m = lmask(W, H)
    d = ImageDraw.Draw(m)
    d.rounded_rectangle([tail_w * K, 0, w * K - 1, h * K - 1], radius * K, fill=255)
    tip = (0.3, h - 0.5)
    pts = _qbez((tail_w + 2.5, h - 17), (tail_w + 1.0, h - 5), tip) + _qbez(tip, (tail_w + 3.0, h + 0.2), (tail_w + 11, h - 1.5))
    d.polygon([(x * K, y * K) for x, y in pts], fill=255)
    return m


def chat_bubbles(outdir):
    """TGLBubbleIn/Out: 40x35 pt, tail 7 pt on the left (in) or right (out); caps top/bottom 17, tail side 23, other 16."""
    kinds = {'In': dict(top=(255, 255, 255), bot=(234, 237, 242), border=(176, 184, 197)),
             'Out': dict(top=(232, 252, 208), bot=(190, 232, 152), border=(138, 184, 100))}
    for scale in (1, 2):
        K = scale * SS
        w, h, tail = 40, 34, 7
        for name, c in kinds.items():
            outer = bubble_shape(K, w, h, tail, 16)
            inner = _erode(outer, K)
            img = Image.new('RGBA', outer.size, (0, 0, 0, 0))
            paint(img, (0, 0, 0), shift(outer, 0, K), 0.14)          # soft 1 pt shadow below
            paint(img, c['border'], outer)
            grad = vgrad(outer.width, outer.height, [(0, c['top']), (1, c['bot'])])
            paint(img, grad, inner)
            hl = ImageChops.subtract(inner, shift(inner, 0, K))
            paint(img, (255, 255, 255), hl, 0.7)
            res = down(img, w * scale, 35 * scale)
            if name == 'Out':
                res = _mirror(res)
            save(res, outdir, 'TGLBubble' + name, scale)


def chat_wallpaper(outdir):
    """TGLWallpaper: seamless 192x192 pt tile, blue-grey with faint doodles (rings, dots, crosses, diamonds, arcs).
    The doodles are thrown at random but never closer than GAP, measured across the edges of the tile, and none has the shape of
    a close neighbour: no rows, no bands, no clumps that the eye would find again in the next tile."""
    import random
    N, GAP = 192, 16.0
    rnd = random.Random(20131)

    def dist(a, b):
        dx, dy = abs(a[0] - b[0]), abs(a[1] - b[1])
        return math.hypot(min(dx, N - dx), min(dy, N - dy))

    spots, misses = [], 0
    while misses < 20000:                         # until there is no room left
        c = (rnd.uniform(0, N), rnd.uniform(0, N))
        if all(dist(c, o) >= GAP for o in spots):
            spots.append(c)
            misses = 0
        else:
            misses += 1
    doodles = []
    for c in spots:
        near = sorted(doodles, key=lambda o: dist(c, o))
        taken = [o[2] for o in near if dist(c, o) < GAP * 1.7]
        kinds = [k for k in range(5) if k not in taken] or [k for k in range(5) if k != taken[0]]
        doodles.append((c[0], c[1], rnd.choice(kinds), rnd.uniform(3.0, 4.8), rnd.uniform(0, 360), rnd.random() < 0.5))
    for scale in (1, 2):
        K = scale * 4
        S = N * K
        faint, strong = lmask(S, S), lmask(S, S)
        lw = int(1.2 * K)
        for cx, cy, kind, r, turn, pale in doodles:
            d = ImageDraw.Draw(faint if pale else strong)
            R = r * K
            for ox in (-N, 0, N):
                for oy in (-N, 0, N):
                    x, y = (cx + ox) * K, (cy + oy) * K
                    if not (-2 * R < x < S + 2 * R and -2 * R < y < S + 2 * R):
                        continue

                    def at(deg, rad=R):
                        a = math.radians(turn + deg)
                        return (x + rad * math.cos(a), y + rad * math.sin(a))
                    if kind == 0:
                        d.ellipse([x - R, y - R, x + R, y + R], outline=255, width=lw)
                    elif kind == 1:
                        d.ellipse([x - 1.6 * K, y - 1.6 * K, x + 1.6 * K, y + 1.6 * K], fill=255)
                    elif kind == 2:
                        d.line([at(0), at(180)], fill=255, width=lw)
                        d.line([at(90), at(270)], fill=255, width=lw)
                    elif kind == 3:
                        pts = [at(a) for a in (0, 90, 180, 270)]
                        d.line(pts + pts[:2], fill=255, width=lw, joint='curve')
                    else:
                        d.arc([x - R, y - R, x + R, y + R], turn, turn + 150, fill=255, width=lw)
        base = solid(S, S, (197, 212, 229))      # flat: the tile must be seamless
        for mask, alpha in ((faint, 0.20), (strong, 0.36)):
            layer = solid(S, S, (92, 112, 140))
            layer.putalpha(mask.point(lambda v: int(v * alpha + 0.5)))
            base.alpha_composite(layer)
        save(base.resize((N * scale, N * scale), Image.LANCZOS), outdir, 'TGLWallpaper', scale)


def pattern_tiles(outdir):
    """TGLPattern*: the other built-in chat backgrounds, seamless 96x96 pt tiles drawn here. Their average colours are in
    core/tgl_wallpaper.c."""
    import random
    N = 96
    for scale in (1, 2):
        K = scale * 3
        S = N * K

        def tile(rgb, layers, name):
            base = solid(S, S, rgb)
            for mask, color, alpha in layers:            # not paint(): that one darkens a light colour laid thinly
                layer = solid(S, S, color)
                layer.putalpha(mask.point(lambda v: int(v * alpha + 0.5)))
                base.alpha_composite(layer)
            save(base.resize((N * scale, N * scale), Image.LANCZOS), outdir, name, scale)

        lw = int(1.5 * K)

        # waves: rows of sine lines, one period per 48 pt
        light, deep = lmask(S, S), lmask(S, S)
        dl, dd = ImageDraw.Draw(light), ImageDraw.Draw(deep)
        for row in range(-1, 7):
            y0 = (row * 16 + 8) * K
            pts = [(x, y0 + math.sin(x / (48.0 * K) * 2 * math.pi) * 4 * K) for x in range(-lw, S + lw + 1, K)]
            dd.line([(x, y + 1.5 * K) for x, y in pts], fill=255, width=lw)
            dl.line(pts, fill=255, width=lw)
        tile((156, 195, 218), [(deep, (90, 135, 175), 0.22), (light, (255, 255, 255), 0.38)], 'TGLPatternWaves')

        # honey: flat-topped hexagons, two columns of three cells per tile
        mask = lmask(S, S)
        d = ImageDraw.Draw(mask)
        cw, ch = 48.0, 32.0
        for col in range(-1, 4):
            for row in range(-1, 5):
                cx, cy = col * cw * K, (row * ch + (col % 2) * ch / 2) * K
                r, h = cw * K / 1.5, ch * K / 2
                d.line([(cx - r, cy), (cx - r / 2, cy - h), (cx + r / 2, cy - h), (cx + r, cy),
                        (cx + r / 2, cy + h), (cx - r / 2, cy + h), (cx - r, cy)], fill=255, width=lw)
        tile((235, 215, 164), [(mask, (255, 250, 232), 0.55)], 'TGLPatternHoney')

        # linen: a woven look made of thin threads at random strengths
        rnd = random.Random(1906)
        light, deep = lmask(S, S), lmask(S, S)
        dl, dd = ImageDraw.Draw(light), ImageDraw.Draw(deep)
        for i in range(0, N, 3):
            for horizontal in (True, False):
                d = dl if rnd.random() < 0.5 else dd
                v = rnd.randrange(90, 256)
                p = i * K
                d.rectangle([0, p, S, p + K] if horizontal else [p, 0, p + K, S], fill=v)
        tile((195, 201, 187), [(light, (255, 255, 255), 0.22), (deep, (110, 120, 98), 0.16)], 'TGLPatternLinen')

        # night: small stars and dots on deep blue
        rnd = random.Random(4013)
        mask = lmask(S, S)
        d = ImageDraw.Draw(mask)
        for gy in range(4):
            for gx in range(4):
                x, y = (gx + rnd.uniform(0.2, 0.8)) * 24 * K, (gy + rnd.uniform(0.2, 0.8)) * 24 * K
                r = rnd.uniform(0.7, 1.4) * K
                v = rnd.randrange(130, 256)
                if rnd.random() < 0.2:
                    a = 3.2 * K
                    d.polygon([(x, y - a), (x + a / 4, y - a / 4), (x + a, y), (x + a / 4, y + a / 4), (x, y + a),
                               (x - a / 4, y + a / 4), (x - a, y), (x - a / 4, y - a / 4)], fill=v)
                else:
                    d.ellipse([x - r, y - r, x + r, y + r], fill=v)
        tile((28, 36, 56), [(mask, (215, 228, 255), 0.55)], 'TGLPatternNight')


def chat_input_bar(outdir):
    """TGLInputBar (4x44, caps top/bottom 4), TGLInputField (31x31, caps 15), TGLSendButton[Pressed|Disabled] (21x29, caps 10)."""
    for scale in (1, 2):
        h = 44 * scale
        img = vgrad(4 * scale, h, [(0, (233, 238, 245)), (1, (196, 205, 218))])
        px = img.load()
        for x in range(img.width):
            px[x, 0] = (140, 150, 166, 255)
            for y in range(1, 1 + scale):
                px[x, y] = (250, 252, 255, 255)
        save(img, outdir, 'TGLInputBar', scale)

        K = scale * SS
        w = hh = 31
        W = w * K
        outer = body_mask(W, W, K, w, hh, 0, 15.5, 'rr', 0)
        inner = body_mask(W, W, K, w, hh, 1.0, 15.5, 'rr', 0)
        field = Image.new('RGBA', (W, W), (0, 0, 0, 0))
        paint(field, (255, 255, 255), shift(outer, 0, K), 0.7)          # light edge under the field
        paint(field, (146, 156, 172), outer)
        paint(field, (255, 255, 255), inner)
        top = ImageChops.subtract(inner, shift(inner, 0, 2 * K))
        paint(field, (0, 0, 0), top, 0.10)
        save(down(field, w * scale, hh * scale), outdir, 'TGLInputField', scale)

        a, b, c, d, border = BTN['Blue']
        for state in ('', 'Pressed', 'Disabled'):
            cols = [a, b, c, d]
            bd = border
            if state == 'Pressed':
                cols = [mul(x, 0.78) for x in cols]
                bd = mul(border, 0.85)
            elif state == 'Disabled':
                ref = (214, 219, 228)
                cols = [mix(x, ref, 0.70) for x in cols]
                bd = mix(border, ref, 0.60)
            stops = [(0, cols[0]), (0.49, cols[1]), (0.5, cols[2]), (1, cols[3])]
            img = glossy(21, 29, scale, stops, bd, 6, hl_alpha=0.0 if state == 'Pressed' else 0.45,
                         inner_shadow=0.3 if state == 'Pressed' else None)
            save(img, outdir, 'TGLSendButton' + state, scale)


def chat_row_images(outdir):
    """TGLBadgeBlue/Grey (23x22, caps 11) and TGLRowSelection (4x73 glossy blue)."""
    for scale in (1, 2):
        K = scale * SS
        for name, top, bot, border in (('Blue', (112, 170, 240), (38, 106, 212), (30, 84, 176)),
                                       ('Grey', (186, 192, 202), (146, 154, 168), (126, 134, 148))):
            w, h = 23, 22
            outer = body_mask(w * K, h * K, K, w, h, 0, 11, 'rr', 0)
            inner = body_mask(w * K, h * K, K, w, h, 1.0, 11, 'rr', 0)
            img = Image.new('RGBA', outer.size, (0, 0, 0, 0))
            paint(img, border, outer)
            paint(img, vgrad(w * K, h * K, [(0, top), (1, bot)]), inner)
            hl = ImageChops.subtract(inner, shift(inner, 0, K))
            paint(img, (255, 255, 255), hl, 0.35)
            save(down(img, w * scale, h * scale), outdir, 'TGLBadge' + name, scale)
        h = 73 * scale
        img = vgrad(4 * scale, h, [(0, (66, 154, 244)), (0.5, (30, 120, 232)), (1, (14, 92, 214))])
        px = img.load()
        for x in range(img.width):
            px[x, 0] = (120, 188, 250, 255)
        save(img, outdir, 'TGLRowSelection', scale)


def _canvas(w, h, scale):
    K = scale * SS
    return K, Image.new('RGBA', (int(w * K), int(h * K)), (0, 0, 0, 0))


def chat_glyphs(outdir):
    """Status glyphs: checks (blue for the list, green inside bubbles), clock, failed mark, pin, muted speaker."""
    for scale in (1, 2):
        for tone, col in (('Blue', (46, 140, 232)), ('Green', (84, 160, 62))):
            for name, w, ticks in (('Sent', 12, [0]), ('Read', 17, [0, 5])):
                K, img = _canvas(w, 10, scale)
                m = lmask(img.width, img.height)
                d = ImageDraw.Draw(m)
                for off in ticks:
                    pts = [((1.4 + off) * K, 5.4 * K), ((4.4 + off) * K, 8.4 * K), ((10.6 + off) * K, 1.6 * K)]
                    d.line(pts, fill=255, width=int(1.9 * K), joint='curve')
                    for p in (pts[0], pts[2]):
                        d.ellipse([p[0] - 0.95 * K, p[1] - 0.95 * K, p[0] + 0.95 * K, p[1] + 0.95 * K], fill=255)
                paint(img, col, m)
                save(down(img, w * scale, 10 * scale), outdir, 'TGLCheck%s%s' % (name, tone), scale)
        for tone, col in (('Grey', (142, 150, 162)), ('Green', (96, 150, 80))):
            K, img = _canvas(11, 11, scale)
            m = lmask(img.width, img.height)
            d = ImageDraw.Draw(m)
            d.ellipse([0.8 * K, 0.8 * K, 10.2 * K, 10.2 * K], outline=255, width=int(1.3 * K))
            d.line([(5.5 * K, 2.6 * K), (5.5 * K, 5.6 * K), (7.8 * K, 6.8 * K)], fill=255, width=int(1.2 * K), joint='curve')
            paint(img, col, m)
            save(down(img, 11 * scale, 11 * scale), outdir, 'TGLClock' + tone, scale)
        # failed: red disc with a white exclamation mark
        K, img = _canvas(20, 20, scale)
        disc = lmask(img.width, img.height)
        ImageDraw.Draw(disc).ellipse([0.5 * K, 0.5 * K, 19.5 * K, 19.5 * K], fill=255)
        paint(img, vgrad(img.width, img.height, [(0, (246, 112, 104)), (1, (200, 40, 36))]), disc)
        rim = ImageChops.subtract(disc, _erode(disc, int(0.8 * K)))
        paint(img, (140, 20, 20), rim, 0.9)
        m = lmask(img.width, img.height)
        d = ImageDraw.Draw(m)
        d.rounded_rectangle([8.7 * K, 4.6 * K, 11.3 * K, 11.8 * K], 1.2 * K, fill=255)
        d.ellipse([8.6 * K, 13.2 * K, 11.4 * K, 16.0 * K], fill=255)
        paint(img, (255, 255, 255), m)
        save(down(img, 20 * scale, 20 * scale), outdir, 'TGLFailed', scale)
        # pinned: thumbtack
        K, img = _canvas(12, 12, scale)
        m = lmask(img.width, img.height)
        d = ImageDraw.Draw(m)
        d.rounded_rectangle([3.4 * K, 0.4 * K, 8.6 * K, 5.4 * K], 1.0 * K, fill=255)
        d.rounded_rectangle([1.6 * K, 5.0 * K, 10.4 * K, 6.8 * K], 0.8 * K, fill=255)
        d.polygon([(5.2 * K, 6.8 * K), (6.8 * K, 6.8 * K), (6.0 * K, 11.8 * K)], fill=255)
        paint(img, (150, 157, 168), m)
        save(down(img, 12 * scale, 12 * scale), outdir, 'TGLPinned', scale)
        # muted: speaker with a slash
        K, img = _canvas(12, 12, scale)
        m = lmask(img.width, img.height)
        d = ImageDraw.Draw(m)
        d.rectangle([0.8 * K, 4.2 * K, 3.2 * K, 7.8 * K], fill=255)
        d.polygon([(3.0 * K, 4.2 * K), (7.2 * K, 1.2 * K), (7.2 * K, 10.8 * K), (3.0 * K, 7.8 * K)], fill=255)
        d.line([(9.8 * K, 3.6 * K), (9.8 * K, 8.4 * K)], fill=255, width=int(1.0 * K))
        paint(img, (150, 157, 168), m)
        sl = lmask(img.width, img.height)
        ImageDraw.Draw(sl).line([(1.2 * K, 10.8 * K), (10.8 * K, 1.2 * K)], fill=255, width=int(1.3 * K))
        clear = ImageChops.invert(_erode(ImageChops.invert(sl), 0))
        paint(img, (150, 157, 168), sl)
        save(down(img, 12 * scale, 12 * scale), outdir, 'TGLMuted', scale)


def chat_assets(outdir):
    chat_bubbles(outdir)
    chat_wallpaper(outdir)
    pattern_tiles(outdir)
    chat_input_bar(outdir)
    chat_row_images(outdir)
    chat_glyphs(outdir)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    outdir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, '..', 'Resources')
    os.makedirs(outdir, exist_ok=True)
    for scale in (1, 2):
        save(navbar(44, scale), outdir, 'TGLNavBar', scale)
        save(navbar(32, scale), outdir, 'TGLNavBarLandscape', scale)
        save(navshadow(scale), outdir, 'TGLNavShadow', scale)
    bar_buttons(outdir)
    big_buttons(outdir)
    field_panel(outdir)
    tab_icons(outdir)
    icons(outdir)
    emblem(outdir)
    launch_images(outdir)
    chat_assets(outdir)


if __name__ == '__main__':
    main()
