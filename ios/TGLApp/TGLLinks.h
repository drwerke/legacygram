/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Where a tapped link or mention goes: into the app for a public name it can open, otherwise Safari. */
#import <UIKit/UIKit.h>

@class TGLPeer;

/* The user name of a t.me link to a user or public chat, nil for every other address. */
NSString *TGLLinkUsername(NSURL *url);
/* http, https, mailto and tel only. `from` is the conversation on screen. */
/* Opens a chat from a screen that is in a navigation controller; a conversation on screen is replaced, not covered. */
void TGLLinksShowPeer(TGLPeer *peer, UIViewController *from);
void TGLLinksOpen(NSURL *url, UIViewController *from);
void TGLLinksOpenUsername(NSString *name, UIViewController *from);
