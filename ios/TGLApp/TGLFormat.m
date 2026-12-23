/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLFormat.m */
#import "TGLFormat.h"
#import "TGLPlural.h"

static NSDateFormatter *gTime, *gWeekday, *gShortDate, *gDay, *gDayYear;

static void TGLFormatReset(void)
{
    gTime = gWeekday = gShortDate = gDay = gDayYear = nil;
}

@implementation TGLFormat

+ (void)initialize
{
    if (self != [TGLFormat class]) return;
    [[NSNotificationCenter defaultCenter] addObserverForName:NSCurrentLocaleDidChangeNotification object:nil
                                                       queue:[NSOperationQueue mainQueue]
                                                  usingBlock:^(NSNotification *n) { TGLFormatReset(); }];
    [[NSNotificationCenter defaultCenter] addObserverForName:NSSystemTimeZoneDidChangeNotification object:nil
                                                       queue:[NSOperationQueue mainQueue]
                                                  usingBlock:^(NSNotification *n) { [NSTimeZone resetSystemTimeZone]; TGLFormatReset(); }];
}

+ (NSDateFormatter *)formatterWithTemplate:(NSString *)tmpl
{
    NSDateFormatter *f = [[NSDateFormatter alloc] init];
    [f setLocale:[NSLocale currentLocale]];
    [f setDateFormat:[NSDateFormatter dateFormatFromTemplate:tmpl options:0 locale:[NSLocale currentLocale]]];
    return f;
}

+ (NSInteger)dayNumber:(NSTimeInterval)ts
{
    NSTimeZone *tz = [NSTimeZone localTimeZone];
    NSTimeInterval local = ts + [tz secondsFromGMTForDate:[NSDate dateWithTimeIntervalSince1970:ts]];
    return (NSInteger)floor(local / 86400.0);
}

+ (NSString *)dialogDate:(NSTimeInterval)ts
{
    NSInteger today = [self dayNumber:[[NSDate date] timeIntervalSince1970]];
    NSInteger day = [self dayNumber:ts];
    NSDate *d = [NSDate dateWithTimeIntervalSince1970:ts];
    if (day == today) return [self messageTime:ts];
    if (day < today && today - day < 7) {
        if (!gWeekday) gWeekday = [self formatterWithTemplate:@"EEE"];
        return [gWeekday stringFromDate:d];
    }
    if (!gShortDate) {
        gShortDate = [[NSDateFormatter alloc] init];
        [gShortDate setLocale:[NSLocale currentLocale]];
        [gShortDate setDateStyle:NSDateFormatterShortStyle];
        [gShortDate setTimeStyle:NSDateFormatterNoStyle];
    }
    return [gShortDate stringFromDate:d];
}

+ (NSString *)readDate:(NSTimeInterval)ts
{
    NSInteger today = [self dayNumber:[[NSDate date] timeIntervalSince1970]];
    NSInteger day = [self dayNumber:ts];
    if (day == today) return [NSString stringWithFormat:NSLocalizedString(@"seen.time.today", nil), [self messageTime:ts]];
    if (day == today - 1) return [NSString stringWithFormat:NSLocalizedString(@"seen.time.yesterday", nil), [self messageTime:ts]];
    if (!gShortDate) {
        gShortDate = [[NSDateFormatter alloc] init];
        [gShortDate setLocale:[NSLocale currentLocale]];
        [gShortDate setDateStyle:NSDateFormatterShortStyle];
        [gShortDate setTimeStyle:NSDateFormatterNoStyle];
    }
    return [NSString stringWithFormat:@"%@ %@", [gShortDate stringFromDate:[NSDate dateWithTimeIntervalSince1970:ts]], [self messageTime:ts]];
}

+ (NSString *)messageTime:(NSTimeInterval)ts
{
    if (!gTime) {
        gTime = [[NSDateFormatter alloc] init];
        [gTime setLocale:[NSLocale currentLocale]];
        [gTime setDateStyle:NSDateFormatterNoStyle];
        [gTime setTimeStyle:NSDateFormatterShortStyle];
    }
    return [gTime stringFromDate:[NSDate dateWithTimeIntervalSince1970:ts]];
}

+ (NSString *)dayTitle:(NSTimeInterval)ts
{
    NSDate *d = [NSDate dateWithTimeIntervalSince1970:ts];
    NSCalendar *cal = [NSCalendar currentCalendar];
    NSDateComponents *now = [cal components:NSYearCalendarUnit fromDate:[NSDate date]];
    NSDateComponents *then = [cal components:NSYearCalendarUnit fromDate:d];
    if ([now year] == [then year]) {
        if (!gDay) gDay = [self formatterWithTemplate:@"MMMMd"];
        return [gDay stringFromDate:d];
    }
    if (!gDayYear) gDayYear = [self formatterWithTemplate:@"MMMMdy"];
    return [gDayYear stringFromDate:d];
}


+ (NSString *)statusTextForKind:(NSInteger)kind wasOnline:(NSTimeInterval)t
{
    NSTimeInterval now = [[NSDate date] timeIntervalSince1970], diff = now - t;
    NSInteger today, day;
    switch (kind) {
    case 1: return NSLocalizedString(@"status.online", nil);
    case 3: return NSLocalizedString(@"status.recently", nil);
    case 4: return NSLocalizedString(@"status.week", nil);
    case 5: return NSLocalizedString(@"status.month", nil);
    case 2: break;
    default: return NSLocalizedString(@"status.unknown", nil);
    }
    if (t <= 0) return NSLocalizedString(@"status.unknown", nil);
    if (diff < 60) return NSLocalizedString(@"status.now", nil);
    if (diff < 3600) {
        long m = (long)(diff / 60);
        return [TGLPlural stringForKey:@"status.min.count" count:(NSInteger)m];
    }
    today = [self dayNumber:now];
    day = [self dayNumber:t];
    if (day == today) return [NSString stringWithFormat:NSLocalizedString(@"status.today", nil), [self messageTime:t]];
    if (day == today - 1) return [NSString stringWithFormat:NSLocalizedString(@"status.yesterday", nil), [self messageTime:t]];
    if (!gShortDate) {
        gShortDate = [[NSDateFormatter alloc] init];
        [gShortDate setLocale:[NSLocale currentLocale]];
        [gShortDate setDateStyle:NSDateFormatterShortStyle];
        [gShortDate setTimeStyle:NSDateFormatterNoStyle];
    }
    return [NSString stringWithFormat:NSLocalizedString(@"status.date", nil), [gShortDate stringFromDate:[NSDate dateWithTimeIntervalSince1970:t]]];
}

@end
