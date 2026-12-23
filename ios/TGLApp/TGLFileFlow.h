/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLFileFlow: the two ways a file that is not yet in a chat gets sent. Another app hands us one ("Open in"): it waits until the
 * app is logged in and ready, then chat, preview, send. Or a library original chosen in a chat: preview, send. One at a time.
 * Main thread only. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

@interface TGLFileFlow : NSObject
+ (TGLFileFlow *)shared;
/* Files the system left in the Inbox after a crash. `keep` is the one the app was just launched with. */
+ (void)cleanInboxExcept:(NSURL *)keep;
/* application:openURL:. NO: not a file another app handed to us. */
- (BOOL)receiveURL:(NSURL *)url;
/* A library item chosen as a file in the chat `peer`, whose screen is `host`. */
- (void)sendAssetURL:(NSURL *)url peer:(TGLPeer *)peer replyTo:(int32_t)replyTo from:(UIViewController *)host;
@end
