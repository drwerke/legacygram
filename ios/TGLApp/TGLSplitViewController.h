/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLSplitViewController: the iPad screen. The tab bar (lists) stays in a 320 pt column on the left, the open chat is on the
 * right, in both orientations. Never created on iPhone.
 *
 * Our own container and not UISplitViewController: that one is only supported as the window's root view controller, and ours
 * is TGLRootViewController, which swaps the launch, login and main screens and owns the global alerts. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

static inline BOOL TGLIsPad(void) { return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad; }

/* Posted when the chat on the right changes: the chat list moves its highlight. */
extern NSString *const TGLSplitSelectionDidChangeNotification;

@interface TGLSplitViewController : UIViewController
- (id)initWithMaster:(UIViewController *)master;
@property (nonatomic, readonly, strong) TGLPeer *shownPeer;          /* nil: the placeholder is on the right */
/* Puts the chat of `peer` on the right (closing the one there, and any form sheet). */
- (void)showPeer:(TGLPeer *)peer;
/* Back to the placeholder. */
- (void)closeChat;
/* The split on screen, nil on iPhone and before the login. */
+ (TGLSplitViewController *)current;
/* Every "open this chat" goes through here: YES when the split took it, NO when the caller has to push as on a phone. */
+ (BOOL)showPeer:(TGLPeer *)peer;
/* The same for a secret chat; shownSecretID is 0 when something else is on the right. */
@property (nonatomic, readonly) int32_t shownSecretID;
- (void)showSecretChat:(int32_t)chatID;
@end

/* A form sheet with its own navigation bar. A screen without a left button of its own gets "Done". */
@interface TGLSheetNavigationController : UINavigationController
+ (void)presentScreen:(UIViewController *)screen from:(UIViewController *)presenter;
@end
