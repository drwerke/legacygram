/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Bot buttons under messages, bot keyboards in place of the system one, the START button and the command list. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"
#import "TGLChatViews.h"
#include "tgl_chats_bots.h"

#import "TGLConversationViewController.h"

/* What a bot request gave back. */
@interface TGLBotResult : NSObject
@property (nonatomic) BOOL timeout, alert;
@property (nonatomic, copy) NSString *message, *url;
@property (nonatomic, copy) NSArray *commands;        /* TGLBotCommand */
@end

@interface TGLBotCommand : NSObject
@property (nonatomic, copy) NSString *command, *details;  /* command without the slash, with "@bot" where needed */
@end

typedef NS_ENUM(NSInteger, TGLBotOp) { TGLBotOpCallback, TGLBotOpPhone, TGLBotOpCommands };

/* Client thread. arg: Callback row * 100 + column, Phone the message to answer. */
TGLBotResult *TGLBotsPerform(tgl_chats *s, tgl_peer p, NSInteger op, int msgID, int arg, int *rc);

/* The buttons under a bubble, one rect per button row after row; empty when there are none. Any thread. */
NSArray *TGLBotButtonRects(NSData *markup, CGRect bubble, BOOL outgoing, BOOL bubbleless, CGFloat width);

/* The inline buttons of one row, over the cell view. Touches elsewhere fall through. */
@interface TGLBotButtonsView : UIView
- (void)configureForRow:(TGLChatRow *)row target:(id)target;     /* target: the conversation's TGLBotsController owner */
@end

/* The part of the conversation screen that belongs to bots. Main thread. */
@interface TGLBotsController : NSObject <UIAlertViewDelegate, UITableViewDataSource, UITableViewDelegate>
- (id)initWithOwner:(TGLConversationViewController *)owner peer:(TGLPeer *)peer;
- (void)attachToView:(UIView *)view bar:(TGLInputBar *)bar;
- (void)messagesChanged;
- (void)textChanged;
- (void)systemKeyboardOpens;                       /* the keyboard panel gives way */
- (void)close;                                     /* leaving: alerts go */
- (CGFloat)panelHeight;                            /* of the bot keyboard, 0 = closed */
- (void)layoutWithBarFrame:(CGRect)bar;
- (void)hidePanel;
- (void)tapButtonOfMessage:(TGLMessage *)m row:(int)row column:(int)column;
@end

@interface TGLConversationViewController (TGLBotsHost)
- (void)botButtonTappedInMessage:(TGLMessage *)m row:(int)row column:(int)column;
- (void)botReplyTo:(TGLMessage *)m;                /* a bot asks for an answer: the reply bar opens */
@end
