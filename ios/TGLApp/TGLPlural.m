/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLPlural.m */
#import "TGLPlural.h"
#import "TGLLanguage.h"
#include "tgl_plural.h"

@implementation TGLPlural

+ (NSString *)formatForKey:(NSString *)base count:(NSInteger)count
{
    static NSString *const miss = @"\x01TGL-MISSING\x01";
    NSBundle *b = [NSBundle mainBundle];
    NSString *cat = [NSString stringWithUTF8String:tgl_plural_name(tgl_plural_category([[TGLLanguage activeCode] UTF8String], (long)count))];
    NSString *s = [b localizedStringForKey:[NSString stringWithFormat:@"%@.%@", base, cat] value:miss table:nil];
    if ([s isEqualToString:miss] || ![s length]) s = [b localizedStringForKey:[base stringByAppendingString:@".other"] value:miss table:nil];
    return [s isEqualToString:miss] ? base : s;
}

+ (NSString *)stringForKey:(NSString *)base count:(NSInteger)count
{
    return [NSString stringWithFormat:[self formatForKey:base count:count], (long)count];
}

@end
