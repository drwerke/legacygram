/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLManageViewController: what we may do with a group, supergroup or channel: name, description, picture, public name,
 * invite link, members, leave, delete. Only what our rights allow is shown. A basic group that became a supergroup is
 * followed without closing the screen. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

@interface TGLManageViewController : UITableViewController <UIActionSheetDelegate, UIAlertViewDelegate>
- (id)initWithPeer:(TGLPeer *)peer;
@end
