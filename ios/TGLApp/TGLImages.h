/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLImages: pictures (message photos and profile pictures) for the UI. Main thread only, except where noted.
 *
 * Lookup order: memory (NSCache with a byte limit, purged on memory warning) -> encrypted disk cache (core/tgl_cache.h,
 * same key as the chat cache) -> network (core/tgl_media.h, driven by TGLClient's thread). Crypto, file access and JPEG
 * decoding happen on ONE background serial queue, never on the main thread and never on the client thread. Requests for
 * the same picture are merged; a request is cancelled with its token (cell reuse). Failed pictures are not asked again
 * for a while (and never in a loop): they are retried when the view asks again after the cool-down, on reconnect (the
 * TGLImagesRetryNotification), or at once with `force`. Nothing is logged. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

typedef NS_ENUM(NSInteger, TGLImageKind) { TGLImageKindPhoto = 0, TGLImageKindAvatar, TGLImageKindInline,
                                      TGLImageKindProfile /* a picture of the profile list of peerID, by photoID */,
                                      TGLImageKindVideoThumb /* the real thumbnail of video message messageID of the open chat peerID (photoID unused) */,
                                      TGLImageKindSticker /* a static WebP sticker: photoID = the document id (the cache key, so one sticker sent ten times is fetched once);
                                                           * messageID / peerID say where to download it from; Fit mode, transparent result */,
                                      TGLImageKindStickerThumb /* the real thumbnail (WebP or JPEG) of a sticker document, same keys; for Lottie and video stickers */,
                                      TGLImageKindStickerSet /* the icon of a sticker set: photoID = the set id. Sticker kinds with messageID 0
                                                              * are looked up in the sticker library */ };
/* Fill: the result is exactly `pixels` big (centre crop, optional rounded corners). Fit: the whole picture, longest side
 * at most max(pixels.width, pixels.height), never enlarged. */
typedef NS_ENUM(NSInteger, TGLImageMode) { TGLImageModeFill = 0, TGLImageModeFit };
typedef NS_ENUM(NSInteger, TGLImageState) { TGLImageStateLoaded = 0, TGLImageStateFailed, TGLImageStateOffline };

/* Posted on the main thread after a reconnect (and when the network came back): views that show a failed or offline picture
 * ask again. */
extern NSString *const TGLImagesRetryNotification;

@interface TGLImageSpec : NSObject
@property (nonatomic) TGLImageKind kind;
@property (nonatomic) TGLImageMode mode;
@property (nonatomic) TGLPeerType peerType;            /* avatars */
@property (nonatomic) int64_t peerID;                  /* avatars: whose picture; photos: the open chat */
@property (nonatomic) int32_t messageID;               /* photos: server id of the message (> 0) */
@property (nonatomic) int64_t photoID;
@property (nonatomic) BOOL full;                       /* photos: the viewer size (a bigger file) instead of the bubble size */
@property (nonatomic) CGSize pixels;
@property (nonatomic) CGFloat corner;                  /* Fill: radius in pixels */
@property (nonatomic, strong) NSData *inlineData;      /* kind Inline: a small JPEG, decoded and blurred, never stored */
@property (nonatomic) BOOL privateCache;               /* the caller keeps the picture itself: not put into the shared memory cache */
@property (nonatomic) BOOL thumbnail;                  /* photos: a small grid tile; its own file, the bubble keeps the bigger one */
@property (nonatomic) BOOL prefetch;                   /* not on screen yet: downloads after everything else */
- (NSString *)memoryKey;
@end

@interface TGLImageToken : NSObject
@end

@interface TGLImages : NSObject
+ (TGLImages *)sharedImages;
/* Memory only, no side effect: nil when the decoded picture is not in memory. */
- (UIImage *)cachedImageForSpec:(TGLImageSpec *)spec;
/* Starts (or joins) the work and calls `completion` on the main thread, once, with the picture or the reason. A memory hit
 * calls it before returning (token nil). Cancel with -cancel: after it the completion never runs. `force` ignores the
 * cool-down of a failed picture (user tapped). */
- (TGLImageToken *)requestSpec:(TGLImageSpec *)spec force:(BOOL)force
                    completion:(void (^)(UIImage *image, TGLImageState state))completion;
- (void)cancel:(TGLImageToken *)token;
/* Photos we sent: puts our own JPEG (already metadata free, at most 1280 px) into the sealed disk cache under the id the server gave
 * it, for the bubble size and for the viewer, so neither downloads what we already have. Nothing is written in clear (same seal and
 * folder as downloaded pictures; wiped with them at logout, reset and server switch). Main thread; the work runs on the IO queue. */
- (void)seedPhotoID:(int64_t)photoID jpeg:(NSData *)jpeg;
/* The same for a video we sent (a round video message above all: its own sender would have to download it): `path` is a file of ours
 * that is deleted afterwards. Main thread. */
- (void)seedVideoPeerType:(NSInteger)peerType peerID:(int64_t)peerID messageID:(int32_t)messageID path:(NSString *)path;
+ (BOOL)keepsVideoOfSize:(unsigned long long)size;
/* Puts an already decoded picture into the memory cache for `spec`, so that a view that shows it right after (the bubble of a photo that
 * was just delivered) finds it at once and does not flicker. */
- (void)seedMemoryImage:(UIImage *)image forSpec:(TGLImageSpec *)spec;
/* YES while a failure of this picture is remembered (no request would start now). */
- (BOOL)isCoolingDownSpec:(TGLImageSpec *)spec;
/* Logout, reset, logged out: forgets everything in memory, deletes the cache folder of that environment only (any thread,
 * idempotent). The two servers have separate folders. */
+ (void)wipeAllForTest:(BOOL)test;
/* Main thread, switching server: drops all memory, pending requests and failures and moves to the other folder (not deleted). */
+ (void)switchToTest:(BOOL)test;
@end

/* One avatar in a row or a header: keeps its token and the decoded picture; `changed` runs on the main thread when the picture
 * arrived (redraw only that view). nil image = draw the initials. */
@interface TGLAvatarSource : NSObject
@property (nonatomic, copy) void (^changed)(void);
@property (nonatomic, readonly, strong) UIImage *image;
@property (nonatomic) BOOL round;                                  /* a circle, set before the first request */
- (void)setPeerType:(TGLPeerType)type peerID:(int64_t)peerID photoID:(int64_t)photoID points:(CGFloat)points;
- (void)reset;
@end
