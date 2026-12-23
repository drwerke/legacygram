/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLConversationViewController: one chat. Messages come from TGLChats (snapshots); this controller only draws them,
 * sends text, and keeps the scroll position sane. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

@interface TGLConversationViewController : UIViewController <UITableViewDataSource, UITableViewDelegate, UITextViewDelegate,
                                                             UIActionSheetDelegate, UISearchBarDelegate>
/* Opens the chat in TGLChats at once (history loads while the screen slides in) and closes it when popped. */
- (id)initWithPeer:(TGLPeer *)peer;
/* Closes the chat now (iPad: the screen is replaced, not popped). The screen is of no use afterwards. */
- (void)closeChat;
@end
