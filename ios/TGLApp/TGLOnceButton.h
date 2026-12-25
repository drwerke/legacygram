/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The small round button that makes a photo, video or recording disappear after it is seen. Off for every new one: nothing is
 * remembered. Off it shows a clock, on it is lit and shows "1" or the seconds. Main thread only. */
#import <UIKit/UIKit.h>

#define TGL_ONCE_SIDE 32.0

@interface TGLOnceButton : UIButton <UIActionSheetDelegate>
/* 0 = off, TGL_TTL_ONCE = view once, else seconds. */
@property (nonatomic) NSInteger ttl;
/* For the recordings: a tap switches between off and view once. NO: a tap asks for the duration with an action sheet. */
@property (nonatomic) BOOL toggle;
- (void)switchOnce;             /* toggle mode only: also for the finger that slides onto the button; says the new state aloud */
- (void)dismissChoices;         /* the screen is going away */
@end
