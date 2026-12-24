/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLImages.m
 *
 * Threads: the main thread owns the entries, the memory cache and the failure table. The IO queue (one serial queue) owns
 * the key copy, the file index and every file operation, plus all JPEG decoding. The client thread only runs the media
 * job completion, which hops to the IO queue at once. A "wipe epoch" (guarded by a lock) invalidates work that was queued
 * before a logout: such a block neither writes nor reads, and a write that finishes after the wipe removes its own file. */
#import "TGLImages.h"
#include "tgl_webp.h"
#import "TGLImagesInternal.h"
#import "TGLCache.h"
#import "TGLKeychain.h"
#import "TGLStorage.h"
#include "tgl_diskuse.h"
#include "tgl_cache.h"
#include "tgl_crypto.h"
#include <CommonCrypto/CommonDigest.h>
#import <ImageIO/ImageIO.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

NSString *const TGLImagesRetryNotification = @"TGLImagesRetry";

#define TGL_VOICE_CACHE_MAX (1u << 20)      /* a voice file above this stays in memory only */
#define TGL_VIDEO_CACHE_MAX (6u << 20)      /* a video above this stays in memory only (the cache may hold as little as 20 MB of everything) */
#define TGL_FAIL_COOLDOWN 20.0
#define TGL_MAX_SIDE 4096
#define TGL_MAX_PIXELS (12u << 20)

@implementation TGLMediaJob
@synthesize key, avatar, profile, voice, video, imageFile, videoRound, videoThumb, sticker, stickerThumb, setThumb, path, progress, lastProgress, peerType, peerID, messageID, photoID, boxW, boxH, priority, requestID, completion;
@end

/* ---- spec ---------------------------------------------------------------------------------------------- */

@interface TGLImageSpec ()
- (NSString *)fileKey;
@end

@implementation TGLImageSpec
@synthesize kind, mode, peerType, peerID, messageID, photoID, full, pixels, corner, inlineData, privateCache, thumbnail, prefetch;

- (id)copyWithZone:(NSZone *)z
{
    TGLImageSpec *s = [[TGLImageSpec alloc] init];
    s.kind = kind; s.mode = mode; s.peerType = peerType; s.peerID = peerID; s.messageID = messageID; s.photoID = photoID;
    s.full = full; s.pixels = pixels; s.corner = corner; s.inlineData = inlineData; s.privateCache = privateCache; s.thumbnail = thumbnail; s.prefetch = prefetch;
    return s;
}

- (NSString *)fileKey
{
    if (kind == TGLImageKindSticker || kind == TGLImageKindStickerThumb || kind == TGLImageKindStickerSet)   /* keyed by the document: the same sticker in many messages is one file */
        return [NSString stringWithFormat:@"%d|%lld", (int)kind, (long long)photoID];
    if (kind == TGLImageKindVideoThumb)       /* keyed by the message: a document has no id of its own in the view */
        return [NSString stringWithFormat:@"%d|%d|%lld|%d", (int)kind, (int)peerType, (long long)peerID, (int)messageID];
    return [NSString stringWithFormat:@"%d|%lld|%d", (int)kind, (long long)photoID, full ? 1 : thumbnail ? 2 : 0];
}

- (NSString *)memoryKey
{
    return [NSString stringWithFormat:@"%@|%d|%.0fx%.0f|%.1f", [self fileKey], (int)mode, pixels.width, pixels.height, corner];
}
@end

/* ---- helpers on the IO queue ------------------------------------------------------------------------------ */

static BOOL TGLProbe(CGImageSourceRef src, size_t *w, size_t *h)
{
    CFStringRef type = CGImageSourceGetType(src);
    CFDictionaryRef props;
    NSNumber *nw, *nh;
    long lw, lh;
    if (!type || !CFEqual(type, CFSTR("public.jpeg")) || CGImageSourceGetCount(src) != 1) return NO;
    props = CGImageSourceCopyPropertiesAtIndex(src, 0, NULL);
    if (!props) return NO;
    nw = (__bridge NSNumber *)CFDictionaryGetValue(props, kCGImagePropertyPixelWidth);
    nh = (__bridge NSNumber *)CFDictionaryGetValue(props, kCGImagePropertyPixelHeight);
    lw = [nw isKindOfClass:[NSNumber class]] ? [nw longValue] : 0;
    lh = [nh isKindOfClass:[NSNumber class]] ? [nh longValue] : 0;
    CFRelease(props);
    if (lw < 1 || lh < 1 || lw > TGL_MAX_SIDE || lh > TGL_MAX_SIDE || (unsigned long)lw * (unsigned long)lh > TGL_MAX_PIXELS) return NO;
    *w = (size_t)lw;
    *h = (size_t)lh;
    return YES;
}

/* Bytes are hostile until the header says: one JPEG of sane size. */
static BOOL TGLValidJPEG(NSData *d)
{
    CGImageSourceRef src;
    size_t w, h;
    BOOL ok;
    if ([d length] < 100 || [d length] > (5u << 20)) return NO;
    src = CGImageSourceCreateWithData((__bridge CFDataRef)d, NULL);
    if (!src) return NO;
    ok = TGLProbe(src, &w, &h);
    CFRelease(src);
    return ok;
}

/* Sticker kinds carry a WebP (a thumbnail may also be a JPEG); the core already checked the container, this checks the header against the
 * decoder's own limits (size, no animation) before the bytes are stored or decoded. */
static BOOL TGLValidImageData(NSData *d, TGLImageKind kind)
{
    if ((kind == TGLImageKindSticker || kind == TGLImageKindStickerThumb || kind == TGLImageKindStickerSet) && tgl_webp_sniff((const uint8_t *)[d bytes], [d length]))
        return tgl_webp_probe((const uint8_t *)[d bytes], [d length], NULL, NULL, NULL) == TGL_OK;
    if (kind == TGLImageKindSticker) return NO;
    return TGLValidJPEG(d);
}

static void TGLFreePixels(void *info, const void *data, size_t size) { free(info); }

/* WebP -> CGImage (premultiplied RGBA, +1 reference) through our own decoder wrapper; NULL when the file is refused. */
static CGImageRef TGLCreateWebPImage(NSData *d)
{
    uint8_t *px = NULL;
    int w = 0, h = 0;
    CGDataProviderRef prov;
    CGColorSpaceRef cs;
    CGImageRef img;
    if (tgl_webp_decode((const uint8_t *)[d bytes], [d length], &px, &w, &h) != TGL_OK || !px) return NULL;
    prov = CGDataProviderCreateWithData(px, px, (size_t)w * (size_t)h * 4, TGLFreePixels);
    if (!prov) { free(px); return NULL; }
    cs = CGColorSpaceCreateDeviceRGB();
    img = CGImageCreate((size_t)w, (size_t)h, 8, 32, (size_t)w * 4, cs, kCGImageAlphaPremultipliedLast | kCGBitmapByteOrderDefault,
                        prov, NULL, false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(cs);
    CGDataProviderRelease(prov);
    return img;
}

static void TGLRoundedPath(CGContextRef c, CGRect r, CGFloat rad)
{
    CGFloat x0 = CGRectGetMinX(r), x1 = CGRectGetMaxX(r), y0 = CGRectGetMinY(r), y1 = CGRectGetMaxY(r);
    CGContextBeginPath(c);
    CGContextMoveToPoint(c, x0 + rad, y0);
    CGContextAddArcToPoint(c, x1, y0, x1, y1, rad);
    CGContextAddArcToPoint(c, x1, y1, x0, y1, rad);
    CGContextAddArcToPoint(c, x0, y1, x0, y0, rad);
    CGContextAddArcToPoint(c, x0, y0, x1, y0, rad);
    CGContextClosePath(c);
}

/* Decodes with ImageIO at (at most) the needed size, then redraws into our own bitmap: the decoded pixels exist when this
 * returns (never lazily on the main thread), and rounded corners are part of the bitmap. */
static UIImage *TGLRender(NSData *jpeg, TGLImageSpec *spec, CGFloat scale)
{
    BOOL webp = tgl_webp_sniff((const uint8_t *)[jpeg bytes], [jpeg length]);
    CGImageSourceRef src = webp ? NULL : CGImageSourceCreateWithData((__bridge CFDataRef)jpeg, NULL);
    size_t w, h, cw, ch, ow, oh;
    CGFloat tw = spec.pixels.width, th = spec.pixels.height, s, maxSide;
    CGImageRef thumb = NULL, out = NULL;
    CGColorSpaceRef cs;
    CGContextRef ctx;
    BOOL alpha;
    UIImage *img = nil;
    NSDictionary *opts;
    if (webp) {                                   /* decoded whole (at most 512 x 512), scaled when drawn below */
        thumb = TGLCreateWebPImage(jpeg);
        if (!thumb) return nil;
        w = CGImageGetWidth(thumb);
        h = CGImageGetHeight(thumb);
    } else {
        if (!src) return nil;
        if (!TGLProbe(src, &w, &h)) { CFRelease(src); return nil; }
    }
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;
    if (tw > 2048) tw = 2048;
    if (th > 2048) th = 2048;
    if (spec.mode == TGLImageModeFill) s = MAX(tw / (CGFloat)w, th / (CGFloat)h);
    else s = MIN(MAX(tw, th) / (CGFloat)MAX(w, h), 1.0);
    if (s > 1.0) s = 1.0;
    maxSide = ceil((CGFloat)MAX(w, h) * s);
    if (maxSide < 1) maxSide = 1;
    opts = [NSDictionary dictionaryWithObjectsAndKeys:
            [NSNumber numberWithBool:YES], (__bridge id)kCGImageSourceCreateThumbnailFromImageAlways,
            [NSNumber numberWithBool:YES], (__bridge id)kCGImageSourceCreateThumbnailWithTransform,
            [NSNumber numberWithDouble:maxSide], (__bridge id)kCGImageSourceThumbnailMaxPixelSize, nil];
    if (!webp) {
        thumb = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)opts);
        CFRelease(src);
    }
    if (!thumb) return nil;
    cw = CGImageGetWidth(thumb);
    ch = CGImageGetHeight(thumb);
    if (webp && s < 1.0) {                        /* a decoded WebP is full size: the target size is the scaled one */
        cw = (size_t)MAX(ceil((CGFloat)w * s), 1);
        ch = (size_t)MAX(ceil((CGFloat)h * s), 1);
    }
    if (cw < 1 || ch < 1) { CGImageRelease(thumb); return nil; }
    if (spec.mode == TGLImageModeFill) { ow = (size_t)floor(tw + 0.5); oh = (size_t)floor(th + 0.5); }
    else { ow = cw; oh = ch; }
    alpha = webp || (spec.mode == TGLImageModeFill && spec.corner > 0.5);       /* stickers are transparent */
    cs = CGColorSpaceCreateDeviceRGB();
    ctx = CGBitmapContextCreate(NULL, ow, oh, 8, 0, cs,
                                (alpha ? kCGImageAlphaPremultipliedFirst : kCGImageAlphaNoneSkipFirst) | kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(cs);
    if (ctx) {
        CGRect dst;
        CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
        if (alpha) {
            CGFloat r = MIN(spec.corner, MIN((CGFloat)ow, (CGFloat)oh) / 2);
            TGLRoundedPath(ctx, CGRectMake(0, 0, ow, oh), r);
            CGContextClip(ctx);
        }
        if (spec.mode == TGLImageModeFill) {
            CGFloat k = MAX((CGFloat)ow / cw, (CGFloat)oh / ch), dw = cw * k, dh = ch * k;
            dst = CGRectMake(((CGFloat)ow - dw) / 2, ((CGFloat)oh - dh) / 2, dw, dh);
        } else {
            dst = CGRectMake(0, 0, ow, oh);
        }
        CGContextDrawImage(ctx, dst, thumb);
        out = CGBitmapContextCreateImage(ctx);
        CGContextRelease(ctx);
    }
    CGImageRelease(thumb);
    if (out) {
        img = [UIImage imageWithCGImage:out scale:scale orientation:UIImageOrientationUp];
        CGImageRelease(out);
    }
    return img;
}

/* ---- bookkeeping objects ------------------------------------------------------------------------------- */

@interface TGLImageToken ()
{
    @public
    __weak id _entry;
    void (^_block)(UIImage *, TGLImageState);
    BOOL _done;
}
@end
@implementation TGLImageToken
@end

@interface TGLImgEntry : NSObject
{
    @public
    NSString *_key;
    TGLImageSpec *_spec;
    NSMutableArray *_observers;
    volatile BOOL _cancelled;
    BOOL _inNet;
}
@end
@implementation TGLImgEntry
@end

@interface TGLRawFetch : NSObject
{
    @public
    NSString *_fileKey, *_context;
    NSMutableArray *_entries;
    BOOL _test;
    int64_t _uid;
}
@end
@implementation TGLRawFetch
@end

@interface TGLFailure : NSObject
{
    @public
    NSTimeInterval _time;
    TGLImageState _state;
}
@end
@implementation TGLFailure
@end

@interface TGLImages (VoicePrivate)
- (void)abortVoiceWaits;
- (void)abortVideoWaits;
@end

@implementation TGLVideoToken {
    @public
    NSString *_key;
    void (^_block)(NSData *, TGLMediaStatus);
    void (^_progress)(float);
    BOOL _done;
}
@end

@implementation TGLVoiceToken {
    @public
    NSString *_key;
    void (^_block)(NSData *, TGLMediaStatus);
    BOOL _done;
}
@end

/* ---- TGLImages ---------------------------------------------------------------------------------------- */

@implementation TGLImages {
    /* main thread */
    NSCache *_mem;
    NSMutableDictionary *_entries, *_raw, *_failed;
    NSMutableDictionary *_voiceWaits;          /* voice file key -> NSMutableArray of TGLVoiceToken */
    NSMutableDictionary *_videoWaits;          /* video file key -> NSMutableArray of TGLVideoToken */
    CGFloat _scale;
    BOOL _needsRetry;
    TGLConnectionState _lastState;
    /* shared */
    NSLock *_lock;
    int _epoch;
    dispatch_queue_t _q;
    /* IO queue only */
    uint8_t _key[TGL_CACHE_KEY_LEN];
    BOOL _haveKey;
    NSMutableDictionary *_index;               /* file name -> @[size, mtime] */
    unsigned long long _total;
    NSString *_dir;
}

+ (TGLImages *)sharedImages
{
    static TGLImages *shared;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ shared = [[TGLImages alloc] init]; });
    return shared;
}

- (id)init
{
    self = [super init];
    if (self) {
        unsigned long long phys = [[NSProcessInfo processInfo] physicalMemory];
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _mem = [[NSCache alloc] init];
        _mem.totalCostLimit = phys <= (300ull << 20) ? (8u << 20) : (phys <= (600ull << 20) ? (20u << 20) : (40u << 20));
        _entries = [NSMutableDictionary dictionary];
        _raw = [NSMutableDictionary dictionary];
        _failed = [NSMutableDictionary dictionary];
        _lock = [[NSLock alloc] init];
        _q = dispatch_queue_create("org.legacygram.images", DISPATCH_QUEUE_SERIAL);
        _dir = [TGLImages directoryForTest:[TGLClient launchTestServer]];
        [nc addObserver:self selector:@selector(memoryWarning) name:UIApplicationDidReceiveMemoryWarningNotification object:nil];
        /* Also when leaving the app: a small footprint is what keeps a connected app from being killed on a 256 MB phone. */
        [nc addObserver:self selector:@selector(memoryWarning) name:UIApplicationDidEnterBackgroundNotification object:nil];
        [nc addObserver:self selector:@selector(connectionChanged) name:TGLClientConnectionDidChangeNotification object:nil];
    }
    return self;
}

/* One folder per environment: logging out, resetting or booting one server must never delete the pictures of the other. The
 * production folder keeps its old name ("img"); a test session made before the server choice existed is moved by TGLClient. */
+ (NSString *)directoryForTest:(BOOL)test
{
    NSArray *dirs = NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES);
    if (![dirs count]) return nil;
    return [[[dirs objectAtIndex:0] stringByAppendingPathComponent:@"org.legacygram"] stringByAppendingPathComponent:test ? @"img-test" : @"img"];
}

/* Main thread, when the user switches server: everything of the old environment goes (memory, requests, failures, the key and
 * the file index), work that was queued before is invalidated by the epoch, and the disk folder becomes the other one. The
 * old folder is NOT touched. */
+ (void)switchToTest:(BOOL)test
{
    TGLImages *s = [self sharedImages];
    [s->_lock lock];
    s->_epoch++;
    [s->_lock unlock];
    dispatch_async(s->_q, ^{
        if (s->_haveKey) tgl_wipe(s->_key, sizeof s->_key);
        s->_haveKey = NO;
        s->_index = nil;
        s->_total = 0;
        s->_dir = [TGLImages directoryForTest:test];
    });
    for (TGLImgEntry *e in [s->_entries allValues]) e->_cancelled = YES;
    [s->_entries removeAllObjects];
    [s->_raw removeAllObjects];
    [s->_failed removeAllObjects];
    s->_needsRetry = NO;
    [s->_mem removeAllObjects];
    [s abortVoiceWaits];
        [s abortVideoWaits];
}

- (void)memoryWarning { [_mem removeAllObjects]; }

/* Main thread only (the object itself may be created on any thread: +wipeAllForTest: can run first, on the client thread). */
- (CGFloat)scale
{
    if (_scale < 1) _scale = [UIScreen mainScreen].scale;
    return _scale;
}

- (int)currentEpoch
{
    int e;
    [_lock lock];
    e = _epoch;
    [_lock unlock];
    return e;
}

/* ---- main thread API ---------------------------------------------------------------------------------- */

- (UIImage *)cachedImageForSpec:(TGLImageSpec *)spec { return [_mem objectForKey:[spec memoryKey]]; }

- (void)seedMemoryImage:(UIImage *)image forSpec:(TGLImageSpec *)spec
{
    if (!image || !spec) return;
    [_mem setObject:image forKey:[spec memoryKey] cost:(NSUInteger)(image.size.width * image.scale * image.size.height * image.scale * 4)];
}

- (void)seedPhotoID:(int64_t)photoID jpeg:(NSData *)jpeg
{
    int64_t uid = [[[TGLClient sharedClient] loginInfo] userID];
    BOOL test = [[TGLClient sharedClient] testServer];
    int epoch = [self currentEpoch];
    TGLCache *cache;
    NSMutableArray *ctxs = [NSMutableArray array];
    int full;
    if (photoID == 0 || [jpeg length] == 0 || uid <= 0 || !TGLValidJPEG(jpeg)) return;
    cache = [[TGLCache alloc] initWithStorage:[TGLKeychain storage] testEnvironment:test];
    for (full = 0; full < 2; full++) {
        TGLImageSpec *s = [[TGLImageSpec alloc] init];
        s.kind = TGLImageKindPhoto; s.photoID = photoID; s.full = full == 1;
        [ctxs addObject:[self contextForSpec:s uid:uid test:test]];
    }
    dispatch_async(_q, ^{
        for (NSString *ctx in ctxs) [self diskWriteData:jpeg context:ctx cache:cache epoch:epoch];
    });
}

+ (BOOL)keepsVideoOfSize:(unsigned long long)size { return size > 0 && size <= TGL_VIDEO_CACHE_MAX; }

static NSString *file_key(NSString *prefix, NSInteger peerType, int64_t peerID, int32_t messageID)
{
    return [NSString stringWithFormat:@"%@|%ld|%lld|%d", prefix, (long)peerType, (long long)peerID, (int)messageID];
}

static NSString *file_context(NSString *key, BOOL test, int64_t uid)
{
    return [NSString stringWithFormat:@"legacygram.video.v1|%@|%lld|%@", test ? @"test" : @"prod", (long long)uid, key];
}

- (void)seedVideoPeerType:(NSInteger)peerType peerID:(int64_t)peerID messageID:(int32_t)messageID path:(NSString *)path
{
    int64_t uid = [[[TGLClient sharedClient] loginInfo] userID];
    BOOL test = [[TGLClient sharedClient] testServer];
    int epoch = [self currentEpoch];
    NSString *ctx = file_context(file_key(@"VD", peerType, peerID, messageID), test, uid);
    TGLCache *cache = uid > 0 && messageID > 0 ? [[TGLCache alloc] initWithStorage:[TGLKeychain storage] testEnvironment:test] : nil;
    dispatch_async(_q, ^{ @autoreleasepool {
        NSData *d = cache ? [NSData dataWithContentsOfFile:path] : nil;
        if ([d length] && [d length] <= TGL_VIDEO_CACHE_MAX) [self diskWriteData:d context:ctx cache:cache epoch:epoch];
        [[NSFileManager defaultManager] removeItemAtPath:path error:NULL];
    } });
}

- (BOOL)isCoolingDownSpec:(TGLImageSpec *)spec
{
    TGLFailure *f = [_failed objectForKey:[spec memoryKey]];
    if (!f) return NO;
    if (f->_state == TGLImageStateOffline) return ![[TGLClient sharedClient] networkPossible];
    return [NSDate timeIntervalSinceReferenceDate] - f->_time < TGL_FAIL_COOLDOWN;
}

- (TGLImageToken *)requestSpec:(TGLImageSpec *)specIn force:(BOOL)force completion:(void (^)(UIImage *, TGLImageState))completion
{
    TGLImageSpec *spec = [specIn copy];
    NSString *key = [spec memoryKey];
    UIImage *hit = [_mem objectForKey:key];
    TGLImgEntry *entry;
    TGLImageToken *token;
    TGLFailure *f;
    if (hit) {
        completion(hit, TGLImageStateLoaded);
        return nil;
    }
    if (spec.kind == TGLImageKindSticker || spec.kind == TGLImageKindStickerThumb ? (spec.photoID == 0 || spec.messageID < 0 || (spec.messageID > 0 && spec.peerID == 0)) :
        spec.kind == TGLImageKindVideoThumb ? (spec.messageID <= 0 || spec.peerID == 0) : (spec.kind != TGLImageKindInline && spec.photoID == 0)) {
        completion(nil, TGLImageStateFailed);
        return nil;
    }
    if (spec.kind == TGLImageKindInline && [spec.inlineData length] == 0) {
        completion(nil, TGLImageStateFailed);
        return nil;
    }
    f = [_failed objectForKey:key];
    if (f && !force && [self isCoolingDownSpec:spec]) {
        completion(nil, f->_state);
        return nil;
    }
    if (f) [_failed removeObjectForKey:key];
    entry = [_entries objectForKey:key];
    if (!entry) {
        entry = [[TGLImgEntry alloc] init];
        entry->_key = key;
        entry->_spec = spec;
        entry->_observers = [NSMutableArray array];
        [_entries setObject:entry forKey:key];
        [self startEntry:entry];
    }
    token = [[TGLImageToken alloc] init];
    token->_entry = entry;
    token->_block = [completion copy];
    [entry->_observers addObject:token];
    return token;
}

- (void)cancel:(TGLImageToken *)token
{
    TGLImgEntry *entry;
    if (!token || token->_done) return;
    token->_done = YES;
    token->_block = nil;
    entry = token->_entry;
    if (!entry) return;
    [entry->_observers removeObject:token];
    if ([entry->_observers count] == 0) {
        entry->_cancelled = YES;
        if ([_entries objectForKey:entry->_key] == entry) [_entries removeObjectForKey:entry->_key];
        if (entry->_inNet) [self detachFromRaw:entry];
    }
}

- (void)detachFromRaw:(TGLImgEntry *)entry
{
    NSString *fk = [entry->_spec fileKey];
    TGLRawFetch *raw = [_raw objectForKey:fk];
    entry->_inNet = NO;
    if (!raw) return;
    [raw->_entries removeObject:entry];
    if ([raw->_entries count] == 0) {
        [_raw removeObjectForKey:fk];
        [[TGLClient sharedClient] cancelMediaJobKey:fk];
    }
}

/* ---- entry life cycle (main thread) ---------------------------------------------------------------------- */

- (NSString *)contextForSpec:(TGLImageSpec *)s uid:(int64_t)uid test:(BOOL)test
{
    return [NSString stringWithFormat:@"legacygram.img.v1|%@|%lld|%@", test ? @"test" : @"prod", (long long)uid, [s fileKey]];
}

- (void)startEntry:(TGLImgEntry *)entry
{
    TGLImageSpec *spec = entry->_spec;
    CGFloat scale = [self scale];
    if (spec.kind == TGLImageKindInline) {
        dispatch_async(_q, ^{
            UIImage *img;
            if (entry->_cancelled) return;
            img = TGLRender(spec.inlineData, spec, scale);
            dispatch_async(dispatch_get_main_queue(), ^{
                if (img) [self entryLoaded:entry image:img]; else [self entryFailed:entry state:TGLImageStateFailed];
            });
        });
        return;
    }
    {
        int64_t uid = [[[TGLClient sharedClient] loginInfo] userID];
        BOOL test = [[TGLClient sharedClient] testServer];
        int epoch = [self currentEpoch];
        NSString *ctx = uid > 0 ? [self contextForSpec:spec uid:uid test:test] : nil;
        TGLCache *cache = uid > 0 ? [[TGLCache alloc] initWithStorage:[TGLKeychain storage] testEnvironment:test] : nil;
        dispatch_async(_q, ^{
            NSData *jpeg = nil;
            UIImage *img = nil;
            if (entry->_cancelled) return;
            if (ctx && epoch == [self currentEpoch]) jpeg = [self diskReadContext:ctx cache:cache];
            if (jpeg) img = TGLRender(jpeg, spec, scale);
            if (jpeg && !img) [self diskRemoveContext:ctx];
            dispatch_async(dispatch_get_main_queue(), ^{
                if (img) [self entryLoaded:entry image:img];
                else if (epoch == [self currentEpoch]) [self entryNeedsNet:entry];
            });
        });
    }
}

- (void)entryLoaded:(TGLImgEntry *)entry image:(UIImage *)img
{
    NSArray *obs;
    if ([_entries objectForKey:entry->_key] != entry) return;
    [_entries removeObjectForKey:entry->_key];
    if (!entry->_spec.privateCache) [_mem setObject:img forKey:entry->_key cost:(NSUInteger)(img.size.width * img.scale * img.size.height * img.scale * 4)];
    obs = [entry->_observers copy];
    for (TGLImageToken *t in obs) {
        void (^b)(UIImage *, TGLImageState) = t->_block;
        t->_done = YES;
        t->_block = nil;
        if (b) b(img, TGLImageStateLoaded);
    }
}

- (void)entryFailed:(TGLImgEntry *)entry state:(TGLImageState)state
{
    NSArray *obs;
    TGLFailure *f;
    if ([_entries objectForKey:entry->_key] != entry) return;
    [_entries removeObjectForKey:entry->_key];
    entry->_inNet = NO;
    f = [[TGLFailure alloc] init];
    f->_time = [NSDate timeIntervalSinceReferenceDate];
    f->_state = state;
    [_failed setObject:f forKey:entry->_key];
    if (entry->_spec.kind != TGLImageKindInline) _needsRetry = YES;
    obs = [entry->_observers copy];
    for (TGLImageToken *t in obs) {
        void (^b)(UIImage *, TGLImageState) = t->_block;
        t->_done = YES;
        t->_block = nil;
        if (b) b(nil, state);
    }
}

- (void)entryNeedsNet:(TGLImgEntry *)entry
{
    TGLImageSpec *spec = entry->_spec;
    NSString *fk = [spec fileKey];
    TGLRawFetch *raw;
    TGLMediaJob *job;
    if ([_entries objectForKey:entry->_key] != entry) return;
    if (![[TGLClient sharedClient] networkPossible]) {
        [self entryFailed:entry state:TGLImageStateOffline];
        return;
    }
    entry->_inNet = YES;
    raw = [_raw objectForKey:fk];
    if (raw) {
        [raw->_entries addObject:entry];
        return;
    }
    raw = [[TGLRawFetch alloc] init];
    raw->_fileKey = fk;
    raw->_entries = [NSMutableArray arrayWithObject:entry];
    raw->_uid = [[[TGLClient sharedClient] loginInfo] userID];
    raw->_test = [[TGLClient sharedClient] testServer];
    raw->_context = [self contextForSpec:spec uid:raw->_uid test:raw->_test];
    [_raw setObject:raw forKey:fk];

    job = [[TGLMediaJob alloc] init];
    job.key = fk;
    job.avatar = spec.kind == TGLImageKindAvatar;
    job.profile = spec.kind == TGLImageKindProfile;
    job.videoThumb = spec.kind == TGLImageKindVideoThumb;
    job.sticker = spec.kind == TGLImageKindSticker;
    job.stickerThumb = spec.kind == TGLImageKindStickerThumb;
    job.setThumb = spec.kind == TGLImageKindStickerSet;
    job.peerType = spec.peerType;
    job.peerID = spec.peerID;
    job.messageID = spec.messageID;
    job.photoID = spec.photoID;
    if (spec.full) {
        CGSize sc = [UIScreen mainScreen].bounds.size;
        job.boxW = (int)(sc.width * [self scale]);
        job.boxH = (int)(sc.height * [self scale]);
    } else {
        job.boxW = (int)MAX(spec.pixels.width, 1);
        job.boxH = (int)MAX(spec.pixels.height, 1);
    }
    job.priority = spec.prefetch ? 0 : spec.full ? 2 : 1;
    {
        int epoch = [self currentEpoch];
        TGLCache *cache = [[TGLCache alloc] initWithStorage:[TGLKeychain storage] testEnvironment:raw->_test];
        NSString *ctx = raw->_uid > 0 ? raw->_context : nil;      /* no account: memory only, nothing on disk */
        job.completion = ^(NSData *jpeg, TGLMediaStatus st) {         /* client thread: hop to the IO queue at once */
            dispatch_async(self->_q, ^{
                NSData *good = nil;
                TGLMediaStatus status = st;
                if (st == TGLMediaStatusOK) {
                    if (TGLValidImageData(jpeg, spec.kind)) good = jpeg; else status = TGLMediaStatusFailed;
                }
                if (good && ctx && epoch == [self currentEpoch]) [self diskWriteData:good context:ctx cache:cache epoch:epoch];
                dispatch_async(dispatch_get_main_queue(), ^{ [self rawDone:raw data:good status:status epoch:epoch]; });
            });
        };
    }
    [[TGLClient sharedClient] submitMediaJob:job];
}

- (void)rawDone:(TGLRawFetch *)raw data:(NSData *)data status:(TGLMediaStatus)status epoch:(int)epoch
{
    NSArray *entries;
    CGFloat scale = [self scale];
    if (epoch != [self currentEpoch] || [_raw objectForKey:raw->_fileKey] != raw) return;
    [_raw removeObjectForKey:raw->_fileKey];
    entries = [raw->_entries copy];
    for (TGLImgEntry *e in entries) {
        TGLImageSpec *spec = e->_spec;
        e->_inNet = NO;
        if (status != TGLMediaStatusOK || !data) {
            [self entryFailed:e state:(status == TGLMediaStatusFailed ? TGLImageStateFailed : TGLImageStateOffline)];
            continue;
        }
        dispatch_async(_q, ^{
            UIImage *img;
            if (e->_cancelled) return;
            img = TGLRender(data, spec, scale);
            dispatch_async(dispatch_get_main_queue(), ^{
                if (img) [self entryLoaded:e image:img]; else [self entryFailed:e state:TGLImageStateFailed];
            });
        });
    }
}

/* The network went away: pictures that wait for it say so (no spinner); when it is back, views ask again. */
- (void)connectionChanged
{
    TGLClient *c = [TGLClient sharedClient];
    TGLConnectionState st = c.connectionState;
    if (![c networkPossible]) {
        for (NSString *fk in [_raw allKeys]) {
            TGLRawFetch *raw = [_raw objectForKey:fk];
            NSArray *entries = [raw->_entries copy];
            [_raw removeObjectForKey:fk];
            [c cancelMediaJobKey:fk];
            for (TGLImgEntry *e in entries) [self entryFailed:e state:TGLImageStateOffline];
        }
    } else if (st == TGLConnectionStateConnected && _lastState != TGLConnectionStateConnected && _needsRetry) {
        _needsRetry = NO;
        [_failed removeAllObjects];
        [[NSNotificationCenter defaultCenter] postNotificationName:TGLImagesRetryNotification object:self];
    }
    _lastState = st;
}

/* ---- wipe -------------------------------------------------------------------------------------------- */

/* Logout, reset, logged out: forgets the memory and deletes the folder of THAT environment (any thread). Epoch, key and index
 * are shared state of the one active environment, so they are reset too; they are rebuilt from the Keychain on demand. */
+ (void)wipeAllForTest:(BOOL)test
{
    TGLImages *s = [self sharedImages];
    [s->_lock lock];
    s->_epoch++;
    [s->_lock unlock];
    dispatch_async(s->_q, ^{
        if (s->_haveKey) tgl_wipe(s->_key, sizeof s->_key);
        s->_haveKey = NO;
        s->_index = nil;
        s->_total = 0;
        NSString *dir = [TGLImages directoryForTest:test];
        if (dir) [[NSFileManager defaultManager] removeItemAtPath:dir error:NULL];
    });
    dispatch_async(dispatch_get_main_queue(), ^{
        for (TGLImgEntry *e in [s->_entries allValues]) e->_cancelled = YES;
        [s->_entries removeAllObjects];
        [s->_raw removeAllObjects];
        [s->_failed removeAllObjects];
        s->_needsRetry = NO;
        [s->_mem removeAllObjects];
        [s abortVoiceWaits];
        [s abortVideoWaits];
    });
}

/* ---- storage screen ---------------------------------------------------------------------------------- */

/* "Clear cache". Unlike the logout wipe nothing is invalidated: the account stays, so requests under way go on and their views
 * are answered. Deleting and writing both happen on the serial IO queue, so the index and the folder cannot disagree: a
 * download that ends now is written either before (and deleted) or after, into an empty index. Only the folder of the server in
 * use goes; the key stays. */
- (void)clearCache:(void (^)(void))done
{
    [_mem removeAllObjects];
    [_failed removeAllObjects];
    dispatch_async(_q, ^{
        if (self->_dir) [[NSFileManager defaultManager] removeItemAtPath:self->_dir error:NULL];
        self->_index = nil;
        self->_total = 0;
        dispatch_async(dispatch_get_main_queue(), ^{
            [self->_mem removeAllObjects];                    /* what was decoded while the files were going */
            [[NSNotificationCenter defaultCenter] postNotificationName:TGLImagesRetryNotification object:self];
            if (done) done();
        });
    });
}

- (void)trimDiskCache:(void (^)(void))done
{
    dispatch_async(_q, ^{
        [self loadIndex];
        [self diskTrimFresh:nil];
        dispatch_async(dispatch_get_main_queue(), ^{ if (done) done(); });
    });
}

/* ---- disk (IO queue only) ------------------------------------------------------------------------------ */

- (BOOL)ensureKeyFrom:(TGLCache *)cache
{
    if (_haveKey) return YES;
    if (!cache) return NO;
    if ([cache copyKeyInto:_key] > 0) _haveKey = YES;
    return _haveKey;
}

- (NSString *)nameForContext:(NSString *)ctx
{
    CC_SHA256_CTX h;
    unsigned char d[CC_SHA256_DIGEST_LENGTH];
    const char *c = [ctx UTF8String];
    char hex[33];
    int i;
    CC_SHA256_Init(&h);
    CC_SHA256_Update(&h, c, (CC_LONG)strlen(c));
    CC_SHA256_Update(&h, _key, TGL_CACHE_KEY_LEN);         /* the name is not guessable from ids */
    CC_SHA256_Final(d, &h);
    for (i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", d[i]);
    return [NSString stringWithUTF8String:hex];
}

- (void)loadIndex
{
    NSFileManager *fm = [NSFileManager defaultManager];
    if (_index) return;
    _index = [NSMutableDictionary dictionary];
    _total = 0;
    if (!_dir) return;
    for (NSString *n in [fm contentsOfDirectoryAtPath:_dir error:NULL]) {
        NSDictionary *a = [fm attributesOfItemAtPath:[_dir stringByAppendingPathComponent:n] error:NULL];
        if (!a) continue;
        [_index setObject:[NSArray arrayWithObjects:[a objectForKey:NSFileSize], [a objectForKey:NSFileModificationDate], nil] forKey:n];
        _total += [[a objectForKey:NSFileSize] unsignedLongLongValue];
    }
}

- (void)forgetName:(NSString *)name
{
    NSArray *e = [_index objectForKey:name];
    if (e) _total -= MIN(_total, [[e objectAtIndex:0] unsignedLongLongValue]);
    [_index removeObjectForKey:name];
}

- (NSData *)diskReadContext:(NSString *)ctx cache:(TGLCache *)cache
{
    NSString *name, *path;
    NSData *box;
    uint8_t *plain = NULL;
    size_t pn = 0;
    NSArray *e;
    if (!_dir || ![self ensureKeyFrom:cache]) return nil;
    [self loadIndex];
    name = [self nameForContext:ctx];
    path = [_dir stringByAppendingPathComponent:name];
    box = [NSData dataWithContentsOfFile:path options:NSDataReadingMappedIfSafe error:NULL];
    if (!box) return nil;
    if (tgl_cache_open(_key, [ctx UTF8String], (const uint8_t *)[box bytes], [box length], &plain, &pn) != TGL_OK || !plain) {
        [[NSFileManager defaultManager] removeItemAtPath:path error:NULL];
        [self forgetName:name];
        return nil;
    }
    e = [_index objectForKey:name];                         /* LRU: touch a file that has not been used for a while */
    if (e && [[NSDate date] timeIntervalSinceDate:[e objectAtIndex:1]] > 3600) {
        NSDate *now = [NSDate date];
        [[NSFileManager defaultManager] setAttributes:[NSDictionary dictionaryWithObject:now forKey:NSFileModificationDate] ofItemAtPath:path error:NULL];
        [_index setObject:[NSArray arrayWithObjects:[e objectAtIndex:0], now, nil] forKey:name];
    }
    return [NSData dataWithBytesNoCopy:plain length:pn freeWhenDone:YES];
}

- (void)diskRemoveContext:(NSString *)ctx
{
    NSString *name;
    if (!_dir || !_haveKey) return;
    name = [self nameForContext:ctx];
    [[NSFileManager defaultManager] removeItemAtPath:[_dir stringByAppendingPathComponent:name] error:NULL];
    [self forgetName:name];
}

- (void)diskWriteData:(NSData *)jpeg context:(NSString *)ctx cache:(TGLCache *)cache epoch:(int)epoch
{
    uint8_t *box = NULL;
    size_t bn = 0;
    NSString *name, *path;
    NSFileManager *fm = [NSFileManager defaultManager];
    BOOL ok;
    if (!_dir || ![self ensureKeyFrom:cache] || epoch != [self currentEpoch]) return;
    if (tgl_cache_seal(_key, [ctx UTF8String], (const uint8_t *)[jpeg bytes], [jpeg length], &box, &bn) != TGL_OK || !box) return;
    [self loadIndex];
    name = [self nameForContext:ctx];
    path = [_dir stringByAppendingPathComponent:name];
    [fm createDirectoryAtPath:_dir withIntermediateDirectories:YES attributes:nil error:NULL];
    {
        NSData *data = [NSData dataWithBytesNoCopy:box length:bn freeWhenDone:NO];
        ok = [data writeToFile:path options:NSDataWritingAtomic | NSDataWritingFileProtectionCompleteUntilFirstUserAuthentication error:NULL];
    }
    free(box);
    if (!ok) return;
    (void)[[NSURL fileURLWithPath:path] setResourceValue:[NSNumber numberWithBool:YES] forKey:NSURLIsExcludedFromBackupKey error:NULL];
    if (epoch != [self currentEpoch]) {                      /* logout while this write ran: leave nothing behind */
        [fm removeItemAtPath:path error:NULL];
        return;
    }
    [self forgetName:name];
    [_index setObject:[NSArray arrayWithObjects:[NSNumber numberWithUnsignedLongLong:bn], [NSDate date], nil] forKey:name];
    _total += bn;
    [self diskTrimFresh:name];
}

/* Keeps the folder within the chosen size (core/tgl_diskuse.h), and from growing when the device is nearly full. `fresh` is the
 * file just written, nil when only the limit changed. */
- (void)diskTrimFresh:(NSString *)fresh
{
    NSFileManager *fm = [NSFileManager defaultManager];
    uint64_t limit = (uint64_t)[TGLStorage limitMB] << 20;
    unsigned long long freeBytes = [[[fm attributesOfFileSystemForPath:NSHomeDirectory() error:NULL] objectForKey:NSFileSystemFreeSize] unsignedLongLongValue];
    NSArray *names;
    tgl_du_entry *e;
    uint8_t *drop;
    size_t i, n, at = TGL_DU_NONE;
    if (_total <= limit && (!fresh || freeBytes >= TGL_DU_FREE_FLOOR)) return;
    names = [_index allKeys];
    n = [names count];
    if (!n) return;
    e = malloc(n * sizeof *e);
    drop = malloc(n);
    if (e && drop) {
        for (i = 0; i < n; i++) {
            NSArray *v = [_index objectForKey:[names objectAtIndex:i]];
            e[i].size = [[v objectAtIndex:0] unsignedLongLongValue];
            e[i].used = [[v objectAtIndex:1] timeIntervalSinceReferenceDate];
            if (fresh && [fresh isEqualToString:[names objectAtIndex:i]]) at = i;
        }
        if (tgl_du_plan(e, n, limit, freeBytes, at, drop) > 0)
            for (i = 0; i < n; i++) {
                if (!drop[i]) continue;
                [fm removeItemAtPath:[_dir stringByAppendingPathComponent:[names objectAtIndex:i]] error:NULL];
                [self forgetName:[names objectAtIndex:i]];
            }
    }
    free(e);
    free(drop);
}
@end

/* ---- avatar source -------------------------------------------------------------------------------------- */

@implementation TGLAvatarSource {
    TGLImageToken *_token;
    UIImage *_image;
    TGLImageSpec *_spec;
    void (^_changed)(void);
}
@synthesize image = _image, changed = _changed, round = _round;

- (id)init
{
    self = [super init];
    if (self) [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(retry) name:TGLImagesRetryNotification object:nil];
    return self;
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [[TGLImages sharedImages] cancel:_token];
}

- (void)reset
{
    [[TGLImages sharedImages] cancel:_token];
    _token = nil;
    _spec = nil;
    _image = nil;
}

- (void)start:(BOOL)notify
{
    __weak TGLAvatarSource *weak = self;
    __block BOOL sync = YES;
    TGLImageToken *t;
    TGLImageSpec *spec = _spec;
    t = [[TGLImages sharedImages] requestSpec:spec force:NO completion:^(UIImage *img, TGLImageState st) {
        TGLAvatarSource *s = weak;
        if (!s || s->_spec != spec) return;
        s->_token = nil;
        if (img) {
            s->_image = img;
            if (!sync && s->_changed) s->_changed();
        }
    }];
    sync = NO;
    if (!_image && t) _token = t;
    (void)notify;
}

- (void)setPeerType:(TGLPeerType)type peerID:(int64_t)peerID photoID:(int64_t)photoID points:(CGFloat)points
{
    TGLImageSpec *spec;
    CGFloat scale = [UIScreen mainScreen].scale, px = ceil(points * scale);
    if (photoID == 0 || peerID == 0 || points < 1) {
        [self reset];
        return;
    }
    spec = [[TGLImageSpec alloc] init];
    spec.kind = TGLImageKindAvatar;
    spec.mode = TGLImageModeFill;
    spec.peerType = type;
    spec.peerID = peerID;
    spec.photoID = photoID;
    spec.pixels = CGSizeMake(px, px);
    spec.corner = _round ? px / 2 : px * 0.14;
    if (_spec && [[_spec memoryKey] isEqualToString:[spec memoryKey]] && _spec.peerID == peerID) {
        if (!_image && !_token) [self start:NO];             /* same picture, still missing: ask again (cool-down applies) */
        return;
    }
    [self reset];
    _spec = spec;
    [self start:NO];
}

- (void)retry
{
    if (_spec && !_image && !_token) [self start:YES];
}
@end

/* ---- voice files ------------------------------------------------------------------------------------- */

@implementation TGLImages (Voice)

- (void)abortVoiceWaits
{
    NSDictionary *all = _voiceWaits;
    _voiceWaits = nil;
    for (NSString *k in all) {
        for (TGLVoiceToken *t in [all objectForKey:k]) {
            void (^b)(NSData *, TGLMediaStatus) = t->_block;
            t->_block = nil;
            if (!t->_done && b) { t->_done = YES; b(nil, TGLMediaStatusAborted); }
        }
    }
}

- (void)voiceDoneKey:(NSString *)key data:(NSData *)data status:(TGLMediaStatus)status epoch:(int)epoch
{
    NSArray *list = [_voiceWaits objectForKey:key];
    if (epoch != [self currentEpoch] || !list) return;
    [_voiceWaits removeObjectForKey:key];
    for (TGLVoiceToken *t in list) {
        void (^b)(NSData *, TGLMediaStatus) = t->_block;
        t->_block = nil;
        if (t->_done || !b) continue;
        t->_done = YES;
        b(data, status);
    }
}

- (TGLVoiceToken *)fetchVoicePeerType:(NSInteger)peerType peerID:(int64_t)peerID messageID:(int32_t)messageID
                           completion:(void (^)(NSData *, TGLMediaStatus))completion
{
    NSString *key = [NSString stringWithFormat:@"V|%ld|%lld|%d", (long)peerType, (long long)peerID, (int)messageID];
    TGLVoiceToken *t = [[TGLVoiceToken alloc] init];
    NSMutableArray *list;
    int64_t uid;
    BOOL test;
    int epoch;
    NSString *ctx;
    TGLCache *cache;
    t->_key = key;
    t->_block = [completion copy];
    if (!_voiceWaits) _voiceWaits = [NSMutableDictionary dictionary];
    list = [_voiceWaits objectForKey:key];
    if (list) {                                     /* the same file is already on its way: join it */
        [list addObject:t];
        return t;
    }
    [_voiceWaits setObject:[NSMutableArray arrayWithObject:t] forKey:key];
    uid = [[[TGLClient sharedClient] loginInfo] userID];
    test = [[TGLClient sharedClient] testServer];
    epoch = [self currentEpoch];
    ctx = uid > 0 ? [NSString stringWithFormat:@"legacygram.voice.v1|%@|%lld|%@", test ? @"test" : @"prod", (long long)uid, key] : nil;
    cache = uid > 0 ? [[TGLCache alloc] initWithStorage:[TGLKeychain storage] testEnvironment:test] : nil;
    dispatch_async(_q, ^{
        NSData *d = nil;
        if (ctx && epoch == [self currentEpoch]) d = [self diskReadContext:ctx cache:cache];
        dispatch_async(dispatch_get_main_queue(), ^{
            if (d) [self voiceDoneKey:key data:d status:TGLMediaStatusOK epoch:epoch];
            else [self voiceNeedsNetKey:key ctx:ctx cache:cache epoch:epoch peerType:peerType peerID:peerID messageID:messageID];
        });
    });
    return t;
}

- (void)voiceNeedsNetKey:(NSString *)key ctx:(NSString *)ctx cache:(TGLCache *)cache epoch:(int)epoch peerType:(NSInteger)peerType
                  peerID:(int64_t)peerID messageID:(int32_t)messageID
{
    TGLMediaJob *job;
    if (epoch != [self currentEpoch] || ![_voiceWaits objectForKey:key]) return;
    if (![[TGLClient sharedClient] networkPossible]) {
        [self voiceDoneKey:key data:nil status:TGLMediaStatusNet epoch:epoch];
        return;
    }
    job = [[TGLMediaJob alloc] init];
    job.key = key;
    job.voice = YES;
    job.peerType = peerType;
    job.peerID = peerID;
    job.messageID = messageID;
    job.priority = 2;                               /* the user asked for it */
    job.completion = ^(NSData *ogg, TGLMediaStatus st) {         /* client thread: hop to the IO queue at once */
        dispatch_async(self->_q, ^{
            if (st == TGLMediaStatusOK && ogg && ctx && [ogg length] <= TGL_VOICE_CACHE_MAX && epoch == [self currentEpoch])
                [self diskWriteData:ogg context:ctx cache:cache epoch:epoch];
            dispatch_async(dispatch_get_main_queue(), ^{
                [self voiceDoneKey:key data:(st == TGLMediaStatusOK ? ogg : nil) status:st epoch:epoch];
            });
        });
    };
    [[TGLClient sharedClient] submitMediaJob:job];
}

- (void)cancelVoice:(TGLVoiceToken *)token
{
    NSMutableArray *list;
    if (!token || token->_done) return;
    token->_done = YES;
    token->_block = nil;
    list = [_voiceWaits objectForKey:token->_key];
    [list removeObject:token];
    if ([list count] == 0) {
        [_voiceWaits removeObjectForKey:token->_key];
        [[TGLClient sharedClient] cancelMediaJobKey:token->_key];
    }
}
@end

/* ---- video files ------------------------------------------------------------------------------------- */

@implementation TGLImages (Video)

- (void)abortVideoWaits
{
    NSDictionary *all = _videoWaits;
    _videoWaits = nil;
    for (NSString *k in all) {
        for (TGLVideoToken *t in [all objectForKey:k]) {
            void (^b)(NSData *, TGLMediaStatus) = t->_block;
            t->_block = nil;
            t->_progress = nil;
            if (!t->_done && b) { t->_done = YES; b(nil, TGLMediaStatusAborted); }
        }
    }
}

- (void)videoDoneKey:(NSString *)key data:(NSData *)data status:(TGLMediaStatus)status epoch:(int)epoch
{
    NSArray *list = [_videoWaits objectForKey:key];
    if (epoch != [self currentEpoch] || !list) return;
    [_videoWaits removeObjectForKey:key];
    for (TGLVideoToken *t in list) {
        void (^b)(NSData *, TGLMediaStatus) = t->_block;
        t->_block = nil;
        t->_progress = nil;
        if (t->_done || !b) continue;
        t->_done = YES;
        b(data, status);
    }
}

- (void)videoProgressKey:(NSString *)key fraction:(float)f epoch:(int)epoch
{
    if (epoch != [self currentEpoch]) return;
    for (TGLVideoToken *t in [[_videoWaits objectForKey:key] copy]) {
        void (^p)(float) = t->_progress;
        if (!t->_done && p) p(f);
    }
}

- (TGLVideoToken *)fetchVideoPeerType:(NSInteger)peerType peerID:(int64_t)peerID messageID:(int32_t)messageID round:(BOOL)round
                             progress:(void (^)(float))progress completion:(void (^)(NSData *, TGLMediaStatus))completion
{
    return [self fetchFileKey:@"VD" image:NO peerType:peerType peerID:peerID messageID:messageID round:round progress:progress completion:completion];
}

- (TGLVideoToken *)fetchImageFilePeerType:(NSInteger)peerType peerID:(int64_t)peerID messageID:(int32_t)messageID
                                 progress:(void (^)(float))progress completion:(void (^)(NSData *, TGLMediaStatus))completion
{
    return [self fetchFileKey:@"IF" image:YES peerType:peerType peerID:peerID messageID:messageID round:NO progress:progress completion:completion];
}

/* A document of a message as bytes (a video, or a photo sent as a file; the two keys keep them apart). */
- (TGLVideoToken *)fetchFileKey:(NSString *)prefix image:(BOOL)image peerType:(NSInteger)peerType peerID:(int64_t)peerID
                      messageID:(int32_t)messageID round:(BOOL)round progress:(void (^)(float))progress
                     completion:(void (^)(NSData *, TGLMediaStatus))completion
{
    NSString *key = file_key(prefix, peerType, peerID, messageID);
    TGLVideoToken *t = [[TGLVideoToken alloc] init];
    NSMutableArray *list;
    int64_t uid;
    BOOL test;
    int epoch;
    NSString *ctx;
    TGLCache *cache;
    t->_key = key;
    t->_block = [completion copy];
    t->_progress = [progress copy];
    if (!_videoWaits) _videoWaits = [NSMutableDictionary dictionary];
    list = [_videoWaits objectForKey:key];
    if (list) {                                     /* the same file is already on its way: join it */
        [list addObject:t];
        return t;
    }
    [_videoWaits setObject:[NSMutableArray arrayWithObject:t] forKey:key];
    uid = [[[TGLClient sharedClient] loginInfo] userID];
    test = [[TGLClient sharedClient] testServer];
    epoch = [self currentEpoch];
    ctx = uid > 0 ? file_context(key, test, uid) : nil;
    cache = uid > 0 ? [[TGLCache alloc] initWithStorage:[TGLKeychain storage] testEnvironment:test] : nil;
    dispatch_async(_q, ^{
        NSData *d = nil;
        if (ctx && epoch == [self currentEpoch]) d = [self diskReadContext:ctx cache:cache];
        dispatch_async(dispatch_get_main_queue(), ^{
            if (d) [self videoDoneKey:key data:d status:TGLMediaStatusOK epoch:epoch];
            else [self videoNeedsNetKey:key image:image ctx:ctx cache:cache epoch:epoch peerType:peerType peerID:peerID messageID:messageID round:round];
        });
    });
    return t;
}

- (void)videoNeedsNetKey:(NSString *)key image:(BOOL)image ctx:(NSString *)ctx cache:(TGLCache *)cache epoch:(int)epoch peerType:(NSInteger)peerType
                  peerID:(int64_t)peerID messageID:(int32_t)messageID round:(BOOL)round
{
    TGLMediaJob *job;
    if (epoch != [self currentEpoch] || ![_videoWaits objectForKey:key]) return;
    if (![[TGLClient sharedClient] networkPossible]) {
        [self videoDoneKey:key data:nil status:TGLMediaStatusNet epoch:epoch];
        return;
    }
    job = [[TGLMediaJob alloc] init];
    job.key = key;
    job.video = !image;
    job.imageFile = image;
    job.videoRound = round;
    job.peerType = peerType;
    job.peerID = peerID;
    job.messageID = messageID;
    job.priority = 2;                               /* the user asked for it */
    job.progress = ^(float f) {                     /* client thread */
        dispatch_async(dispatch_get_main_queue(), ^{ [self videoProgressKey:key fraction:f epoch:epoch]; });
    };
    job.completion = ^(NSData *file, TGLMediaStatus st) {         /* client thread: hop to the IO queue at once */
        dispatch_async(self->_q, ^{
            if (st == TGLMediaStatusOK && file && ctx && [file length] <= TGL_VIDEO_CACHE_MAX && epoch == [self currentEpoch])
                [self diskWriteData:file context:ctx cache:cache epoch:epoch];
            dispatch_async(dispatch_get_main_queue(), ^{
                [self videoDoneKey:key data:(st == TGLMediaStatusOK ? file : nil) status:st epoch:epoch];
            });
        });
    };
    [[TGLClient sharedClient] submitMediaJob:job];
}

- (void)cancelVideo:(TGLVideoToken *)token
{
    NSMutableArray *list;
    if (!token || token->_done) return;
    token->_done = YES;
    token->_block = nil;
    token->_progress = nil;
    list = [_videoWaits objectForKey:token->_key];
    [list removeObject:token];
    if ([list count] == 0) {
        [_videoWaits removeObjectForKey:token->_key];
        [[TGLClient sharedClient] cancelMediaJobKey:token->_key];
    }
}
@end
