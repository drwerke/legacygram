/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The screens of a chat's shared media (TGLShared.h): the strip of thumbnails in the profile, the grid of photos and videos and
 * the lists of files, voice messages, music and links. Each item offers "Show in Chat" (long press) when the open conversation
 * has the message loaded. */
#import <UIKit/UIKit.h>
#import "TGLShared.h"

NSString *TGLSharedTitle(TGLSharedCategory category);

/* The screen of one category, to push on the profile's navigation controller. */
UIViewController *TGLSharedScreen(TGLSharedSession *session, TGLSharedCategory category);

#define TGL_SHARED_STRIP_HEIGHT 87

/* The profile's row of recent photos and videos, scrolled sideways. Only the tiles in sight are loaded. */
@interface TGLSharedStripCell : UITableViewCell <UIScrollViewDelegate>
/* `screen` presents the viewer. */
- (id)initWithSession:(TGLSharedSession *)session screen:(UIViewController *)screen;
- (void)reload;
@end
