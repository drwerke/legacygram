/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLVideoPrep: turns a video (picked, or just recorded) into what is sent: compressed with the system exporter, every tag of the
 * original stripped and checked (core tgl_mp4_scrub_file), a small JPEG thumbnail, size and length. */
#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>

@interface TGLOutVideo : NSObject
@property (nonatomic, copy) NSString *path;         /* a file of TGLSendFiles; whoever holds this object owns it */
@property (nonatomic, strong) NSData *thumb;
@property (nonatomic) NSInteger width, height, durationMs;
@property (nonatomic) BOOL round, hasAudio;
@end

@interface TGLVideoPrep : NSObject
/* Strips and checks the produced MP4 at path and reads what the message needs. nil (and the file deleted) if that cannot be
 * guaranteed. Blocking: call from a worker. */
+ (TGLOutVideo *)finishFile:(NSString *)path;
/* Duration in seconds, size on screen and bytes of a picked video; NO when it cannot be read. */
+ (BOOL)inspect:(NSURL *)url seconds:(double *)seconds size:(CGSize *)size bytes:(unsigned long long *)bytes;
/* What compressing it is expected to give, in bytes. */
+ (unsigned long long)estimateForSeconds:(double)seconds size:(CGSize)size bytes:(unsigned long long)bytes;

/* Compression of one picked video. The completion runs on the main thread: a finished video, or nil with cancelled / tooBig. */
- (void)exportURL:(NSURL *)url completion:(void (^)(TGLOutVideo *video, BOOL tooBig))completion;
@property (nonatomic, readonly) float progress;     /* 0..1 */
- (void)cancel;                                     /* the completion is not called */
@end
