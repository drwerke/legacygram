/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLGroups: the app's door to core/tgl_groups.h (create and manage groups and channels, invite links, joining, mentions).
 * Main thread; each call runs on the client thread and completes exactly once on the main thread. Nothing is queued while
 * offline and nothing is repeated: a failed action is reported and the person decides. */
#import <Foundation/Foundation.h>
#import "TGLChats.h"
#include "tgl_groups.h"

typedef NS_ENUM(NSInteger, TGLGroupOp) {
    TGLGroupOpRights,                 /* no network */
    TGLGroupOpCreate,                 /* title, users -> peer, missing */
    TGLGroupOpCreateChannel,          /* title, about -> peer */
    TGLGroupOpCheckName,              /* text -> available */
    TGLGroupOpSetName,                /* text */
    TGLGroupOpSetTitle, TGLGroupOpSetAbout, TGLGroupOpSetPhoto,      /* text / jpeg */
    TGLGroupOpAdd,                    /* users -> missing */
    TGLGroupOpMembers,                /* text (query), offset -> members, next, more, total */
    TGLGroupOpRemove,                 /* user */
    TGLGroupOpSetAdmin,               /* user, rights */
    TGLGroupOpLeave, TGLGroupOpDelete,
    TGLGroupOpLink,                   /* -> link */
    TGLGroupOpRevoke,                 /* text (the old link) -> link */
    TGLGroupOpCheckInvite,            /* text (hash) -> invite */
    TGLGroupOpImportInvite,           /* text (hash) -> peer */
    TGLGroupOpJoin,
    TGLGroupOpSendText,               /* peer = the target chat, text */
    TGLGroupOpNextMention,            /* -> messageID (0: none left) */
    TGLGroupOpReadMention,            /* messageID */
    TGLGroupOpClearMentions
};

@interface TGLMember : NSObject
@property (nonatomic) int64_t userID;
@property (nonatomic) NSInteger role;                 /* TGL_MEMBER, TGL_MEMBER_ADMIN, TGL_MEMBER_CREATOR */
@property (nonatomic) BOOL isSelf, canEdit;
@property (nonatomic) NSUInteger rights;              /* TGL_ADM_* */
@property (nonatomic, copy) NSString *name;
@end

@interface TGLGroupResult : NSObject
@property (nonatomic, strong) TGLPeer *peer;          /* created or joined */
@property (nonatomic, copy) NSArray *missing;         /* names of the people who could not be added */
@property (nonatomic, copy) NSArray *members;         /* TGLMember */
@property (nonatomic) NSInteger next, total, messageID;
@property (nonatomic) BOOL more, available, known;
@property (nonatomic, copy) NSString *link;
@property (nonatomic) tgl_group_rights rights;
@property (nonatomic) tgl_invite_info invite;         /* title is UTF-8 */
@end

typedef void (^TGLGroupCompletion)(TGLGroupResult *result, NSError *error);

@interface TGLGroups : NSObject
/* args: keys "text", "about", "users" (NSNumbers), "user" (NSNumber), "rights", "offset", "message", "jpeg". */
+ (void)run:(TGLGroupOp)op peer:(TGLPeer *)peer args:(NSDictionary *)args completion:(TGLGroupCompletion)completion;
/* Errors of these operations in plain words (server text included when nothing better is known). */
+ (NSString *)messageForError:(NSError *)error;
/* Shows it, unless the app handles that error for everybody. */
+ (void)alertError:(NSError *)error;
+ (void)alert:(NSString *)text;
@end

/* Client thread only (TGLClient): runs the request and reports the core's code. */
TGLGroupResult *TGLGroupsPerform(tgl_chats *s, tgl_peer peer, NSDictionary *request, int *rc);
