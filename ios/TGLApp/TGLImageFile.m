/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLImageFile.m */
#import "TGLImageFile.h"
#import "TGLShared.h"
#import "TGLImagesInternal.h"
#import "TGLPhotoViewerController.h"
#import "TGLClient.h"
#import <ImageIO/ImageIO.h>
#include "tgl_media.h"
#include "tgl_webp.h"
#include "tgl_heic.h"
#include "tgl_heif.h"
#include "tgl_client.h"

NSString *const TGLImageFileDidChangeNotification = @"TGLImageFileDidChange";
NSString *const TGLImageFileFailedNotification = @"TGLImageFileFailed";

static int TGLKindOfType(CFStringRef type)
{
    if (!type) return TGL_IMAGE_NONE;
    if (CFEqual(type, CFSTR("public.jpeg"))) return TGL_IMAGE_JPEG;
    if (CFEqual(type, CFSTR("public.png"))) return TGL_IMAGE_PNG;
    if (CFEqual(type, CFSTR("com.compuserve.gif"))) return TGL_IMAGE_GIF;
    if (CFEqual(type, CFSTR("public.tiff"))) return TGL_IMAGE_TIFF;
    if (CFEqual(type, CFSTR("com.microsoft.bmp"))) return TGL_IMAGE_BMP;
    return TGL_IMAGE_NONE;
}

static void TGLFreeWebP(void *info, const void *data, size_t size) { free(info); }

/* HEIC: our container reader and the HEVC decoder, tile by tile into a picture already at its final size. */
static UIImage *TGLDecodeHEIC(NSData *file, CGFloat maxPixel, BOOL *tooLarge, const tgl_heic_ctl *ctl)
{
    uint8_t *px = NULL;
    int w = 0, h = 0;
    CGDataProviderRef prov;
    CGColorSpaceRef cs;
    CGImageRef img;
    UIImage *out = nil;
    int rc = tgl_heic_render((const uint8_t *)[file bytes], [file length], (int)maxPixel, ctl, &px, &w, &h);
    if (rc != TGL_OK || !px) {
        if (tooLarge) *tooLarge = rc == TGL_ERR_UNSUPPORTED;
        return nil;
    }
    prov = CGDataProviderCreateWithData(px, px, (size_t)w * (size_t)h * 4, TGLFreeWebP);
    if (!prov) { free(px); return nil; }
    cs = CGColorSpaceCreateDeviceRGB();
    img = CGImageCreate((size_t)w, (size_t)h, 8, 32, (size_t)w * 4, cs, kCGImageAlphaNoneSkipLast | kCGBitmapByteOrderDefault,
                        prov, NULL, false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(cs);
    CGDataProviderRelease(prov);
    if (img) { out = [UIImage imageWithCGImage:img]; CGImageRelease(img); }
    return out;
}

/* WebP: our own decoder (at most 512 x 512, so whole). */
static UIImage *TGLDecodeWebP(NSData *file, BOOL *tooLarge)
{
    uint8_t *px = NULL;
    int w = 0, h = 0;
    CGDataProviderRef prov;
    CGColorSpaceRef cs;
    CGImageRef img;
    UIImage *out = nil;
    if (tgl_webp_probe((const uint8_t *)[file bytes], [file length], &w, &h, NULL) != TGL_OK ||
        tgl_webp_decode((const uint8_t *)[file bytes], [file length], &px, &w, &h) != TGL_OK || !px) {
        if (tooLarge) *tooLarge = YES;
        return nil;
    }
    prov = CGDataProviderCreateWithData(px, px, (size_t)w * (size_t)h * 4, TGLFreeWebP);
    if (!prov) { free(px); return nil; }
    cs = CGColorSpaceCreateDeviceRGB();
    img = CGImageCreate((size_t)w, (size_t)h, 8, 32, (size_t)w * 4, cs, kCGImageAlphaPremultipliedLast | kCGBitmapByteOrderDefault,
                        prov, NULL, false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(cs);
    CGDataProviderRelease(prov);
    if (img) { out = [UIImage imageWithCGImage:img]; CGImageRelease(img); }
    return out;
}

UIImage *TGLImageFileDecode(NSData *file, CGFloat maxPixel, BOOL *tooLarge) { return TGLImageFileDecodeControlled(file, maxPixel, tooLarge, NULL); }

UIImage *TGLImageFileDecodeControlled(NSData *file, CGFloat maxPixel, BOOL *tooLarge, const struct tgl_heic_ctl_s *ctl)
{
    CGImageSourceRef src;
    CFDictionaryRef props;
    NSDictionary *d, *opts;
    CGImageRef img = NULL;
    UIImage *out = nil;
    int kind, w, h;
    BOOL progressive;
    if (tooLarge) *tooLarge = NO;
    if (tgl_webp_sniff((const uint8_t *)[file bytes], [file length])) return TGLDecodeWebP(file, tooLarge);
    if (tgl_heif_sniff((const uint8_t *)[file bytes], [file length])) return TGLDecodeHEIC(file, maxPixel, tooLarge, ctl);
    opts = [NSDictionary dictionaryWithObject:[NSNumber numberWithBool:NO] forKey:(__bridge id)kCGImageSourceShouldCache];
    src = CGImageSourceCreateWithData((__bridge CFDataRef)file, (__bridge CFDictionaryRef)opts);
    if (!src) return nil;
    kind = TGLKindOfType(CGImageSourceGetType(src));
    props = kind != TGL_IMAGE_NONE ? CGImageSourceCopyPropertiesAtIndex(src, 0, (__bridge CFDictionaryRef)opts) : NULL;
    if (props) {
        d = (__bridge NSDictionary *)props;
        w = [[d objectForKey:(__bridge id)kCGImagePropertyPixelWidth] intValue];
        h = [[d objectForKey:(__bridge id)kCGImagePropertyPixelHeight] intValue];
        progressive = [[[d objectForKey:(__bridge id)kCGImagePropertyJFIFDictionary]
                        objectForKey:(__bridge id)kCGImagePropertyJFIFIsProgressive] boolValue];
        CFRelease(props);
        if (tgl_image_decode_ok(kind, w, h, progressive)) {          /* asked BEFORE any pixel is decoded */
            opts = [NSDictionary dictionaryWithObjectsAndKeys:
                    [NSNumber numberWithBool:YES], (__bridge id)kCGImageSourceCreateThumbnailFromImageAlways,
                    [NSNumber numberWithBool:YES], (__bridge id)kCGImageSourceCreateThumbnailWithTransform,   /* EXIF orientation */
                    [NSNumber numberWithDouble:maxPixel], (__bridge id)kCGImageSourceThumbnailMaxPixelSize,
                    [NSNumber numberWithBool:NO], (__bridge id)kCGImageSourceShouldCache, nil];
            img = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)opts);
        } else if (tooLarge) {
            *tooLarge = YES;
        }
    }
    CFRelease(src);
    if (img) { out = [UIImage imageWithCGImage:img]; CGImageRelease(img); }
    return out;
}

@implementation TGLImageFile {
    TGLVideoToken *_fetch;
    TGLPeer *_peer;
    int32_t _messageID;
    float _fraction;
    NSUInteger _gen;
    __weak UIViewController *_presenter;
}

+ (TGLImageFile *)shared
{
    static TGLImageFile *shared;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ shared = [[TGLImageFile alloc] init]; });
    return shared;
}

- (id)init
{
    self = [super init];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        [nc addObserver:self selector:@selector(stop) name:UIApplicationDidEnterBackgroundNotification object:nil];
        [nc addObserver:self selector:@selector(stop) name:TGLClientEnvironmentDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(stop) name:TGLClientLoggedOutNotification object:nil];
    }
    return self;
}

- (void)postChange { [[NSNotificationCenter defaultCenter] postNotificationName:TGLImageFileDidChangeNotification object:self]; }

- (void)stop
{
    if (!_fetch && !_peer) return;
    _gen++;
    [[TGLImages sharedImages] cancelVideo:_fetch];
    _fetch = nil;
    _peer = nil;
    _messageID = 0;
    [self postChange];
}

- (void)stopForPeer:(TGLPeer *)peer { if (_peer && [_peer isEqual:peer]) [self stop]; }

- (float)downloadFractionForPeer:(TGLPeer *)peer messageID:(int32_t)messageID
{
    return (_peer && messageID == _messageID && [_peer isEqual:peer]) ? _fraction : -1;
}

- (void)failWithKey:(NSString *)key
{
    [self stop];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLImageFileFailedNotification object:self
                                                      userInfo:[NSDictionary dictionaryWithObject:key forKey:@"text"]];
}

- (void)tapMessage:(TGLMessage *)m peer:(TGLPeer *)peer presenter:(UIViewController *)presenter
{
    __weak TGLImageFile *weak = self;
    NSUInteger gen;
    BOOL same;
    if (!m.hasImage || !peer || m.messageID <= 0) return;
    same = _peer && _messageID == m.messageID && [_peer isEqual:peer];
    [self stop];
    if (same) return;                                           /* the second tap cancels */
    if (!m.imageDownload) return;                               /* TGLFileOpener hands those to another app */
    _peer = peer;
    _messageID = m.messageID;
    _presenter = presenter;
    _fraction = 0;
    gen = ++_gen;
    [self postChange];
    _fetch = [[TGLImages sharedImages] fetchImageFilePeerType:peer.type peerID:peer.peerID messageID:m.messageID
        progress:^(float f) {
            TGLImageFile *s = weak;
            if (!s || s->_gen != gen) return;
            s->_fraction = f;
            [s postChange];
        }
        completion:^(NSData *file, TGLMediaStatus st) {
            TGLImageFile *s = weak;
            UIViewController *p;
            TGLPeer *open = [TGLChats sharedChats].openPeer;
            if (!s || s->_gen != gen) return;
            s->_fetch = nil;
            p = s->_presenter;
            if (!file) {
                if (st == TGLMediaStatusAborted) [s stop];
                else [s failWithKey:st == TGLMediaStatusNet ? NSLocalizedString(@"file.image.net", nil) : NSLocalizedString(@"file.image.failed", nil)];
                return;
            }
            [s stop];
            if (p && !p.presentedViewController && ((open && [open isEqual:peer]) || [TGLSharedSession isShowingPeer:peer]))
                [p presentViewController:[[TGLPhotoViewerController alloc] initWithImageFile:file message:m peer:peer] animated:YES completion:nil];
        }];
}

@end
