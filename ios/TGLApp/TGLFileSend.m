/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLFileSend.m */
#import "TGLFileSend.h"
#import "TGLSendFiles.h"
#import <AssetsLibrary/AssetsLibrary.h>
#import <ImageIO/ImageIO.h>
#import <MobileCoreServices/MobileCoreServices.h>
#import <UIKit/UIKit.h>
#include "tgl_chats.h"
#include "tgl_filename.h"
#include "tgl_mp4.h"
#include "tgl_outfile.h"
#include <stdlib.h>

@implementation TGLOutFile
@synthesize path, name, mime, thumb, width, height, size;
- (void)discard
{
    [TGLSendFiles remove:self.path];
    self.path = nil;
}
@end

static unsigned long long TGLFreeSpace(void)
{
    NSDictionary *a = [[NSFileManager defaultManager] attributesOfFileSystemForPath:NSTemporaryDirectory() error:NULL];
    return [[a objectForKey:NSFileSystemFreeSize] unsignedLongLongValue];
}

/* One library for the app: an asset stops being readable when the library it came from goes away. */
static ALAssetsLibrary *TGLAssets(void)
{
    static ALAssetsLibrary *lib;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ lib = [[ALAssetsLibrary alloc] init]; });
    return lib;
}

static BOOL TGLCopyAsset(ALAssetRepresentation *rep, NSString *path)
{
    long long total = [rep size], done = 0;
    uint8_t *buf = (uint8_t *)malloc(1 << 18);
    NSOutputStream *o = [NSOutputStream outputStreamToFileAtPath:path append:NO];
    BOOL ok = buf != NULL;
    [o open];
    while (ok && done < total) {
        NSError *e = nil;
        NSUInteger n = [rep getBytes:buf fromOffset:done length:1 << 18 error:&e];
        NSUInteger w = 0;
        ok = n > 0;
        while (ok && w < n) {
            NSInteger r = [o write:buf + w maxLength:n - w];
            ok = r > 0;
            if (ok) w += (NSUInteger)r;
        }
        done += (long long)n;
    }
    [o close];
    free(buf);
    return ok && total > 0;
}

/* The place and date out of the copy at path, without recompressing. */
static BOOL TGLStrip(NSString *path, NSString *uti)
{
    BOOL jpeg = UTTypeConformsTo((__bridge CFStringRef)uti, kUTTypeJPEG), png = UTTypeConformsTo((__bridge CFStringRef)uti, kUTTypePNG);
    if (jpeg || png) {
        NSData *in = [NSData dataWithContentsOfFile:path options:NSDataReadingMappedIfSafe error:NULL];
        uint8_t *out = NULL;
        size_t n = 0;
        int rc = !in ? -1 : jpeg ? tgl_jpeg_strip_place([in bytes], [in length], &out, &n) : tgl_png_strip([in bytes], [in length], &out, &n);
        BOOL ok = NO;
        in = nil;
        if (rc == 0) ok = [[NSData dataWithBytesNoCopy:out length:n freeWhenDone:NO] writeToFile:path atomically:YES];
        free(out);
        return ok;
    }
    if (UTTypeConformsTo((__bridge CFStringRef)uti, kUTTypeMovie))
        return tgl_mp4_scrub_file([path fileSystemRepresentation]) == 0 && tgl_mp4_file_clean([path fileSystemRepresentation], NULL) == 0;
    return NO;
}

@implementation TGLFilePrep

+ (NSString *)newPathForName:(NSString *)name
{
    char safe[TGL_FILENAME_MAX + 8];
    NSString *ext;
    tgl_filename_sanitize([name UTF8String], safe, sizeof safe);
    ext = [[[NSString stringWithUTF8String:safe] pathExtension] lowercaseString];
    return [TGLSendFiles newPathWithExtension:[ext length] ? ext : @"bin"];
}

+ (void)describe:(TGLOutFile *)out
{
    CGImageSourceRef src;
    NSDictionary *props;
    long w, h;
    out.size = (long long)[[[NSFileManager defaultManager] attributesOfItemAtPath:out.path error:NULL] fileSize];
    src = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:out.path], NULL);
    if (!src) return;
    props = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(src, 0, NULL));
    w = [[props objectForKey:(__bridge NSString *)kCGImagePropertyPixelWidth] longValue];
    h = [[props objectForKey:(__bridge NSString *)kCGImagePropertyPixelHeight] longValue];
    if (w > 0 && h > 0 && (unsigned long long)w * (unsigned long long)h <= 24000000ull) {     /* a 3GS cannot decode more */
        NSDictionary *o = [NSDictionary dictionaryWithObjectsAndKeys:(id)kCFBooleanTrue, (id)kCGImageSourceCreateThumbnailFromImageAlways,
                           (id)kCFBooleanTrue, (id)kCGImageSourceCreateThumbnailWithTransform,
                           [NSNumber numberWithInt:320], (id)kCGImageSourceThumbnailMaxPixelSize, nil];
        CGImageRef img = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)o);
        if (img) {
            UIImage *u = [UIImage imageWithCGImage:img];
            CGFloat q;
            NSData *d = nil;
            for (q = 0.7; q > 0.1; q -= 0.2) {
                d = UIImageJPEGRepresentation(u, q);
                if ([d length] <= TGL_VIDEO_MAX_THUMB - 4096) break;
            }
            out.thumb = d;
            if ([[props objectForKey:(__bridge NSString *)kCGImagePropertyOrientation] intValue] > 4) { long t = w; w = h; h = t; }
            out.width = w;
            out.height = h;
            CGImageRelease(img);
        }
    }
    CFRelease(src);
}

+ (void)inspectAssetURL:(NSURL *)url completion:(void (^)(NSString *name, long long bytes, id thumbnail))completion
{
    [TGLAssets() assetForURL:url resultBlock:^(ALAsset *a) {
        ALAssetRepresentation *rep = [a defaultRepresentation];
        UIImage *t = a ? [UIImage imageWithCGImage:[a thumbnail]] : nil;
        NSString *name = [rep filename];
        long long n = [rep size];
        dispatch_async(dispatch_get_main_queue(), ^{ completion(name, n, t); });
    } failureBlock:^(NSError *e) {
        dispatch_async(dispatch_get_main_queue(), ^{ completion(nil, 0, nil); });
    }];
}

+ (void)prepareAssetURL:(NSURL *)url removePlace:(BOOL)removePlace completion:(void (^)(TGLOutFile *, TGLFilePrepError))completion
{
    void (^fail)(TGLFilePrepError) = ^(TGLFilePrepError e) {
        dispatch_async(dispatch_get_main_queue(), ^{ completion(nil, e); });
    };
    [TGLAssets() assetForURL:url resultBlock:^(ALAsset *asset) {
        dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
            ALAssetRepresentation *rep = [asset defaultRepresentation];       /* the block keeps the asset alive */
            TGLOutFile *f;
            if (!rep || [rep size] <= 0) { fail(TGLFilePrepUnreadable); return; }
            if ([rep size] > (long long)TGL_FILE_MAX) { fail(TGLFilePrepTooBig); return; }
            /* the copy, one rewrite while stripping, and something left for the system */
            if ((unsigned long long)[rep size] * 2 + (20u << 20) > TGLFreeSpace()) { fail(TGLFilePrepNoSpace); return; }
            f = [[TGLOutFile alloc] init];
            f.name = [[rep filename] length] ? [rep filename] : @"file";
            f.path = [TGLFilePrep newPathForName:f.name];
            if (!TGLCopyAsset(rep, f.path)) { [f discard]; fail(TGLFilePrepUnreadable); return; }
            if (removePlace && !TGLStrip(f.path, [rep UTI])) { [f discard]; fail(TGLFilePrepCannotStrip); return; }
            [TGLSendFiles protect:f.path];
            [TGLFilePrep describe:f];
            dispatch_async(dispatch_get_main_queue(), ^{ completion(f, TGLFilePrepOK); });
        });
    } failureBlock:^(NSError *e) { fail(TGLFilePrepUnreadable); }];
}

+ (NSString *)messageForError:(TGLFilePrepError)error
{
    switch (error) {
    case TGLFilePrepTooBig:      return NSLocalizedString(@"filesend.too_big", nil);
    case TGLFilePrepNoSpace:     return NSLocalizedString(@"filesend.no_space", nil);
    case TGLFilePrepCannotStrip: return NSLocalizedString(@"filesend.cannot_strip", nil);
    default:                     return NSLocalizedString(@"filesend.unreadable", nil);
    }
}

@end
