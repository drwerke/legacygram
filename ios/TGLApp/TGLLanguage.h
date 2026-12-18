/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLLanguage: the language of the interface. iOS 6 follows the system language list, so the app adds two things on top:
 *  - a language override (Settings > Language), kept in NSUserDefaults and applied at launch by swapping the class of
 *    the main bundle (the standard "bundle swap": NSLocalizedString goes through -localizedStringForKey:value:table:);
 *  - a per-key fallback to English, so a partly translated language never shows raw keys.
 * Dates, numbers and country names keep following the system locale, not the override. Main thread (the lookup itself is safe from any thread once set up). */
#import <Foundation/Foundation.h>

@interface TGLLanguage : NSObject
/* Call once, first thing in main() / application:didFinishLaunching, before any string is looked up. */
+ (void)install;
/* Languages bundled in the app (lproj names, "Base" excluded), sorted. */
+ (NSArray *)availableCodes;
/* Saved choice: an lproj code, or nil for "System". Takes effect at the next launch. */
+ (NSString *)overrideCode;
+ (void)setOverrideCode:(NSString *)code;
/* The language the interface really uses now: the override, else the best bundled match for the system list. Never nil. */
+ (NSString *)activeCode;
/* Name of a language written in that language ("Italiano", "Deutsch"), first letter capitalised. */
+ (NSString *)nativeNameForCode:(NSString *)code;
@end
