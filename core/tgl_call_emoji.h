/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Emoji table for the call key verification (see tgl_call_emoji.c for the source and licence). */
#ifndef TGL_CALL_EMOJI_H
#define TGL_CALL_EMOJI_H
#include <stddef.h>
#include <stdint.h>
#define TGL_CALL_EMOJI_COUNT 333
/* UTF-8 string of entry idx (0..332), NULL if out of range. Some entries are several code points (flags, keycaps, family). */
const char *tgl_call_emoji_utf8(unsigned idx);
/* 1 if the entry is drawable by the emoji font of iOS 6 (Unicode <= 6.0, no ZWJ). 0: not guaranteed (3 entries are
 * Unicode 6.1, 1 is a ZWJ family drawn as three glyphs): the UI should show the index or a text fallback instead. */
int tgl_call_emoji_ios6_ok(unsigned idx);
/* 0 ok, 1 Unicode 6.1 (unverified on iOS 6), 2 ZWJ sequence (split into three glyphs), -1 out of range. */
int tgl_call_emoji_ios6_class(unsigned idx);
#endif
