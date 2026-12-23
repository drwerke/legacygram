/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* tgl_diskuse.c */
#include "tgl_diskuse.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const unsigned tgl_du_choices_mb[TGL_DU_CHOICES] = { 20, 40, 100, 250, 500 };

unsigned tgl_du_limit_mb(long stored)
{
    int i;
    for (i = 0; i < TGL_DU_CHOICES; i++)
        if (stored == (long)tgl_du_choices_mb[i]) return tgl_du_choices_mb[i];
    return TGL_DU_DEFAULT_MB;
}

typedef struct { double used; size_t i; } du_order;

static int du_older(const void *a, const void *b)
{
    const du_order *x = a, *y = b;
    if (x->used < y->used) return -1;
    if (x->used > y->used) return 1;
    return x->i < y->i ? -1 : x->i > y->i;
}

long tgl_du_plan(const tgl_du_entry *e, size_t n, uint64_t limit, uint64_t free_bytes, size_t fresh, uint8_t *drop)
{
    uint64_t total = 0, target;
    du_order *o;
    size_t i, m = 0;
    long gone = 0;
    int low = free_bytes < TGL_DU_FREE_FLOOR && fresh < n;
    if (!n) return 0;
    memset(drop, 0, n);
    for (i = 0; i < n; i++) total += e[i].size;
    target = total > limit ? limit / 5 * 4 : total;
    if (low && total - e[fresh].size < target) target = total - e[fresh].size;      /* what it was before this file */
    if (total <= target) return 0;
    o = malloc(n * sizeof *o);
    if (!o) return -1;
    for (i = 0; i < n; i++)
        if (i != fresh) { o[m].used = e[i].used; o[m].i = i; m++; }
    qsort(o, m, sizeof *o, du_older);
    for (i = 0; i < m && total > target; i++) {
        drop[o[i].i] = 1;
        total -= e[o[i].i].size;
        gone++;
    }
    free(o);
    if (low && total > target) { drop[fresh] = 1; gone++; }
    return gone;
}

int tgl_du_format(uint64_t bytes, const char *sep, char *out, size_t cap)
{
    int unit = TGL_DU_B;
    uint64_t scale = 1, tenths, whole;
    while (unit < TGL_DU_GB && bytes / scale >= 1024) { scale *= 1024; unit++; }
    if (unit < TGL_DU_MB) {
        whole = (bytes + scale / 2) / scale;
        if (whole < 1024) { snprintf(out, cap, "%llu", (unsigned long long)whole); return unit; }
        scale *= 1024;                                /* rounding reached the next unit */
        unit++;
    }
    tenths = bytes / scale * 10 + (bytes % scale * 10 + scale / 2) / scale;
    if (tenths >= 10240 && unit < TGL_DU_GB) { tenths = 10; unit++; }
    if (tenths % 10) snprintf(out, cap, "%llu%s%llu", (unsigned long long)(tenths / 10), sep, (unsigned long long)(tenths % 10));
    else snprintf(out, cap, "%llu", (unsigned long long)(tenths / 10));
    return unit;
}

static int du_prefix(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

int tgl_du_temp_kind(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (du_prefix(name, "tglvideo-gif-")) return TGL_DU_TMP_GIF;
    if (du_prefix(name, "tglvideo-")) return TGL_DU_TMP_VIDEO;
    if (du_prefix(name, "tgl-once-")) return TGL_DU_TMP_ONCE;
    if (!strcmp(name, "tglopen")) return TGL_DU_TMP_OPEN;
    if (!strcmp(name, "tglsend") || !strcmp(name, "h264") || !strcmp(name, "capture") || du_prefix(name, "trim.") ||
        (dot && (!strcmp(dot, ".mov") || !strcmp(dot, ".MOV")))) return TGL_DU_TMP_KEEP;
    return TGL_DU_TMP_OTHER;
}
