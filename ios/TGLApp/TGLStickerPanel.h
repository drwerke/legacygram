/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The sticker picker: a strip of sets below a grid, as tall as the keyboard it replaces. A plain view (not an inputView), so
 * that on the iPad it stays inside the conversation column. Built for a small device: only thumbnails of visible cells are
 * asked for, a few at a time, cancelled when they scroll away, and everything is dropped with the view. Main thread. */
#import <UIKit/UIKit.h>
#import "TGLStickers.h"
#import "TGLGifs.h"

@class TGLStickerPanel;

@protocol TGLStickerPanelDelegate <NSObject>
- (void)stickerPanel:(TGLStickerPanel *)panel didPick:(TGLSticker *)sticker;
- (void)stickerPanel:(TGLStickerPanel *)panel didPickGif:(TGLGif *)gif fromResults:(BOOL)results;
- (void)stickerPanelSearchingChanged:(TGLStickerPanel *)panel;       /* the GIF search keyboard came or went */
@end

@interface TGLStickerPanel : UIView
@property (nonatomic, weak) id<TGLStickerPanelDelegate> delegate;
/* The GIF tab (left of the strip): what may be sent in this chat, and which chat a search is asked for. */
- (void)setStickersAllowed:(BOOL)stickers gifsAllowed:(BOOL)gifs peerType:(NSInteger)type peerID:(int64_t)peerID;
@property (nonatomic, readonly) BOOL searching;                      /* the panel wants the whole height above the keyboard */
- (void)open;                  /* what is cached first, then the lists from the server */
- (void)close;                 /* cancels every picture request and drops the pictures; also the preview */
@end
