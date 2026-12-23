/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLImageFile: photos sent as files (originals, often 12 megapixels or more). One download at a time: a tap starts it (the bubble
 * shows a ring), a second tap cancels, the finished file opens in the photo viewer. Main thread only.
 *
 * The file is held in memory and never decoded at full size: ImageIO reads it subsampled to what the screen needs, after the
 * dimensions passed tgl_image_decode_ok. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

extern NSString *const TGLImageFileDidChangeNotification;   /* state or progress changed */
extern NSString *const TGLImageFileFailedNotification;      /* userInfo "text": what to tell the user */

/* The picture of `file`, its longest side at most maxPixel, EXIF orientation applied. nil when it is not a picture we read or its
 * dimensions are too large for this device (*tooLarge set). Any thread. */
UIImage *TGLImageFileDecode(NSData *file, CGFloat maxPixel, BOOL *tooLarge);
/* The same with a HEIC decode that can be followed and stopped (it takes seconds): `ctl` may be NULL; other kinds ignore it. */
struct tgl_heic_ctl_s;
UIImage *TGLImageFileDecodeControlled(NSData *file, CGFloat maxPixel, BOOL *tooLarge, const struct tgl_heic_ctl_s *ctl);

@interface TGLImageFile : NSObject
+ (TGLImageFile *)shared;
- (void)tapMessage:(TGLMessage *)message peer:(TGLPeer *)peer presenter:(UIViewController *)presenter;
/* -1: not downloading this message; else 0..1. */
- (float)downloadFractionForPeer:(TGLPeer *)peer messageID:(int32_t)messageID;
- (void)stopForPeer:(TGLPeer *)peer;                        /* leaving the chat */
- (void)stop;
@end
