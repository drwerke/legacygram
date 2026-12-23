/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLMore: what core/tgl_chats_more.h offers, for the screens (typing, drafts, pins, unread mark, search). Main thread only, except TGLMorePublish. Nothing is
 * stored or logged here; everything is forgotten on logout and on a change of server. */
#import <Foundation/Foundation.h>
#import "TGLChats.h"
#include "tgl_chats_more.h"

/* Posted on the main thread when something returned below changed (also when a "typing..." expired). */
extern NSString *const TGLMoreDidChangeNotification;

/* An unsent text of a chat (kept by the store, sealed in its snapshot; shown, never logged). */
@interface TGLDraft : NSObject
@property (nonatomic, readonly, copy) NSString *text;             /* never nil */
@property (nonatomic, readonly) int32_t replyID;                  /* 0: not an answer */
@end

/* A pinned message of the open chat, as much as the bar shows. */
@interface TGLPin : NSObject
@property (nonatomic, readonly) int32_t messageID;
@property (nonatomic, readonly, copy) NSString *text;
@end

typedef void (^TGLMoreCompletion)(NSError *error);                /* nil: done */

/* One message found by a search (memory only, never logged). */
@interface TGLHit : NSObject
@property (nonatomic, readonly, strong) TGLPeer *peer;
@property (nonatomic, readonly) int32_t messageID;
@property (nonatomic, readonly, copy) NSString *chatTitle, *senderName, *text;
@property (nonatomic, readonly) NSTimeInterval date;
@property (nonatomic, readonly) BOOL outgoing;
@end

@interface TGLMore : NSObject
+ (TGLMore *)shared;
- (TGLDraft *)draftForPeer:(TGLPeer *)peer;                       /* nil: none */
/* Keeps (or with a blank text and no reply removes) the draft; the store saves it to the server when it can. */
- (void)setDraft:(NSString *)text replyTo:(int32_t)replyID peer:(TGLPeer *)peer;

/* ---- pinned chats, unread mark: nothing changes on screen before the server agreed ---- */
- (void)setChatPinned:(BOOL)pinned peer:(TGLPeer *)peer completion:(TGLMoreCompletion)completion;
- (void)setChatUnread:(BOOL)unread peer:(TGLPeer *)peer completion:(TGLMoreCompletion)completion;
/* What to tell the user when one of these (or a pin below) failed. */
+ (NSString *)pinErrorText:(NSError *)error;

/* ---- pinned messages of the open chat ---- */
- (void)loadPins;                                                 /* after a chat is opened */
- (NSArray *)pinsForPeer:(TGLPeer *)peer;                         /* TGLPin, newest first; empty: none */
- (BOOL)pinsHiddenForPeer:(TGLPeer *)peer;
- (BOOL)canPinInPeer:(TGLPeer *)peer;                             /* the open chat only */
- (void)hidePinsForPeer:(TGLPeer *)peer;
- (void)setMessagePinned:(BOOL)pinned message:(int32_t)messageID silent:(BOOL)silent peer:(TGLPeer *)peer
              completion:(TGLMoreCompletion)completion;
/* "typing...", "Anna is recording a voice message...", "2 people are typing..."; nil when nobody does anything there. */
- (NSString *)typingTextForPeer:(TGLPeer *)peer;
/* What the user is doing (tgl_typing_action). Cheap to call on every keystroke: the server hears it at most every 5 s. Nothing
 * is sent offline or where we cannot write. */
- (void)setTypingAction:(NSInteger)action forPeer:(TGLPeer *)peer;
/* A message went out, which ends the action on the server: the next keystroke tells it again. */
- (void)messageSent;

/* ---- search ---- in one chat, or with peer nil in all of them. A newer request makes the older ones be skipped, and their
 * completion is not called. */
- (void)search:(NSString *)text inPeer:(TGLPeer *)peer completion:(TGLMoreCompletion)completion;
- (void)searchMoreWithCompletion:(TGLMoreCompletion)completion;
- (void)clearSearch;
- (NSArray *)searchHits;                                          /* TGLHit, newest first */
- (TGLPeer *)searchPeer;                                          /* nil: all chats */
- (NSInteger)searchTotal;
- (BOOL)searchHasMore;
+ (NSString *)searchErrorText:(NSError *)error wait:(NSInteger)seconds;
- (NSInteger)searchWait;                                          /* seconds the server asked to wait, 0: none */

/* ---- the history of the open chat around one message ---- */
- (BOOL)historyDetached;                                          /* what is shown does not reach the newest message */
- (void)jumpToMessage:(int32_t)messageID completion:(TGLMoreCompletion)completion;
- (void)loadNewerWithCompletion:(TGLMoreCompletion)completion;
- (void)showLatest;
@end

/* Client thread: hands the changes of the store to the main thread. */
void TGLMorePublish(tgl_chats *chats, NSUInteger environment);
