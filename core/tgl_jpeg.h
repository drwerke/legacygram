/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* JPEG metadata stripping for pictures we send. The core never decodes pixels: it only walks the marker segments.
 * Why here and not only in the UI: the guarantee "no EXIF / GPS / maker notes leave the device" must hold for the exact bytes
 * that go on the wire, and must be testable on the host. Pure functions, safe from any thread. */
#ifndef TGL_JPEG_H
#define TGL_JPEG_H
#include <stddef.h>
#include <stdint.h>

/* Walks a baseline or progressive JPEG (SOF0, SOF1, SOF2; 8 bit; 1 or 3 components) and writes a copy that holds only what a
 * decoder needs: SOI, DQT, DHT, DRI, SOF, SOS with its entropy coded data, EOI. Every APPn segment (EXIF, XMP, ICC, Adobe,
 * thumbnails ...) and every COM segment is dropped; the only exception is a plain JFIF APP0 without a thumbnail (16 bytes). Bytes
 * after EOI are dropped. *out is malloc'ed (caller frees; wipe it if it is sensitive). w and h (optional) get the size of the
 * frame header. TGL_ERR_ARG: not a JPEG we accept (truncated, no EOI, no SOF or SOS, unsupported process, zero size);
 * TGL_ERR_MEM. The input is hostile: every length is checked. */
int tgl_jpeg_sanitize(const uint8_t *in, size_t n, uint8_t **out, size_t *outn, int *w, int *h);
/* 1 if the file contains any APPn or COM segment other than the plain JFIF APP0 described above, or trailing bytes after EOI;
 * 0 if clean; -1 if it cannot be parsed. Used to prove (in tests and in the app) that what leaves the device is clean. */
int tgl_jpeg_has_metadata(const uint8_t *in, size_t n);
#endif
