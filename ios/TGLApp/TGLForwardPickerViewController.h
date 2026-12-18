/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLForwardPickerViewController: "Forward to ...". Saved Messages first, then the recent chats where the user can write, then
 * the contacts that have no chat yet; a search field filters all of them. Present it modally inside a navigation controller.
 * The handler gets the chosen peer on the main thread; the presenter dismisses the picker. Main thread only. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

@interface TGLForwardPickerViewController : UIViewController <UITableViewDataSource, UITableViewDelegate, UISearchBarDelegate>
- (id)initWithHandler:(void (^)(TGLPeer *peer))handler cancel:(void (^)(void))cancel;
@end
