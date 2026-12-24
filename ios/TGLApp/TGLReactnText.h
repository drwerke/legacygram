/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The words of a reaction notification. Main thread. */
#import "TGLNotifier.h"

/* e.reaction != 0. messageLabel: what our message shows (text, or "Photo ..."), used only when the message is known. */
void TGLReactionStrings(TGLNotifyEvent *e, BOOL preview, NSString *messageLabel, NSString **title, NSString **text, NSString **body);
