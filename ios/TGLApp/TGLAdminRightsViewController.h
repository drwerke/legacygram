/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLAdminRightsViewController: the rights of a new or present administrator of a supergroup or channel (TGL_ADM_*). Only
 * the rights we may give can be switched on. */
#import <UIKit/UIKit.h>

@interface TGLAdminRightsViewController : UITableViewController
/* rights (NSUInteger)-1: a new administrator, everything usual that is allowed is on. */
- (id)initWithBroadcast:(BOOL)broadcast rights:(NSUInteger)rights allowed:(NSUInteger)allowed handler:(void (^)(NSUInteger rights))handler;
@end
