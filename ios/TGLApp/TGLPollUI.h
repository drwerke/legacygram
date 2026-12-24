/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* What the conversation screen does with polls: taps on a bubble, the menu items, the form for a new one. Main thread. */
#import <UIKit/UIKit.h>
#import "TGLChatViews.h"

@interface TGLPollUI : NSObject
/* A tap inside a poll bubble, `point` relative to the poll. NO: nothing there, the screen handles the tap. */
+ (BOOL)tap:(CGPoint)point row:(TGLChatRow *)row view:(UIView *)view peer:(TGLPeer *)peer controller:(UIViewController *)vc;
+ (void)retract:(int32_t)messageID peer:(TGLPeer *)peer controller:(UIViewController *)vc;
+ (void)stop:(int32_t)messageID peer:(TGLPeer *)peer controller:(UIViewController *)vc;       /* asks first */
+ (void)createInPeer:(TGLPeer *)peer broadcast:(BOOL)broadcast replyTo:(int32_t)replyTo controller:(UIViewController *)vc
                sent:(void (^)(void))sent;
@end
