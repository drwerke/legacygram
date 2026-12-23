/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLWallpaperPreviewViewController: a background as a chat will show it, with sample bubbles, and Cancel / Set. Presented
 * full screen in a navigation controller of its own; it dismisses itself. */
#import <UIKit/UIKit.h>

@interface TGLWallpaperPreviewViewController : UIViewController
- (id)initWithWallpaperID:(NSString *)wallpaperID;
- (id)initWithPhoto:(UIImage *)photo;             /* prepared, stored only on Set */
@end
