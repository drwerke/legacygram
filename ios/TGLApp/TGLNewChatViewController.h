/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLNewChatViewController: the last step of "New group" (name, picture) and the only one of "New channel" (name,
 * description, picture, public with a user name or private). `finished` gets the new chat once everything is done. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

@class TGLContactsViewController;

/* The compose screen's "New group" / "New channel": pushes the steps in the picker's navigation controller, then dismisses
 * it and opens the new chat. */
@interface TGLNewChatFlow : NSObject
+ (void (^)(BOOL channel))handlerFrom:(UIViewController *)list picker:(TGLContactsViewController *)picker;
@end

@interface TGLNewChatViewController : UITableViewController <UITextFieldDelegate, UIAlertViewDelegate>
- (id)initGroupWithMembers:(NSArray *)userIDs finished:(void (^)(TGLPeer *peer))finished;
- (id)initChannelWithFinished:(void (^)(TGLPeer *peer))finished;
@end
