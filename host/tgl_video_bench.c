/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* CPU time of one VP8 frame, encoded and decoded with the settings of a call, on the three send sizes. Optimised build of libvpx
 * without sanitizer and without SIMD (toolchain/vpx-hostbench). The picture is synthetic: moving shapes and some noise. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vpx/vp8cx.h>
#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>
#include <vpx/vpx_encoder.h>

static double ms(void) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

static void paint(uint8_t *p, int w, int h, int k)
{
    int x, y;
    unsigned r = (unsigned)k * 2654435761u + 1;
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
        r = r * 1664525u + 1013904223u;
        p[y * w + x] = (uint8_t)(((x + 3 * k) % w > w / 2 ? 170 : 70) + ((y + k) % 32 > 16 ? 30 : 0) + (int)(r >> 29));
    }
    memset(p + w * h, 118 + k % 20, (size_t)w * h / 2);
}

int main(void)
{
    static const struct { int w, h, fps, kbps; } S[3] = { { 240, 180, 11, 160 }, { 320, 240, 15, 280 }, { 480, 360, 18, 600 } };
    int i, k, n = 300;
    for (i = 0; i < 3; i++) {
        vpx_codec_ctx_t enc, dec;
        vpx_codec_enc_cfg_t c;
        vpx_image_t img;
        uint8_t *pic = malloc((size_t)S[i].w * S[i].h * 3 / 2);
        double te = 0, td = 0, t;
        size_t bytes = 0;
        if (!pic || vpx_codec_enc_config_default(vpx_codec_vp8_cx(), &c, 0)) return 1;
        c.g_w = S[i].w; c.g_h = S[i].h; c.g_timebase.num = 1; c.g_timebase.den = 1000; c.rc_end_usage = VPX_CBR;
        c.rc_target_bitrate = S[i].kbps; c.g_lag_in_frames = 0; c.g_error_resilient = 1; c.g_threads = 1;
        if (vpx_codec_enc_init(&enc, vpx_codec_vp8_cx(), &c, 0) || vpx_codec_control_(&enc, VP8E_SET_CPUUSED, -12) ||
            vpx_codec_dec_init(&dec, vpx_codec_vp8_dx(), NULL, 0)) return 1;
        vpx_img_wrap(&img, VPX_IMG_FMT_I420, S[i].w, S[i].h, 1, pic);
        for (k = 0; k < n; k++) {
            const vpx_codec_cx_pkt_t *pkt;
            vpx_codec_iter_t it = NULL, di = NULL;
            paint(pic, S[i].w, S[i].h, k);
            t = ms();
            if (vpx_codec_encode(&enc, &img, k * 1000 / S[i].fps, 1000 / S[i].fps, 0, VPX_DL_REALTIME)) return 1;
            te += ms() - t;
            while ((pkt = vpx_codec_get_cx_data(&enc, &it)) != NULL) {
                if (pkt->kind != VPX_CODEC_CX_FRAME_PKT) continue;
                bytes += pkt->data.frame.sz;
                t = ms();
                if (vpx_codec_decode(&dec, pkt->data.frame.buf, (unsigned)pkt->data.frame.sz, NULL, 0)) return 1;
                (void)vpx_codec_get_frame(&dec, &di);
                td += ms() - t;
            }
        }
        printf("%dx%d at %d fps, %d kbps: encode %.2f ms/frame, decode %.2f ms/frame, %.0f kbps produced\n", S[i].w, S[i].h, S[i].fps,
               S[i].kbps, te / n, td / n, (double)bytes * 8 * S[i].fps / n / 1000);
        vpx_codec_destroy(&enc); vpx_codec_destroy(&dec); free(pic);
    }
    return 0;
}
