/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLApiKeysViewController: the "Telegram API keys" screen. Explains what the pair is, takes api_id and api_hash, validates
 * them locally and saves them through TGLClient (Keychain + in-place re-initialisation of the connection). Used as the first
 * screen when no pair exists (mandatory), after Telegram rejected the pair (modal), from the welcome screen and from Settings.
 * A stored hash is never shown again in full: only the api_id and the last 4 characters. */
#import "TGLBaseViewController.h"

@interface TGLApiKeysViewController : TGLBaseViewController <UITextFieldDelegate, UIAlertViewDelegate>
/* Shown in red above the explanation: why the screen opened (Telegram refused the pair). */
@property (nonatomic, copy) NSString *noticeText;
/* The api_id that was in use, to fill the field in. */
@property (nonatomic) int prefillAPIID;
/* YES: no way out except saving (first launch: nothing works without a pair). */
@property (nonatomic) BOOL mandatory;
/* YES: presented modally, so a Cancel button is shown (unless mandatory). */
@property (nonatomic) BOOL modal;
/* After a successful save. */
@property (nonatomic, copy) void (^doneHandler)(void);
/* Cancel tapped (modal only). */
@property (nonatomic, copy) void (^cancelHandler)(void);
@end
