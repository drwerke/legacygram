/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLWallpaper.h"
#import <AssetsLibrary/AssetsLibrary.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#include "tgl_wallpaper.h"

NSString *const TGLWallpaperDidChangeNotification = @"TGLWallpaperDidChange";
static NSString *const kLoadedNotification = @"TGLWallpaperPhotoLoaded";
static NSString *const kChoiceKey = @"org.legacygram.wallpaper";
static NSString *const kLumaKey = @"org.legacygram.wallpaper.luma";      /* of the stored picture: known before it is decoded */

#define TGL_WALL_QUALITY 0.85
#define TGL_WALL_MAX_BYTES (48u << 20)

/* The decoded picture: one copy for every view. Main thread. */
static UIImage *sPhoto;
static BOOL sLoading, sFailed;
static int sOnScreen;                /* wallpaper views in a window */
static unsigned sEpoch;              /* bumped by a logout or a new picture: what was under way is dropped */

/* Reading, decoding, writing and deleting, in the order they were asked. */
static dispatch_queue_t TGLWallQueue(void)
{
    static dispatch_queue_t q;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ q = dispatch_queue_create("org.legacygram.wallpaper", DISPATCH_QUEUE_SERIAL); });
    return q;
}

static NSString *TGLPhotoPath(void)
{
    NSString *base = [NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES) lastObject];
    return [[base stringByAppendingPathComponent:@"Wallpaper"] stringByAppendingPathComponent:@"photo.jpg"];
}

static CGSize TGLCanvasPixels(CGFloat scale)
{
    CGSize s = [UIScreen mainScreen].bounds.size;
    tgl_wall_size c = tgl_wallpaper_canvas((int)MIN(s.width, s.height), (int)MAX(s.width, s.height),
                                           UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad);
    return CGSizeMake(c.w * scale, c.h * scale);
}

/* Draws `src` aspect-filled into a new opaque bitmap of the given size. The drawing is where the pixels really get decoded,
 * so calling this on the worker keeps the main thread free. */
static CGImageRef TGLCopyFilled(CGImageRef src, CGSize size) CF_RETURNS_RETAINED;
static CGImageRef TGLCopyFilled(CGImageRef src, CGSize size)
{
    size_t w = (size_t)size.width, h = (size_t)size.height;
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(NULL, w, h, 8, 0, cs, kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
    tgl_wall_rect r;
    CGImageRef out;
    CGColorSpaceRelease(cs);
    if (!ctx) return NULL;
    r = tgl_wallpaper_fill(CGImageGetWidth(src), CGImageGetHeight(src), w, h);
    CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
    CGContextDrawImage(ctx, CGRectMake(r.x, r.y, r.w, r.h), src);
    out = CGBitmapContextCreateImage(ctx);
    CGContextRelease(ctx);
    return out;
}

static double TGLAverageLuma(CGImageRef img)
{
    unsigned char px[8 * 8 * 4];
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(px, 8, 8, 8, 8 * 4, cs, kCGImageAlphaNoneSkipLast);
    double sum = 0;
    int i;
    CGColorSpaceRelease(cs);
    if (!ctx) return 0.5;
    CGContextDrawImage(ctx, CGRectMake(0, 0, 8, 8), img);
    CGContextRelease(ctx);
    for (i = 0; i < 64; i++) sum += tgl_wallpaper_luma((unsigned)(px[4 * i] << 16 | px[4 * i + 1] << 8 | px[4 * i + 2]));
    return sum / 64;
}

/* Encoded bytes to a canvas-sized picture. Worker queue. ImageIO decodes at the reduced size: never the full bitmap. */
static UIImage *TGLDecode(NSData *data, CGSize canvas, CGFloat scale)
{
    CGImageSourceRef src = [data length] ? CGImageSourceCreateWithData((__bridge CFDataRef)data, NULL) : NULL;
    NSDictionary *props, *opts;
    CGImageRef thumb, filled;
    UIImage *img;
    int max;
    if (!src) return nil;
    props = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(src, 0, NULL));
    max = tgl_wallpaper_decode_max([[props objectForKey:(__bridge id)kCGImagePropertyPixelWidth] intValue],
                                   [[props objectForKey:(__bridge id)kCGImagePropertyPixelHeight] intValue],
                                   [[props objectForKey:(__bridge id)kCGImagePropertyOrientation] intValue],
                                   (int)canvas.width, (int)canvas.height);
    if (max < 1) { CFRelease(src); return nil; }
    opts = [NSDictionary dictionaryWithObjectsAndKeys:
            [NSNumber numberWithBool:YES], (__bridge id)kCGImageSourceCreateThumbnailFromImageAlways,
            [NSNumber numberWithBool:YES], (__bridge id)kCGImageSourceCreateThumbnailWithTransform,
            [NSNumber numberWithInt:max], (__bridge id)kCGImageSourceThumbnailMaxPixelSize, nil];
    thumb = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)opts);
    CFRelease(src);
    if (!thumb) return nil;
    filled = TGLCopyFilled(thumb, canvas);
    CGImageRelease(thumb);
    if (!filled) return nil;
    img = [UIImage imageWithCGImage:filled scale:scale orientation:UIImageOrientationUp];
    CGImageRelease(filled);
    return img;
}

@implementation TGLWallpaper

+ (void)initialize
{
    if (self != [TGLWallpaper class]) return;
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(memoryWarning)
                                                 name:UIApplicationDidReceiveMemoryWarningNotification object:nil];
}

+ (void)memoryWarning { if (sOnScreen <= 0) sPhoto = nil; }

+ (BOOL)hasPhoto { return [[NSFileManager defaultManager] fileExistsAtPath:TGLPhotoPath()]; }

+ (NSString *)currentID
{
    NSString *s = [[NSUserDefaults standardUserDefaults] stringForKey:kChoiceKey];
    if ([s isEqualToString:@TGL_WALLPAPER_PHOTO]) {
        if (sPhoto || (!sFailed && [self hasPhoto])) return s;      /* no file system call while rows are drawn */
    } else if (tgl_wallpaper_find([s UTF8String]) >= 0) {
        return s;
    }
    return [NSString stringWithUTF8String:tgl_wallpaper_at(0)->id];
}

+ (void)store:(NSString *)wallpaperID
{
    NSUserDefaults *d = [NSUserDefaults standardUserDefaults];
    if (wallpaperID) [d setObject:wallpaperID forKey:kChoiceKey];
    else [d removeObjectForKey:kChoiceKey];
    [d synchronize];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLWallpaperDidChangeNotification object:nil];
}

+ (void)choose:(NSString *)wallpaperID
{
    BOOL photo = [wallpaperID isEqualToString:@TGL_WALLPAPER_PHOTO];
    if (photo ? [self hasPhoto] : tgl_wallpaper_find([wallpaperID UTF8String]) >= 0) [self store:wallpaperID];
}

+ (BOOL)isDark
{
    NSString *cur = [self currentID];
    const tgl_wall *w;
    if ([cur isEqualToString:@TGL_WALLPAPER_PHOTO])
        return tgl_wallpaper_is_dark([[NSUserDefaults standardUserDefaults] doubleForKey:kLumaKey]) != 0;
    w = tgl_wallpaper_at(tgl_wallpaper_find([cur UTF8String]));
    return tgl_wallpaper_is_dark((tgl_wallpaper_luma(w->top) + tgl_wallpaper_luma(w->bottom)) / 2) != 0;
}

+ (CGFloat)pillAlpha { return (CGFloat)tgl_wallpaper_pill_alpha([[self currentID] UTF8String]); }

+ (CGSize)conversationSizeForOrientation:(UIInterfaceOrientation)o
{
    CGSize s = [UIScreen mainScreen].bounds.size;
    tgl_wall_size v = tgl_wallpaper_view_size((int)MIN(s.width, s.height), (int)MAX(s.width, s.height),
                                              UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad, UIInterfaceOrientationIsLandscape(o));
    return CGSizeMake(v.w, v.h);
}

+ (void)preparePhotoAtAssetURL:(NSURL *)url completion:(void (^)(UIImage *))completion
{
    CGFloat scale = [UIScreen mainScreen].scale;
    CGSize canvas = TGLCanvasPixels(scale);
    ALAssetsLibrary *lib = [[ALAssetsLibrary alloc] init];
    if (!url) { completion(nil); return; }
    [lib assetForURL:url resultBlock:^(ALAsset *asset) {
        dispatch_async(TGLWallQueue(), ^{
            UIImage *img = nil;
            @autoreleasepool {
                ALAssetRepresentation *rep = [asset defaultRepresentation];
                long long n = rep ? [rep size] : 0;
                if (n > 0 && n <= (long long)TGL_WALL_MAX_BYTES) {
                    NSMutableData *raw = [NSMutableData dataWithLength:(NSUInteger)n];
                    NSError *error = nil;
                    if ([rep getBytes:(uint8_t *)[raw mutableBytes] fromOffset:0 length:(NSUInteger)n error:&error] == (NSUInteger)n)
                        img = TGLDecode(raw, canvas, scale);
                }
            }
            (void)lib;                                      /* the library must outlive the asset */
            dispatch_async(dispatch_get_main_queue(), ^{ completion(img); });
        });
    } failureBlock:^(NSError *error) {
        (void)lib;
        dispatch_async(dispatch_get_main_queue(), ^{ completion(nil); });
    }];
}

+ (void)savePhoto:(UIImage *)photo completion:(void (^)(BOOL))completion
{
    unsigned epoch = sEpoch;
    dispatch_async(TGLWallQueue(), ^{
        NSString *path = TGLPhotoPath();
        NSMutableData *out = [NSMutableData data];
        NSDictionary *props = [NSDictionary dictionaryWithObject:[NSNumber numberWithDouble:TGL_WALL_QUALITY]
                                                          forKey:(__bridge id)kCGImageDestinationLossyCompressionQuality];
        /* The bitmap was drawn by us: nothing of the original (position, camera, date) is in it. */
        CGImageDestinationRef dst = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)out, CFSTR("public.jpeg"), 1, NULL);
        BOOL ok = NO;
        double luma = TGLAverageLuma(photo.CGImage);
        if (dst) {
            CGImageDestinationAddImage(dst, photo.CGImage, (__bridge CFDictionaryRef)props);
            ok = CGImageDestinationFinalize(dst);
            CFRelease(dst);
        }
        if (ok) {
            [[NSFileManager defaultManager] createDirectoryAtPath:[path stringByDeletingLastPathComponent]
                                      withIntermediateDirectories:YES attributes:nil error:NULL];
            ok = [out writeToFile:path options:NSDataWritingAtomic | NSDataWritingFileProtectionCompleteUntilFirstUserAuthentication error:NULL];
        }
        if (ok) (void)[[NSURL fileURLWithPath:path] setResourceValue:[NSNumber numberWithBool:YES] forKey:NSURLIsExcludedFromBackupKey error:NULL];
        dispatch_async(dispatch_get_main_queue(), ^{
            if (epoch != sEpoch) { completion(NO); return; }        /* logged out meanwhile: the queued delete takes the file */
            if (ok) {
                sEpoch++;
                sPhoto = photo;
                sFailed = NO;
                sLoading = NO;
                [[NSUserDefaults standardUserDefaults] setDouble:luma forKey:kLumaKey];
                [self store:@TGL_WALLPAPER_PHOTO];
            }
            completion(ok);
        });
    });
}

+ (void)removePersonal
{
    dispatch_async(dispatch_get_main_queue(), ^{
        NSUserDefaults *d = [NSUserDefaults standardUserDefaults];
        sEpoch++;
        sPhoto = nil;
        sFailed = NO;
        sLoading = NO;
        dispatch_async(TGLWallQueue(), ^{ [[NSFileManager defaultManager] removeItemAtPath:TGLPhotoPath() error:NULL]; });
        [d removeObjectForKey:kLumaKey];
        if ([[d stringForKey:kChoiceKey] isEqualToString:@TGL_WALLPAPER_PHOTO]) [self store:nil];
    });
}

/* The stored picture, or nil while it is being read. */
+ (UIImage *)photo
{
    CGFloat scale = [UIScreen mainScreen].scale;
    CGSize canvas = TGLCanvasPixels(scale);
    unsigned epoch = sEpoch;
    if (sPhoto || sLoading || sFailed) return sPhoto;
    sLoading = YES;
    dispatch_async(TGLWallQueue(), ^{
        NSData *data = [NSData dataWithContentsOfFile:TGLPhotoPath() options:NSDataReadingMappedIfSafe error:NULL];
        UIImage *img = data ? TGLDecode(data, canvas, scale) : nil;
        dispatch_async(dispatch_get_main_queue(), ^{
            if (epoch != sEpoch) return;
            sLoading = NO;
            sPhoto = img;
            sFailed = data && !img;                         /* damaged: the default from now on. Unreadable (locked): asked again */
            if (data) [[NSNotificationCenter defaultCenter] postNotificationName:kLoadedNotification object:nil];
        });
    });
    return nil;
}

@end

/* A narrow vertical ramp, stretched by the layer: the GPU does the work once per frame at no cost worth naming. */
static UIImage *TGLRamp(unsigned top, unsigned bottom)
{
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGFloat c[8] = {(top >> 16 & 255) / 255.0, (top >> 8 & 255) / 255.0, (top & 255) / 255.0, 1,
                    (bottom >> 16 & 255) / 255.0, (bottom >> 8 & 255) / 255.0, (bottom & 255) / 255.0, 1};
    CGGradientRef g = CGGradientCreateWithColorComponents(cs, c, NULL, 2);
    UIImage *img;
    CGColorSpaceRelease(cs);
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(8, 256), YES, 1);
    CGContextDrawLinearGradient(UIGraphicsGetCurrentContext(), g, CGPointZero, CGPointMake(0, 256), 0);
    img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    CGGradientRelease(g);
    return img;
}

static UIColor *TGLRGB(unsigned c)
{
    return [UIColor colorWithRed:(c >> 16 & 255) / 255.0 green:(c >> 8 & 255) / 255.0 blue:(c & 255) / 255.0 alpha:1];
}

@implementation TGLWallpaperView {
    NSString *_fixedID;
    UIImage *_fixedPhoto;
    BOOL _thumbnail, _counted;
}

- (id)initWithFrame:(CGRect)frame wallpaperID:(NSString *)wallpaperID photo:(UIImage *)photo
{
    self = [super initWithFrame:frame];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _fixedID = [wallpaperID copy];
        _fixedPhoto = photo;
        self.opaque = YES;
        self.clipsToBounds = YES;
        self.userInteractionEnabled = NO;
        self.isAccessibilityElement = NO;
        if (!wallpaperID && !photo) [nc addObserver:self selector:@selector(apply) name:TGLWallpaperDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(apply) name:kLoadedNotification object:nil];
        [nc addObserver:self selector:@selector(memoryWarning) name:UIApplicationDidReceiveMemoryWarningNotification object:nil];
    }
    return self;
}

- (id)initWithFrame:(CGRect)frame wallpaperID:(NSString *)wallpaperID { return [self initWithFrame:frame wallpaperID:wallpaperID photo:nil]; }
- (id)initWithFrame:(CGRect)frame photo:(UIImage *)photo { return [self initWithFrame:frame wallpaperID:nil photo:photo]; }

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (BOOL)thumbnail { return _thumbnail; }
- (void)setThumbnail:(BOOL)t { _thumbnail = t; [self apply]; }

/* Off screen the layer lets go of the picture; it is taken again on the way back. */
- (void)memoryWarning { if (!self.window) self.layer.contents = nil; }

- (void)didMoveToWindow
{
    [super didMoveToWindow];
    if (self.window && !_counted) { _counted = YES; sOnScreen++; [self apply]; }
    else if (!self.window && _counted) { _counted = NO; sOnScreen--; }
}

- (void)apply
{
    NSString *wid;
    UIImage *img = _fixedPhoto;
    const tgl_wall *w;
    UIImage *tile;
    if (!self.window) return;
    wid = _fixedID ? _fixedID : [TGLWallpaper currentID];
    if (!img && [wid isEqualToString:@TGL_WALLPAPER_PHOTO]) img = [TGLWallpaper photo];
    if (img) {
        /* Cut from the centre at one pixel per pixel; scaled only in thumbnails or if the screen is not the one it was made for. */
        BOOL covers = img.size.width >= self.bounds.size.width && img.size.height >= self.bounds.size.height;
        self.layer.contentsScale = img.scale;
        self.layer.contentsGravity = (_thumbnail || !covers) ? kCAGravityResizeAspectFill : kCAGravityCenter;
        self.layer.contents = (__bridge id)img.CGImage;
        return;
    }
    w = tgl_wallpaper_at(tgl_wallpaper_find([wid UTF8String]));      /* also the default while a picture is read, or without one */
    tile = w->tile ? [UIImage imageNamed:[NSString stringWithUTF8String:w->tile]] : nil;
    self.backgroundColor = tile ? [UIColor colorWithPatternImage:tile] : TGLRGB(w->top);
    if (w->kind == TGL_WALL_GRADIENT) {
        self.layer.contentsScale = 1;
        self.layer.contentsGravity = kCAGravityResize;
        self.layer.contents = (__bridge id)TGLRamp(w->top, w->bottom).CGImage;
    } else {
        self.layer.contents = nil;
    }
}

- (void)layoutSubviews
{
    [super layoutSubviews];
    if (self.layer.contents) [self apply];                  /* the gravity depends on the size */
}

@end

@implementation TGLBackdropLabel
@synthesize wallpaperID;

- (id)initWithFrame:(CGRect)frame
{
    self = [super initWithFrame:frame];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.textColor = [UIColor whiteColor];
        self.shadowColor = [UIColor colorWithWhite:0 alpha:0.35];
        self.shadowOffset = CGSizeMake(0, -1);
        self.textAlignment = NSTextAlignmentCenter;
        self.numberOfLines = 0;
        self.lineBreakMode = NSLineBreakByWordWrapping;
        self.font = [UIFont boldSystemFontOfSize:14];
        self.contentMode = UIViewContentModeRedraw;
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(setNeedsDisplay)
                                                     name:TGLWallpaperDidChangeNotification object:nil];
    }
    return self;
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (void)drawTextInRect:(CGRect)rect
{
    CGRect t = [self textRectForBounds:CGRectInset(rect, 12, 6) limitedToNumberOfLines:self.numberOfLines];
    if (![self.text length]) return;
    t.origin.x = floor(CGRectGetMidX(rect) - t.size.width / 2);
    t.origin.y = floor(CGRectGetMidY(rect) - t.size.height / 2);
    [[UIColor colorWithWhite:0.15 alpha:self.wallpaperID ? (CGFloat)tgl_wallpaper_pill_alpha([self.wallpaperID UTF8String])
                                                       : [TGLWallpaper pillAlpha]] setFill];
    [[UIBezierPath bezierPathWithRoundedRect:CGRectInset(t, -12, -6) cornerRadius:12] fill];
    [super drawTextInRect:t];
}

@end
