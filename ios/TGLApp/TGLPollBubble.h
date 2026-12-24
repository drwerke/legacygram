/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The inside of a poll bubble: geometry computed once for a width, static drawing, hit testing. */
#import <UIKit/UIKit.h>
#import "TGLPolls.h"

enum { TGLPollHitNone = -1, TGLPollHitVote = -2, TGLPollHitResults = -3 };    /* >= 0: an option */

@interface TGLPollBubble : NSObject
+ (TGLPollBubble *)bubbleWithPoll:(TGLPoll *)poll width:(CGFloat)width;
@property (nonatomic, readonly, strong) TGLPoll *poll;
@property (nonatomic, readonly) CGFloat height;
- (void)drawAtPoint:(CGPoint)origin outgoing:(BOOL)outgoing;                    /* main thread */
- (NSInteger)hitAtPoint:(CGPoint)point;                                           /* relative to the origin */
- (NSString *)accessibilityText;
@end
