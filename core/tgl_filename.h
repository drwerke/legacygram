/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* File names that come with received files, and what kind of thing they name. The name is written by a stranger: it becomes a file
 * on our disk and is shown to the user, so it must not leave its folder, hide, or lie about its ending. */
#ifndef TGL_FILENAME_H
#define TGL_FILENAME_H
#include <stddef.h>

#define TGL_FILENAME_MAX 120          /* bytes of a name we make, the ending included */

/* A safe single path component from `name` (any bytes), written to out[cap] (cap > TGL_FILENAME_MAX): no / \ :, no control,
 * invisible or text-direction characters, no leading dot or space, no trailing dot or space, invalid UTF-8 replaced, at most
 * TGL_FILENAME_MAX bytes with the ending kept. Never empty ("file"). */
void tgl_filename_sanitize(const char *name, char *out, size_t cap);
/* 1: the file can install something or run code (ipa, deb, profiles, web pages, scripts, ...), by its ending or its MIME type
 * (either may be NULL or ""): ask before downloading, and never render it ourselves. */
int tgl_filename_risky(const char *name, const char *mime);
/* 1: a kind the system's preview can show (documents, text, pictures, sound, video), by the ending; never a risky one. */
int tgl_filename_previewable(const char *name, const char *mime);
#endif
