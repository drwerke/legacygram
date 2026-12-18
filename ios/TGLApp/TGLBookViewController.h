/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLBookViewController: the "Address book" screen (grouped table): the sync switch, last sync, counts, progress, "Sync now"
 * and "Delete uploaded contacts". Reached from Settings and from the empty Contacts tab. */
#import <UIKit/UIKit.h>

@interface TGLBookViewController : UITableViewController <UIActionSheetDelegate, UIAlertViewDelegate>
- (id)init;
@end
