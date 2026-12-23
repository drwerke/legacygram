/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLPhotoViewerController: full-screen viewer of one message photo. Present it modally over the conversation.
 * Black background, pinch and double-tap zoom, swipe down or Done to close, caption, action button (Save to Photos, Copy).
 * Shows the bubble-size picture at once (from the cache), the big one is downloaded on top of it. Main thread only. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

@interface TGLPhotoViewerController : UIViewController <UIScrollViewDelegate, UIActionSheetDelegate, UIGestureRecognizerDelegate>
/* `peer` must be the open chat (the download is resolved through it). */
- (id)initWithMessage:(TGLMessage *)message peer:(TGLPeer *)peer;
/* A photo sent as a file: `file` is the downloaded original (TGLImageFile). It is decoded here, downsampled; Save stores the
 * original bytes. */
- (id)initWithImageFile:(NSData *)file message:(TGLMessage *)message peer:(TGLPeer *)peer;
/* A profile's pictures (TGLProfilePhoto, newest first), starting at `index`: swipe left for older ones, right for newer ones.
 * `total` is the number the server has (-1 unknown, more than listed = more can be asked). `loadMore` asks for the next page and
 * calls `done` once on the main thread with the new complete list (nil when it failed); the viewer keeps showing the same
 * picture (it follows it by id, never by position). */
- (id)initWithProfilePhotos:(NSArray *)photos index:(NSUInteger)index peer:(TGLPeer *)peer total:(NSInteger)total
                   loadMore:(void (^)(void (^done)(NSArray *photos, NSInteger total)))loadMore;
/* The shared photos and videos of a chat (TGLMessage, newest first), starting at `index`: swiped like the above, neighbours are
 * fetched ahead one at a time, `loadMore` as above with messages. A video shows its thumbnail and a button that starts the
 * video player. "Show in Chat" is offered for messages the open conversation has loaded. */
- (id)initWithSharedMessages:(NSArray *)messages index:(NSUInteger)index peer:(TGLPeer *)peer total:(NSInteger)total
                    loadMore:(void (^)(void (^done)(NSArray *messages, NSInteger total)))loadMore;
@end
