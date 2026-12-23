/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLFormat: locale-aware dates for the chat screens. Main thread only (NSDateFormatter is not thread safe). */
#import <Foundation/Foundation.h>

@interface TGLFormat : NSObject
/* Chat list: time today, short weekday within the last week, otherwise short date. */
+ (NSString *)dialogDate:(NSTimeInterval)timestamp;
/* Inside a bubble: short time. */
+ (NSString *)messageTime:(NSTimeInterval)timestamp;
/* When a message was read: "today 14:05", "yesterday 14:05", otherwise short date and time. */
+ (NSString *)readDate:(NSTimeInterval)timestamp;
/* Day separator: "December 16", with the year when it is not the current one. */
+ (NSString *)dayTitle:(NSTimeInterval)timestamp;
/* Local calendar day of a timestamp as an integer (equal for the same day); used to group messages. */
+ (NSInteger)dayNumber:(NSTimeInterval)timestamp;
/* Presence of a user, localized: "online", "last seen just now / 5 minutes ago / today at 14:20 / yesterday at 14:20 / 12/03/13",
 * "last seen recently", "within a week", "within a month", "a long time ago". `kind` is tgl_user_status (0 unknown, 1 online,
 * 2 offline, 3 recently, 4 week, 5 month); wasOnline is a unix time, used for offline only. Cheap: call it again as time passes. */
+ (NSString *)statusTextForKind:(NSInteger)kind wasOnline:(NSTimeInterval)wasOnline;
@end
