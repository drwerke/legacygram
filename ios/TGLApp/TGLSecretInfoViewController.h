/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The person of a secret chat, the key picture to compare, and the way to end the chat. */
#import <UIKit/UIKit.h>

@interface TGLSecretInfoViewController : UITableViewController
- (id)initWithChat:(int32_t)chatID;
@end
