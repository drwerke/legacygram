/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLLaunchViewController: shown at start until the first connect tells which screen comes next. Shows the
 * connection status, a message while the Keychain is not readable yet, or an error with a Retry button. */
#import <UIKit/UIKit.h>

@interface TGLLaunchViewController : UIViewController
@property (nonatomic, copy) void (^retryHandler)(void);
/* Title of the button; nil = "Try Again". Changes with the next -showStatus:. */
@property (nonatomic, copy) NSString *retryTitle;
/* text: status or error; spinning: show the activity indicator; retry: show the Retry button. */
- (void)showStatus:(NSString *)text spinning:(BOOL)spinning retry:(BOOL)retry;
@end
