/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLCallsViewController: the Calls tab. Recent calls (messages.search with the phone-call filter, through TGLCalls), an All / Missed
 * control in the navigation bar like the Phone app of iOS 6, tap to call back, swipe to delete. */
#import <UIKit/UIKit.h>

@interface TGLCallsViewController : UIViewController <UITableViewDataSource, UITableViewDelegate>
@end
