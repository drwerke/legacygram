/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLSendFiles: the temporary files of videos being recorded, compressed and sent. One directory in tmp (never backed up),
 * protected, emptied at launch and at logout. A file handed to the core belongs to it and is deleted there. Any thread. */
#import <Foundation/Foundation.h>

@interface TGLSendFiles : NSObject
/* A path that does not exist yet, with this extension ("mp4"). */
+ (NSString *)newPathWithExtension:(NSString *)ext;
/* Data protection for a file just created: unreadable once closed while the device is locked. */
+ (void)protect:(NSString *)path;
+ (void)remove:(NSString *)path;
/* Also the copies the system picker leaves in tmp (they still carry the location of the original). */
+ (void)removeAll;
@end
