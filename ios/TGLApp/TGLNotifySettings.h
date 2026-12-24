/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLNotifySettings: the user's notification choices (NSUserDefaults). Readable from any thread: the client thread asks
 * before it hands events to the UI. The message TEXTS are never part of any setting or file. */
#import <Foundation/Foundation.h>

extern NSString *const TGLNotifySettingsDidChangeNotification;      /* main thread, after any setter */

@interface TGLNotifySettings : NSObject
+ (void)registerDefaults;                                           /* all default to YES; call once at launch */
+ (BOOL)enabled;                                                    /* banners, notifications, icon badge */
+ (void)setEnabled:(BOOL)on;
+ (BOOL)stayConnected;                                              /* keep the connection while in background (more battery) */
+ (void)setStayConnected:(BOOL)on;
+ (BOOL)preview;                                                    /* name and text; off = only "New message" */
+ (void)setPreview:(BOOL)on;
+ (BOOL)sound;
+ (void)setSound:(BOOL)on;
+ (BOOL)reactions;                                                  /* notify reactions to our messages */
+ (void)setReactions:(BOOL)on;
@end
