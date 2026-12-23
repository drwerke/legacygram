/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The views of a GIF: the picture in a bubble or full screen (thumbnail, then what TGLGifPlayer plays), and the choice of the GIF
 * that plays by itself in a chat. Main thread. */
#import <UIKit/UIKit.h>
#import "TGLChatViews.h"

@interface TGLGifView : UIView
- (void)configureForRow:(TGLChatRow *)row;
- (void)showMessage:(TGLMessage *)message peer:(TGLPeer *)peer fullScreen:(BOOL)full;
- (void)reset;
@end

@interface TGLGifViewController : UIViewController
- (id)initWithMessage:(TGLMessage *)message peer:(TGLPeer *)peer;
@end

/* While the table moves: stops the playing GIF when it has left the screen. Cheap. */
void TGLGifCheckOnScreen(UITableView *table);
/* Once it stands still: starts the most visible GIF (according to the policy of TGLGifPlayer). */
void TGLGifPickInTable(UITableView *table, TGLPeer *peer);
