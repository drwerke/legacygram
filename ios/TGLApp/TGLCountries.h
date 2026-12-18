/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLCountries: static table of ISO country codes with calling codes, localized names (from NSLocale),
 * and phone number formatting helpers used by the login screens. */
#import <Foundation/Foundation.h>

@interface TGLCountry : NSObject
@property (nonatomic, readonly, copy) NSString *iso;     /* "IT" */
@property (nonatomic, readonly, copy) NSString *code;    /* calling code digits, "39" */
@property (nonatomic, readonly, copy) NSString *name;    /* localized */
@end

@interface TGLCountries : NSObject
/* Sorted by localized name. The pseudo-country "Test numbers" (999) is included only when includeTest is YES. */
+ (NSArray *)allCountriesIncludingTest:(BOOL)includeTest;
/* Country of the user's locale, or the United States. On the test server: the test pseudo-country (99966XYYYY numbers). */
+ (TGLCountry *)defaultCountryForTest:(BOOL)test;
/* Country for typed calling-code digits; keeps `current` when it already has that code. nil if none. */
+ (TGLCountry *)countryForCode:(NSString *)digits preferring:(TGLCountry *)current includeTest:(BOOL)includeTest;
/* Digits only. */
+ (NSString *)digitsOf:(NSString *)s;
/* "1234567890" -> "123 456 7890" (basic grouping while typing). */
+ (NSString *)groupedNumber:(NSString *)digits;
/* "391234567890" -> "+39 123 456 7890" for display. */
+ (NSString *)displayPhone:(NSString *)fullDigits;
@end
