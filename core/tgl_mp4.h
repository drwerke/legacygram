/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* MP4 / MOV box reader for received videos: finds the video codec, its profile / level (avcC) and picture size WITHOUT decoding
 * anything, so that the app can tell before it starts the player whether this device can play the file. There is no software
 * decoder in the app: a file the hardware decoder of the device refuses must be reported, not handed to AVFoundation.
 *
 * Input is hostile (any peer can send any bytes): every read is bounds checked against the enclosing box, the nesting depth and
 * the number of boxes are capped, a size of 0 means "to the end of the parent", sizes that do not fit are rejected, and nothing
 * is allocated. Pure function: no I/O, no state, no logging. */
#ifndef TGL_MP4_H
#define TGL_MP4_H
#include <stddef.h>
#include <stdint.h>

#define TGL_MP4_MAX_DEPTH 8
#define TGL_MP4_MAX_BOXES 4096

typedef struct {
    int has_ftyp, has_moov;
    int has_video, has_audio;
    uint32_t brand;               /* major brand of ftyp, 0 = none */
    uint32_t video_codec;         /* FOURCC of the sample entry of the first video track ('avc1', 'hvc1', ...) */
    uint32_t audio_codec;         /* FOURCC of the first audio track's sample entry ('mp4a', ...), 0 = none */
    int width, height;            /* pixels of the coded picture from the sample entry (not the display rotation) */
    int has_avcc;                 /* an avcC box was found: the three values below are valid */
    int avc_profile;              /* profile_idc: 66 Baseline, 77 Main, 88 Extended, 100 High, ... */
    int avc_compat;               /* constraint_set flags byte */
    int avc_level;                /* level_idc: 30 = level 3.0, 31 = 3.1, 41 = 4.1 */
    int64_t duration_ms;          /* movie duration from mvhd, 0 = unknown */
} tgl_mp4_info;

#define TGL_MP4_FOURCC(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

/* Reads the boxes of a COMPLETE file (moov may be anywhere). TGL_OK when a moov box with at least a video track was parsed;
 * TGL_ERR_PROTO for anything that is not a well formed MP4 / MOV with video (info is still filled with what was found).
 * Never reads outside [p, p + n). */
int tgl_mp4_probe(const uint8_t *p, size_t n, tgl_mp4_info *out);

/* Hardware decoder classes of the supported devices. */
typedef enum {
    TGL_VDEV_3GS = 0,             /* iPhone 3GS, iPod touch 3: H.264 Baseline up to level 3.0, 640x480 */
    TGL_VDEV_A4,                  /* iPhone 4, iPod touch 4, iPad 1: Baseline / Main up to level 3.1, 1280x720 */
    TGL_VDEV_A5                   /* iPhone 4S and later, iPad 2 and later: up to High level 4.1, 1920x1080 */
} tgl_vdev;

typedef enum {
    TGL_VPLAY_OK = 0,
    TGL_VPLAY_NOT_MP4,            /* not a readable MP4 / MOV with video */
    TGL_VPLAY_CODEC,              /* not H.264 (HEVC, VP9, AV1, ...) */
    TGL_VPLAY_PROFILE,            /* H.264 profile above what the device decodes */
    TGL_VPLAY_LEVEL,
    TGL_VPLAY_SIZE
} tgl_vplay;

/* Can this device's decoder play it? Uses only the probe result. */
tgl_vplay tgl_video_can_play(const tgl_mp4_info *info, tgl_vdev dev);
/* Quick test from the size the server announced, before anything is downloaded: TGL_VPLAY_SIZE when the picture is certainly too big. */
tgl_vplay tgl_video_size_ok(int w, int h, tgl_vdev dev);
#endif
