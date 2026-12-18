/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLErrorText: turns TGLClient errors into short, human-readable, localized messages. Stateless; main thread (it reads the localized bundle). */
#import <Foundation/Foundation.h>

@interface TGLErrorText : NSObject
/* Message for an alert. Unknown server codes are shown raw so they can be reported. */
+ (NSString *)messageForError:(NSError *)error;
/* YES for errors the root controller already explains with its own alert (logged out, key rejected, api keys refused). */
+ (BOOL)isHandledGlobally:(NSError *)error;
/* The text for one server error name (CHAT_SEND_PHOTOS_FORBIDDEN, PHOTO_INVALID_DIMENSIONS, ...). */
+ (NSString *)messageForRPC:(NSString *)name;
@end
