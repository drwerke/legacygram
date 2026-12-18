/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLPasswordViewController: two-step verification password. The field is cleared as soon as the password is
 * handed to the client; nothing is logged or kept. "Forgot password?" explains that recovery needs an official app. */
#import "TGLBaseViewController.h"

@interface TGLPasswordViewController : TGLBaseViewController <UITextFieldDelegate>
@end
