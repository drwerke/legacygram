/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLChatsExtras.h: what the screens need from TGLMessage beyond TGLChats.h. */
#import "TGLChats.h"

@interface TGLMessage (TGLExtras)
@property (nonatomic, readonly) NSTimeInterval timestamp;         /* seconds since 1970 */
@end

/* Posted on the main thread when title, status or write permission of the open chat changed (TGLChats.openInfo). */
extern NSString *const TGLChatsOpenInfoDidChangeNotification;
