/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLVideoHW.h"
#import "TGLVideoWriter.h"
#include "tgl_vwriter.h"
#import <Foundation/Foundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>         /* types only: every function comes from dlsym */
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

/* The SDK knows these as public from iOS 8 on; here they are only ever reached through dlsym, after checking each one. */
#pragma clang diagnostic ignored "-Wunguarded-availability"

/* The declarations only give the types: __typeof__ does not reference the symbol, so nothing is linked. */
#define VT_FUNCTIONS(F) \
    F(VTCompressionSessionCreate) F(VTCompressionSessionEncodeFrame) F(VTCompressionSessionCompleteFrames) \
    F(VTCompressionSessionInvalidate) F(VTSessionSetProperty) F(VTDecompressionSessionCreate) F(VTDecompressionSessionDecodeFrame) \
    F(VTDecompressionSessionWaitForAsynchronousFrames) F(VTDecompressionSessionInvalidate)
#define DECLARE(n) static __typeof__(&n) p_##n;
VT_FUNCTIONS(DECLARE)

static int vt_load(void)
{
    static dispatch_once_t once;
    static int ok;
    dispatch_once(&once, ^{
        void *l = dlopen("/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox", RTLD_NOW);
        if (!l) l = dlopen("/System/Library/PrivateFrameworks/VideoToolbox.framework/VideoToolbox", RTLD_NOW);
        if (!l) return;
        ok = 1;
#define LOAD(n) p_##n = (__typeof__(&n))dlsym(l, #n); if (!p_##n) ok = 0;
        VT_FUNCTIONS(LOAD)
    });
    return ok;
}

static NSDictionary *buffer_attributes(void)
{
    return [NSDictionary dictionaryWithObjectsAndKeys:
            [NSNumber numberWithUnsignedInt:kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange], (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey,
            [NSDictionary dictionary], (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey,
            [NSNumber numberWithBool:YES], (__bridge NSString *)kCVPixelBufferOpenGLESCompatibilityKey, nil];
}

/* ---- pictures: CVPixelBuffers, NV12 ---- */

static void *pic_new(void *ctx, int w, int h)
{
    CVPixelBufferRef b = NULL;
    (void)ctx;
    @autoreleasepool {
        if (CVPixelBufferCreate(NULL, (size_t)w, (size_t)h, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                (__bridge CFDictionaryRef)buffer_attributes(), &b) != kCVReturnSuccess) return NULL;
    }
    return b;
}

static int pic_map(void *picture, int write, uint8_t **y, int *sy, uint8_t **uv, int *suv, int *w, int *h)
{
    CVPixelBufferRef b = (CVPixelBufferRef)picture;
    CVOptionFlags flags = write ? 0 : kCVPixelBufferLock_ReadOnly;
    if (CVPixelBufferLockBaseAddress(b, flags) != kCVReturnSuccess) return 0;
    if (CVPixelBufferGetPlaneCount(b) != 2) { CVPixelBufferUnlockBaseAddress(b, flags); return 0; }
    *y = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(b, 0); *uv = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(b, 1);
    *sy = (int)CVPixelBufferGetBytesPerRowOfPlane(b, 0); *suv = (int)CVPixelBufferGetBytesPerRowOfPlane(b, 1);
    *w = (int)CVPixelBufferGetWidth(b); *h = (int)CVPixelBufferGetHeight(b);
    return 1;
}

static void pic_unmap(void *picture, int write) { CVPixelBufferUnlockBaseAddress((CVPixelBufferRef)picture, write ? 0 : kCVPixelBufferLock_ReadOnly); }
static void *pic_retain(void *picture) { return CVPixelBufferRetain((CVPixelBufferRef)picture); }
static void pic_release(void *picture) { CVPixelBufferRelease((CVPixelBufferRef)picture); }

/* ---- encoder ---- */

typedef struct {
    VTCompressionSessionRef s;
    CMSampleBufferRef out;             /* what the callback gave for the frame in progress */
    OSStatus status;
    int64_t pts;
    int w, h, fps;
    int kbps, want_kbps;               /* what the session was made with, what is asked now */
    int frames;                        /* given to this session */
    int dropped;                       /* pictures in a row that gave nothing */
} encoder;

static void encoded(void *ref, void *frame, OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample)
{
    encoder *e = (encoder *)ref;
    (void)frame; (void)flags;
    if (status) e->status = status;
    if (sample && !e->out) e->out = (CMSampleBufferRef)CFRetain(sample);
}

static void set(VTCompressionSessionRef s, CFStringRef key, id value)
{
    (void)p_VTSessionSetProperty(s, key, (__bridge CFTypeRef)value);         /* a refused property keeps the default */
}

/* Measured on iOS 6: a running session takes a new bit rate and the "force key frame" option without complaint and ignores both.
 * A new session costs a few milliseconds, starts with a key frame and obeys its rate, so that is how both are done. */
static void session_close(encoder *e)
{
    if (e->s) { p_VTCompressionSessionInvalidate(e->s); CFRelease(e->s); }        /* no callback after this */
    e->s = NULL;
}

static int session_open(encoder *e)
{
    session_close(e);
    e->frames = 0;
    e->kbps = e->want_kbps;
    @autoreleasepool {
        if (p_VTCompressionSessionCreate(NULL, e->w, e->h, kCMVideoCodecType_H264, NULL, (__bridge CFDictionaryRef)buffer_attributes(), NULL,
                                         encoded, e, &e->s) != noErr || !e->s) { e->s = NULL; return 0; }
        set(e->s, CFSTR("RealTime"), [NSNumber numberWithBool:YES]);
        set(e->s, CFSTR("ProfileLevel"), @"H264_Baseline_3_1");
        set(e->s, CFSTR("AllowFrameReordering"), [NSNumber numberWithBool:NO]);
        set(e->s, CFSTR("MaxKeyFrameInterval"), [NSNumber numberWithInt:e->fps * 60]);     /* otherwise on request only */
        set(e->s, CFSTR("ExpectedFrameRate"), [NSNumber numberWithInt:e->fps]);
        set(e->s, CFSTR("AverageBitRate"), [NSNumber numberWithInt:e->kbps * 1000]);
    }
    return 1;
}

static void enc_rate(void *enc, int kbps) { ((encoder *)enc)->want_kbps = kbps; }

/* A new rate is worth a key frame only when it differs much, and not often: sooner for less than for more. */
static int rate_due(const encoder *e)
{
    if (e->want_kbps * 4 < e->kbps * 3) return e->frames >= e->fps * 3;
    if (e->want_kbps * 2 > e->kbps * 3) return e->frames >= e->fps * 10;
    return 0;
}

static void enc_free(void *enc)
{
    encoder *e = (encoder *)enc;
    if (!e) return;
    session_close(e);
    if (e->out) CFRelease(e->out);
    free(e);
}

static void *enc_new(void *ctx, int w, int h, int fps, int kbps)
{
    encoder *e;
    (void)ctx;
    if (!vt_load() || !(e = (encoder *)calloc(1, sizeof *e))) return NULL;
    e->w = w; e->h = h; e->fps = fps > 0 ? fps : 15; e->want_kbps = kbps;
    if (!session_open(e)) { free(e); return NULL; }
    return e;
}

/* The avcC record of a format description, as raw bytes. */
static NSData *avcc_of(CMFormatDescriptionRef f)
{
    NSDictionary *atoms = f ? (__bridge NSDictionary *)CMFormatDescriptionGetExtension(f, CFSTR("SampleDescriptionExtensionAtoms")) : nil;
    id d = [atoms isKindOfClass:[NSDictionary class]] ? [atoms objectForKey:@"avcC"] : nil;
    return [d isKindOfClass:[NSData class]] ? d : nil;
}

static int enc_encode(void *enc, void *picture, int force_key, uint8_t *out, size_t cap, size_t *n, tgl_h264_params *ps)
{
    encoder *e = (encoder *)enc;
    int r = -1;
    *n = 0;
    e->status = noErr;
    if (e->out) { CFRelease(e->out); e->out = NULL; }
    if ((!e->s || (e->frames && (force_key || rate_due(e)))) && !session_open(e)) return -1;
    e->frames++;
    @autoreleasepool {
        CMTime duration = CMTimeMake(1000 / e->fps, 1000);
        OSStatus st = p_VTCompressionSessionEncodeFrame(e->s, (CVPixelBufferRef)picture, CMTimeMake(e->pts, 1000), duration,
                                                        NULL, NULL, NULL);
        e->pts += 1000 / e->fps;
        if (st == noErr) st = p_VTCompressionSessionCompleteFrames(e->s, kCMTimeInvalid);    /* the callback has run */
        if (st == noErr && e->status == noErr) {
            CMBlockBufferRef bytes = e->out ? CMSampleBufferGetDataBuffer(e->out) : NULL;
            size_t len = bytes ? CMBlockBufferGetDataLength(bytes) : 0;
            if (!len) r = ++e->dropped > 30 ? -1 : 0;      /* one is normal (or a passing device error); all of them is not */
            else if (len <= cap && CMBlockBufferCopyDataBytes(bytes, 0, len, out) == noErr) {
                NSData *avcc = avcc_of(CMSampleBufferGetFormatDescription(e->out));
                tgl_h264_params now;
                /* the engine reads 4-byte lengths: any other prefix is a session we cannot use */
                if (avcc && tgl_h264_avcc_parse((const uint8_t *)[avcc bytes], [avcc length], &now) == 4) {
                    if (tgl_h264_is_idr(out, len)) *ps = now;
                    *n = len;
                    e->dropped = 0;
                    r = 0;
                }
            }
        }
    }
    if (e->out) { CFRelease(e->out); e->out = NULL; }
    return r;
}

/* ---- decoder ---- */

typedef struct {
    VTDecompressionSessionRef s;
    CMVideoFormatDescriptionRef format;
    CVImageBufferRef out;
    OSStatus status;
} decoder;

static void decoded(void *ref, void *frame, OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef image, CMTime pts, CMTime duration)
{
    decoder *d = (decoder *)ref;
    (void)frame; (void)flags; (void)pts; (void)duration;
    if (status) d->status = status;
    if (image && !d->out) d->out = CVBufferRetain(image);
}

static void dec_free(void *dec)
{
    decoder *d = (decoder *)dec;
    if (!d) return;
    if (d->s) { p_VTDecompressionSessionInvalidate(d->s); CFRelease(d->s); }
    if (d->format) CFRelease(d->format);
    if (d->out) CVBufferRelease(d->out);
    free(d);
}

static void *dec_new(void *ctx, const uint8_t *avcc, size_t avcc_n, int w, int h)
{
    decoder *d;
    (void)ctx;
    if (!vt_load() || !(d = (decoder *)calloc(1, sizeof *d))) return NULL;
    @autoreleasepool {
        /* CMVideoFormatDescriptionCreateFromH264ParameterSets is iOS 7: the avcC atom does the same */
        NSDictionary *atoms = [NSDictionary dictionaryWithObject:[NSData dataWithBytes:avcc length:avcc_n] forKey:@"avcC"];
        NSDictionary *ext = [NSDictionary dictionaryWithObject:atoms forKey:@"SampleDescriptionExtensionAtoms"];
        VTDecompressionOutputCallbackRecord cb = { decoded, d };
        if (CMVideoFormatDescriptionCreate(NULL, kCMVideoCodecType_H264, w, h, (__bridge CFDictionaryRef)ext, &d->format) != noErr ||
            p_VTDecompressionSessionCreate(NULL, d->format, NULL, (__bridge CFDictionaryRef)buffer_attributes(), &cb, &d->s) != noErr || !d->s) {
            dec_free(d);
            d = NULL;
        }
    }
    return d;
}

static int dec_decode(void *dec, const uint8_t *unit, size_t n, void **picture)
{
    decoder *d = (decoder *)dec;
    CMBlockBufferRef bytes = NULL;
    CMSampleBufferRef sample = NULL;
    OSStatus st;
    *picture = NULL;
    d->status = noErr;
    if (d->out) { CVBufferRelease(d->out); d->out = NULL; }
    @autoreleasepool {
        /* the unit is lent, not copied: the decode is over when this returns */
        st = CMBlockBufferCreateWithMemoryBlock(NULL, (void *)unit, n, kCFAllocatorNull, NULL, 0, n, 0, &bytes);
        if (st == noErr) st = CMSampleBufferCreate(NULL, bytes, TRUE, NULL, NULL, d->format, 1, 0, NULL, 1, &n, &sample);
        if (st == noErr) st = p_VTDecompressionSessionDecodeFrame(d->s, sample, 0, NULL, NULL);
        if (st == noErr) st = p_VTDecompressionSessionWaitForAsynchronousFrames(d->s);
    }
    if (sample) CFRelease(sample);
    if (bytes) CFRelease(bytes);
    if (st != noErr || d->status != noErr) return -1;
    *picture = d->out;                  /* our reference goes to the caller */
    d->out = NULL;
    return 0;
}

/* ---- can it really be done here ---- */

/* One picture through an encoder, and a decoder made from what came out. */
static int try_sessions(void)
{
    void *pic = pic_new(NULL, 320, 240), *enc = NULL, *dec = NULL, *back = NULL;
    uint8_t *out = (uint8_t *)malloc(1 << 18), *y, *uv, avcc[512];
    tgl_h264_params ps;
    size_t n = 0, an;
    int sy, suv, w, h, ok = 0;
    memset(&ps, 0, sizeof ps);
    if (pic && out && pic_map(pic, 1, &y, &sy, &uv, &suv, &w, &h)) {
        memset(y, 128, (size_t)sy * (size_t)h); memset(uv, 128, (size_t)suv * (size_t)h / 2);
        pic_unmap(pic, 1);
        enc = enc_new(NULL, 320, 240, 15, 300);
        if (enc && enc_encode(enc, pic, 1, out, 1 << 18, &n, &ps) == 0 && n && (an = tgl_h264_avcc_build(&ps, avcc, sizeof avcc)) != 0) {
            dec = dec_new(NULL, avcc, an, 320, 240);
            ok = dec && dec_decode(dec, out, n, &back) == 0 && back;
        }
    }
    if (back) pic_release(back);
    if (dec) dec_free(dec);
    if (enc) enc_free(enc);
    if (pic) pic_release(pic);
    free(out);
    return ok;
}

/* Asked at the start of every call. Only success is remembered: a failure may be passing (the app in the background). */
static int ready(void *ctx)
{
    static int ok;
    (void)ctx;
    if (!ok && vt_load()) ok = try_sessions();
    return ok ? TGL_VHW_ENC | TGL_VHW_DEC : 0;
}

/* Sessions where the codec may be opened (outside the app sandbox), otherwise the system's movie writer (TGLVideoWriter). */
const tgl_vhw *TGLVideoHWOps(void)
{
    static const tgl_vhw sessions = { NULL, ready, enc_new, enc_encode, enc_rate, enc_free, dec_new, dec_decode, dec_free,
                                      pic_new, pic_map, pic_unmap, pic_retain, pic_release, NULL };
    static const tgl_vhw *ops;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        tgl_vwriter *v = tgl_vwriter_new(TGLVideoWriterIO(), &sessions, &sessions);      /* kept for the life of the app */
        ops = v ? tgl_vwriter_ops(v) : &sessions;
    });
    return ops;
}
