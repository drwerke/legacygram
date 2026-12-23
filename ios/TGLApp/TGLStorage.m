/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLStorage.m */
#import "TGLStorage.h"
#import "TGLClient.h"
#import "TGLImages.h"
#import "TGLImagesInternal.h"
#import "TGLFileOpener.h"
#import "TGLGifPlayer.h"
#import "TGLSecretMedia.h"
#import "TGLVideoPlayer.h"
#include "tgl_diskuse.h"

NSString *const TGLStorageLimitKey = @"storage.limitMB";

/* A file, or everything under a folder. A missing path is 0. */
static unsigned long long TGLSizeAt(NSString *path)
{
    NSFileManager *fm = [[NSFileManager alloc] init];          /* a manager of our own: any thread */
    NSDictionary *a = [fm attributesOfItemAtPath:path error:NULL];
    unsigned long long n = 0;
    if (!a) return 0;
    if (![[a fileType] isEqualToString:NSFileTypeDirectory]) return [a fileSize];
    NSDirectoryEnumerator *e = [fm enumeratorAtPath:path];
    for (;;) {
        @autoreleasepool {
            if (![e nextObject]) break;
            if ([[[e fileAttributes] fileType] isEqualToString:NSFileTypeRegular]) n += [[e fileAttributes] fileSize];
        }
    }
    return n;
}

@implementation TGLStorage

+ (unsigned)limitMB { return tgl_du_limit_mb((long)[[NSUserDefaults standardUserDefaults] integerForKey:TGLStorageLimitKey]); }

+ (void)setLimitMB:(unsigned)mb completion:(void (^)(void))done
{
    [[NSUserDefaults standardUserDefaults] setInteger:tgl_du_limit_mb((long)mb) forKey:TGLStorageLimitKey];
    [[TGLImages sharedImages] trimDiskCache:done];
}

+ (void)measure:(void (^)(TGLStorageUsage))done
{
    BOOL test = [[TGLClient sharedClient] testServer];
    dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_LOW, 0), ^{
        TGLStorageUsage u = { 0, 0, 0, 0, 0, 0 };
        NSFileManager *fm = [[NSFileManager alloc] init];
        NSString *media = [TGLImages directoryForTest:test], *other = [TGLImages directoryForTest:!test];
        NSString *base = [media stringByDeletingLastPathComponent], *tmp = NSTemporaryDirectory();
        if (media) u.media = TGLSizeAt(media);
        if (other) u.otherMedia = TGLSizeAt(other);
        for (NSString *n in [fm contentsOfDirectoryAtPath:base error:NULL])
            if ([[n pathExtension] isEqualToString:@"lgc"]) u.chats += TGLSizeAt([base stringByAppendingPathComponent:n]);
        for (NSString *n in [fm contentsOfDirectoryAtPath:tmp error:NULL])
            if (tgl_du_temp_kind([n fileSystemRepresentation]) != TGL_DU_TMP_OTHER)
                u.temporary += TGLSizeAt([tmp stringByAppendingPathComponent:n]);
        u.total = u.media + u.otherMedia + u.chats + u.temporary;
        u.free = [[[fm attributesOfFileSystemForPath:NSHomeDirectory() error:NULL] objectForKey:NSFileSystemFreeSize] unsignedLongLongValue];
        dispatch_async(dispatch_get_main_queue(), ^{ done(u); });
    });
}

/* On the main thread, where the players start and stop: what nobody holds now cannot be taken before it is removed. Only the
 * names listed as removable go; files being sent or recorded and those of a call are never among them. */
+ (void)removeIdleTemporaryFiles
{
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *tmp = NSTemporaryDirectory();
    BOOL video = [[TGLVideoPlayer sharedPlayer] holdsTemporaryFile], gif = [[TGLGifPlayer sharedPlayer] holdsTemporaryFile];
    BOOL once = [TGLSecretMedia holdsTemporaryFile], opened = [[TGLFileOpener shared] holdsTemporaryFile];
    for (NSString *n in [fm contentsOfDirectoryAtPath:tmp error:NULL]) {
        int kind = tgl_du_temp_kind([n fileSystemRepresentation]);
        if ((kind == TGL_DU_TMP_VIDEO && !video) || (kind == TGL_DU_TMP_GIF && !gif) ||
            (kind == TGL_DU_TMP_ONCE && !once) || (kind == TGL_DU_TMP_OPEN && !opened))
            [fm removeItemAtPath:[tmp stringByAppendingPathComponent:n] error:NULL];
    }
}

+ (void)clearCache:(void (^)(void))done
{
    [self removeIdleTemporaryFiles];
    [[TGLImages sharedImages] clearCache:done];
}

+ (NSString *)stringForBytes:(unsigned long long)bytes
{
    char num[32];
    NSString *sep = [[NSLocale currentLocale] objectForKey:NSLocaleDecimalSeparator];
    int unit = tgl_du_format(bytes, sep ? [sep UTF8String] : ".", num, sizeof num);
    NSString *u = unit == TGL_DU_GB ? NSLocalizedString(@"storage.unit.gb", nil)
                : unit == TGL_DU_MB ? NSLocalizedString(@"storage.unit.mb", nil)
                : unit == TGL_DU_KB ? NSLocalizedString(@"storage.unit.kb", nil) : NSLocalizedString(@"storage.unit.b", nil);
    return [NSString stringWithFormat:@"%@ %@", [NSString stringWithUTF8String:num], u];
}

@end
