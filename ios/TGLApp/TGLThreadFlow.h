/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* What the conversation screen needs only in thread mode: where it was opened from, its state, its title, its own draft (the
 * group's draft is left alone) and the "Join group" button that stands in for the input bar. Main thread. */
#import <UIKit/UIKit.h>
#import "TGLThreads.h"

@interface TGLThreadFlow : NSObject
- (id)initWithPeer:(TGLPeer *)peer messageID:(int32_t)messageID;
@property (nonatomic, readonly, strong) TGLPeer *postPeer;
@property (nonatomic, readonly) int32_t postID;
@property (nonatomic, strong) TGLThreadState *state;              /* nil until the discussion is found */
- (NSString *)title;                                              /* "Comments" or "Replies" */
- (NSString *)subtitle;                                           /* the count, nil when there is none */
- (NSString *)blockedText;                                        /* nil: the input bar works */
- (void)layoutInView:(UIView *)view overBar:(UIView *)bar;       /* the join button, when it is needed */
- (NSString *)draft;
- (void)saveDraft:(NSString *)text;
@end
