/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Several photos and videos sent together. The picker shows the library (ALAssetsLibrary: iOS 6 has no multiple choice of its own)
 * with an order number on what is chosen; the second screen lists the choice (look at one, remove one, one caption) and on Send
 * prepares the items one after the other, never two in memory. Present the picker in a navigation controller. Main thread only. */
#import <UIKit/UIKit.h>
#import "TGLVideoPrep.h"

/* One prepared item: a JPEG without metadata (TGLPhotoPrep) or a compressed video (TGLVideoPrep). Exactly one is set. */
@interface TGLAlbumItem : NSObject
@property (nonatomic, strong) NSMutableData *jpeg;
@property (nonatomic, strong) TGLOutVideo *video;
@property (nonatomic) NSInteger ttl;             /* view once / timer, only for a choice of one item; 0 = ordinary */
- (void)discard;
@end

@interface TGLAlbumPickerViewController : UIViewController <UITableViewDataSource, UITableViewDelegate>
- (id)initWithVideos:(BOOL)videos;                 /* NO: videos may not be sent in this chat and are not listed */
@property (nonatomic) BOOL allowsOnce;           /* the chat takes disappearing media: offered when one item is chosen */
/* Called once: the prepared items (now the receiver's) and the caption, or nil when cancelled. The receiver dismisses. */
@property (nonatomic, copy) void (^onDone)(NSArray *items, NSString *caption);
@end
