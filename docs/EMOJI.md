# Emoji on iOS 6

Apple Color Emoji on iOS 6 covers the Unicode 6.0 era set. Skin tones, ZWJ sequences (families, professions),
most flags and everything after Unicode 7 show as empty boxes or as broken sequences. Legacygram splits message
text into emoji clusters and draws the ones iOS 6 cannot draw from Twemoji pictures.

## Pieces

| File | Role |
|---|---|
| `core/tgl_emoji.{h,c}` | Cluster segmentation (UTS #51) and classification. C99, no allocation, UTF-8 and UTF-16. |
| `core/tgl_emoji_data.{h,c}` | Tables. `tgl_emoji_data.c` is generated, do not edit. |
| `ios/tools/make_emoji.py` | Generates the tables and the PNG atlases from the official data. |
| `ios/TGLApp/TGLEmojiText.{h,m}` | CoreText glue: run delegates, drawing, cache, sizing. |
| `ios/Resources/emoji/emoji{20,40}_NNN.png` | Atlases, 16 x 16 cells, 20 px (1x) and 40 px (Retina). |
| `tests/test_emoji.c` | Host test (all RGI sequences, tricky cases, hostile input, fuzz). |

## Classes

- Native: iOS 6 draws it. Unicode 6.0 single emoji (698), 12 keycaps, 10 flags (CN DE ES FR GB IT JP KR RU US).
- Image: drawn from the atlas (3233 clusters, 13 pages). 280 of them are single emoji of Unicode 7.0 or older that iOS 6
  may or may not have; the app asks the system font at run time (`CTFontGetGlyphsForCharacters` on `AppleColorEmoji`)
  and uses the picture only if there is no glyph.
- Simplified: a cluster with no picture (a made-up or future ZWJ sequence) is cut at the last ZWJ or skin tone that
  leaves something drawable, so a family never turns into four boxes.

The native set is the emoji-test.txt version tag E0.6, which is the set of the first Unicode emoji release. This is a
proxy for Apple's 2012 font, not a dump of it: see "Doubts" below.

## Rebuilding

    python3 -I ios/tools/make_emoji.py --fetch      # first time: downloads, then checks SHA-256
    python3 -I ios/tools/make_emoji.py              # tables + atlases (needs Pillow)

Sources (pinned by SHA-256 in the script, never executed, the Twemoji archive is read in memory and not extracted):

- Unicode 17.0.0: `emoji-test.txt`, `emoji-sequences.txt`, `emoji-zwj-sequences.txt`, `emoji-data.txt`, `DerivedAge.txt`
  from https://www.unicode.org/Public/17.0.0/ (stored in `toolchain/dl-unicode/`, hashes in `SHA256SUMS`).
- Twemoji 17.0.3, the `jdecked/twemoji` fork, tag `v17.0.3`, archive SHA-256
  `a0855654b633045ae2337537e77f1bb4361162f7fcd910e613eaab1d6d9c5fca` (stored in `toolchain/dl-twemoji/`).

The 72 x 72 PNGs are scaled to 20 and 40 px with Lanczos and packed into 256-cell pages in tiers (single emoji, flags,
ZWJ, skin tones), so ordinary chats touch the first pages only. Pages are 256-colour PNGs: visually the same on this
flat artwork and 5 times smaller (1.27 MB instead of 6.7 MB at 40 px). Options if the bundle must shrink:
`--drop-tier 3` removes the skin tones (about 2030 images, 0.7 MB less at 40 px; they then show the plain emoji),
`--quant 128`, or ship only the 40 px pages and scale down on 1x devices.

## Attribution (for the About screen and THIRD_PARTY.md)

About screen, one line:

    Emoji graphics: Twemoji, CC-BY 4.0, (c) Twitter, Inc. and other contributors, (c) Jason Sofonia and Justine De Caires.

THIRD_PARTY.md entry:

    ## Twemoji 17.0.3 (jdecked/twemoji), graphics CC-BY 4.0, code MIT
    The emoji pictures (ios/Resources/emoji/*.png) are scaled and re-packed from the 72x72 PNGs of Twemoji
    https://github.com/jdecked/twemoji (tag v17.0.3). Graphics: Copyright 2014-2021 Twitter, Inc. and other contributors,
    Copyright 2022-present Jason Sofonia and Justine De Caires, licensed under CC-BY 4.0
    (https://creativecommons.org/licenses/by/4.0/). Changes: resized to 20 and 40 px, packed in atlases, colours
    reduced to 256 per page. The generator script (MIT) only reads the files. Unicode emoji data files are used under the
    Unicode License v3 (https://www.unicode.org/license.txt).

## Doubts

- The iOS 6.1 repertoire was not dumped from a device. E0.6 is certain for what it includes; some E0.7/E1.0 emoji
  that iOS 6 does have are drawn as pictures (harmless, only a different look) unless they are in the probe set.
  The probe covers single emoji up to Unicode 7.0 only. Flags beyond the ten original ones are always pictures,
  although iOS 6 may draw more of them.
- `TGL_PIC_SCALE` (1.25 em) and `TGL_PIC_ASC` (0.8) in `TGLEmojiText.m` match Apple's glyph size by estimate and
  need a check on a 3GS next to a native emoji.
