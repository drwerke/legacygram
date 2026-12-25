/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* One secret chat: the bubbles, the input bar and the text layout of the ordinary conversation, and only what a secret chat
 * has. Its own screen, not a mode of the big one. */
#import <UIKit/UIKit.h>

@interface TGLSecretChatViewController : UIViewController
- (id)initWithChat:(int32_t)chatID;
@property (nonatomic, readonly) int32_t chatID;
- (void)closeChat;                       /* the screen goes away for good: stop publishing its messages */
@end
