/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLWelcomeViewController: first screen: emblem, name, one-line description, "unofficial client" note and the
 * "Start Messaging" button. */
#import "TGLBaseViewController.h"

@interface TGLWelcomeViewController : TGLBaseViewController
@property (nonatomic, copy) void (^startHandler)(void);
/* The discreet "Server: ..." line under the button. */
@property (nonatomic, copy) void (^serverHandler)(void);
/* The discreet "API keys" link next to it. */
@property (nonatomic, copy) void (^keysHandler)(void);
@end
