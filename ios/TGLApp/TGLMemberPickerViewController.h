/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLMemberPickerViewController: choose several people from the contacts (for a new group, or to add to one). */
#import <UIKit/UIKit.h>

@interface TGLMemberPickerViewController : UITableViewController <UISearchBarDelegate>
/* `action`: title of the right button. The handler gets NSNumber user ids (at least one unless allowsNone). */
- (id)initWithAction:(NSString *)action allowsNone:(BOOL)allowsNone handler:(void (^)(NSArray *userIDs))handler;
@end
