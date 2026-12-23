/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Files we send as they are: their type, whether another app really handed them to us, and removing the place and date from a
 * picture without recompressing it. Pure functions plus two that work on files; safe from any thread. */
#ifndef TGL_OUTFILE_H
#define TGL_OUTFILE_H
#include <stddef.h>
#include <stdint.h>

/* The MIME type to announce: `claimed` when it is a well formed "type/subtype", else by the ending of name, else
 * application/octet-stream. */
void tgl_mime_for_file(const char *claimed, const char *name, char *out, size_t cap);
/* 1: path is a regular file (not a link) below a folder where the system puts files other apps open with us: Documents/Inbox or
 * tmp/<id>-Inbox under home. Any other path is refused: a file URL must never make us send our own store. */
int tgl_outfile_in_inbox(const char *path, const char *home);
/* Copy of a JPEG without EXIF, GPS, XMP, comments or anything appended; the picture data is untouched. An orientation other than
 * upright is kept in a new EXIF block holding that one tag. *out is malloc'ed. TGL_ERR_ARG / TGL_ERR_MEM as tgl_jpeg_sanitize. */
int tgl_jpeg_strip_place(const uint8_t *in, size_t n, uint8_t **out, size_t *outn);
/* Copy of a PNG with only the chunks that draw it (no eXIf, text or time). *out is malloc'ed. */
int tgl_png_strip(const uint8_t *in, size_t n, uint8_t **out, size_t *outn);
#endif
