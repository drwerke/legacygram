/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLPhotoPrep: turns what the picker gives into the JPEG that is sent: orientation applied, longest side at most 1280 pixels,
 * quality about 0.8, redrawn into a fresh bitmap and re-encoded, so no EXIF, GPS, maker notes, thumbnail or colour profile of the
 * original survives; the produced bytes are then checked marker by marker (core/tgl_jpeg.h) before they are handed out.
 *
 * Memory: a picture of the library is read as ENCODED bytes (ALAssetRepresentation, a few MB) and decoded by ImageIO straight at
 * the target size, so no full-size bitmap ever exists. A camera picture arrives as a UIImage: it is drawn down once and released.
 * One job at a time on a background queue (never the main thread); results come back on the main thread. Nothing is written to
 * disk and nothing is logged. */
#import <UIKit/UIKit.h>

#define TGL_PHOTO_MAX_SIDE 1280

/* jpeg: the picture (mutable so that whoever ends up owning it can wipe it), size in pixels; or nil and an error code:
 * TGLPhotoPrepErrorProportions (sides or ratio Telegram refuses), TGLPhotoPrepErrorUnreadable (not an image / out of memory). */
typedef void (^TGLPhotoPrepCompletion)(NSMutableData *jpeg, CGSize size, NSInteger error);
enum { TGLPhotoPrepErrorProportions = 1, TGLPhotoPrepErrorUnreadable = 2 };

@interface TGLPhotoPrep : NSObject
/* A picture of the library: `url` is the assets-library reference of the picker (read as encoded bytes); `fallback` (may be nil) is used
 * when the asset cannot be read. */
+ (void)prepareFromAssetURL:(NSURL *)url fallbackImage:(UIImage *)fallback completion:(TGLPhotoPrepCompletion)completion;
/* A picture just taken (or any UIImage). It is not kept. */
+ (void)prepareFromImage:(UIImage *)image completion:(TGLPhotoPrepCompletion)completion;
/* Encoded JPEG bytes (the unit tests of the app and the library path use it): the same processing. Synchronous, call from a worker. */
+ (NSMutableData *)processEncodedData:(NSData *)data size:(CGSize *)size error:(NSInteger *)error;
/* A small decoded picture for the preview screen, decoded off the main thread; completion on the main thread. */
+ (void)previewForJPEG:(NSData *)jpeg maxPixel:(CGFloat)maxPixel completion:(void (^)(UIImage *image))completion;
/* 0 clean, 1 carries metadata, -1 not a JPEG we understand. */
+ (int)metadataStateOfJPEG:(NSData *)jpeg;
/* Library permission: YES when pictures may be read (or the system will ask), NO when the user denied it or it is restricted. */
+ (BOOL)libraryAllowed;
/* Camera permission where the system can tell (iOS 7 and later); always YES on iOS 6 (the system shows its own message). */
+ (BOOL)cameraAllowed;
@end
