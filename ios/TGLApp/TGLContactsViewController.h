/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLContactsViewController: the Contacts tab, and the same list as a picker for new messages.
 * Plain table with letter sections and an index, rows drawn by one view per cell, search over names, usernames and
 * numbers, and a "Search on Telegram" row for what looks like a username. Data comes from TGLChats (the contacts of the
 * Telegram account). The phone's address book is read only after the user turned on address book sync (TGLBook), never otherwise. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

@interface TGLContactsViewController : UIViewController <UITableViewDataSource, UITableViewDelegate, UISearchDisplayDelegate,
                                                         UIActionSheetDelegate>
/* The tab: tap opens the conversation, "+" adds a contact, swipe deletes. */
- (id)init;
/* Picker presented modally: Saved Messages on top, Cancel button; the handler runs on the main thread with the chosen peer
 * and the presenter dismisses the picker. */
- (id)initPickerWithHandler:(void (^)(TGLPeer *peer))handler;
/* Picker only (compose): adds "New group" and "New channel" rows on top. */
- (void)setNewChatHandler:(void (^)(BOOL channel))handler;
/* A third row, "New Secret Chat". Only together with the handler above. */
- (void)setNewSecretHandler:(void (^)(void))handler;
@end
