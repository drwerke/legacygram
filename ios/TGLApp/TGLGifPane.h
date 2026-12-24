/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The GIF tab of the sticker panel: a search field over a grid of STILL thumbnails (saved GIFs, or the results of the search).
 * Nothing animated and no GIF downloaded to show the grid; only the thumbnails of visible cells, a few at a time, like the
 * stickers. Main thread. */
#import <UIKit/UIKit.h>
#import "TGLGifs.h"

@class TGLGifPane;

@protocol TGLGifPaneDelegate <NSObject>
- (void)gifPane:(TGLGifPane *)pane didPick:(TGLGif *)gif fromResults:(BOOL)results;
- (void)gifPaneEditingChanged:(TGLGifPane *)pane;            /* the search keyboard came or went */
@end

@interface TGLGifPane : UIView
@property (nonatomic, weak) id<TGLGifPaneDelegate> delegate;
@property (nonatomic) BOOL allowed;                          /* GIFs may be sent in this chat */
@property (nonatomic, readonly) BOOL editing;
- (void)setPeerType:(NSInteger)type peerID:(int64_t)peerID;
- (void)open;              /* the tab is shown */
- (void)close;             /* cancels timers and pictures, ends editing */
@end
