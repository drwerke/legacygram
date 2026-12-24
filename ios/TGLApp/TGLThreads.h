/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Comments under channel posts and reply threads (core/tgl_chats_thread.h) for the UI: the counter of a message snapshot, the
 * state of the open thread and the bar under a bubble. An open thread is the discussion group's chat opened with a filter, so the
 * screen's peer is the group and everything else works as in any chat. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"
#include "tgl_chats_thread.h"

@interface TGLThreadFace : NSObject
@property (nonatomic) TGLPeerType peerType;
@property (nonatomic) int64_t peerID, photoID;
@property (nonatomic, copy) NSString *initial;
@end

/* The counter under a message. Immutable after the client thread made it. */
@interface TGLThreadInfo : NSObject
@property (nonatomic) BOOL comments, unread;                      /* comments: a channel post; else replies in a supergroup */
@property (nonatomic) NSInteger count;
@property (nonatomic, copy) NSArray *faces;                       /* TGLThreadFace, latest commenters */
@property (nonatomic) uint64_t signature;                         /* changes with anything the bar shows */
- (NSString *)title;                                              /* "Leave a comment", "3 comments", "1 reply" */
@end

/* The open thread. */
@interface TGLThreadState : NSObject
@property (nonatomic, readonly) tgl_thread thread;                /* what tgl_chats_thread_open takes again */
@property (nonatomic, readonly) BOOL comments, canWrite, mustJoin;
@property (nonatomic, readonly) NSInteger count;
@property (nonatomic, readonly) int32_t root;
- (id)initWithThread:(const tgl_thread *)t;
- (TGLPeer *)newGroupPeer;                                        /* a new object each time: screens compare by pointer */
@end

/* ---- client thread ---- */
TGLThreadInfo *TGLThreadInfoFrom(tgl_chats *s, tgl_peer p, int msgID);       /* nil: nothing to show (always inside a thread) */
TGLThreadState *TGLThreadStateFrom(const tgl_chats *s);                      /* nil: no thread is open */
BOOL TGLThreadStateChanged(const tgl_chats *s);                              /* since the last call */
BOOL TGLThreadPoll(tgl_chats *s);                                            /* only while a thread screen is visible */

/* ---- main thread ---- */
void TGLThreadSetVisible(BOOL visible);
/* [net] Finds the discussion of post `messageID` of `peer`. */
void TGLThreadFind(TGLPeer *peer, int32_t messageID, void (^completion)(TGLThreadState *state, NSError *error));

#define TGL_THREAD_BAR_HEIGHT 36.0
/* The bar "3 comments >" at the foot of a bubble. A control of its own so that VoiceOver gets a button. */
@interface TGLThreadBarView : UIControl
+ (CGFloat)widthForInfo:(TGLThreadInfo *)info;                    /* what it needs to show everything */
/* boxed: no bubble around it (stickers, round videos): draws its own background. */
- (void)configureWithInfo:(TGLThreadInfo *)info boxed:(BOOL)boxed;
@end
