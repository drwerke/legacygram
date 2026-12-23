/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The second H.264 encoder backend of tgl_vhw, and the choice between the two. Where an app may not open the codec (the
 * sandbox), the system's movie writer still encodes in hardware, in its own process: camera pictures go in, and the NAL units
 * are read back from the growing file. The writer cannot be told anything once started, gives out a picture only when the next
 * one comes, and was seen to stop for half a minute; so this module replaces writers (overlapping, to hide the start) for key
 * frames, new bit rates and short files, watches each one, and gives up for the rest of the call after repeated faults.
 * The platform part (tgl_wr_io) never blocks; everything that decides is here. */
#ifndef TGL_VWRITER_H
#define TGL_VWRITER_H
#include "tgl_vhw.h"

typedef struct tgl_wr_io {             /* every call returns at once */
    void *ctx;
    int (*usable)(void *ctx);
    void *(*open)(void *ctx, int w, int h, int fps, int kbps);                   /* NULL: failed */
    int (*state)(void *w);             /* 0: starting, 1: takes pictures and params are known, -1: failed */
    int (*put)(void *w, void *picture, int64_t ms);                              /* 1: taken, 0: busy */
    int (*params)(void *w, tgl_h264_params *ps);                                 /* 1: given */
    long (*read)(void *w, uint64_t off, uint8_t *buf, size_t cap);               /* bytes of the file at off; 0: none yet */
    void (*close)(void *w);            /* the writer and its file go away, later if need be */
    int64_t (*clock_ms)(void *ctx);
    void (*sleep_ms)(void *ctx, int ms);
} tgl_wr_io;

typedef struct tgl_vwriter tgl_vwriter;

/* direct: the session backend, tried first (may be NULL); its pic_* functions serve both. io must outlive the object. */
tgl_vwriter *tgl_vwriter_new(const tgl_wr_io *io, const tgl_vhw *direct, const tgl_vhw *pictures);
void tgl_vwriter_free(tgl_vwriter *v);
/* What the video engine is given; lives as long as the object. */
const tgl_vhw *tgl_vwriter_ops(tgl_vwriter *v);

#define TGL_VWRITER_ROTATE_MS 30000    /* a new file, so that no file grows large */
#define TGL_VWRITER_MIN_RESTART_MS 2000
#define TGL_VWRITER_STALL_MS 700       /* a running writer that gives nothing although pictures go in */
#define TGL_VWRITER_START_MS 2500      /* a new one has this long for its first picture */
#define TGL_VWRITER_FAULTS 3           /* this many without a good stretch: no more writers in this call */
#endif
