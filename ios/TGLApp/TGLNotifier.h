/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLNotifier: what the user sees and hears when a message arrives. Main thread only.
 *
 * Input: events of the core queue (core/tgl_chats.h, "notification events"), built by TGLClient's thread after each poll and
 * delivered here on the main thread. The core already applied every rule (own messages, muted, read, duplicates, summary).
 *   - app active: a banner at the top (not for the open chat, not over login, a modal screen such as the photo viewer or an
 *     alert), a short system sound, rate limited;
 *   - otherwise: a UILocalNotification presented at once. APNs does not exist for a fake-signed app: the app has to be awake
 *     (connected in background, see TGLKeepAlive.h) to know about a message at all.
 * The icon badge is the total unread of non-muted chats (TGLChats.totalUnread); notifications of chats that were read here or
 * on another device are cancelled. Texts: shown, never stored (no defaults, no file, no log; the only in-memory copies are the
 * notification objects kept to cancel them, at most 30, dropped on read, logout and server switch). A notification carries
 * environment, account id, peer type and id in userInfo and nothing else; a tap is validated against them. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

@interface TGLNotifyEvent : NSObject
@property (nonatomic) TGLPeerType peerType;
@property (nonatomic) int64_t peerID;
@property (nonatomic) NSInteger messageID, count, kind;          /* kind: tgl_msg_kind */
@property (nonatomic) BOOL summary, silent, group;
@property (nonatomic) BOOL secret, expired;                  /* disappearing media: the words only */
/* Secret chats: 1 a new message, 2 a request. Nothing else is known about it, on purpose. */
@property (nonatomic) NSInteger secretChat;
@property (nonatomic, copy) NSString *sender, *title, *text;
@property (nonatomic) NSInteger reaction;                    /* != 0: somebody (sender) reacted to our message messageID */
@property (nonatomic) BOOL known, noPreview;
@property (nonatomic, copy) NSString *emoji;
@end

@interface TGLNotifier : NSObject
+ (TGLNotifier *)sharedNotifier;
/* Once, at launch, after TGLNotifySettings registerDefaults. */
- (void)start;
/* Events of the account `userID` on the current server (the client drops those of another server before calling). */
- (void)handleEvents:(NSArray *)events userID:(int64_t)userID;
/* The user tapped a notification (application:didReceiveLocalNotification: while not active). Invalid ones are ignored. */
- (void)handleLocalNotification:(UILocalNotification *)notification;
/* Messages deleted: (channel id or 0, message id) pairs; their banner and local notifications are cancelled. Main thread. */
- (void)messagesDeleted:(NSArray *)events userID:(int64_t)userID;
/* Schedules a local notification 10 seconds ahead (diagnostics). */
- (void)scheduleTestNotification;
- (void)hideBanner;
- (void)applicationDidEnterBackground;
- (void)applicationDidBecomeActive;
@end
