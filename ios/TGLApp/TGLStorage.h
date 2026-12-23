/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLStorage: what the app keeps on the device (Settings > Storage), its sizes and the "clear cache" action. The decisions are
 * in core/tgl_diskuse.h. Main thread; measuring and deleting the cache run on background queues. Nothing is logged: no names,
 * paths or contents. */
#import <Foundation/Foundation.h>

/* NSUserDefaults: the maximum size of the media cache in MB; only a value accepted by tgl_du_limit_mb counts. */
extern NSString *const TGLStorageLimitKey;

typedef struct {
    unsigned long long media;        /* photos, videos, stickers, voice of the server in use: what "clear" removes */
    unsigned long long otherMedia;   /* the same for the other server: never touched from here */
    unsigned long long chats;        /* the sealed chat and sticker list files */
    unsigned long long temporary;
    unsigned long long total;        /* the four above */
    unsigned long long free;         /* free space on the device */
} TGLStorageUsage;

@interface TGLStorage : NSObject
+ (unsigned)limitMB;
/* Stores a choice and trims the cache at once; `done` on the main thread. */
+ (void)setLimitMB:(unsigned)mb completion:(void (^)(void))done;
/* `done` on the main thread. */
+ (void)measure:(void (^)(TGLStorageUsage usage))done;
/* Deletes the media cache of the server in use, the pictures in memory and the temporary files nobody holds. Login, keys,
 * chats, drafts, unsent messages, files being sent and wallpapers are not touched. */
+ (void)clearCache:(void (^)(void))done;
/* "12,3 MB" with the locale's decimal separator. */
+ (NSString *)stringForBytes:(unsigned long long)bytes;
@end
