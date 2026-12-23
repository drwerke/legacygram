/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* tgl_diskuse: the decisions behind what the app keeps on the device: the size limit of the media cache, which files of it go,
 * how a size is written, and what a name in the temporary folder is. Pure functions: no files, no globals, any thread. */
#ifndef TGL_DISKUSE_H
#define TGL_DISKUSE_H
#include <stddef.h>
#include <stdint.h>

#define TGL_DU_CHOICES 5
#define TGL_DU_DEFAULT_MB 40u
/* With less free space than this on the device the media cache does not grow: a new file only replaces older ones. */
#define TGL_DU_FREE_FLOOR (200ull << 20)

extern const unsigned tgl_du_choices_mb[TGL_DU_CHOICES];
/* The limit to use for a stored preference (which may be absent: 0, or anything else): one of the choices. */
unsigned tgl_du_limit_mb(long stored);

typedef struct {
    uint64_t size;
    double used;                 /* last use; larger is more recent */
} tgl_du_entry;

#define TGL_DU_NONE ((size_t)-1)
/* Which files go: sets drop[i] for each. Over `limit` bytes the least recently used go until 80 % of it is left. `fresh` is the
 * index of the file just written (TGL_DU_NONE: none); it stays, except when the device is low on space (`free_bytes` under the
 * floor) and nothing else can make room, so that the cache never grows then. Returns how many go, or -1 (no memory). */
long tgl_du_plan(const tgl_du_entry *e, size_t n, uint64_t limit, uint64_t free_bytes, size_t fresh, uint8_t *drop);

enum { TGL_DU_B = 0, TGL_DU_KB, TGL_DU_MB, TGL_DU_GB };
/* The number of a size, without its unit, which is returned (TGL_DU_*; 1 KB = 1024). One decimal from MB up, left out when it
 * is zero; `sep` is the locale's decimal separator. */
int tgl_du_format(uint64_t bytes, const char *sep, char *out, size_t cap);

/* What a name in the temporary folder is. Without a sandbox that folder is shared, so anything not known is not ours. */
enum {
    TGL_DU_TMP_OTHER = 0,        /* not ours: neither counted nor touched */
    TGL_DU_TMP_VIDEO,            /* the file of the video player */
    TGL_DU_TMP_GIF,              /* the file of the GIF player */
    TGL_DU_TMP_ONCE,             /* disappearing media being shown */
    TGL_DU_TMP_OPEN,             /* the folder of files opened in other apps */
    TGL_DU_TMP_KEEP              /* being sent or recorded, or of a call: counted, never deleted here */
};
int tgl_du_temp_kind(const char *name);
#endif
