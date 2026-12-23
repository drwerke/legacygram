/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The small row of reactions over a message: a scrolling strip; a touch anywhere else closes it. */
#import <UIKit/UIKit.h>

@interface TGLReactionBar : UIView
/* Covers `host`; the strip sits above `anchor` (host coordinates), below it when there is no room. */
- (id)initInView:(UIView *)host anchor:(CGRect)anchor pick:(void (^)(NSString *emoji))pick;
/* nil: still loading (a spinner); an empty array: note is shown instead. */
- (void)setEmoji:(NSArray *)emoji note:(NSString *)note;
- (void)dismiss;
@end
