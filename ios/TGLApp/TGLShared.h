/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLShared: what was exchanged in one chat (core/tgl_chats.h "shared media"), for the profile and its screens. Main thread only.
 * The lists live in the client thread's store, apart from the open chat; a session is a copy of them for the screens and frees them
 * when the last screen that uses it is gone. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

typedef NS_ENUM(NSInteger, TGLSharedCategory) {          /* same order as tgl_shared_cat */
    TGLSharedMedia = 0, TGLSharedFiles, TGLSharedVoice, TGLSharedMusic, TGLSharedLinks, TGLSharedCategoryCount
};

/* What the client thread is asked to do (TGLActionShared / TGLActionSharedLocal). */
typedef NS_ENUM(NSInteger, TGLSharedOp) { TGLSharedOpRead = 0, TGLSharedOpClose, TGLSharedOpCounters, TGLSharedOpLoad };

@interface TGLSharedItem : NSObject
@property (nonatomic, strong) TGLMessage *message;       /* for the viewer and the players */
@property (nonatomic) int64_t size;
@property (nonatomic) NSInteger duration;
@property (nonatomic, copy) NSString *name, *info;       /* file name / music or link title; performer / address. Never nil */
@end

/* One list as the store has it, and the totals of all of them (-1 unknown). open = NO: the store lists another chat. */
@interface TGLSharedResult : NSObject
@property (nonatomic) BOOL open, loaded, complete;
@property (nonatomic) NSInteger category;
@property (nonatomic, copy) NSArray *items, *totals;
@end

extern NSString *const TGLSharedDidChangeNotification;          /* posted by TGLClient: an update changed the lists */
extern NSString *const TGLSharedSessionDidChangeNotification;   /* object = the session */
/* A request to show a message in the open conversation: userInfo "peer", "message" (NSNumber). */
extern NSString *const TGLShowMessageNotification;
/* "Search messages" from a chat's profile: userInfo "peer". */
extern NSString *const TGLSearchInChatNotification;

/* Only for a message the open conversation has loaded. */
BOOL TGLSharedCanShowInChat(TGLPeer *peer, int32_t messageID);
void TGLSharedShowInChat(TGLPeer *peer, int32_t messageID);

@interface TGLSharedSession : NSObject
- (id)initWithPeer:(TGLPeer *)peer;
/* A screen lists this chat: the players and the picture files then work although it may not be the open one. */
+ (BOOL)isShowingPeer:(TGLPeer *)peer;
@property (nonatomic, readonly, strong) TGLPeer *peer;
/* Small decoded thumbnails; emptied on a memory warning and freed with the session. */
@property (nonatomic, readonly, strong) NSCache *thumbnails;
@property (nonatomic, readonly, strong) NSError *error;           /* the last failed request */
- (NSInteger)totalForCategory:(TGLSharedCategory)c;               /* -1 unknown */
- (NSArray *)itemsForCategory:(TGLSharedCategory)c;               /* TGLSharedItem, newest first */
- (BOOL)loadedCategory:(TGLSharedCategory)c;
- (BOOL)completeCategory:(TGLSharedCategory)c;
- (BOOL)loadingCategory:(TGLSharedCategory)c;
- (void)loadCounts;
/* The first page, or (more) the next older one. A request already on its way is not repeated. `done` may be nil. */
- (void)loadCategory:(TGLSharedCategory)c more:(BOOL)more done:(void (^)(void))done;
/* On appearing: takes what the store has; loads again when it lists another chat meanwhile. */
- (void)refresh;
@end
