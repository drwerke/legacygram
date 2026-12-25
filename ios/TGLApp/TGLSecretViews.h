/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The small views of the secret chats and the ways into them. Main thread. */
#import <UIKit/UIKit.h>
#import "TGLSecretChats.h"

/* A green padlock drawn in code, `height` points high. */
UIImage *TGLSecretLockImage(UIColor *color, CGFloat height);
UIColor *TGLSecretGreen(void);

/* The row of a secret chat in the chat list. */
@interface TGLSecretListCell : UITableViewCell
- (void)setChat:(TGLSecretChat *)chat;
@end

/* Puts the chat on screen: on the right on the iPad, else pushed on nav. */
void TGLSecretOpen(int32_t chatID, UINavigationController *nav);
/* Asks userID for a secret chat, with a spinner while the key is made, then opens it; says why when it cannot. */
void TGLSecretStart(int64_t userID, UINavigationController *nav);
