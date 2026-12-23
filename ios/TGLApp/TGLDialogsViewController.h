/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLDialogsViewController: the Chats tab. List of dialogs from TGLChats, connection state in the title,
 * infinite scroll, local search over the loaded dialogs. */
#import <UIKit/UIKit.h>

@interface TGLDialogsViewController : UIViewController <UITableViewDataSource, UITableViewDelegate, UISearchDisplayDelegate, UIActionSheetDelegate>
/* The archive screen (folder 1): the same list and cells, fed by TGLChats.archiveDialogs; swiping a row says "Unarchive". */
- (id)initArchive;
@end
