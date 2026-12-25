/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLChatsInternal.h: the seam between TGLClient (client thread) and TGLChats (main thread). Not for view controllers.
 *
 * The client thread owns the C store. After a change it builds immutable snapshots with a TGLChatsBuilder and hands them
 * to the main thread through a mailbox (only the newest snapshot of each kind is delivered). */
#import "TGLChats.h"
#import "TGLChatsExtras.h"
#import "TGLShared.h"
#include "tgl_chats.h"

/* What TGLSecretChats knows about one message of a secret chat, to make the object the bubbles draw. Client thread. */
@interface TGLSecretMessageSpec : NSObject
@property (nonatomic) int32_t number, replyNumber;
@property (nonatomic) int64_t randomID, date, expireAt;
@property (nonatomic) NSInteger ttl, replyState;
@property (nonatomic) BOOL outgoing, read, service, pending, failed, canCopy, reply;
@property (nonatomic, copy) NSString *text, *preview, *replyName, *replyText;
@property (nonatomic, copy) NSArray *entities;
@end

@interface TGLMessage (Secret)
+ (TGLMessage *)secretMessage:(TGLSecretMessageSpec *)spec;
@end

@interface TGLDialogsSnapshot : NSObject
@property (nonatomic, readonly, copy) NSArray *dialogs;
@property (nonatomic, readonly) BOOL loaded, complete;
@property (nonatomic, readonly) NSInteger totalUnread;
/* The archive (folder 1): its rows, the state of its paging and the numbers of the "Archived chats" row. */
@property (nonatomic, readonly, copy) NSArray *archiveDialogs;
@property (nonatomic, readonly) BOOL archiveLoaded, archiveComplete, archivePresent;
@property (nonatomic, readonly) NSInteger archiveUnread;
@end

@interface TGLMessagesSnapshot : NSObject
@property (nonatomic, readonly, strong) TGLPeer *peer;            /* nil when no chat is open */
@property (nonatomic, readonly) NSUInteger generation;
@property (nonatomic, readonly, copy) NSArray *messages;
@property (nonatomic, readonly) BOOL loaded, complete;
@property (nonatomic, readonly, strong) TGLThreadState *thread;   /* nil: the open chat is not a discussion */
@end

@interface TGLContactsSnapshot : NSObject
@property (nonatomic, readonly, copy) NSArray *contacts;          /* sorted by name */
@property (nonatomic, readonly) BOOL loaded;
@end

@interface TGLInfoSnapshot : NSObject
@property (nonatomic, readonly, strong) TGLPeer *peer;
@property (nonatomic, readonly) NSUInteger generation;
@property (nonatomic, readonly, strong) TGLDialog *info;          /* nil: unknown peer */
@end

/* Client thread only. Keeps the objects of the previous snapshot so that unchanged rows are reused (same pointer). */
@interface TGLChatsBuilder : NSObject
/* nil when nothing the list shows changed (a presence change, for instance): the UI must not reload then. */
- (TGLDialogsSnapshot *)dialogsFromStore:(tgl_chats *)s;
/* nil when the same objects in the same order (presence-only changes keep the order and do not re-sort). */
- (TGLContactsSnapshot *)contactsFromStore:(tgl_chats *)s;
/* nil when unchanged since the last call for this chat. */
- (TGLInfoSnapshot *)infoFromStore:(tgl_chats *)s generation:(NSUInteger)generation;
- (TGLMessagesSnapshot *)messagesFromStore:(tgl_chats *)s generation:(NSUInteger)generation;
/* Client thread: the profile of one peer as far as the store knows it (also the listed pictures). */
- (TGLProfile *)profileFromStore:(tgl_chats *)s peer:(tgl_peer)p;
/* Client thread: one shared list of p and all the totals. */
- (TGLSharedResult *)sharedFromStore:(tgl_chats *)s peer:(tgl_peer)p category:(NSInteger)category;
- (void)reset;
@end

/* Every snapshot carries the environment generation of the client that built it (see TGLClient): the mailbox only accepts the
 * current one, so a late snapshot of the server the user just left can never show up under the other account. */
@interface TGLChats (Client)
/* Any thread. */
+ (void)submitDialogs:(TGLDialogsSnapshot *)snapshot environment:(NSUInteger)env;
+ (void)submitMessages:(TGLMessagesSnapshot *)snapshot environment:(NSUInteger)env;
+ (void)submitContacts:(TGLContactsSnapshot *)snapshot environment:(NSUInteger)env;
+ (void)submitInfo:(TGLInfoSnapshot *)snapshot environment:(NSUInteger)env;
+ (void)submitVoiceProgress:(int64_t)localID fraction:(float)fraction environment:(NSUInteger)env;   /* fraction < 0: finished */
+ (void)submitSelfPhoto:(int64_t)photoID environment:(NSUInteger)env;
+ (void)submitResetForEnvironment:(NSUInteger)env;    /* logout / reset: forget everything, drops snapshots not yet delivered */
/* Main thread, when the user switches server: forgets everything NOW and accepts only snapshots of generation `env`. */
+ (void)beginEnvironment:(NSUInteger)env;
/* Main thread: whether something built under generation `env` still belongs on screen. */
- (BOOL)acceptsEnvironment:(NSUInteger)env;
/* Main thread (hops there itself): the reason the server gave for a refused send, for the failed-message sheet. */
- (void)noteSendFailureReason:(NSString *)text forLocalID:(int64_t)localID;
@end

/* TGLChats.m: the words for a pinned message. */
NSString *TGLPinnedText(int kind, const char *text, const char *media);
