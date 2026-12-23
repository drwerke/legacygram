#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Simulated preview of the chat screens (docs/preview_chats.png), composed with Pillow from the REAL assets in ios/Resources.

It is NOT a screenshot: layout rules are copied from TGLDialogsViewController.m / TGLChatViews.m by hand, the font is
Liberation Sans instead of Helvetica, names and messages are invented, and only features that exist in the app are shown.
Usage: make_preview.py [OUTPUT_PNG] | --wallpapers OUTPUT_PNG      Needs: Python 3, Pillow."""
import os
import re
import sys

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
RES = os.path.join(HERE, '..', 'Resources')
FONTS = '/usr/share/fonts/truetype/liberation/'
S = 2                      # @2x
W, H = 320 * S, 568 * S    # iPhone 5 screen


def font(size, bold=False):
    return ImageFont.truetype(FONTS + ('LiberationSans-Bold.ttf' if bold else 'LiberationSans-Regular.ttf'), int(size * S))


def img(name):
    return Image.open(os.path.join(RES, name + '@2x.png')).convert('RGBA')


def nine(src, w, h, caps):
    """Stretch like resizableImageWithCapInsets; caps = (top, left, bottom, right) in points; w, h in pixels."""
    t, l, b, r = [c * S for c in caps]
    sw, sh = src.size
    out = Image.new('RGBA', (w, h), (0, 0, 0, 0))
    xs = [(0, l, 0, l), (l, w - r, l, sw - r), (w - r, w, sw - r, sw)]
    ys = [(0, t, 0, t), (t, h - b, t, sh - b), (h - b, h, sh - b, sh)]
    for dy0, dy1, sy0, sy1 in ys:
        for dx0, dx1, sx0, sx1 in xs:
            if dx1 <= dx0 or dy1 <= dy0 or sx1 <= sx0 or sy1 <= sy0:
                continue
            piece = src.crop((sx0, sy0, sx1, sy1)).resize((dx1 - dx0, dy1 - dy0), Image.BILINEAR)
            out.alpha_composite(piece, (dx0, dy0))
    return out


def text(d, xy, s, f, fill, shadow=None):
    if shadow:
        d.text((xy[0] + shadow[0][0], xy[1] + shadow[0][1]), s, font=f, fill=shadow[1])
    d.text(xy, s, font=f, fill=fill)


def tw(s, f):
    return f.getlength(s)


PALETTE = [((250, 153, 128), (230, 92, 82)), ((133, 209, 115), (71, 158, 71)), ((252, 189, 117), (240, 133, 61)),
           ((128, 184, 252), (56, 117, 219)), ((194, 158, 247), (133, 92, 204)), ((115, 209, 235), (46, 143, 204)),
           ((252, 148, 184), (224, 71, 128)), ((117, 209, 194), (41, 148, 138))]


def avatar(initials, uid, size_pt):
    n = int(size_pt * S)
    K = 4
    top, bot = PALETTE[uid % 8]
    g = Image.new('RGBA', (n * K, n * K))
    gd = ImageDraw.Draw(g)
    for y in range(n * K):
        t = y / (n * K - 1)
        gd.line([(0, y), (n * K, y)], fill=tuple(int(top[i] * (1 - t) + bot[i] * t) for i in range(3)) + (255,))
    m = Image.new('L', (n * K, n * K), 0)
    ImageDraw.Draw(m).rounded_rectangle([0, 0, n * K - 1, n * K - 1], radius=int(n * K * 0.14), fill=255)
    g.putalpha(m)
    a = g.resize((n, n), Image.LANCZOS)
    d = ImageDraw.Draw(a)
    f = font(size_pt * 0.40, True)
    w = tw(initials, f)
    d.text(((n - w) / 2, n * 0.5 - f.size * 0.58 + 1), initials, font=f, fill=(0, 0, 0, 60))
    d.text(((n - w) / 2, n * 0.5 - f.size * 0.58), initials, font=f, fill=(255, 255, 255, 255))
    return a


def status_and_nav(canvas, title, subtitle=None, back=None, right_avatar=None):
    d = ImageDraw.Draw(canvas)
    d.rectangle([0, 0, W, 20 * S], fill=(0, 0, 0))
    d.text((W // 2 - 14 * S, 3 * S), '9:41', font=font(12, True), fill=(255, 255, 255))
    bar = img('TGLNavBar').resize((W, 44 * S), Image.NEAREST)
    canvas.alpha_composite(bar, (0, 20 * S))
    canvas.alpha_composite(img('TGLNavShadow').resize((W, 3 * S)), (0, 64 * S))
    d = ImageDraw.Draw(canvas)
    sh = ((0, 1), (0, 0, 0, 140))
    if subtitle:
        f1, f2 = font(17, True), font(12)
        text(d, ((W - tw(title, f1)) / 2, 22 * S + 4 * S), title, f1, (255, 255, 255), sh)
        text(d, ((W - tw(subtitle, f2)) / 2, 22 * S + 22 * S), subtitle, f2, (204, 224, 245), sh)
    else:
        f1 = font(20, True)
        text(d, ((W - tw(title, f1)) / 2, 20 * S + 10 * S), title, f1, (255, 255, 255), sh)
    if back:
        f = font(12, True)
        bw = int((tw(back, f) / S + 13 + 4 + 12) * S)
        b = nine(img('TGLBackButton'), bw, 30 * S, (0, 17, 0, 6))
        canvas.alpha_composite(b, (6 * S, 20 * S + 7 * S))
        text(d, (6 * S + 17 * S, 20 * S + 14 * S), back, f, (255, 255, 255), ((0, 1), (0, 0, 0, 120)))
    if right_avatar:
        canvas.alpha_composite(right_avatar, (W - 8 * S - right_avatar.width, 20 * S + 7 * S))


def tab_bar(canvas, active='Chats'):
    d = ImageDraw.Draw(canvas)
    top = H - 49 * S
    d.rectangle([0, top, W, H], fill=(18, 18, 18))
    d.line([(0, top), (W, top)], fill=(60, 60, 60), width=S)
    for i, (name, label) in enumerate((('Contacts', 'Contacts'), ('Chats', 'Chats'), ('Settings', 'Settings'))):
        cx = int(W / 3 * (i + 0.5))
        mask = img('TGLTab' + name)
        col = (61, 153, 255) if name == active else (150, 150, 150)
        icon = Image.new('RGBA', mask.size, col + (255,))
        icon.putalpha(mask.split()[3])
        canvas.alpha_composite(icon, (cx - icon.width // 2, top + 3 * S))
        f = font(10, True)
        d.text((cx - tw(label, f) / 2, top + 34 * S), label, font=f, fill=col)


# ---------------------------------------------------------------- chat list
ROWS = [  # title, initials, id, text, sender, date, status, unread, muted, pinned
    ('Family', 'F', 3, 'Dinner at 8?', 'Mom', '10:51', None, 0, False, True),
    ('Weekend trip', 'WT', 1, "Great! Here's the route", 'Marta', '10:42', None, 2, False, False),
    ('Anna Bianchi', 'AB', 4, 'See you tomorrow!', None, '09:15', 'read', 0, False, False),
    ('Saved Messages', 'SM', 6, '[Photo] Receipt', None, 'Tue', 'sent', 0, False, False),
    ('Dev Chat', 'DC', 5, 'Build 212 is green again', 'Luca', 'Mon', None, 12, True, False),
    ('Chiara Neri', 'CN', 0, "Ok, I'm on my way", None, 'Sun', 'pending', 0, False, False),
    ('Project News', 'PN', 2, '[Video] Release notes', None, '12/02/13', None, 1, False, False),
    ('Paolo Gialli', 'PG', 7, 'Not sent: call me back', None, '11/28/13', 'failed', 0, False, False),
]


def dialogs_screen():
    c = Image.new('RGBA', (W, H), (255, 255, 255, 255))
    d = ImageDraw.Draw(c)
    y = 64 * S
    rh = 73 * S
    for (title, ini, uid, msg, who, date, st, unread, muted, pinned) in ROWS:
        c.alpha_composite(avatar(ini, uid, 56), (10 * S, y + int((rh - 56 * S) / 2)))
        right = W - 10 * S
        df = font(14)
        dcol = (46, 107, 199) if unread and not muted else (140, 140, 140)
        d.text((right - tw(date, df), y + 12 * S), date, font=df, fill=dcol)
        tr = right - tw(date, df) - 6 * S
        if st:
            im = {'read': img('TGLCheckReadBlue'), 'sent': img('TGLCheckSentBlue'), 'pending': img('TGLClockGrey'),
                  'failed': img('TGLFailed')}[st]
            c.alpha_composite(im, (int(tr - im.width), y + 12 * S + int((17 * S - im.height) / 2)))
            tr -= im.width + 4 * S
        tf = font(17, True)
        avail = tr - 76 * S - 6 * S - (16 * S if muted else 0)
        t = title
        while tw(t, tf) > avail and len(t) > 1:
            t = t[:-2] + '…'
        d.text((76 * S, y + 9 * S), t, font=tf, fill=(0, 0, 0))
        if muted:
            c.alpha_composite(img('TGLMuted'), (int(76 * S + tw(t, tf) + 5 * S), y + 13 * S))
        pr = right
        if unread:
            num = str(unread)
            bf = font(14, True)
            bw = max(22 * S, int(tw(num, bf) + 14 * S))
            badge = nine(img('TGLBadgeGrey' if muted else 'TGLBadgeBlue'), bw, 22 * S, (0, 11, 0, 11))
            c.alpha_composite(badge, (right - bw, y + 38 * S))
            d.text((right - bw + (bw - tw(num, bf)) / 2, y + 40 * S), num, font=bf, fill=(255, 255, 255))
            pr = right - bw - 6 * S
        elif pinned:
            pin = img('TGLPinned')
            c.alpha_composite(pin, (right - pin.width, y + 44 * S))
            pr = right - pin.width - 6 * S
        pf = font(15)
        if who:
            d.text((76 * S, y + 32 * S), who, font=pf, fill=(38, 38, 38))
            d.text((76 * S, y + 50 * S), msg, font=pf, fill=(128, 128, 128))
        else:
            d.text((76 * S, y + 32 * S), msg, font=pf, fill=(128, 128, 128))
        y += rh
        d.line([(0, y - 1), (W, y - 1)], fill=(209, 209, 209), width=1)
    status_and_nav(c, 'Chats')
    tab_bar(c)
    return c


# ---------------------------------------------------------------- conversation
CONST = dict(side=4, tail=7, padx=10, padtop=8, padbot=8, nameh=17, timeh=13, minh=35, gap=3)


def wrap(s, f, maxw):
    lines, cur = [], ''
    for word in s.split(' '):
        trial = word if not cur else cur + ' ' + word
        if tw(trial, f) <= maxw or not cur:
            cur = trial
        else:
            lines.append(cur)
            cur = word
    lines.append(cur)
    return lines


def bubble(canvas, y, out, sender, body, time, status=None, link=None, failed=False):
    """Returns the y of the next row. Geometry follows TGLChatRow layoutMessageForWidth."""
    k = CONST
    d = ImageDraw.Draw(canvas)
    tf, nf, timef = font(16), font(14, True), font(11)
    maxbubble = min(int(320 * 0.82), 460)
    maxcontent = (maxbubble - k['tail'] - 2 * k['padx']) * S
    lines = wrap(body, tf, maxcontent)
    textw = max(tw(l, tf) for l in lines)
    last = tw(lines[-1], tf)
    stimg = None
    if status:
        stimg = {'sent': img('TGLCheckSentGreen'), 'read': img('TGLCheckReadGreen'), 'pending': img('TGLClockGreen')}[status]
    timew = tw(time, timef)
    block = timew + ((3 * S + stimg.width) if stimg else 0)
    namew = tw(sender, nf) if sender else 0
    inline = last + 8 * S + block <= maxcontent
    contentw = max(textw, namew, last + 8 * S + block if inline else block)
    lineh = 19 * S
    contenth = (k['nameh'] * S if sender else 0) + lineh * len(lines) + (0 if inline else (k['timeh'] - 2) * S)
    bw = int(contentw + (k['tail'] + 2 * k['padx']) * S)
    bh = max(k['minh'] * S, int(k['padtop'] * S + contenth + k['padbot'] * S))
    x = W - k['side'] * S - bw if out else k['side'] * S
    img_b = img('TGLBubbleOut' if out else 'TGLBubbleIn')
    caps = (17, 16, 17, 23) if out else (17, 23, 17, 16)
    canvas.alpha_composite(nine(img_b, bw, bh + S * 0, caps), (x, y + k['gap'] * S))
    cx = x + ((0 if out else k['tail']) + k['padx']) * S
    ty = y + (k['gap'] + k['padtop']) * S
    if sender:
        pal = [(204, 56, 51), (56, 148, 51), (214, 117, 26), (41, 107, 204)]
        d.text((cx, ty - S), sender, font=nf, fill=pal[sum(map(ord, sender)) % 4])
        ty += k['nameh'] * S
    for i, l in enumerate(lines):
        d.text((cx, ty + i * lineh), l, font=tf, fill=(20, 20, 20))
    if link:
        li = next(i for i, l in enumerate(lines) if link in l)
        pre = tw(lines[li][:lines[li].index(link)], tf)
        lw = tw(link, tf)
        # repaint the link in the link colour and underline it, like TGLTextLayout does
        d.rectangle([cx + pre, ty + li * lineh + 2 * S, cx + pre + lw, ty + li * lineh + lineh - 2 * S], fill=(250, 250, 250))
        d.text((cx + pre, ty + li * lineh), link, font=tf, fill=(26, 87, 189))
        d.line([(cx + pre, ty + li * lineh + 17 * S), (cx + pre + lw, ty + li * lineh + 17 * S)], fill=(26, 87, 189), width=S)
    right = cx + contentw
    tcol = (92, 148, 77) if out else (148, 148, 148)
    tyy = y + (k['gap'] * S) + bh - k['padbot'] * S - k['timeh'] * S + S
    d.text((right - block, tyy), time, font=timef, fill=tcol)
    if stimg:
        canvas.alpha_composite(stimg, (int(right - stimg.width), int(tyy + (k['timeh'] * S - stimg.height) / 2 + S)))
    if failed:
        canvas.alpha_composite(img('TGLFailed'), (x - 26 * S, y + (k['gap'] * S) + bh - 22 * S))
    return y + bh + 2 * k['gap'] * S


def pill(canvas, y, s, alpha=107):
    f = font(12, True)
    w = int(tw(s, f) + 20 * S)
    h = 15 * S + 8 * S
    layer = Image.new('RGBA', canvas.size, (0, 0, 0, 0))
    ld = ImageDraw.Draw(layer)
    x = (W - w) // 2
    ld.rounded_rectangle([x, y + 6 * S, x + w, y + 6 * S + h], radius=12 * S, fill=(38, 38, 38, alpha))
    canvas.alpha_composite(layer)
    d = ImageDraw.Draw(canvas)
    d.text((x + 10 * S, y + 6 * S + 4 * S + 1), s, font=f, fill=(0, 0, 0, 90))
    d.text((x + 10 * S, y + 6 * S + 4 * S), s, font=f, fill=(255, 255, 255))
    return y + h + 12 * S


def conversation_screen():
    c = Image.new('RGBA', (W, H), (255, 255, 255, 255))
    wall = img('TGLWallpaper')
    for yy in range(64 * S, H, wall.height):
        for xx in range(0, W, wall.width):
            c.paste(wall, (xx, yy))
    y = 64 * S + 8 * S
    y = pill(c, y, 'December 14')
    y = bubble(c, y, False, 'Marta', 'Anyone up for the lake on Saturday?', '10:31')
    y = bubble(c, y, False, 'Luca', "I'm in. Leaving at 9?", '10:33')
    y = bubble(c, y, True, None, "9 works for me. I'll bring the tent.", '10:35', status='read')
    y = bubble(c, y, False, 'Marta', 'Great! The route: example.org/lake-route', '10:42', link='example.org/lake-route')
    y = pill(c, y, 'Luca added Paolo')
    y = bubble(c, y, True, None, 'See you there', '10:44', status='pending')
    y = bubble(c, y, True, None, 'Did anyone check the weather?', '10:45', failed=True)
    # input bar (not writable chats show text instead; this one is writable)
    bar_h = 44 * S
    bar = nine(img('TGLInputBar'), W, bar_h, (4, 0, 4, 0))
    c.alpha_composite(bar, (0, H - bar_h))
    fw = W - (8 + 8 + 6 + 62) * S
    c.alpha_composite(nine(img('TGLInputField'), fw, 31 * S, (15, 15, 15, 15)), (8 * S, H - bar_h + 7 * S))
    c.alpha_composite(nine(img('TGLSendButtonDisabled'), 62 * S, 29 * S, (0, 10, 0, 10)), (W - 8 * S - 62 * S, H - bar_h + 8 * S))
    d = ImageDraw.Draw(c)
    f = font(15, True)
    d.text((W - 8 * S - 62 * S + (62 * S - tw('Send', f)) / 2, H - bar_h + 12 * S), 'Send', font=f, fill=(240, 244, 250))
    status_and_nav(c, 'Weekend trip', '4 members', back='Chats', right_avatar=avatar('WT', 1, 30))
    return c


# ---------------------------------------------------------------- chat backgrounds
def wallpapers():
    """(id, kind, top, bottom, tile) of every built-in background, read from the table the app itself uses."""
    src = open(os.path.join(HERE, '..', '..', 'core', 'tgl_wallpaper.c')).read()
    rows = re.findall(r'\{ "(\w+)",\s*TGL_WALL_(\w+),\s*0x(\w{6}), 0x(\w{6}), (?:"(\w+)"|NULL) \}', src)
    return [(i, k, tuple(bytes.fromhex(a)), tuple(bytes.fromhex(b)), t) for i, k, a, b, t in rows]


def wallpaper_sheet(out):
    """Contact sheet: each built-in background, 320x250 pt, with a date, two bubbles and a service line."""
    cw, ch, cols = W, 250 * S, 4
    items = wallpapers()
    lines = (len(items) + cols - 1) // cols
    sheet = Image.new('RGB', (cols * (cw + 20) + 20, lines * (ch + 56) + 20), (255, 255, 255))
    for n, (wid, kind, top, bottom, tile) in enumerate(items):
        c = Image.new('RGBA', (cw, ch), top + (255,))
        if kind == 'GRADIENT':
            d = ImageDraw.Draw(c)
            for yy in range(ch):
                t = yy / (ch - 1)
                d.line([(0, yy), (cw, yy)], fill=tuple(int(top[i] * (1 - t) + bottom[i] * t) for i in range(3)) + (255,))
        elif tile:
            t = img(tile)
            for yy in range(0, ch, t.height):
                for xx in range(0, cw, t.width):
                    c.paste(t, (xx, yy))
        alpha = 107 if wid == 'default' else 158          # tgl_wallpaper_pill_alpha
        y = pill(c, 4 * S, 'Today', alpha)
        y = bubble(c, y, False, None, 'How does this look?', '10:31')
        y = bubble(c, y, True, None, 'I like it!', '10:32', status='read')
        pill(c, y, 'Luca added Paolo', alpha)
        x, yy = 20 + (n % cols) * (cw + 20), 20 + (n // cols) * (ch + 56)
        ImageDraw.Draw(sheet).text((x, yy), wid, font=font(14, True), fill=(0, 0, 0))
        sheet.paste(c.convert('RGB'), (x, yy + 36))
    sheet.save(out, optimize=True)


# ---------------------------------------------------------------- contacts
CONTACTS = [('A', [('Anna', 'Bianchi', 4, 'online'), ('Arturo', 'Conti', 1, 'last seen 5 minutes ago')]),
            ('B', [('Beatrice', 'Rossi', 6, 'last seen today at 9:15 AM')]),
            ('C', [('Chiara', 'Neri', 0, 'last seen yesterday at 6:02 PM')]),
            ('D', [('Dario', 'Verdi', 5, 'last seen recently'), ('Dev', 'Chat Bot', 2, 'bot')]),
            ('L', [('Luca', 'Marino', 3, 'online')])]


def contacts_screen():
    c = Image.new('RGBA', (W, H), (255, 255, 255, 255))
    d = ImageDraw.Draw(c)
    y = 64 * S + 44 * S                                      # search bar
    d.rectangle([0, 64 * S, W, y], fill=(197, 204, 212))
    d.rounded_rectangle([8 * S, 64 * S + 8 * S, W - 8 * S, y - 8 * S], radius=14 * S, fill=(255, 255, 255))
    d.text((34 * S, 64 * S + 13 * S), 'Search', font=font(15), fill=(150, 150, 150))
    for letter, people in CONTACTS:
        d.rectangle([0, y, W, y + 22 * S], fill=(224, 228, 233))
        d.text((10 * S, y + 2 * S), letter, font=font(16, True), fill=(80, 90, 100))
        y += 22 * S
        for first, last, uid, st in people:
            c.alpha_composite(avatar(first[0] + last[0], uid, 40), (10 * S, y + int(5.5 * S)))
            f, fb = font(17), font(17, True)
            d.text((60 * S, y + 6 * S), first, font=f, fill=(0, 0, 0))
            d.text((60 * S + tw(first + ' ', f), y + 6 * S), last, font=fb, fill=(0, 0, 0))
            d.text((60 * S, y + 28 * S), st, font=font(14), fill=(46, 107, 199) if st == 'online' else (128, 128, 128))
            y += 51 * S
            d.line([(60 * S, y - 1), (W, y - 1)], fill=(209, 209, 209), width=1)
    idx = font(11, True)
    for i, (letter, _) in enumerate(CONTACTS):
        d.text((W - 14 * S, 64 * S + 60 * S + i * 14 * S), letter, font=idx, fill=(60, 100, 160))
    status_and_nav(c, 'Contacts')
    tab_bar(c, 'Contacts')
    return c


def main():
    if len(sys.argv) > 2 and sys.argv[1] == '--wallpapers':       # make_preview.py --wallpapers OUT.png
        wallpaper_sheet(sys.argv[2])
        return
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, '..', '..', 'docs', 'preview_chats.png')
    a, b, k = dialogs_screen(), conversation_screen(), contacts_screen()
    sheet = Image.new('RGBA', (W * 3 + 80, H + 40), (232, 234, 238, 255))
    sheet.alpha_composite(k, (20, 20))
    sheet.alpha_composite(a, (W + 40, 20))
    sheet.alpha_composite(b, (W * 2 + 60, 20))
    sheet.convert('RGB').save(out, optimize=True)


if __name__ == '__main__':
    main()
