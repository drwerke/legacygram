/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLSched: scheduled messages and reminders (core/tgl_sched.h) on screen: the sheet behind a long press on Send, the date
 * picker, the clock in the input bar and the list of what is waiting. Main thread. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"
@class TGLInputBar;

/* What the chat screen does for the flow. */
@protocol TGLSchedHost <NSObject>
- (int32_t)schedReplyID;                       /* the message being replied to, 0 = none */
- (void)schedSendSilently;                     /* the ordinary send of what is typed, without sound */
- (void)schedDidSchedule:(NSString *)text;     /* the composer may be emptied, if it still holds this text */
@end

@interface TGLSchedFlow : NSObject
- (id)initWithController:(UIViewController<TGLSchedHost> *)controller peer:(TGLPeer *)peer bar:(TGLInputBar *)bar;
- (void)refresh;                               /* the chat appeared or changed: the clock follows */
- (void)close;                                 /* takes down sheets and pickers: the chat screen is going */
@end
