/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Disappearing media (ttl_seconds): the words used everywhere, the covered placeholder of the bubble and the one screen that opens it.
 *
 * Nothing of the content exists before the user taps: no thumbnail, no file reference, no cache entry. The screen downloads into
 * memory, tells the client "shown" only once the content is really on screen (or audible), and wipes what it owns when it goes away,
 * when the app resigns active (call, lock, home) and on logout. A video needs a file on iOS 6: tmp, NSFileProtectionComplete,
 * random name, deleted on close, on background and at launch. Screenshots cannot be prevented or detected on iOS 6. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

/* "Disappearing photo" / "... sent" / "Photo expired"; kind is a tgl_msg_kind. */
NSString *TGLSecretLabel(NSInteger kind, BOOL outgoing, BOOL expired);
/* "View once", "10 s", "1 min". */
NSString *TGLSecretDurationText(NSInteger ttl);
/* The bubble's placeholder: a plain cover with a flame drawn here, the words and the time limit. Never any picture. */
void TGLSecretDraw(CGRect rect, TGLMessage *message, NSString *time, UIImage *status);

@interface TGLSecretMedia : NSObject
/* A tap on the placeholder: opens an incoming, not yet opened one. Anything else does nothing. */
+ (void)tapMessage:(TGLMessage *)message peer:(TGLPeer *)peer presenter:(UIViewController *)presenter;
+ (BOOL)holdsTemporaryFile;                              /* a viewer is up: its file in tmp is in use (TGLStorage) */
+ (void)removeTemporaryFiles;
@end
