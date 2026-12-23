/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLSeen: who read a message (core/tgl_seen.h) for the UI. */
#import <Foundation/Foundation.h>
#import "TGLChats.h"
@class TGLChatsBuilder;
#include "tgl_seen.h"

@interface TGLSeenReader : NSObject
@property (nonatomic) int64_t userID;
@property (nonatomic) NSTimeInterval date;
@property (nonatomic) NSInteger peerType;              /* a reaction may come from a channel; 0 = a user */
@property (nonatomic, copy) NSString *reaction;        /* in a list of reactions, else nil */
@property (nonatomic, strong) TGLDialog *info;          /* nil: a user we know nothing about */
@end

@interface TGLSeenResult : NSObject
@property (nonatomic) tgl_seen_status status;
@property (nonatomic, copy) NSArray *readers;           /* TGLSeenReader, newest first */
@end

/* Client thread. nil with *rc set on a failure; with messageID 0 only the limits are read (nil result). */
TGLSeenResult *TGLSeenPerform(tgl_chats *s, tgl_peer p, int messageID, TGLChatsBuilder *builder, int *rc);

/* Main thread: what the menu of message m may offer in chat `peer` (info may be nil). Never waits: uses the limits
 * known so far and asks for the server's once, for the next time. */
tgl_seen_offer_kind TGLSeenOffer(TGLPeer *peer, TGLDialog *info, TGLMessage *m);
/* Main thread. messageID > 0. completion: result, or an error. */
void TGLSeenLoad(TGLPeer *peer, int32_t messageID, void (^completion)(TGLSeenResult *result, NSError *error));
