/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The list of who read (or heard) one of our messages; in a private chat, when it was read. */
#import <UIKit/UIKit.h>
#import "TGLSeen.h"

@interface TGLSeenViewController : UITableViewController
- (id)initWithPeer:(TGLPeer *)peer messageID:(int32_t)messageID kind:(tgl_seen_offer_kind)kind;
/* The same list for the reactions of a message: who, when and with what. */
- (id)initReactionsWithPeer:(TGLPeer *)peer messageID:(int32_t)messageID;
@end
