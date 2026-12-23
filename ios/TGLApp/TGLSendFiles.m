/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLSendFiles.h"

@implementation TGLSendFiles

+ (NSString *)directory
{
    NSString *d = [NSTemporaryDirectory() stringByAppendingPathComponent:@"tglsend"];
    NSDictionary *a = [NSDictionary dictionaryWithObject:NSFileProtectionCompleteUnlessOpen forKey:NSFileProtectionKey];
    [[NSFileManager defaultManager] createDirectoryAtPath:d withIntermediateDirectories:YES attributes:a error:NULL];
    [[NSURL fileURLWithPath:d isDirectory:YES] setResourceValue:[NSNumber numberWithBool:YES] forKey:NSURLIsExcludedFromBackupKey error:NULL];
    return d;
}

+ (NSString *)newPathWithExtension:(NSString *)ext
{
    CFUUIDRef u = CFUUIDCreate(NULL);
    NSString *name = CFBridgingRelease(CFUUIDCreateString(NULL, u));
    CFRelease(u);
    return [[self directory] stringByAppendingPathComponent:[name stringByAppendingPathExtension:ext]];
}

+ (void)protect:(NSString *)path
{
    [[NSFileManager defaultManager] setAttributes:[NSDictionary dictionaryWithObject:NSFileProtectionCompleteUnlessOpen forKey:NSFileProtectionKey]
                                     ofItemAtPath:path error:NULL];
}

+ (void)remove:(NSString *)path
{
    if ([path length]) [[NSFileManager defaultManager] removeItemAtPath:path error:NULL];
}

+ (void)removeAll
{
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *tmp = NSTemporaryDirectory();
    for (NSString *n in [fm contentsOfDirectoryAtPath:tmp error:NULL]) {
        NSString *e = [[n pathExtension] lowercaseString];
        if ([n isEqualToString:@"tglsend"] || [n isEqualToString:@"capture"] || [n hasPrefix:@"trim."] || [e isEqualToString:@"mov"])
            [fm removeItemAtPath:[tmp stringByAppendingPathComponent:n] error:NULL];
    }
}

@end
