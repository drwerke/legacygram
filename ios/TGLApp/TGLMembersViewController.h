/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLMembersViewController: the members of a group or channel, in pages, with search; remove, make or remove administrator. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"
#include "tgl_groups.h"

@interface TGLMembersViewController : UITableViewController <UISearchBarDelegate, UIActionSheetDelegate, UIAlertViewDelegate>
- (id)initWithPeer:(TGLPeer *)peer rights:(tgl_group_rights)rights title:(NSString *)chatTitle;
@end
