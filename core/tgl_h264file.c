/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_h264file.h"
#include <string.h>

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* Box types that can only mean the media data is over, or that there is something here we do not follow. */
static int box_after_data(const uint8_t *t)
{
    return !memcmp(t, "moov", 4) || !memcmp(t, "mdat", 4) || !memcmp(t, "moof", 4) || !memcmp(t, "wide", 4) || !memcmp(t, "free", 4);
}

int tgl_mdat_next(tgl_mdat *s, const uint8_t *p, size_t n, size_t *used, const uint8_t **unit, size_t *unit_n)
{
    size_t at = 0;
    *used = 0; *unit = NULL; *unit_n = 0;
    for (;;) {
        uint32_t len;
        if (s->skip) {
            size_t k = n - at < s->skip ? n - at : s->skip;
            at += k; s->skip -= (uint32_t)k; *used = at;
            if (s->skip) return 0;
        }
        if (!s->in_mdat) {
            const uint8_t *b = p + at;
            if (n - at < 8) return 0;
            len = be32(b);
            if (!memcmp(b + 4, "mdat", 4)) {
                size_t head = len == 1 ? 16 : 8;                   /* the size itself is not written yet */
                if (n - at < head) return 0;
                at += head; s->in_mdat = 1; *used = at;
                continue;
            }
            if (memcmp(b + 4, "ftyp", 4) && memcmp(b + 4, "wide", 4) && memcmp(b + 4, "free", 4) && memcmp(b + 4, "skip", 4))
                return len ? -1 : 0;
            if (len < 8 || len > 65536) return -1;
            s->skip = len;
            continue;
        }
        if (n - at < 4) return 0;
        len = be32(p + at);
        if (!len) return 0;                                        /* room reserved, nothing in it yet */
        if (n - at >= 8 && box_after_data(p + at + 4)) return -1;
        if (len > TGL_H264FILE_MAX_NAL) return -1;
        if (n - at - 4 < len) return 0;
        {
            const uint8_t *nal = p + at + 4;
            int type = nal[0] & 31;
            if (nal[0] & 0x80) return -1;
            if (type == 1 || type == 5) {
                if (len < 2 || !(nal[1] & 0x80)) return -1;        /* first_mb_in_slice = 0: the whole picture */
                *unit = p + at; *unit_n = 4 + (size_t)len;
                *used = at + *unit_n;
                return 1;
            }
        }
        at += 4 + (size_t)len; *used = at;
    }
}
