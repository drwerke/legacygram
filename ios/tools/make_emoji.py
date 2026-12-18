#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Builds the emoji tables (core/tgl_emoji_data.c) and the PNG atlases for iOS 6.

Run with:  python3 -I ios/tools/make_emoji.py [--fetch] [--out DIR] [--quant N] [--drop-tier T ...] [--dry]

Why this exists: iOS 6 Apple Color Emoji only knows the Unicode 6.0 era repertoire (no skin tones, no ZWJ
sequences, no new flags, nothing after Unicode 7). Everything else is drawn from Twemoji images. This script
decides, from official Unicode data, which clusters need an image and renders only those.

Inputs (verified against pinned SHA-256, treated as untrusted data, never executed or extracted to disk):
  toolchain/dl-unicode/{emoji-test,emoji-sequences,emoji-zwj-sequences,emoji-data,DerivedAge}.txt   (Unicode 17.0.0)
  toolchain/dl-twemoji/twemoji-17.0.3.tar.gz                                                        (jdecked/twemoji v17.0.3)
Outputs:
  core/tgl_emoji_data.c                 generated tables (do not edit by hand)
  <out>/emoji{20,40}_NNN.png            atlas pages, 16x16 cells (default out: ios/Resources/emoji)
  build/emoji/manifest.txt              counts and sizes
Only Pillow is needed (no rsvg/cairo): Twemoji ships 72x72 PNGs, which are downscaled with Lanczos in
premultiplied space (Pillow does that for RGBA) so edges do not get dark fringes.
"""
import argparse
import hashlib
import io
import os
import re
import sys
import tarfile
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
UNI = os.path.join(ROOT, "toolchain", "dl-unicode")
TWD = os.path.join(ROOT, "toolchain", "dl-twemoji")
UNI_BASE = "https://www.unicode.org/Public/17.0.0/"
UNI_FILES = {   # name -> (url suffix, sha256)
    "emoji-test.txt": ("emoji/emoji-test.txt", "1d8a944f88d7952f7ef7c5167fef3c67995bcae24543949710231b03a201acda"),
    "emoji-sequences.txt": ("emoji/emoji-sequences.txt", "12cc8267dc33cbd11ed32bcf6fc5dc2ad9c7a77bae1bdfba2f41b1b9b3ead8dd"),
    "emoji-zwj-sequences.txt": ("emoji/emoji-zwj-sequences.txt", "5b25441daed2322b068c5e70cda522946a4f0274df864445a1965a92e5fc5cad"),
    "emoji-data.txt": ("ucd/emoji/emoji-data.txt", "2cb2bb9455cda83e8481541ecf5b6dfda66a3bb89efa3fa7c5297eccf607b72b"),
    "DerivedAge.txt": ("ucd/DerivedAge.txt", "f8ecdf768bdc210f201abd271d9bc587825618a86a7046a8146cc816393f1998"),
}
TW_NAME = "twemoji-17.0.3.tar.gz"
TW_URL = "https://github.com/jdecked/twemoji/archive/refs/tags/v17.0.3.tar.gz"
TW_SHA = "a0855654b633045ae2337537e77f1bb4361162f7fcd910e613eaab1d6d9c5fca"

COLS = ROWS = 16
CELLS = COLS * ROWS
FE0F, ZWJ, KEYCAP = 0xFE0F, 0x200D, 0x20E3
MODS = range(0x1F3FB, 0x1F400)
HASH_SEED = 0xCBF29CE484222325
M64 = (1 << 64) - 1


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def fetch(path, url):
    if not os.path.exists(path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        if not url.startswith("https://www.unicode.org/") and not url.startswith("https://github.com/jdecked/twemoji/"):
            raise SystemExit("refusing to download from " + url)
        urllib.request.urlretrieve(url, path)


def verify_sources(do_fetch):
    for name, (suf, want) in UNI_FILES.items():
        path = os.path.join(UNI, name)
        if do_fetch:
            fetch(path, UNI_BASE + suf)
        if not os.path.exists(path):
            raise SystemExit("missing %s (run with --fetch)" % path)
        got = sha256(path)
        if got != want:
            raise SystemExit("SHA-256 mismatch for %s: %s (expected %s)" % (name, got, want))
    path = os.path.join(TWD, TW_NAME)
    if do_fetch:
        fetch(path, TW_URL)
    if not os.path.exists(path) or sha256(path) != TW_SHA:
        raise SystemExit("Twemoji archive missing or SHA-256 mismatch")


def fnv(cps):
    """FNV-1a 64 over the code points (4 bytes each, little endian). Mirrored by tgl_emoji.c."""
    h = HASH_SEED
    for c in cps:
        for k in range(4):
            h ^= (c >> (8 * k)) & 0xFF
            h = (h * 0x100000001B3) & M64
    return h


def norm(cps):
    return tuple(c for c in cps if c != FE0F)


def parse_test():
    """RGI list: [(cps, status, version(float), group)] in file order."""
    out, group = [], ""
    for ln in open(os.path.join(UNI, "emoji-test.txt"), encoding="utf-8"):
        if ln.startswith("# group:"):
            group = ln.split(":", 1)[1].strip()
            continue
        if ln.startswith("#") or not ln.strip():
            continue
        m = re.match(r"([0-9A-F ]+?)\s*;\s*([a-z-]+)\s*#\s*\S+\s+E(\d+\.\d+)", ln)
        if not m:
            raise SystemExit("bad emoji-test line: " + ln[:60])
        cps = tuple(int(x, 16) for x in m.group(1).split())
        out.append((cps, m.group(2), float(m.group(3)), group))
    return out


def parse_prop(path, want):
    """Ranges (lo, hi) of code points having property `want` in emoji-data.txt."""
    r = []
    for ln in open(path, encoding="utf-8"):
        ln = ln.split("#", 1)[0].strip()
        if not ln:
            continue
        rng, prop = [x.strip() for x in ln.split(";")]
        if prop != want:
            continue
        a, _, b = rng.partition("..")
        r.append((int(a, 16), int(b or a, 16)))
    return merge(r)


def parse_age():
    age = {}
    for ln in open(os.path.join(UNI, "DerivedAge.txt"), encoding="utf-8"):
        ln = ln.split("#", 1)[0].strip()
        if not ln:
            continue
        rng, v = [x.strip() for x in ln.split(";")]
        a, _, b = rng.partition("..")
        for c in range(int(a, 16), int(b or a, 16) + 1):
            age[c] = float(v)
    return age


def merge(pts):
    pts = sorted(pts)
    out = []
    for a, b in pts:
        if out and a <= out[-1][1] + 1:
            out[-1] = (out[-1][0], max(out[-1][1], b))
        else:
            out.append((a, b))
    return out


def ranges_of(cps):
    return merge([(c, c) for c in cps])


def crosscheck(rgi):
    """Every sequence of emoji-sequences/zwj-sequences must be in emoji-test (same RGI set)."""
    have = set(norm(c) for c, _, _, _ in rgi)
    for fn in ("emoji-sequences.txt", "emoji-zwj-sequences.txt"):
        for ln in open(os.path.join(UNI, fn), encoding="utf-8"):
            ln = ln.split("#", 1)[0].strip()
            if not ln:
                continue
            f = [x.strip() for x in ln.split(";")]
            if f[1] in ("Basic_Emoji", "Emoji_Keycap_Sequence", "RGI_Emoji_Flag_Sequence", "RGI_Emoji_Tag_Sequence",
                        "RGI_Emoji_Modifier_Sequence", "RGI_Emoji_ZWJ_Sequence"):
                a, _, b = f[0].partition("..")
                lo, hi = int(a.split()[0], 16), int((b or a).split()[0], 16)
                if " " in f[0] or b == "":
                    seqs = [tuple(int(x, 16) for x in f[0].split())]
                else:
                    seqs = [(c,) for c in range(lo, hi + 1)]
                for s in seqs:
                    if norm(s) not in have:
                        raise SystemExit("in %s but not in emoji-test: %s" % (fn, s))


def twemoji_images():
    """{normalized cps: png bytes} read straight from the tarball (never extracted)."""
    from PIL import Image
    out = {}
    with tarfile.open(os.path.join(TWD, TW_NAME), "r:gz") as t:
        for mem in t:
            m = re.match(r"^[^/]+/assets/72x72/([0-9a-f]+(?:-[0-9a-f]+)*)\.png$", mem.name)
            if not m or not mem.isfile() or mem.size > 100000:
                continue
            cps = tuple(int(x, 16) for x in m.group(1).split("-"))
            data = t.extractfile(mem).read()
            im = Image.open(io.BytesIO(data))
            if im.size != (72, 72):
                continue
            out.setdefault(norm(cps), data)
    return out


def tier_of(nk):
    if any(c in MODS for c in nk) and len(nk) > 1:
        return 3                      # skin tones: the big, rarely used bulk
    if len(nk) == 1 or nk[-1] == KEYCAP:
        return 0                      # single emoji
    if 0x1F1E6 <= nk[0] <= 0x1F1FF or nk[0] == 0x1F3F4:
        return 1                      # flags
    return 2                          # ZWJ and other sequences without tones


def fmt_ranges(name, r):
    s = "const tgl_emoji_range %s[] = {\n" % name
    for i in range(0, len(r), 6):
        s += "    " + " ".join("{0x%X,0x%X}," % x for x in r[i:i + 6]) + "\n"
    return s + "};\nconst unsigned %s_count = %d;\n\n" % (name, len(r))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--fetch", action="store_true")
    ap.add_argument("--out", default=os.path.join(ROOT, "ios", "Resources", "emoji"))
    ap.add_argument("--quant", type=int, default=256, help="palette size (0 = truecolor PNG; 256 is visually lossless on this flat art and 5x smaller)")
    ap.add_argument("--drop-tier", type=int, action="append", default=[], help="0 single,1 flags,2 zwj,3 skin tones")
    ap.add_argument("--dry", action="store_true", help="tables only, no PNG")
    ap.add_argument("--probe-max-age", type=float, default=7.0)
    a = ap.parse_args()
    verify_sources(a.fetch)
    rgi = parse_test()
    crosscheck(rgi)
    age = parse_age()
    emoji = parse_prop(os.path.join(UNI, "emoji-data.txt"), "Emoji")
    pres = parse_prop(os.path.join(UNI, "emoji-data.txt"), "Emoji_Presentation")
    # The segmenter handles ASCII keycap bases and regional indicators itself, so they are not in the table.
    def drop(r):
        out = []
        for lo, hi in r:
            for c in range(lo, hi + 1):
                if c < 0x80 or 0x1F1E6 <= c <= 0x1F1FF:
                    continue
                out.append((c, c))
        return merge(out)
    emoji, pres = drop(emoji), drop(pres)

    # Sure native: the Unicode 6.0 emoji set (emoji-test version tag E0.6; the 2010 carrier-derived repertoire that
    # iOS 5/6 shipped). Singles, 12 keycaps and the 10 original flags.
    nat_single, nat_flags = set(), []
    first_ver = {}
    for cps, st, ver, grp in rgi:
        k = norm(cps)
        first_ver[k] = min(ver, first_ver.get(k, 99))
    for k, v in first_ver.items():
        if v > 0.6:
            continue
        if len(k) == 1 and k[0] >= 0x80 and not 0x1F1E6 <= k[0] <= 0x1F1FF:
            nat_single.add(k[0])
        elif len(k) == 2 and 0x1F1E6 <= k[0] <= 0x1F1FF:
            nat_flags.append(k)
    nat_single = set(c for c in nat_single if c not in MODS)
    nat_flags.sort()
    # Probe: single emoji that iOS 6 might have (Unicode <= 7.0) but that are not in the sure set. The device checks
    # the real font (CTFontGetGlyphsForCharacters) at run time; the image is the fallback.
    probe = set()
    for k in first_ver:
        if len(k) == 1 and k[0] >= 0x80 and k[0] not in nat_single and not 0x1F1E6 <= k[0] <= 0x1F1FF \
                and k[0] not in MODS and age.get(k[0], 99) <= a.probe_max_age:
            probe.add(k[0])

    tw = twemoji_images()
    keys, missing = {}, []
    flagset = set(nat_flags)
    for cps, st, ver, grp in rgi:
        k = norm(cps)
        if (len(k) == 1 and k[0] in nat_single) or k in flagset or (len(k) == 2 and k[1] == KEYCAP and k[0] < 0x80):
            continue
        if k in keys:
            continue
        if k not in tw:
            missing.append(k)
            continue
        keys[k] = 1
    keys = list(keys)
    keys = [k for k in keys if tier_of(k) not in a.drop_tier]
    # Tiered order, each tier starts on a fresh page: a normal chat only touches the first few pages.
    order, tiers = [], {}
    for t in range(4):
        part = [k for k in keys if tier_of(k) == t]
        while len(order) % CELLS:
            order.append(None)
        tiers[t] = (len(order) // CELLS, len(part))
        order.extend(part)
    while len(order) % CELLS:
        order.append(None)
    pages = len(order) // CELLS

    entries, seen = [], {}
    for idx, k in enumerate(order):
        if k is None:
            continue
        h = fnv(k)
        if h in seen:
            raise SystemExit("hash collision %s %s" % (k, seen[h]))
        seen[h] = k
        entries.append((h, idx // CELLS, idx % CELLS, 1 if (len(k) == 1 and k[0] in probe) else 0))
    entries.sort()

    c = ["/* SPDX-License-Identifier: GPL-3.0-or-later\n * Copyright (C) 2026 Legacygram contributors */\n",
         "/* GENERATED by ios/tools/make_emoji.py from Unicode 17.0.0 emoji data and Twemoji 17.0.3. Do not edit. */\n",
         '#include "tgl_emoji_data.h"\n\n',
         "/* Emoji=Yes, minus ASCII and regional indicators (handled in code). */\n", fmt_ranges("tgl_emoji_t_emoji", emoji),
         "/* Emoji_Presentation=Yes (same exclusions). */\n", fmt_ranges("tgl_emoji_t_pres", pres),
         "/* Single emoji that Apple Color Emoji on iOS 6 certainly draws (emoji-test version <= E0.6). */\n",
         fmt_ranges("tgl_emoji_t_native", ranges_of(nat_single)),
         "/* Single emoji iOS 6 may draw (Unicode age <= %.1f): the device probes the font, the image is the fallback. */\n" % a.probe_max_age,
         fmt_ranges("tgl_emoji_t_probe", ranges_of(probe)),
         "/* The ten flags of Unicode 6.0, as two regional indicators each. */\n",
         "const unsigned tgl_emoji_native_flags[][2] = {\n" + "".join("    {0x%X,0x%X},\n" % f for f in nat_flags) + "};\n",
         "const unsigned tgl_emoji_native_flags_count = %d;\n\n" % len(nat_flags),
         "/* Sorted by hash: FNV-1a 64 of the code points without VS16. {hash, page, cell, flags(1=probe)}. */\n",
         "const tgl_emoji_entry tgl_emoji_index[] = {\n"]
    for i in range(0, len(entries), 3):
        c.append("    " + " ".join("{0x%XULL,%d,%d,%d}," % e for e in entries[i:i + 3]) + "\n")
    c.append("};\nconst unsigned tgl_emoji_index_count = %d;\nconst unsigned tgl_emoji_t_pages = %d;\n" % (len(entries), pages))
    p = os.path.join(ROOT, "core", "tgl_emoji_data.c")
    open(p, "w").write("".join(c))

    os.makedirs(os.path.join(ROOT, "build", "emoji"), exist_ok=True)
    mf = ["unicode 17.0.0, twemoji 17.0.3", "rgi sequences: %d" % len(rgi),
          "native singles (sure): %d, native flags: %d, probe singles: %d" % (len(nat_single), len(nat_flags), len(probe)),
          "images: %d  pages: %d  twemoji missing for rgi: %d" % (len(entries), pages, len(missing))]
    for t in range(4):
        mf.append("tier %d: first page %d, %d images" % (t, tiers[t][0], tiers[t][1]))
    if not a.dry:
        from PIL import Image
        os.makedirs(a.out, exist_ok=True)
        total = {20: 0, 40: 0}
        for size in (20, 40):
            for pg in range(pages):
                atlas = Image.new("RGBA", (COLS * size, ROWS * size), (0, 0, 0, 0))
                for cell in range(CELLS):
                    k = order[pg * CELLS + cell]
                    if k is None:
                        continue
                    im = Image.open(io.BytesIO(tw[k])).convert("RGBA").resize((size, size), Image.LANCZOS)
                    atlas.paste(im, ((cell % COLS) * size, (cell // COLS) * size))
                if a.quant:
                    atlas = atlas.quantize(a.quant, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE)
                fn = os.path.join(a.out, "emoji%d_%03d.png" % (size, pg))
                atlas.save(fn, optimize=True)
                total[size] += os.path.getsize(fn)
        for size in (20, 40):
            mf.append("atlas %dpx: %.2f MB" % (size, total[size] / 1e6))
    open(os.path.join(ROOT, "build", "emoji", "manifest.txt"), "w").write("\n".join(mf) + "\n")
    print("\n".join(mf))


if __name__ == "__main__":
    main()
