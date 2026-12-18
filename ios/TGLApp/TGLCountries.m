/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLCountries.m: country table and phone formatting. Names come from NSLocale so they follow the UI language. */
#import "TGLCountries.h"

typedef struct { const char *iso, *code; } TGLCountryRow;

/* Calling codes of NANP territories include the area code (as in the official apps), so +1242 selects the Bahamas. */
static const TGLCountryRow kRows[] = {
    {"AD", "376"}, {"AE", "971"}, {"AF", "93"}, {"AG", "1268"}, {"AI", "1264"}, {"AL", "355"}, {"AM", "374"},
    {"AO", "244"}, {"AR", "54"}, {"AS", "1684"}, {"AT", "43"}, {"AU", "61"}, {"AW", "297"}, {"AZ", "994"},
    {"BA", "387"}, {"BB", "1246"}, {"BD", "880"}, {"BE", "32"}, {"BF", "226"}, {"BG", "359"}, {"BH", "973"},
    {"BI", "257"}, {"BJ", "229"}, {"BL", "590"}, {"BM", "1441"}, {"BN", "673"}, {"BO", "591"}, {"BQ", "599"},
    {"BR", "55"}, {"BS", "1242"}, {"BT", "975"}, {"BW", "267"}, {"BY", "375"}, {"BZ", "501"}, {"CA", "1"},
    {"CD", "243"}, {"CF", "236"}, {"CG", "242"}, {"CH", "41"}, {"CI", "225"}, {"CK", "682"}, {"CL", "56"},
    {"CM", "237"}, {"CN", "86"}, {"CO", "57"}, {"CR", "506"}, {"CU", "53"}, {"CV", "238"}, {"CW", "599"},
    {"CY", "357"}, {"CZ", "420"}, {"DE", "49"}, {"DJ", "253"}, {"DK", "45"}, {"DM", "1767"}, {"DO", "1809"},
    {"DZ", "213"}, {"EC", "593"}, {"EE", "372"}, {"EG", "20"}, {"ER", "291"}, {"ES", "34"}, {"ET", "251"},
    {"FI", "358"}, {"FJ", "679"}, {"FK", "500"}, {"FM", "691"}, {"FO", "298"}, {"FR", "33"}, {"GA", "241"},
    {"GB", "44"}, {"GD", "1473"}, {"GE", "995"}, {"GF", "594"}, {"GG", "44"}, {"GH", "233"}, {"GI", "350"},
    {"GL", "299"}, {"GM", "220"}, {"GN", "224"}, {"GP", "590"}, {"GQ", "240"}, {"GR", "30"}, {"GT", "502"},
    {"GU", "1671"}, {"GW", "245"}, {"GY", "592"}, {"HK", "852"}, {"HN", "504"}, {"HR", "385"}, {"HT", "509"},
    {"HU", "36"}, {"ID", "62"}, {"IE", "353"}, {"IL", "972"}, {"IM", "44"}, {"IN", "91"}, {"IO", "246"},
    {"IQ", "964"}, {"IR", "98"}, {"IS", "354"}, {"IT", "39"}, {"JE", "44"}, {"JM", "1876"}, {"JO", "962"},
    {"JP", "81"}, {"KE", "254"}, {"KG", "996"}, {"KH", "855"}, {"KI", "686"}, {"KM", "269"}, {"KN", "1869"},
    {"KP", "850"}, {"KR", "82"}, {"KW", "965"}, {"KY", "1345"}, {"KZ", "7"}, {"LA", "856"}, {"LB", "961"},
    {"LC", "1758"}, {"LI", "423"}, {"LK", "94"}, {"LR", "231"}, {"LS", "266"}, {"LT", "370"}, {"LU", "352"},
    {"LV", "371"}, {"LY", "218"}, {"MA", "212"}, {"MC", "377"}, {"MD", "373"}, {"ME", "382"}, {"MF", "590"},
    {"MG", "261"}, {"MH", "692"}, {"MK", "389"}, {"ML", "223"}, {"MM", "95"}, {"MN", "976"}, {"MO", "853"},
    {"MP", "1670"}, {"MQ", "596"}, {"MR", "222"}, {"MS", "1664"}, {"MT", "356"}, {"MU", "230"}, {"MV", "960"},
    {"MW", "265"}, {"MX", "52"}, {"MY", "60"}, {"MZ", "258"}, {"NA", "264"}, {"NC", "687"}, {"NE", "227"},
    {"NG", "234"}, {"NI", "505"}, {"NL", "31"}, {"NO", "47"}, {"NP", "977"}, {"NR", "674"}, {"NU", "683"},
    {"NZ", "64"}, {"OM", "968"}, {"PA", "507"}, {"PE", "51"}, {"PF", "689"}, {"PG", "675"}, {"PH", "63"},
    {"PK", "92"}, {"PL", "48"}, {"PM", "508"}, {"PR", "1787"}, {"PS", "970"}, {"PT", "351"}, {"PW", "680"},
    {"PY", "595"}, {"QA", "974"}, {"RE", "262"}, {"RO", "40"}, {"RS", "381"}, {"RU", "7"}, {"RW", "250"},
    {"SA", "966"}, {"SB", "677"}, {"SC", "248"}, {"SD", "249"}, {"SE", "46"}, {"SG", "65"}, {"SH", "290"},
    {"SI", "386"}, {"SK", "421"}, {"SL", "232"}, {"SM", "378"}, {"SN", "221"}, {"SO", "252"}, {"SR", "597"},
    {"SS", "211"}, {"ST", "239"}, {"SV", "503"}, {"SX", "1721"}, {"SY", "963"}, {"SZ", "268"}, {"TC", "1649"},
    {"TD", "235"}, {"TG", "228"}, {"TH", "66"}, {"TJ", "992"}, {"TK", "690"}, {"TL", "670"}, {"TM", "993"},
    {"TN", "216"}, {"TO", "676"}, {"TR", "90"}, {"TT", "1868"}, {"TV", "688"}, {"TW", "886"}, {"TZ", "255"},
    {"UA", "380"}, {"UG", "256"}, {"US", "1"}, {"UY", "598"}, {"UZ", "998"}, {"VA", "379"}, {"VC", "1784"},
    {"VE", "58"}, {"VG", "1284"}, {"VI", "1340"}, {"VN", "84"}, {"VU", "678"}, {"WF", "681"}, {"WS", "685"},
    {"XK", "383"}, {"YE", "967"}, {"YT", "262"}, {"ZA", "27"}, {"ZM", "260"}, {"ZW", "263"},
};
#define TGL_TEST_ISO "ZZ"          /* pseudo-country for the test DC numbers 99966XYYYY */

@interface TGLCountry ()
- (id)initWithISO:(NSString *)iso code:(NSString *)code name:(NSString *)name;
@end

@implementation TGLCountry
@synthesize iso = _iso, code = _code, name = _name;
- (id)initWithISO:(NSString *)iso code:(NSString *)code name:(NSString *)name
{
    self = [super init];
    if (self) { _iso = [iso copy]; _code = [code copy]; _name = [name copy]; }
    return self;
}
@end

@implementation TGLCountries

+ (NSArray *)allCountriesIncludingTest:(BOOL)includeTest
{
    static NSArray *cache;
    static NSString *cacheLang;
    NSLocale *loc = [NSLocale currentLocale];
    NSArray *langs = [NSLocale preferredLanguages];
    NSString *lang = [langs count] ? [langs objectAtIndex:0] : nil;
    NSMutableArray *all;
    size_t i;

    if (!cache || ![cacheLang isEqualToString:lang ? lang : @""]) {
        all = [NSMutableArray array];
        for (i = 0; i < sizeof kRows / sizeof kRows[0]; i++) {
            NSString *iso = [NSString stringWithUTF8String:kRows[i].iso];
            NSString *name = [loc displayNameForKey:NSLocaleCountryCode value:iso];
            [all addObject:[[TGLCountry alloc] initWithISO:iso code:[NSString stringWithUTF8String:kRows[i].code]
                                                      name:[name length] ? name : iso]];
        }
        [all sortUsingComparator:^NSComparisonResult(TGLCountry *a, TGLCountry *b) {
            return [[a name] compare:[b name] options:NSCaseInsensitiveSearch | NSDiacriticInsensitiveSearch
                               range:NSMakeRange(0, [[a name] length]) locale:[NSLocale currentLocale]];
        }];
        cache = all;
        cacheLang = lang ? [lang copy] : @"";
    }
    if (!includeTest) return cache;
    all = [cache mutableCopy];
    [all insertObject:[[TGLCountry alloc] initWithISO:@TGL_TEST_ISO code:@"999"
                                                 name:NSLocalizedString(@"country.test", nil)] atIndex:0];
    return all;
}

+ (TGLCountry *)defaultCountryForTest:(BOOL)test
{
    if (test) return [[self allCountriesIncludingTest:YES] objectAtIndex:0];
    NSString *iso = [[NSLocale currentLocale] objectForKey:NSLocaleCountryCode];
    TGLCountry *us = nil;
    for (TGLCountry *c in [self allCountriesIncludingTest:NO]) {
        if (iso && [[c iso] isEqualToString:iso]) return c;
        if ([[c iso] isEqualToString:@"US"]) us = c;
    }
    return us;
}

+ (TGLCountry *)countryForCode:(NSString *)digits preferring:(TGLCountry *)current includeTest:(BOOL)includeTest
{
    TGLCountry *found = nil;
    if (![digits length]) return nil;
    if (current && [[current code] isEqualToString:digits]) return current;
    for (TGLCountry *c in [self allCountriesIncludingTest:includeTest]) {
        if ([[c code] isEqualToString:digits]) { found = c; break; }
    }
    /* Prefer the main country of a shared code (+1 -> US, +7 -> RU, +44 -> GB). */
    if ([digits isEqualToString:@"1"]) { for (TGLCountry *c in [self allCountriesIncludingTest:NO]) if ([[c iso] isEqualToString:@"US"]) return c; }
    if ([digits isEqualToString:@"7"]) { for (TGLCountry *c in [self allCountriesIncludingTest:NO]) if ([[c iso] isEqualToString:@"RU"]) return c; }
    if ([digits isEqualToString:@"44"]) { for (TGLCountry *c in [self allCountriesIncludingTest:NO]) if ([[c iso] isEqualToString:@"GB"]) return c; }
    return found;
}

+ (NSString *)digitsOf:(NSString *)s
{
    NSMutableString *out = [NSMutableString string];
    NSUInteger i, n = [s length];
    for (i = 0; i < n; i++) {
        unichar ch = [s characterAtIndex:i];
        if (ch >= '0' && ch <= '9') [out appendFormat:@"%C", ch];
    }
    return out;
}

+ (NSString *)groupedNumber:(NSString *)digits
{
    static const int groups[] = {3, 3, 4, 4, 4};
    NSMutableString *out = [NSMutableString string];
    NSUInteger i = 0, n = [digits length];
    int g = 0;
    while (i < n) {
        NSUInteger len = g < 5 ? (NSUInteger)groups[g] : 4;
        if (len > n - i) len = n - i;
        if ([out length]) [out appendString:@" "];
        [out appendString:[digits substringWithRange:NSMakeRange(i, len)]];
        i += len;
        g++;
    }
    return out;
}

+ (NSString *)displayPhone:(NSString *)fullDigits
{
    NSString *d = [self digitsOf:fullDigits];
    NSUInteger len;
    for (len = 4; len >= 1; len--) {       /* longest calling code that matches */
        if ([d length] > len) {
            NSString *prefix = [d substringToIndex:len];
            for (TGLCountry *c in [self allCountriesIncludingTest:YES]) {
                if ([[c code] isEqualToString:prefix])
                    return [NSString stringWithFormat:@"+%@ %@", prefix, [self groupedNumber:[d substringFromIndex:len]]];
            }
        }
    }
    return [@"+" stringByAppendingString:d];
}

@end
