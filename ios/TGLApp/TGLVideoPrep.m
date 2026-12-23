/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLVideoPrep.h"
#import "TGLSendFiles.h"
#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>
#include "tgl_chats.h"
#include "tgl_mp4.h"

@implementation TGLOutVideo
@synthesize path, thumb, width, height, durationMs, round, hasAudio;
@end

/* The picture as it is shown: the track says how to turn it. */
static CGSize TGLShownSize(AVAssetTrack *t)
{
    CGSize s = CGSizeApplyAffineTransform(t.naturalSize, t.preferredTransform);
    return CGSizeMake(fabs(s.width), fabs(s.height));
}

static NSData *TGLThumbnail(AVAsset *asset)
{
    AVAssetImageGenerator *g = [AVAssetImageGenerator assetImageGeneratorWithAsset:asset];
    CGImageRef img;
    NSData *d = nil;
    CGFloat q;
    g.appliesPreferredTrackTransform = YES;
    g.maximumSize = CGSizeMake(320, 320);
    img = [g copyCGImageAtTime:kCMTimeZero actualTime:NULL error:NULL];
    if (!img) return nil;
    for (q = 0.7; q > 0.1; q -= 0.2) {
        d = UIImageJPEGRepresentation([UIImage imageWithCGImage:img], q);
        if ([d length] <= TGL_VIDEO_MAX_THUMB - 4096) break;
    }
    CGImageRelease(img);
    return d;
}

/* The preset for a picture of this size: the dimension preset only when it cannot upscale and the result stays reasonable. */
static BOOL TGLUsesVGA(double seconds, CGSize size) { return MAX(size.width, size.height) >= 640 && seconds <= 120; }

@implementation TGLVideoPrep {
    AVAssetExportSession *_session;
    BOOL _cancelled;
}

+ (TGLOutVideo *)finishFile:(NSString *)path
{
    AVURLAsset *a;
    AVAssetTrack *t;
    TGLOutVideo *v;
    NSArray *video;
    double secs;
    [TGLSendFiles protect:path];
    if (tgl_mp4_scrub_file([path fileSystemRepresentation]) != 0 || tgl_mp4_file_clean([path fileSystemRepresentation], NULL) != 0) {
        [TGLSendFiles remove:path];
        return nil;
    }
    a = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:path] options:nil];
    video = [a tracksWithMediaType:AVMediaTypeVideo];
    secs = CMTimeGetSeconds(a.duration);
    t = [video count] ? [video objectAtIndex:0] : nil;
    v = [[TGLOutVideo alloc] init];
    v.path = path;
    v.thumb = t ? TGLThumbnail(a) : nil;
    v.width = (NSInteger)TGLShownSize(t).width;
    v.height = (NSInteger)TGLShownSize(t).height;
    v.durationMs = isfinite(secs) ? (NSInteger)(secs * 1000) : 0;
    v.hasAudio = [[a tracksWithMediaType:AVMediaTypeAudio] count] > 0;
    if (!v.thumb || v.width <= 0 || v.height <= 0) {
        [TGLSendFiles remove:path];
        return nil;
    }
    return v;
}

+ (BOOL)inspect:(NSURL *)url seconds:(double *)seconds size:(CGSize *)size bytes:(unsigned long long *)bytes
{
    AVURLAsset *a = [AVURLAsset URLAssetWithURL:url options:nil];
    NSArray *video = [a tracksWithMediaType:AVMediaTypeVideo];
    double s = CMTimeGetSeconds(a.duration);
    if (![video count] || !isfinite(s) || s <= 0) return NO;
    *seconds = s;
    *size = TGLShownSize([video objectAtIndex:0]);
    *bytes = [[[NSFileManager defaultManager] attributesOfItemAtPath:[url path] error:NULL] fileSize];
    return YES;
}

+ (unsigned long long)estimateForSeconds:(double)seconds size:(CGSize)size bytes:(unsigned long long)bytes
{
    unsigned long long e = (unsigned long long)(seconds * (TGLUsesVGA(seconds, size) ? 400000 : 110000));
    return bytes && bytes < e ? bytes : e;
}

- (void)exportURL:(NSURL *)url completion:(void (^)(TGLOutVideo *video, BOOL tooBig))completion
{
    AVURLAsset *a = [AVURLAsset URLAssetWithURL:url options:nil];
    NSString *preset = AVAssetExportPresetMediumQuality, *path = [TGLSendFiles newPathWithExtension:@"mp4"];
    double secs = 0;
    CGSize size = CGSizeZero;
    unsigned long long bytes = 0;
    AVAssetExportSession *s;
    _cancelled = NO;
    /* Far too long to fit the limit even at the lowest rate: no point in compressing for many minutes first. */
    if ([TGLVideoPrep inspect:url seconds:&secs size:&size bytes:&bytes]) {
        if (secs * 80000 > TGL_VIDEO_MAX_FILE) { completion(nil, YES); return; }
        if (TGLUsesVGA(secs, size) && [[AVAssetExportSession exportPresetsCompatibleWithAsset:a] containsObject:AVAssetExportPreset640x480])
            preset = AVAssetExportPreset640x480;
    }
    s = [AVAssetExportSession exportSessionWithAsset:a presetName:preset];
    if (!s || ![s.supportedFileTypes containsObject:AVFileTypeMPEG4]) { completion(nil, NO); return; }
    s.outputURL = [NSURL fileURLWithPath:path];
    s.outputFileType = AVFileTypeMPEG4;
    s.shouldOptimizeForNetworkUse = YES;                 /* moov in front */
    s.metadata = [NSArray array];
    _session = s;
    [s exportAsynchronouslyWithCompletionHandler:^{
        dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
            TGLOutVideo *v = nil;
            BOOL big = NO;
            if (s.status == AVAssetExportSessionStatusCompleted) {
                big = [[[NSFileManager defaultManager] attributesOfItemAtPath:path error:NULL] fileSize] > TGL_VIDEO_MAX_FILE;
                if (!big) v = [TGLVideoPrep finishFile:path];
            }
            if (!v) [TGLSendFiles remove:path];
            dispatch_async(dispatch_get_main_queue(), ^{
                _session = nil;
                if (_cancelled) [TGLSendFiles remove:v.path];
                else completion(v, big);
            });
        });
    }];
}

- (float)progress { return _session.progress; }

- (void)cancel
{
    _cancelled = YES;
    [_session cancelExport];
}

@end
