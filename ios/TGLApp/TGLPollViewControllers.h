/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The form for a new poll and the list of who voted what in a public one. */
#import <UIKit/UIKit.h>
#import "TGLPolls.h"

@interface TGLPollCreateViewController : UITableViewController <UITextFieldDelegate>
- (id)initWithPeer:(TGLPeer *)peer broadcast:(BOOL)broadcast replyTo:(int32_t)replyTo sent:(void (^)(void))sent;
@end

@interface TGLPollVotesViewController : UITableViewController
- (id)initWithPoll:(TGLPoll *)poll messageID:(int32_t)messageID peer:(TGLPeer *)peer;
@end
