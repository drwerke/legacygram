/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLNotificationsViewController: Settings > Notifications. Four switches (TGLNotifySettings). */
#import <UIKit/UIKit.h>

@interface TGLNotificationsViewController : UITableViewController
/* "On" / "Off" for the row of the Settings screen. */
+ (NSString *)summaryText;
@end
