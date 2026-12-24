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
/* Thread mode: the comments of channel post `messageID` of `peer` (or the replies of a supergroup message). Finds them while the
 * screen slides in; the screen under it gets its chat back when it shows again. */
- (id)initWithThreadOfPeer:(TGLPeer *)peer messageID:(int32_t)messageID;
@property (nonatomic, readonly) BOOL threadMode;
- (BOOL)showsChatOfPeer:(TGLPeer *)peer;                         /* the chat itself, not a discussion in it */
/* Closes the chat now (iPad: the screen is replaced, not popped). The screen is of no use afterwards. */
- (void)closeChat;
@end
