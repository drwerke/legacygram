/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLSecretChats: the secret chats as the screens see them. The engine lives in the client thread's store (tgl_chats_e2e_*);
 * what arrives here are plain copies of what is shown and nothing else: no key ever crosses, except the 36 bytes of the
 * key picture, on demand. Main thread unless said otherwise. */
#import <Foundation/Foundation.h>
#import "TGLChats.h"

struct tgl_chats;

extern NSString *const TGLSecretChatsDidChangeNotification;

typedef NS_ENUM(NSInteger, TGLSecretStatus) { TGLSecretStatusNone = 0, TGLSecretStatusPending, TGLSecretStatusSent, TGLSecretStatusRead,
                                              TGLSecretStatusFailed };

@interface TGLSecretChat : NSObject
@property (nonatomic, readonly) int32_t chatID;
@property (nonatomic, readonly) int64_t peerID;
@property (nonatomic, readonly) NSInteger state, endReason;       /* tgl_e2e_state, tgl_e2e_end_reason */
@property (nonatomic, readonly) BOOL originator;                  /* we asked */
@property (nonatomic, readonly, copy) NSString *name, *initials;
@property (nonatomic, readonly) int64_t photoID;
@property (nonatomic, readonly) NSInteger unread, ttl, newerLayer;
@property (nonatomic, readonly, copy) NSString *lastText;         /* preview of the last message, nil: none */
@property (nonatomic, readonly) NSInteger lastStatus;             /* TGLSecretStatus of it, when it is ours */
@property (nonatomic, readonly) int64_t date;                     /* of the last message, else of the chat */
@property (nonatomic, readonly) int32_t typingStamp;              /* changes whenever the other person types */
/* What the list shows as last line when there is no message. */
- (NSString *)stateText;
@end

@interface TGLSecretChats : NSObject
+ (TGLSecretChats *)shared;
@property (nonatomic, readonly, copy) NSArray *chats;             /* newest first */
@property (nonatomic, readonly) NSInteger status;                 /* tgl_e2e_store_state */
@property (nonatomic, readonly) NSInteger totalUnread;
/* The messages of the open chat (TGLMessage, oldest first). messageID is a number of this run, localID the random id. */
@property (nonatomic, readonly, copy) NSArray *messages;
@property (nonatomic, readonly) int32_t messagesChatID;
- (TGLSecretChat *)chatWithID:(int32_t)chatID;
@property (nonatomic, readonly) int64_t serverOffset;             /* add to the device clock for message dates and timers */

- (void)openChat:(int32_t)chatID;                                 /* its messages are published until another one is opened */
- (void)closeChat:(int32_t)chatID;
/* The chat is on screen and the app in use (or not any more): no notifications for it, and received timers start. */
- (void)setShown:(BOOL)shown chat:(int32_t)chatID;

- (void)requestWithUser:(int64_t)userID completion:(void (^)(int32_t chatID, NSError *error))completion;      /* network */
- (void)accept:(int32_t)chatID completion:(void (^)(NSError *error))completion;                            /* network */
/* Declines, cancels or ends; deleteHistory also removes what the other side has. An ended chat is removed. */
- (void)discard:(int32_t)chatID history:(BOOL)deleteHistory completion:(void (^)(NSError *error))completion;
- (void)send:(NSString *)text chat:(int32_t)chatID replyTo:(int64_t)randomID completion:(void (^)(NSError *error))completion;
- (void)deleteMessage:(int64_t)randomID chat:(int32_t)chatID;
- (void)reset;                                                    /* only after the user agreed: the file is deleted */
/* The first 36 visualisation bytes of the key (nil: none), for the key screen only. */
- (void)keyOfChat:(int32_t)chatID completion:(void (^)(NSData *vis))completion;
@end

/* "30 s", "5 min", "1 w": a timer or the time a text has left, rounded up. */
NSString *TGLSecretDuration(int64_t seconds);

/* ---- client thread ---- */
/* Enables the engine when needed and hands the main thread what changed. test: which of the two environments. */
void TGLSecretPublish(struct tgl_chats *s, BOOL test);
/* Logout, reset: the file and the key, also when nothing was loaded in this run. s may be NULL. Before tgl_chats_clear. */
void TGLSecretWipe(struct tgl_chats *s, BOOL test);
/* The store was dropped (other server): forget what was shown. */
void TGLSecretForget(void);
