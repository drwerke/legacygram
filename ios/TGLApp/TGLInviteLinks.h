/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLInviteLinks: opening an invite link (t.me/+..., t.me/joinchat/..., tg://join?invite=...). Shows a preview of the chat
 * (name, picture, members) and joins only when the person confirms. */
#import <UIKit/UIKit.h>

@interface TGLInviteLinks : NSObject
/* For whoever handles a tapped link: YES if `url` is an invite link (it is then handled here: preview, confirmation, the
 * chat is opened), NO if it is something else (the caller goes on as usual). Main thread. */
+ (BOOL)openURL:(NSString *)url fromViewController:(UIViewController *)presenter;
@end
