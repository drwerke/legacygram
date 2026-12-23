/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLVideoWriter.h"
#import <AVFoundation/AVFoundation.h>
#import <CoreVideo/CoreVideo.h>
#include "tgl_mp4.h"
#include <fcntl.h>
#include <libkern/OSAtomic.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

/* Measured on iOS 6 (iPhone 3GS, iPad 4): inside the sandbox the writer encodes in hardware; a picture is in the file when the
 * next one has been appended (72 ms at 15 a second); a new writer takes 20 to 200 ms; its calls have blocked for 30 s. So all of
 * them happen on a queue of the writer's own, and nothing here ever waits for that queue. */

static NSString *directory(void) { return [NSTemporaryDirectory() stringByAppendingPathComponent:@"h264"]; }

static NSString *fresh_path(void)
{
    static int32_t serial;
    return [directory() stringByAppendingPathComponent:[NSString stringWithFormat:@"%d.mp4", (int)OSAtomicIncrement32(&serial)]];
}

/* The voice has a thread of its own, of higher priority. At low priority this queue did not run for long stretches on the one core of a 3GS,
 * and every picture that came meanwhile was lost (3 of 12 a second left the phone, call of 23 Dec 2026). */
static dispatch_queue_t new_queue(void)
{
    dispatch_queue_t q = dispatch_queue_create("org.legacygram.videowriter", DISPATCH_QUEUE_SERIAL);
    dispatch_set_target_queue(q, dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0));
    return q;
}

@interface TGLWriter : NSObject {
@public
    dispatch_queue_t queue;
    AVAssetWriter *writer;
    AVAssetWriterInput *input;
    AVAssetWriterInputPixelBufferAdaptor *adaptor;
    NSString *path;
    tgl_h264_params params;
    int width, height, fps, kbps;
    volatile int32_t state, pending, closed;
    int64_t first_ms, last_ms;
    int fd;                          /* the engine thread's */
}
@end
@implementation TGLWriter
@end

static BOOL start_writer(AVAssetWriter *__strong *writer, AVAssetWriterInput *__strong *input,
                         AVAssetWriterInputPixelBufferAdaptor *__strong *adaptor, NSString *path, int w, int h, int fps, int kbps)
{
    NSError *error = nil;
    AVAssetWriter *a = [[AVAssetWriter alloc] initWithURL:[NSURL fileURLWithPath:path] fileType:AVFileTypeMPEG4 error:&error];
    if (!a) return NO;
    NSDictionary *compression = @{ AVVideoAverageBitRateKey: @(kbps * 1000), AVVideoMaxKeyFrameIntervalKey: @(fps * 60),
                                   AVVideoProfileLevelKey: AVVideoProfileLevelH264Baseline31 };
    AVAssetWriterInput *in = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:
        @{ AVVideoCodecKey: AVVideoCodecH264, AVVideoWidthKey: @(w), AVVideoHeightKey: @(h), AVVideoCompressionPropertiesKey: compression }];
    in.expectsMediaDataInRealTime = YES;
    AVAssetWriterInputPixelBufferAdaptor *ad = [AVAssetWriterInputPixelBufferAdaptor
        assetWriterInputPixelBufferAdaptorWithAssetWriterInput:in sourcePixelBufferAttributes:
        @{ (__bridge id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
           (__bridge id)kCVPixelBufferWidthKey: @(w), (__bridge id)kCVPixelBufferHeightKey: @(h) }];
    if (![a canAddInput:in]) return NO;
    [a addInput:in];
    if (![a startWriting]) return NO;
    [a startSessionAtSourceTime:kCMTimeZero];
    *writer = a; *input = in; *adaptor = ad;
    return YES;
}

static CVPixelBufferRef new_buffer(int w, int h)
{
    CVPixelBufferRef b = NULL;
    NSDictionary *a = @{ (__bridge id)kCVPixelBufferIOSurfacePropertiesKey: @{} };
    if (CVPixelBufferCreate(NULL, (size_t)w, (size_t)h, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                            (__bridge CFDictionaryRef)a, &b) != kCVReturnSuccess) return NULL;
    return b;
}

static BOOL copy_picture(CVPixelBufferRef to, CVPixelBufferRef from)       /* from == NULL: plain grey */
{
    if (CVPixelBufferLockBaseAddress(to, 0) != kCVReturnSuccess) return NO;
    if (from && CVPixelBufferLockBaseAddress(from, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
        CVPixelBufferUnlockBaseAddress(to, 0);
        return NO;
    }
    for (size_t plane = 0; plane < 2; plane++) {
        uint8_t *d = CVPixelBufferGetBaseAddressOfPlane(to, plane);
        size_t ds = CVPixelBufferGetBytesPerRowOfPlane(to, plane), rows = CVPixelBufferGetHeightOfPlane(to, plane);
        size_t bytes = CVPixelBufferGetWidthOfPlane(to, plane) * (plane ? 2 : 1);
        const uint8_t *s = from ? CVPixelBufferGetBaseAddressOfPlane(from, plane) : NULL;
        size_t ss = from ? CVPixelBufferGetBytesPerRowOfPlane(from, plane) : 0;
        for (size_t y = 0; y < rows; y++) {
            if (from) memcpy(d + y * ds, s + y * ss, bytes);
            else memset(d + y * ds, 128, bytes);
        }
    }
    if (from) CVPixelBufferUnlockBaseAddress(from, kCVPixelBufferLock_ReadOnly);
    CVPixelBufferUnlockBaseAddress(to, 0);
    return YES;
}

/* The parameter sets are only in the index of a finished file: a one-picture file of grey, never of the camera, with the same
 * settings. Kept per size. Runs on a writer's queue. */
static BOOL parameter_sets(int w, int h, int fps, int kbps, tgl_h264_params *out)
{
    static NSMutableDictionary *known;
    NSNumber *key = @(w << 16 | h);
    @synchronized ([TGLWriter class]) {
        NSData *d = [known objectForKey:key];
        if (d) { [d getBytes:out length:sizeof *out]; return YES; }
    }
    NSString *path = fresh_path();
    AVAssetWriter *writer = nil;
    AVAssetWriterInput *input = nil;
    AVAssetWriterInputPixelBufferAdaptor *adaptor = nil;
    if (!start_writer(&writer, &input, &adaptor, path, w, h, fps, kbps)) { unlink([path fileSystemRepresentation]); return NO; }
    BOOL ok = NO;
    CVPixelBufferRef b = new_buffer(w, h);
    if (b && copy_picture(b, NULL) && [adaptor appendPixelBuffer:b withPresentationTime:kCMTimeZero]) {
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [input markAsFinished];
        [writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(done); }];
        if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC)) == 0) {
            NSData *file = [NSData dataWithContentsOfFile:path];
            tgl_mp4_movie movie;
            if (file && tgl_mp4_movie_open([file bytes], [file length], &movie) == 0) {
                ok = tgl_h264_avcc_parse(movie.avcc, movie.navcc, out) == 4;
                tgl_mp4_movie_free(&movie);
            }
        }
    }
    if (b) CVPixelBufferRelease(b);
    unlink([path fileSystemRepresentation]);
    if (ok) @synchronized ([TGLWriter class]) {
        if (!known) known = [NSMutableDictionary dictionary];
        [known setObject:[NSData dataWithBytes:out length:sizeof *out] forKey:key];
    }
    return ok;
}

/* ---- tgl_wr_io ---- */

static int io_usable(void *ctx) { (void)ctx; return NSClassFromString(@"AVAssetWriterInputPixelBufferAdaptor") != nil; }

static void *io_open(void *ctx, int w, int h, int fps, int kbps)
{
    (void)ctx;
    TGLWriter *x = [[TGLWriter alloc] init];
    x->queue = new_queue();
    x->width = w; x->height = h; x->fps = fps; x->kbps = kbps; x->fd = -1; x->last_ms = -1;
    x->path = fresh_path();
    dispatch_async(x->queue, ^{ @autoreleasepool {
        if (x->closed) return;
        AVAssetWriter *writer = nil;
        AVAssetWriterInput *input = nil;
        AVAssetWriterInputPixelBufferAdaptor *adaptor = nil;
        BOOL ok = parameter_sets(w, h, fps, kbps, &x->params) && start_writer(&writer, &input, &adaptor, x->path, w, h, fps, kbps);
        x->writer = writer; x->input = input; x->adaptor = adaptor;
        OSMemoryBarrier();
        x->state = ok ? 1 : -1;
    } });
    return (__bridge_retained void *)x;
}

static int io_state(void *p) { return ((__bridge TGLWriter *)p)->state; }

static int io_put(void *p, void *picture, int64_t ms)
{
    TGLWriter *x = (__bridge TGLWriter *)p;
    CVPixelBufferRef from = (CVPixelBufferRef)picture, b;
    if (x->state != 1 || x->pending || !x->input.readyForMoreMediaData) return 0;
    if ((int)CVPixelBufferGetWidth(from) != x->width || (int)CVPixelBufferGetHeight(from) != x->height) return 0;
    /* a copy of our own: a writer that stalls must not keep the camera's buffers */
    b = new_buffer(x->width, x->height);
    if (!b) return 0;
    if (!copy_picture(b, from)) { CVPixelBufferRelease(b); return 0; }
    OSAtomicCompareAndSwap32Barrier(0, 1, &x->pending);
    dispatch_async(x->queue, ^{ @autoreleasepool {
        if (!x->closed) {
            if (!x->first_ms) x->first_ms = ms;
            int64_t t = ms - x->first_ms;
            if (t <= x->last_ms) t = x->last_ms + 1;
            x->last_ms = t;
            if (![x->adaptor appendPixelBuffer:b withPresentationTime:CMTimeMake(t, 1000)]) x->state = -1;
        }
        CVPixelBufferRelease(b);
        OSAtomicCompareAndSwap32Barrier(1, 0, &x->pending);
    } });
    return 1;
}

static int io_params(void *p, tgl_h264_params *ps)
{
    TGLWriter *x = (__bridge TGLWriter *)p;
    if (x->state != 1) return 0;
    *ps = x->params;
    return 1;
}

static long io_read(void *p, uint64_t off, uint8_t *buf, size_t cap)
{
    TGLWriter *x = (__bridge TGLWriter *)p;
    if (x->fd < 0) {
        if (x->state != 1) return 0;
        x->fd = open([x->path fileSystemRepresentation], O_RDONLY);
        if (x->fd < 0) return 0;
        unlink([x->path fileSystemRepresentation]);       /* the writer goes on writing; the file has no name from here on */
    }
    ssize_t r = pread(x->fd, buf, cap, (off_t)off);
    if (r == 0 && x->writer.status == AVAssetWriterStatusFailed) x->state = -1;
    return (long)r;
}

static void io_close(void *p)
{
    TGLWriter *x = (__bridge_transfer TGLWriter *)p;
    x->closed = 1;
    if (x->fd >= 0) close(x->fd);
    x->fd = -1;
    dispatch_async(x->queue, ^{ @autoreleasepool {          /* may run late, or never if the system's side hangs */
        if (x->writer.status == AVAssetWriterStatusWriting) [x->writer cancelWriting];
        unlink([x->path fileSystemRepresentation]);
        x->adaptor = nil; x->input = nil; x->writer = nil;
    } });
}

static int64_t io_clock(void *ctx)
{
    struct timeval t;
    (void)ctx;
    gettimeofday(&t, NULL);
    return (int64_t)t.tv_sec * 1000 + t.tv_usec / 1000;
}
static void io_sleep(void *ctx, int ms) { (void)ctx; usleep((useconds_t)ms * 1000); }

const tgl_wr_io *TGLVideoWriterIO(void)
{
    static const tgl_wr_io io = { NULL, io_usable, io_open, io_state, io_put, io_params, io_read, io_close, io_clock, io_sleep };
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSFileManager *f = [NSFileManager defaultManager];
        [f removeItemAtPath:directory() error:NULL];
        [f createDirectoryAtPath:directory() withIntermediateDirectories:YES
                      attributes:@{ NSFileProtectionKey: NSFileProtectionCompleteUntilFirstUserAuthentication } error:NULL];
    });
    return &io;
}
