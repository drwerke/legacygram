/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* What TGLClient (the client thread's glue) needs and the UI does not: the writable side of the snapshot and the way to deliver one. */
#import "TGLCalls.h"

@interface TGLCallSnapshot ()
@property (nonatomic, readwrite) TGLCallPhase phase;
@property (nonatomic, readwrite) BOOL outgoing, muted, peerMuted, lowBattery, peerLowBattery, video, camera, peerCamera;
@property (nonatomic, readwrite) int64_t peerID, photoID, callID;
@property (nonatomic, readwrite, copy) NSString *name, *initials;
@property (nonatomic, readwrite, copy) NSArray *emoji;
@property (nonatomic, readwrite) TGLCallEnd cause;
@property (nonatomic, readwrite) NSInteger duration;
@property (nonatomic, readwrite, strong) NSDate *published;
@property (nonatomic, readwrite) TGLCallNet net;
@property (nonatomic, readwrite) NSUInteger revision;
@end

@interface TGLCallLogEntry ()
@property (nonatomic, readwrite) int32_t messageID;
@property (nonatomic, readwrite, strong) NSDate *date;
@property (nonatomic, readwrite) NSInteger duration;
@property (nonatomic, readwrite) int64_t userID, photoID;
@property (nonatomic, readwrite, copy) NSString *name, *initials;
@property (nonatomic, readwrite) BOOL outgoing, missed;
@end

@interface TGLCalls ()
/* Main thread, from TGLClient: the log as it is now (all pages loaded so far), and whether the oldest page was reached. */
- (void)clientPublishedLog:(NSArray *)entries complete:(BOOL)complete append:(BOOL)append;
/* Main thread, from TGLClient. nil = no call at all (logout, server switch). */
- (void)clientPublished:(TGLCallSnapshot *)snapshot;
@end
