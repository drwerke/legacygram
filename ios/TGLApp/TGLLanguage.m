/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLLanguage.m */
#import "TGLLanguage.h"
#import <objc/runtime.h>

static NSString *const kOverrideKey = @"org.legacygram.language";
static NSString *const kMiss = @"\x01TGL-MISSING\x01";
static NSBundle *gOverride;       /* the lproj bundle of the chosen language, or nil: follow the system */
static NSBundle *gEnglish;        /* fallback for keys missing from the active language */
static NSString *gActive;

/* A subclass without instance variables: object_setClass() turns the main bundle into one of these. */
@interface TGLLanguageBundle : NSBundle
@end

@implementation TGLLanguageBundle
- (NSString *)localizedStringForKey:(NSString *)key value:(NSString *)value table:(NSString *)table
{
    NSString *s = gOverride ? [gOverride localizedStringForKey:key value:kMiss table:table]
                            : [super localizedStringForKey:key value:kMiss table:table];
    if ([s isEqualToString:kMiss] || ![s length]) {          /* missing or still empty in the template: English */
        s = gEnglish ? [gEnglish localizedStringForKey:key value:value table:table] : value;
        if (!s || [s isEqualToString:kMiss]) s = value ? value : key;
    }
    return s;
}
@end

@implementation TGLLanguage

+ (NSArray *)availableCodes
{
    NSMutableArray *codes = [NSMutableArray array];
    NSArray *files = [[NSFileManager defaultManager] contentsOfDirectoryAtPath:[[NSBundle mainBundle] bundlePath] error:NULL];
    for (NSString *f in files)
        if ([[f pathExtension] isEqualToString:@"lproj"] && ![[f stringByDeletingPathExtension] isEqualToString:@"Base"])
            [codes addObject:[f stringByDeletingPathExtension]];
    [codes sortUsingSelector:@selector(compare:)];
    return codes;
}

+ (NSString *)overrideCode
{
    NSString *c = [[NSUserDefaults standardUserDefaults] stringForKey:kOverrideKey];
    return [c length] && [[self availableCodes] containsObject:c] ? c : nil;
}

+ (void)setOverrideCode:(NSString *)code
{
    NSUserDefaults *d = [NSUserDefaults standardUserDefaults];
    if ([code length]) [d setObject:code forKey:kOverrideKey]; else [d removeObjectForKey:kOverrideKey];
    [d synchronize];
}

+ (void)install
{
    NSBundle *main = [NSBundle mainBundle];
    NSString *code = [self overrideCode], *path;
    if (!gEnglish) {
        path = [[main bundlePath] stringByAppendingPathComponent:@"en.lproj"];
        gEnglish = [NSBundle bundleWithPath:path];
    }
    path = code ? [[main bundlePath] stringByAppendingPathComponent:[code stringByAppendingPathExtension:@"lproj"]] : nil;
    gOverride = path ? [NSBundle bundleWithPath:path] : nil;
    if (![main isKindOfClass:[TGLLanguageBundle class]]) object_setClass(main, [TGLLanguageBundle class]);
    gActive = nil;
}

+ (NSString *)activeCode
{
    if (!gActive) {
        NSString *c = [self overrideCode];
        NSArray *pref = [[NSBundle mainBundle] preferredLocalizations];        /* firstObject is iOS 7 */
        if (!c && [pref count]) c = [pref objectAtIndex:0];
        gActive = [c length] ? c : @"en";
    }
    return gActive;
}

+ (NSString *)nativeNameForCode:(NSString *)code
{
    NSLocale *loc = [[NSLocale alloc] initWithLocaleIdentifier:[code stringByReplacingOccurrencesOfString:@"-" withString:@"_"]];
    NSString *n = [loc displayNameForKey:NSLocaleIdentifier value:[loc localeIdentifier]];
    if (![n length]) return code;
    return [[[n substringToIndex:1] uppercaseStringWithLocale:loc] stringByAppendingString:[n substringFromIndex:1]];
}

@end
