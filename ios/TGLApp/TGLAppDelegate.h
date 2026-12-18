/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLAppDelegate: window, theme, root controller, and the background/foreground handling of the connection (it holds the
 * UIBackgroundTask of the active phase and asks the client thread to stop or resume). UIKit callbacks: main thread only. */
#import <UIKit/UIKit.h>

@interface TGLAppDelegate : UIResponder <UIApplicationDelegate>
@property (strong, nonatomic) UIWindow *window;
@end
