/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLPlural: plural-aware strings without stringsdict (iOS 6 has none). A message with a count is stored under
 * "<base>.zero|one|two|few|many|other" in Localizable.strings; the category comes from the CLDR rule of the language in use
 * (core/tgl_plural.c). A missing category falls back to ".other", then to English. Write every form with the count placeholder
 * (%ld) unless the language really has a special wording for exactly one. Stateless; any thread. */
#import <Foundation/Foundation.h>

@interface TGLPlural : NSObject
/* The format string for `count`; the caller applies stringWithFormat: with the count first, then any other arguments. */
+ (NSString *)formatForKey:(NSString *)base count:(NSInteger)count;
/* Convenience: the format applied to the count alone. */
+ (NSString *)stringForKey:(NSString *)base count:(NSInteger)count;
@end
