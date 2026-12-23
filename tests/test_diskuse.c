/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests of core/tgl_diskuse.h. */
#include "tgl_diskuse.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define MB (1ull << 20)
#define PLENTY (1000 * MB)

static void fmt(uint64_t v, int unit, const char *want)
{
    char out[32];
    CHECK(tgl_du_format(v, ",", out, sizeof out) == unit);
    CHECK(strcmp(out, want) == 0);
}

int main(void)
{
    uint8_t d[4];
    CHECK(tgl_du_limit_mb(0) == 40 && tgl_du_limit_mb(-1) == 40 && tgl_du_limit_mb(41) == 40 && tgl_du_limit_mb(1 << 30) == 40);
    CHECK(tgl_du_limit_mb(20) == 20 && tgl_du_limit_mb(100) == 100 && tgl_du_limit_mb(250) == 250 && tgl_du_limit_mb(500) == 500);

    {   /* at the limit nothing goes; over it the oldest go until 80 % is left */
        tgl_du_entry e[4] = { { 10 * MB, 3 }, { 10 * MB, 1 }, { 10 * MB, 2 }, { 10 * MB, 4 } };
        CHECK(tgl_du_plan(e, 4, 40 * MB, PLENTY, 3, d) == 0 && !d[0] && !d[1] && !d[2] && !d[3]);
        CHECK(tgl_du_plan(e, 4, 39 * MB, PLENTY, 3, d) == 1 && d[1] && !d[0] && !d[2] && !d[3]);
        CHECK(tgl_du_plan(e, 4, 20 * MB, PLENTY, TGL_DU_NONE, d) == 3 && d[1] && d[2] && d[0] && !d[3]);
        /* the new file stays even when it is the oldest by the clock */
        CHECK(tgl_du_plan(e, 4, 20 * MB, PLENTY, 1, d) == 3 && !d[1] && d[0] && d[2] && d[3]);
        /* low space: no growth although under the limit */
        CHECK(tgl_du_plan(e, 4, 500 * MB, 10 * MB, 3, d) == 1 && d[1] && !d[3]);
        CHECK(tgl_du_plan(e, 4, 500 * MB, 10 * MB, TGL_DU_NONE, d) == 0);
        CHECK(tgl_du_plan(e, 4, 500 * MB, TGL_DU_FREE_FLOOR, 3, d) == 0);
    }
    {
        tgl_du_entry e[2] = { { 1 * MB, 1 }, { 5 * MB, 2 } };
        CHECK(tgl_du_plan(e, 1, 40 * MB, 0, 0, d) == 1 && d[0]);              /* an empty cache does not start to grow */
        CHECK(tgl_du_plan(e, 2, 40 * MB, 0, 1, d) == 2 && d[0] && d[1]);       /* bigger than everything it replaces */
        CHECK(tgl_du_plan(e, 0, 40 * MB, 0, TGL_DU_NONE, d) == 0);
    }

    fmt(0, TGL_DU_B, "0");
    fmt(1023, TGL_DU_B, "1023");
    fmt(1024, TGL_DU_KB, "1");
    fmt(1536, TGL_DU_KB, "2");
    fmt(MB - 1, TGL_DU_MB, "1");
    fmt(MB + MB / 4, TGL_DU_MB, "1,3");
    fmt(40 * MB, TGL_DU_MB, "40");
    fmt(1024 * MB - 1, TGL_DU_GB, "1");
    fmt(12ull * 1024 * MB + 512 * MB, TGL_DU_GB, "12,5");

    CHECK(tgl_du_temp_kind("tglvideo-0a1b.mp4") == TGL_DU_TMP_VIDEO);
    CHECK(tgl_du_temp_kind("tglvideo-gif-0a.mp4") == TGL_DU_TMP_GIF);
    CHECK(tgl_du_temp_kind("tgl-once-0a.mp4") == TGL_DU_TMP_ONCE);
    CHECK(tgl_du_temp_kind("tglopen") == TGL_DU_TMP_OPEN);
    CHECK(tgl_du_temp_kind("tglsend") == TGL_DU_TMP_KEEP && tgl_du_temp_kind("h264") == TGL_DU_TMP_KEEP);
    CHECK(tgl_du_temp_kind("capture") == TGL_DU_TMP_KEEP && tgl_du_temp_kind("trim.1.MOV") == TGL_DU_TMP_KEEP);
    CHECK(tgl_du_temp_kind("x.mov") == TGL_DU_TMP_KEEP);
    CHECK(tgl_du_temp_kind("com.other.thing") == TGL_DU_TMP_OTHER && tgl_du_temp_kind("tglopenx") == TGL_DU_TMP_OTHER);
    printf("diskuse: ok\n");
    return 0;
}
