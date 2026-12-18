/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLRootViewController: owns the top-level screen (launch, login navigation or tab bar) and follows the
 * TGLClient login state. It also owns the global alerts: logged out by the server, and "key rejected"
 * (never resolved automatically: the user chooses between trying again and deleting the local session). */
#import <UIKit/UIKit.h>

#import "TGLChats.h"

@interface TGLRootViewController : UIViewController <UIAlertViewDelegate, UIActionSheetDelegate>
/* YES while the tab bar (the logged-in app) is the screen. */
- (BOOL)isMainScreenShown;
/* YES when an in-app banner may be drawn: the tab bar, no modal screen (photo viewer, contact picker, ...), no alert. */
- (BOOL)canShowBanner;
/* Shows the chat list and opens `peer` on top of it (a tapped banner or notification). nil: only the list. Dismisses a modal
 * screen first. Does nothing unless the main screen is shown. */
- (void)openChat:(TGLPeer *)peer;
@end
