/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLProfileViewController: the profile of a person, group or channel (or of the own account), in the grouped iOS 6 style.
 * Shows at once what the store knows (name, status, cached picture), then asks the server for the rest (bio or description,
 * numbers, link) and the profile pictures. Offline it keeps what is known and says that the rest needs a connection.
 * Tapping the picture opens the photo viewer with the profile pictures (swipe for older ones). Nothing is ever marked as read
 * from here. Main thread only. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

@interface TGLProfileViewController : UITableViewController <UIActionSheetDelegate, UIAlertViewDelegate>
- (id)initWithPeer:(TGLPeer *)peer;
@end
