/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* MP4 / MOV box reader for received videos: finds the video codec, its profile / level (avcC) and picture size WITHOUT decoding
 * anything, so that the app can tell before it starts the player whether this device can play the file. There is no software
 * decoder in the app: a file the hardware decoder of the device refuses must be reported, not handed to AVFoundation.
 *
 * Input is hostile (any peer can send any bytes): every read is bounds checked against the enclosing box, the nesting depth and
 * the number of boxes are capped, a size of 0 means "to the end of the parent", sizes that do not fit are rejected, and nothing
 * is allocated. Pure functions: no I/O, no state, no logging.
 * Only the sample table reader (tgl_mp4_movie_open, for the CPU decoder) allocates, within the bounds below. */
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

/* Is it SURELY fine on this device (Apple's published limits)? Uses only the probe result. */
tgl_vplay tgl_video_can_play(const tgl_mp4_info *info, tgl_vdev dev);
/* Quick test from the size the server announced, before anything is downloaded: TGL_VPLAY_SIZE when the picture is certainly too big. */
tgl_vplay tgl_video_size_ok(int w, int h, tgl_vdev dev);

/* The published limits were never measured on the devices and the decoders accept more. So there are three outcomes: surely fine;
 * worth handing to AVFoundation and watching (status, first frame, a timeout); impossible (not H.264 / MPEG-4 Part 2, 10-bit or
 * 4:2:2 profiles, above 1920x1088): never handed over. */
typedef enum { TGL_VTRY_SURE = 0, TGL_VTRY_MAYBE, TGL_VTRY_NEVER } tgl_vtry;
tgl_vtry tgl_video_verdict(const tgl_mp4_info *info, tgl_vdev dev);
/* Before the download, from the announced size only: NEVER when it is above what anything here could decode. */
tgl_vtry tgl_video_size_verdict(int w, int h, tgl_vdev dev);

/* ---- files we send (tgl_mp4scrub.c) ----
 * Strips in place every tag of the original (location, device, dates, timed metadata tracks) from a complete MP4; boxes keep their
 * size, so nothing else moves. TGL_ERR_PROTO: not a file this can be guaranteed for (the caller does not send it). */
int tgl_mp4_scrub_file(const char *path);
/* 0 nothing to strip, 1 carries something, -1 not such a file. moov_first: moov comes before the media data (may be NULL). */
int tgl_mp4_file_clean(const char *path, int *moov_first);

/* ---- what this device did with the MAYBE classes ----
 * A class is codec, profile, level and size (in 16 pixel blocks, either orientation). One success makes it sure; it takes
 * TGL_VMEM_FAILS failures without a success to give up on it, because one damaged file must not condemn all its relatives. */
#define TGL_VMEM_MAX   32
#define TGL_VMEM_FAILS 2
#define TGL_VMEM_BYTES (6 + TGL_VMEM_MAX * 6)     /* largest serialized form */
typedef struct {
    int n;
    struct { uint32_t key; uint8_t ok, fails; } e[TGL_VMEM_MAX];    /* oldest first: the first one is evicted when full */
} tgl_vmem;
uint32_t tgl_video_class(const tgl_mp4_info *info);
int tgl_vmem_recall(const tgl_vmem *m, uint32_t key);             /* 1 works, -1 fails, 0 not known */
void tgl_vmem_record(tgl_vmem *m, uint32_t key, int worked);
/* The verdict with the memory applied: a MAYBE already answered on this device becomes SURE or NEVER. */
tgl_vtry tgl_video_decide(const tgl_mp4_info *info, tgl_vdev dev, const tgl_vmem *m);
/* Classes that worked / failed (counters for the diagnostics screen). */
void tgl_vmem_counts(const tgl_vmem *m, int *works, int *fails);
/* out has room for TGL_VMEM_BYTES; returns the bytes written. Loading is strict (the blob may be damaged); a blob of another
 * device class is ignored. TGL_ERR_PROTO leaves m empty. */
size_t tgl_vmem_save(const tgl_vmem *m, tgl_vdev dev, uint8_t *out);
int tgl_vmem_load(tgl_vmem *m, tgl_vdev dev, const uint8_t *p, size_t n);

/* ---- sample tables, for the CPU decoder ---------------------------------------------------------------- */
#define TGL_MP4_MAX_SAMPLES   200000            /* per track: well over an hour of video */
#define TGL_MP4_MAX_VSAMPLE   (2 << 20)         /* bytes of one coded picture */
#define TGL_MP4_MAX_ASAMPLE   32768             /* bytes of one AAC packet */

typedef struct {
    uint32_t off, size;           /* position in the file, checked to lie inside it */
    int32_t pts_ms;               /* presentation time, the first picture of the track at 0 */
    uint8_t key;                  /* a decoder may start here */
} tgl_mp4_sample;

typedef struct {
    tgl_mp4_sample *v;            /* video, in decoding order */
    int nv;
    tgl_mp4_sample *a;            /* AAC packets; na = 0 when there is no usable sound */
    int na;
    const uint8_t *avcc;          /* AVCDecoderConfigurationRecord, inside the file */
    size_t navcc;
    const uint8_t *esds;          /* ES_Descriptor of the sound (the magic cookie the system decoder takes), inside the file */
    size_t nesds;
    int audio_rate, audio_channels;
    int rotation;                 /* 0, 90, 180, 270: clockwise turn for display (tkhd matrix) */
    int width, height;            /* of the sample entry */
    int64_t duration_ms;          /* the longer of the two tracks */
    uint64_t video_bytes;
} tgl_mp4_movie;

/* p must stay valid as long as the movie is used. TGL_ERR_PROTO: not a file with a usable H.264 track; TGL_ERR_MEM. */
int tgl_mp4_movie_open(const uint8_t *p, size_t n, tgl_mp4_movie *m);
void tgl_mp4_movie_free(tgl_mp4_movie *m);
/* The last picture a decoder may start at whose time is at or before ms (0 when there is none). */
int tgl_mp4_key_before(const tgl_mp4_movie *m, int64_t ms);
/* The first AAC packet that ends after ms (na when past the end). */
int tgl_mp4_audio_at(const tgl_mp4_movie *m, int64_t ms);

/* ---- what the CPU decoder is asked to do ---------------------------------------------------------------- */
/* Limits of the CPU fallback: macroblocks (16x16) of one picture, macroblocks a second, the longer side, video kilobit a second. */
typedef struct { int max_mbs, max_mbps, max_side, max_kbps; } tgl_soft_limits;
tgl_soft_limits tgl_soft_caps(tgl_vdev dev);
/* 1 when the CPU of this device can be expected to keep up: 8-bit 4:2:0 H.264 within the limits. fps_x100 <= 0 means unknown
 * (30 assumed), kbps <= 0 unknown (not checked). */
int tgl_soft_ok(const tgl_mp4_info *info, tgl_vdev dev, int fps_x100, int kbps);
/* The same, with rate and bit rate taken from the sample tables. */
int tgl_soft_movie_ok(const tgl_mp4_info *info, const tgl_mp4_movie *m, tgl_vdev dev);

/* What to give up when the picture is late (the sound leads and is never touched): */
enum {
    TGL_PACE_ALL = 0,             /* decode everything */
    TGL_PACE_NONREF,              /* skip pictures no other picture needs */
    TGL_PACE_NOFILTER             /* and the deblocking filter */
};
#define TGL_PACE_JUMP_MS 1000     /* later than this: go on from the newest key picture that is already due */
int tgl_soft_pace(int late_ms, int current);
#endif
