/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Test helpers: parameter sets of a baseline stream of a given size, and length-prefixed NAL units. */
#include "tgl_h264rtp.h"
#include <string.h>

typedef struct { uint8_t d[64]; size_t bit; } h264_bits;
static void h264_put(h264_bits *b, unsigned v, int n)
{
    while (n-- > 0) { if ((v >> n) & 1) b->d[b->bit / 8] |= (uint8_t)(0x80 >> (b->bit % 8)); b->bit++; }
}
static void h264_ue(h264_bits *b, unsigned v)
{
    int n = 0;
    while ((v + 1) >> (n + 1)) n++;
    h264_put(b, 0, n); h264_put(b, v + 1, n + 1);
}
static void h264_fake_params(tgl_h264_params *ps, int w, int h)
{
    h264_bits b;
    unsigned wm = (unsigned)(w + 15) / 16, hm = (unsigned)(h + 15) / 16;
    size_t n, i;
    int zeros = 0, out = 1;
    memset(&b, 0, sizeof b); memset(ps, 0, sizeof *ps);
    h264_put(&b, 66, 8); h264_put(&b, 0xe0, 8); h264_put(&b, 31, 8);
    h264_ue(&b, 0); h264_ue(&b, 0); h264_ue(&b, 0); h264_ue(&b, 0);        /* id, frame_num bits, poc type 0 and its bits */
    h264_ue(&b, 1); h264_put(&b, 0, 1);                                    /* reference frames, no gaps */
    h264_ue(&b, wm - 1); h264_ue(&b, hm - 1);
    h264_put(&b, 1, 1); h264_put(&b, 1, 1);                                /* frames only, 8x8 inference */
    if (wm * 16 != (unsigned)w || hm * 16 != (unsigned)h) {
        h264_put(&b, 1, 1); h264_ue(&b, 0); h264_ue(&b, (wm * 16 - (unsigned)w) / 2); h264_ue(&b, 0); h264_ue(&b, (hm * 16 - (unsigned)h) / 2);
    } else h264_put(&b, 0, 1);
    h264_put(&b, 0, 1); h264_put(&b, 1, 1);
    n = (b.bit + 7) / 8;
    ps->sps[0] = 0x67;
    for (i = 0; i < n; i++) {                                              /* emulation prevention */
        if (zeros >= 2 && b.d[i] <= 3) { ps->sps[out++] = 3; zeros = 0; }
        ps->sps[out++] = b.d[i];
        zeros = b.d[i] ? 0 : zeros + 1;
    }
    ps->sps_n = out;
    ps->pps[0] = 0x68; ps->pps[1] = 0xce; ps->pps[2] = 0x3c; ps->pps[3] = 0x80; ps->pps_n = 4;
}
static size_t h264_fake_add(uint8_t *f, size_t n, const uint8_t *nal, size_t len)
{
    f[n] = (uint8_t)(len >> 24); f[n + 1] = (uint8_t)(len >> 16); f[n + 2] = (uint8_t)(len >> 8); f[n + 3] = (uint8_t)len;
    memcpy(f + n + 4, nal, len);
    return n + 4 + len;
}
