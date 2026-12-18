/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLServerViewController: the choice between the public Telegram servers and the test servers (grouped table with a
 * checkmark, one short explanation underneath). Used from the welcome screen (switches at once: nobody is logged in on the
 * screen being left) and from Settings (asks first, because the session of the other server is separate). */
#import <UIKit/UIKit.h>

@interface TGLServerViewController : UITableViewController <UIAlertViewDelegate>
/* YES: choosing the other server first asks for confirmation (Settings). */
@property (nonatomic) BOOL confirmsSwitch;
/* Localized name of a server, for rows and labels. */
+ (NSString *)nameForTest:(BOOL)test;
@end
