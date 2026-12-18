/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLPhotoPrep.h"
#import <AssetsLibrary/AssetsLibrary.h>
#import <AVFoundation/AVFoundation.h>
#import <ImageIO/ImageIO.h>
#import <objc/message.h>
#include "tgl_jpeg.h"

#define TGL_JPEG_QUALITY 0.8
#define TGL_ASSET_MAX_BYTES (48u << 20)          /* an original above this is not read whole: fall back to what the picker gave */

static dispatch_queue_t TGLPrepQueue(void)
{
    static dispatch_queue_t q;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ q = dispatch_queue_create("org.legacygram.photoprep", DISPATCH_QUEUE_SERIAL); });
    return q;
}

/* Target size: longest side at most 1280, never enlarged, both sides at least 1. */
static CGSize TGLTargetSize(CGFloat w, CGFloat h)
{
    CGFloat k = MIN(1.0, (CGFloat)TGL_PHOTO_MAX_SIDE / MAX(w, h));
    return CGSizeMake(MAX(1, floor(w * k + 0.5)), MAX(1, floor(h * k + 0.5)));
}

/* The proportions Telegram accepts: width + height up to 10000 and a ratio up to 20. The core checks the same again. */
static BOOL TGLProportionsOK(CGFloat w, CGFloat h)
{
    CGFloat lo = MIN(w, h), hi = MAX(w, h);
    return lo >= 1 && w + h <= 10000 && hi <= 20 * lo;
}

/* Encodes an opaque CGImage as JPEG without any property: no orientation, no EXIF, no GPS. The core's marker walker then strips
 * whatever ImageIO added on its own (JFIF extras, ICC) and the result is verified. */
static NSMutableData *TGLEncode(CGImageRef img, CGSize *sizeOut, NSInteger *err)
{
    NSMutableData *out = [NSMutableData data];
    NSDictionary *props = [NSDictionary dictionaryWithObject:[NSNumber numberWithDouble:TGL_JPEG_QUALITY]
                                                      forKey:(__bridge id)kCGImageDestinationLossyCompressionQuality];
    CGImageDestinationRef dst = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)out, CFSTR("public.jpeg"), 1, NULL);
    uint8_t *clean = NULL;
    size_t cn = 0;
    int w = 0, h = 0;
    NSMutableData *res;
    if (!dst) { *err = TGLPhotoPrepErrorUnreadable; return nil; }
    CGImageDestinationAddImage(dst, img, (__bridge CFDictionaryRef)props);
    if (!CGImageDestinationFinalize(dst)) { CFRelease(dst); *err = TGLPhotoPrepErrorUnreadable; return nil; }
    CFRelease(dst);
    if (tgl_jpeg_sanitize([out bytes], [out length], &clean, &cn, &w, &h) != 0 || !clean) { *err = TGLPhotoPrepErrorUnreadable; return nil; }
    if (!TGLProportionsOK(w, h)) { free(clean); *err = TGLPhotoPrepErrorProportions; return nil; }
    res = [NSMutableData dataWithBytes:clean length:cn];
    memset(clean, 0, cn);
    free(clean);
    if (tgl_jpeg_has_metadata([res bytes], [res length]) != 0) {            /* proof on the bytes that leave */
        memset([res mutableBytes], 0, [res length]);
        *err = TGLPhotoPrepErrorUnreadable;
        return nil;
    }
    memset([out mutableBytes], 0, [out length]);
    if (sizeOut) *sizeOut = CGSizeMake(w, h);
    return res;
}

/* Redraws an (already small) CGImage into our own opaque bitmap (white behind transparency), so the profile and everything attached
 * to the original image is gone, then encodes it. */
static NSMutableData *TGLRedrawAndEncode(CGImageRef src, CGSize *sizeOut, NSInteger *err)
{
    size_t w = CGImageGetWidth(src), h = CGImageGetHeight(src);
    CGColorSpaceRef cs;
    CGContextRef ctx;
    CGImageRef out;
    NSMutableData *res;
    if (w < 1 || h < 1 || w > 4096 || h > 4096) { *err = TGLPhotoPrepErrorUnreadable; return nil; }
    if (!TGLProportionsOK((CGFloat)w, (CGFloat)h)) { *err = TGLPhotoPrepErrorProportions; return nil; }
    cs = CGColorSpaceCreateDeviceRGB();
    ctx = CGBitmapContextCreate(NULL, w, h, 8, 0, cs, kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(cs);
    if (!ctx) { *err = TGLPhotoPrepErrorUnreadable; return nil; }
    CGContextSetRGBFillColor(ctx, 1, 1, 1, 1);
    CGContextFillRect(ctx, CGRectMake(0, 0, w, h));
    CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
    CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), src);
    out = CGBitmapContextCreateImage(ctx);
    CGContextRelease(ctx);
    if (!out) { *err = TGLPhotoPrepErrorUnreadable; return nil; }
    res = TGLEncode(out, sizeOut, err);
    CGImageRelease(out);
    return res;
}

@implementation TGLPhotoPrep

/* Encoded bytes -> ImageIO decodes straight at the target size with the orientation applied. Never a full-size bitmap. */
+ (NSMutableData *)processEncodedData:(NSData *)data size:(CGSize *)size error:(NSInteger *)error
{
    NSInteger e = 0;
    CGImageSourceRef src = [data length] ? CGImageSourceCreateWithData((__bridge CFDataRef)data, NULL) : NULL;
    CGImageRef thumb;
    NSMutableData *res;
    NSDictionary *opts;
    if (!src) { if (error) *error = TGLPhotoPrepErrorUnreadable; return nil; }
    opts = [NSDictionary dictionaryWithObjectsAndKeys:
            [NSNumber numberWithBool:YES], (__bridge id)kCGImageSourceCreateThumbnailFromImageAlways,
            [NSNumber numberWithBool:YES], (__bridge id)kCGImageSourceCreateThumbnailWithTransform,
            [NSNumber numberWithInt:TGL_PHOTO_MAX_SIDE], (__bridge id)kCGImageSourceThumbnailMaxPixelSize, nil];
    thumb = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)opts);
    CFRelease(src);
    if (!thumb) { if (error) *error = TGLPhotoPrepErrorUnreadable; return nil; }
    res = TGLRedrawAndEncode(thumb, size, &e);
    CGImageRelease(thumb);
    if (error) *error = e;
    return res;
}

/* A UIImage (the camera): drawn once at the target size by UIKit, which applies its orientation; released by the caller at once. */
+ (NSMutableData *)processImage:(UIImage *)image size:(CGSize *)size error:(NSInteger *)error
{
    NSInteger e = 0;
    CGSize is = image.size, ts;
    UIImage *small;
    NSMutableData *res;
    if (is.width < 1 || is.height < 1) { if (error) *error = TGLPhotoPrepErrorUnreadable; return nil; }
    ts = TGLTargetSize(is.width, is.height);
    @autoreleasepool {
        UIGraphicsBeginImageContextWithOptions(ts, YES, 1.0);
        [[UIColor whiteColor] setFill];
        UIRectFill(CGRectMake(0, 0, ts.width, ts.height));
        CGContextSetInterpolationQuality(UIGraphicsGetCurrentContext(), kCGInterpolationHigh);
        [image drawInRect:CGRectMake(0, 0, ts.width, ts.height)];
        small = UIGraphicsGetImageFromCurrentImageContext();
        UIGraphicsEndImageContext();
        res = small.CGImage ? TGLRedrawAndEncode(small.CGImage, size, &e) : nil;
        if (!small.CGImage) e = TGLPhotoPrepErrorUnreadable;
    }
    if (error) *error = e;
    return res;
}

+ (void)deliver:(NSMutableData *)jpeg size:(CGSize)size error:(NSInteger)err completion:(TGLPhotoPrepCompletion)completion
{
    dispatch_async(dispatch_get_main_queue(), ^{ completion(jpeg, size, err); });
}

+ (void)prepareFromImage:(UIImage *)image completion:(TGLPhotoPrepCompletion)completion
{
    __block UIImage *img = image;               /* released on the worker as soon as it is drawn: one full-size bitmap at a time */
    dispatch_async(TGLPrepQueue(), ^{
        CGSize sz = CGSizeZero;
        NSInteger e = 0;
        NSMutableData *res = [self processImage:img size:&sz error:&e];
        img = nil;
        [self deliver:res size:sz error:res ? 0 : (e ? e : TGLPhotoPrepErrorUnreadable) completion:completion];
    });
}

+ (void)prepareFromAssetURL:(NSURL *)url fallbackImage:(UIImage *)fallback completion:(TGLPhotoPrepCompletion)completion
{
    __block UIImage *fb = fallback;
    ALAssetsLibrary *lib = url ? [[ALAssetsLibrary alloc] init] : nil;
    void (^useFallback)(void) = ^{
        dispatch_async(TGLPrepQueue(), ^{
            CGSize sz = CGSizeZero;
            NSInteger e = TGLPhotoPrepErrorUnreadable;
            NSMutableData *res = fb ? [self processImage:fb size:&sz error:&e] : nil;
            fb = nil;
            [self deliver:res size:sz error:res ? 0 : (e ? e : TGLPhotoPrepErrorUnreadable) completion:completion];
        });
    };
    if (!lib) { useFallback(); return; }
    [lib assetForURL:url resultBlock:^(ALAsset *asset) {
        dispatch_async(TGLPrepQueue(), ^{
            ALAssetRepresentation *rep = [asset defaultRepresentation];
            long long n = rep ? [rep size] : 0;
            NSMutableData *raw = nil;
            NSMutableData *res = nil;
            CGSize sz = CGSizeZero;
            NSInteger e = 0;
            @autoreleasepool {
                if (n > 0 && n <= (long long)TGL_ASSET_MAX_BYTES) {
                    raw = [NSMutableData dataWithLength:(NSUInteger)n];
                    NSError *re = nil;
                    NSUInteger got = [rep getBytes:(uint8_t *)[raw mutableBytes] fromOffset:0 length:(NSUInteger)n error:&re];
                    if (got != (NSUInteger)n) raw = nil;
                }
                if (raw) res = [self processEncodedData:raw size:&sz error:&e];
                raw = nil;
            }
            (void)lib;                                      /* the library must outlive the asset */
            if (res || e == TGLPhotoPrepErrorProportions || !fb) {
                fb = nil;
                [self deliver:res size:sz error:res ? 0 : (e ? e : TGLPhotoPrepErrorUnreadable) completion:completion];
            } else {
                NSMutableData *r2 = [self processImage:fb size:&sz error:&e];
                fb = nil;
                [self deliver:r2 size:sz error:r2 ? 0 : (e ? e : TGLPhotoPrepErrorUnreadable) completion:completion];
            }
        });
    } failureBlock:^(NSError *error) {
        (void)lib;
        useFallback();
    }];
}

+ (void)previewForJPEG:(NSData *)jpeg maxPixel:(CGFloat)maxPixel completion:(void (^)(UIImage *))completion
{
    NSData *d = jpeg;
    dispatch_async(TGLPrepQueue(), ^{
        UIImage *img = nil;
        CGImageSourceRef src = CGImageSourceCreateWithData((__bridge CFDataRef)d, NULL);
        if (src) {
            NSDictionary *opts = [NSDictionary dictionaryWithObjectsAndKeys:
                [NSNumber numberWithBool:YES], (__bridge id)kCGImageSourceCreateThumbnailFromImageAlways,
                [NSNumber numberWithBool:YES], (__bridge id)kCGImageSourceCreateThumbnailWithTransform,
                [NSNumber numberWithDouble:MAX(maxPixel, 64)], (__bridge id)kCGImageSourceThumbnailMaxPixelSize, nil];
            CGImageRef t = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)opts);
            CFRelease(src);
            if (t) { img = [UIImage imageWithCGImage:t]; CGImageRelease(t); }
        }
        dispatch_async(dispatch_get_main_queue(), ^{ completion(img); });
    });
}

+ (int)metadataStateOfJPEG:(NSData *)jpeg
{
    return tgl_jpeg_has_metadata([jpeg bytes], [jpeg length]);
}

+ (BOOL)libraryAllowed
{
    ALAuthorizationStatus st = [ALAssetsLibrary authorizationStatus];
    return st != ALAuthorizationStatusDenied && st != ALAuthorizationStatusRestricted;
}

+ (BOOL)cameraAllowed
{
    /* iOS 7 added the status; on iOS 6 the system shows its own message the first time (no API to ask), so look it up at run time. */
    if ([AVCaptureDevice respondsToSelector:@selector(authorizationStatusForMediaType:)]) {
        NSInteger (*status)(id, SEL, NSString *) = (NSInteger (*)(id, SEL, NSString *))objc_msgSend;     /* no id round trip: the value is an enum */
        NSInteger st = status([AVCaptureDevice class], @selector(authorizationStatusForMediaType:), AVMediaTypeVideo);
        return st != 1 && st != 2;                       /* AVAuthorizationStatusRestricted = 1, Denied = 2 */
    }
    return YES;
}
@end
