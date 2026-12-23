/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLPhotoChooser: a picture of the library, prepared (small, no metadata), for a group or channel. Keep the object alive
 * while it is up; a popover on iPad. */
#import <UIKit/UIKit.h>

@interface TGLPhotoChooser : NSObject
- (void)chooseFrom:(UIViewController *)presenter rect:(CGRect)rect inView:(UIView *)view completion:(void (^)(NSData *jpeg))completion;
@end
