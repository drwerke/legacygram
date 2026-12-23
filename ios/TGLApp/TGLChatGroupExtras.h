/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLChatGroupExtras: what groups and channels add to an open conversation, kept out of its controller: the "Join" button of
 * a public chat we are not in, "Mute / Unmute" where we cannot write, the "@" button for unread mentions, and following a
 * basic group that became a supergroup. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

@interface TGLChatGroupExtras : NSObject
- (id)initWithController:(UIViewController *)controller peer:(TGLPeer *)peer jump:(void (^)(int32_t messageID))jump;
/* When the header is refreshed; `dialog` may be nil. */
- (void)updateWithDialog:(TGLDialog *)dialog;
/* After the input bar was laid out. */
- (void)layoutOverBar:(UIView *)bar;
@end
