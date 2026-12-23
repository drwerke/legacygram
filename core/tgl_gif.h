/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* GIF bounds and timing arithmetic for animated pictures in chats: a walker over the blocks of a GIF that refuses hostile sizes and
 * frame counts BEFORE ImageIO sees the file, the delay rule, the downsampled size and the number of decoded frames to keep.
 * The pixels are never decoded here (ImageIO does that). Input is hostile: every read is bounds checked, nothing is allocated.
 * Pure functions: no I/O, no state, no logging. */
#ifndef TGL_GIF_H
#define TGL_GIF_H
#include <stddef.h>
#include <stdint.h>

#define TGL_GIF_MAX_SIDE   2048              /* canvas and frame sides */
#define TGL_GIF_MAX_PIXELS (1024 * 1024)     /* canvas and frame area: 4 MB per decoded canvas (a 3GS has 256 MB) */
#define TGL_GIF_MAX_FRAMES 1000
#define TGL_GIF_MAX_BYTES  (8 << 20)         /* the whole file is held in memory while it plays */
#define TGL_GIF_AUTO_BYTES (2 << 20)         /* larger files (GIF or MP4) are only downloaded on a tap */

typedef struct { int width, height, frames; } tgl_gif_info;

/* TGL_OK for a well formed GIF within every limit above; TGL_ERR_PROTO otherwise (out is zeroed). A missing trailer at a block
 * boundary is accepted (common in the wild), a block cut in the middle is not. */
int tgl_gif_scan(const uint8_t *p, size_t n, tgl_gif_info *out);
/* The announced frame delay in seconds -> milliseconds to show the frame: under 20 ms (also 0, negative, NaN) counts as 100 ms,
 * as browsers do; at most 10 s. */
int tgl_gif_delay_ms(double seconds);
/* The size to keep a decoded frame at: inside max_side on both sides, aspect kept, never enlarged, at least 1 x 1. */
void tgl_gif_fit(int w, int h, int max_side, int *dw, int *dh);
/* How many decoded frames of dw x dh to keep ahead within `budget` bytes: 2 to 8 (1 when not even two fit). */
int tgl_gif_window(int dw, int dh, size_t budget);
/* May a file of this announced size be downloaded without a tap? Unknown (<= 0) may not. */
int tgl_gif_auto_download(int64_t size);
#endif
