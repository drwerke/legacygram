/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLPhoneViewController: "Your Phone" screen: country row, calling code + number fields, confirmation alert,
 * then auth.sendCode through TGLClient. The state change (code screen) is routed by the root controller. */
#import "TGLBaseViewController.h"

@interface TGLPhoneViewController : TGLBaseViewController <UIAlertViewDelegate, UITextFieldDelegate>
@end
