/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLApiKeys: where the Telegram api_id / api_hash pair comes from, and how it is stored.
 *
 * Telegram requires every app to identify itself with a pair. This app does not ship anybody's: the user enters their own
 * (created for free at my.telegram.org). Sources, in this order:
 *   1. the pair saved in the Keychain (item "api.keys", same accessibility as the login keys);
 *   2. the pair compiled in from TGLSecrets.h (personal builds only; absent in `make release`);
 *   3. none: the first screen asks for it before anything connects.
 * The pair is common to the public and the test server. Nothing here logs, prints or keeps a copy of the hash: callers hold it
 * in C buffers and wipe them. Safe from any thread. */
#import <Foundation/Foundation.h>
#include "tgl_client.h"

typedef NS_ENUM(NSInteger, TGLApiKeySource) {
    TGLApiKeySourceNone = 0,        /* no pair anywhere: ask the user */
    TGLApiKeySourceStored,          /* the user's own pair, from the Keychain */
    TGLApiKeySourceEmbedded,        /* compiled in (personal build) */
    TGLApiKeySourceUnavailable      /* the Keychain cannot be read now (locked after a reboot): NOT "none"; try again later */
};

@interface TGLApiKeys : NSObject
/* YES when this binary was built with a TGLSecrets.h holding a usable pair. */
+ (BOOL)hasEmbedded;
/* The pair to use. hash must have room for TGL_API_HASH_LEN + 1 bytes; the caller wipes it. Nothing is written for
 * None / Unavailable. */
+ (TGLApiKeySource)resolveAPIID:(int *)apiID hash:(char *)hash;
/* Where the pair in use comes from, for the settings row (reads the Keychain). */
+ (TGLApiKeySource)currentSource;
/* The api_id of the pair in use (stored, else built in), 0 when unknown: only to fill the field of the keys screen. */
+ (int)currentAPIID;
/* Last 4 characters of the STORED hash, nil if none: the only part of it that is ever shown again. */
+ (NSString *)storedHashSuffix;
/* Keychain write; YES on success. The hash is a NUL-terminated C string (not retained). */
+ (BOOL)saveAPIID:(int)apiID hash:(const char *)hash;
/* Deletes the stored pair ("Reset"; the built-in pair, if any, is used again). YES also when there was none. */
+ (BOOL)removeStored;

/* Cleans what the user typed or pasted: removes spaces, tabs and line breaks anywhere, lower-cases (a hash is hex). */
+ (NSString *)cleanedText:(NSString *)raw;
/* Local validation. Returns a localized message for the user, or nil when the pair is well formed; then *apiID is set. */
+ (NSString *)validateIDText:(NSString *)idText hashText:(NSString *)hashText apiID:(int *)apiID;
@end
