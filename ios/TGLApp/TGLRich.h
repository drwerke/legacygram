/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Formatting and reactions for the UI: the immutable objects of a message snapshot, and the reaction commands. */
#import <Foundation/Foundation.h>
#import "TGLChats.h"
#include "tgl_chats.h"
#include "tgl_fmt.h"
@class TGLChatsBuilder, TGLSeenResult;

@interface TGLEntity : NSObject
@property (nonatomic) int type;                       /* tgl_fmt_type */
@property (nonatomic) NSRange range;                  /* in the message text or caption, UTF-16 */
@property (nonatomic, copy) NSString *string;         /* address of a text link */
@property (nonatomic) int64_t userID;                 /* a mention by name */
@end

@interface TGLReaction : NSObject
@property (nonatomic) int kind;                       /* TGL_REACT_* */
@property (nonatomic, copy) NSString *emoji;          /* what is drawn (a placeholder for a custom one) */
@property (nonatomic, copy) NSString *value;          /* what is sent: the emoji exactly as the server wrote it */
@property (nonatomic) NSInteger count;
@property (nonatomic) BOOL mine;
@end

NSArray *TGLEntitiesFromFmt(const tgl_fmt *f);        /* nil: none */
NSArray *TGLEntitiesShifted(NSArray *entities, NSUInteger shift);
NSString *TGLMaskSpoilers(NSString *text, NSArray *entities);   /* hidden parts as blocks */
NSArray *TGLReactionsFrom(const tgl_react *r);        /* nil: none */
NSString *TGLReactionDisplay(NSString *value);        /* with the variation selector where iOS 6 would draw a text glyph */

typedef NS_ENUM(NSInteger, TGLReactOp) {
    TGLReactBegin, TGLReactUndo, TGLReactCached, TGLReactCopied,       /* no network */
    TGLReactLoad, TGLReactSend, TGLReactWho
};
/* Client thread. Cached and Load give an array of the allowed emoji (nil: not known yet), Who a TGLSeenResult. */
id TGLReactPerform(tgl_chats *s, tgl_peer p, NSInteger op, int msgID, NSString *emoji, TGLChatsBuilder *builder, int *rc);

/* Main thread. */
void TGLReactTap(TGLPeer *peer, int32_t messageID, NSString *value, void (^completion)(NSError *error));
void TGLReactAllowed(TGLPeer *peer, BOOL fromServer, void (^completion)(NSArray *emoji, NSError *error));
void TGLReactWhoLoad(TGLPeer *peer, int32_t messageID, void (^completion)(TGLSeenResult *result, NSError *error));
void TGLRememberCopy(TGLPeer *peer, int32_t messageID);
