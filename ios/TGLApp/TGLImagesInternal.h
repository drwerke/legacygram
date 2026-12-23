/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLImagesInternal.h: the seam between TGLImages (main thread, IO queue) and TGLClient (client thread). Not for screens. */
#import <Foundation/Foundation.h>

typedef NS_ENUM(NSInteger, TGLMediaStatus) {
    TGLMediaStatusOK = 0,
    TGLMediaStatusNet,          /* network problem: try again when the connection is back */
    TGLMediaStatusFailed,       /* this picture cannot be had (rejected, gone, bad data, too big, stale reference) */
    TGLMediaStatusAborted,      /* logout, reset */
    TGLMediaStatusDisk          /* a file could not be written (disk full) */
};

/* One file to download. Created on the main thread, owned by TGLClient afterwards; completion runs on the CLIENT thread. */
@interface TGLMediaJob : NSObject
@property (nonatomic, copy) NSString *key;
@property (nonatomic) BOOL avatar;
@property (nonatomic) BOOL voice;                        /* a voice message of the open chat (peerType/peerID/messageID): the OGG file comes back */
@property (nonatomic) BOOL video;                        /* a video or round video of the open chat (peerType/peerID/messageID): the file comes back */
@property (nonatomic) BOOL imageFile;                    /* a photo sent as a file (peerType/peerID/messageID): the original comes back */
@property (nonatomic, copy) NSString *path;              /* any file of a message, written there as it arrives (completion: data nil) */
@property (nonatomic) BOOL videoRound;                   /* video: a round video message (lower size limit) */
@property (nonatomic) BOOL secret;                       /* disappearing media (peerType/peerID/messageID): fetched from the server at once, never cached */
@property (nonatomic) BOOL sticker;                      /* a static WebP sticker of the open chat (peerType/peerID/messageID) */
@property (nonatomic) BOOL stickerThumb;                 /* the real thumbnail of a sticker message of the open chat */
@property (nonatomic) BOOL setThumb;                     /* the icon of sticker set photoID */
@property (nonatomic) BOOL videoThumb;                   /* the real thumbnail (JPEG) of a video message of the open chat */
@property (nonatomic, copy) void (^progress)(float);     /* video: 0..1 when the announced size is known; runs on the CLIENT thread, throttled */
@property (nonatomic) BOOL profile;                      /* one picture of the profile list of peerType/peerID */
@property (nonatomic) NSInteger peerType;                 /* TGLPeerType: the chat of a photo, the owner of an avatar */
@property (nonatomic) int64_t peerID;
@property (nonatomic) int32_t messageID;                  /* photos */
@property (nonatomic) int64_t photoID;
@property (nonatomic) int boxW, boxH;                     /* photos: pixels of the box the size is picked for */
@property (nonatomic) int priority;                       /* 0 prefetch, 1 on screen, 2 full screen */
@property (nonatomic) int64_t requestID;                  /* client thread only */
@property (nonatomic) float lastProgress;                 /* client thread only: what `progress` last got */
@property (nonatomic, copy) void (^completion)(NSData *jpeg, TGLMediaStatus status);
@end

#import "TGLClient.h"
@interface TGLClient ()
/* Any thread. The job is resolved against the store on the client thread (open chat / avatar reference). */
- (void)submitMediaJob:(TGLMediaJob *)job;
/* Any thread. After it the job's completion is not called (unless it already ran). */
- (void)cancelMediaJobKey:(NSString *)key;
/* Any thread. The content of a disappearing message is on screen: recorded at once (also offline), the sender is told when possible. */
- (void)secretShownPeerType:(NSInteger)peerType peerID:(int64_t)peerID messageID:(int32_t)messageID;
@end

#import "TGLImages.h"
@interface TGLImages (Folders)
/* Picture folder of one server (Caches/org.legacygram/img or img-test). */
+ (NSString *)directoryForTest:(BOOL)test;
@end

/* Settings > Storage (TGLStorage). Main thread; `done` on the main thread. */
@interface TGLImages (Storage)
- (void)clearCache:(void (^)(void))done;
- (void)trimDiskCache:(void (^)(void))done;
@end

/* Voice messages: the same sealed cache and the same client-thread loader as the pictures. Main thread. */
@interface TGLVoiceToken : NSObject
@end
@interface TGLImages (Voice)
/* The OGG/Opus file of voice message `messageID` of the OPEN chat (peerType/peerID): from the sealed disk cache when it is there,
 * else downloaded. `completion` runs on the main thread exactly once (never after -cancelVoice:), with the file or the reason
 * (TGLMediaStatusNet: offline, Failed: cannot be had, Aborted: logout or server switch). Files above 1 MB are never written to
 * disk (memory only, owned by the caller); smaller ones are sealed into the picture cache folder, which has its size limit and is
 * wiped at logout, reset and server switch together with the pictures. */
- (TGLVoiceToken *)fetchVoicePeerType:(NSInteger)peerType peerID:(int64_t)peerID messageID:(int32_t)messageID
                           completion:(void (^)(NSData *ogg, TGLMediaStatus status))completion;
- (void)cancelVoice:(TGLVoiceToken *)token;
@end

/* Videos: the same sealed cache and the same client-thread loader. Main thread. A video is up to 24 MB and is held in memory (the 3GS
 * has 256 MB in all); it goes to the sealed disk cache only up to TGL_VIDEO_CACHE_MAX, so round video messages are cached and long
 * videos are fetched again on request. */
@interface TGLVideoToken : NSObject
@end
@interface TGLImages (Video)
/* The file of video message `messageID` of the OPEN chat (peerType/peerID): from the sealed disk cache or downloaded. `progress` runs on
 * the main thread with 0..1 (size announced) while it downloads; `completion` runs on the main thread exactly once (never after
 * -cancelVideo:), with the MP4 bytes or the reason (TGLMediaStatusNet: offline, Failed: cannot be had, Aborted: logout or server
 * switch). The bytes are NOT checked here: the caller runs tgl_mp4_probe on them before any player sees them. */
- (TGLVideoToken *)fetchVideoPeerType:(NSInteger)peerType peerID:(int64_t)peerID messageID:(int32_t)messageID round:(BOOL)round
                             progress:(void (^)(float fraction))progress completion:(void (^)(NSData *file, TGLMediaStatus status))completion;
/* The original of a photo sent as a file: same contract, same cache rules, same -cancelVideo:. */
- (TGLVideoToken *)fetchImageFilePeerType:(NSInteger)peerType peerID:(int64_t)peerID messageID:(int32_t)messageID
                                 progress:(void (^)(float fraction))progress completion:(void (^)(NSData *file, TGLMediaStatus status))completion;
/* Stops the transfer when nobody else waits for it. */
- (void)cancelVideo:(TGLVideoToken *)token;
@end
