/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLLanguageViewController: Settings > Language. "System" plus every language bundled in the app, each written in its own
 * language. The choice is saved at once and applied at the next launch (the screens already built keep their strings). */
#import <UIKit/UIKit.h>

@interface TGLLanguageViewController : UITableViewController
/* Text for the Settings row: the saved choice, or "System". */
+ (NSString *)summaryText;
@end
