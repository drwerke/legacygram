/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLApiKeys.m */
#import "TGLApiKeys.h"
#import "TGLKeychain.h"
#include "tgl_common.h"
#include <string.h>

/* The build flavour is proved by markers, not by looking at the values: `make release` checks that a release binary carries the
 * "no embedded keys" marker and not the "embedded keys" one (see ios/tools/check_release.py). The marker strings contain no
 * secret and are referenced from code so that dead stripping cannot remove them. */
#if !defined(TGL_NO_EMBEDDED_KEYS) && defined(__has_include)
#  if __has_include("TGLSecrets.h")
#    include "TGLSecrets.h"      /* the user's own credentials: TGL_API_ID, TGL_API_HASH. Never printed. */
#    define TGL_EMBEDDED_COMPILED 1
#    ifndef TGL_API_ID
#      define TGL_API_ID 0
#    endif
#    ifndef TGL_API_HASH
#      define TGL_API_HASH ""
#    endif
#  endif
#endif
#ifdef TGL_EMBEDDED_COMPILED
const char TGLBuildMarker[] __attribute__((used)) = "LGRAM-BUILD-MARK:embedded-keys-compiled";
#elif defined(TGL_NO_EMBEDDED_KEYS)
const char TGLBuildMarker[] __attribute__((used)) = "LGRAM-BUILD-MARK:no-embedded-keys";
#else
const char TGLBuildMarker[] __attribute__((used)) = "LGRAM-BUILD-MARK:none";
#endif

static const char kTGLKeysItem[] = "api.keys";     /* common to both servers: no "test." prefix */
#define TGL_KEYS_BLOB 36                           /* 4 bytes big-endian api_id + 32 characters of hash */

/* 1 and fills the output when a pair is compiled in and well formed; the hash buffer holds TGL_API_HASH_LEN + 1 bytes. */
static int TGLEmbeddedPair(int *apiID, char *hash)
{
#ifdef TGL_EMBEDDED_COMPILED
    int i = (int)(TGL_API_ID);
    const char *h = TGL_API_HASH;
    if (!tgl_api_pair_valid(i, h)) return 0;
    if (apiID) *apiID = i;
    if (hash) memcpy(hash, h, TGL_API_HASH_LEN + 1);
    return 1;
#else
    (void)apiID; (void)hash;
    return 0;
#endif
}

/* 1 stored and well formed; 0 not stored (or not a pair: garbage is never used, and only replaced when the user saves);
 * -1 the Keychain cannot be read now. */
static int TGLStoredPair(int *apiID, char *hash)
{
    tgl_storage st = [TGLKeychain storage];
    uint8_t blob[512];                              /* roomy on purpose: an oversized item must read as garbage, not as "unreadable" */
    size_t n = 0;
    int rc = st.load(st.ctx, kTGLKeysItem, blob, sizeof blob, &n), ok = 0;
    if (rc < 0) return -1;
    if (rc == 1 && n == TGL_KEYS_BLOB) {
        char h[TGL_API_HASH_LEN + 1];
        int i = (int)(((uint32_t)blob[0] << 24) | ((uint32_t)blob[1] << 16) | ((uint32_t)blob[2] << 8) | blob[3]);
        memcpy(h, blob + 4, TGL_API_HASH_LEN);
        h[TGL_API_HASH_LEN] = 0;
        if (tgl_api_pair_valid(i, h)) {
            if (apiID) *apiID = i;
            if (hash) memcpy(hash, h, sizeof h);
            ok = 1;
        }
        tgl_wipe(h, sizeof h);
    }
    tgl_wipe(blob, sizeof blob);
    return ok;
}

@implementation TGLApiKeys

+ (BOOL)hasEmbedded
{
    char h[TGL_API_HASH_LEN + 1];
    int i = 0, r = TGLEmbeddedPair(&i, h);
    tgl_wipe(h, sizeof h);
    return r && TGLBuildMarker[0] != 0;
}

+ (TGLApiKeySource)resolveAPIID:(int *)apiID hash:(char *)hash
{
    int r = TGLStoredPair(apiID, hash);
    if (r < 0) return TGLApiKeySourceUnavailable;
    if (r == 1) return TGLApiKeySourceStored;
    return TGLEmbeddedPair(apiID, hash) ? TGLApiKeySourceEmbedded : TGLApiKeySourceNone;
}

+ (TGLApiKeySource)currentSource
{
    char h[TGL_API_HASH_LEN + 1];
    int i = 0;
    TGLApiKeySource s = [self resolveAPIID:&i hash:h];
    tgl_wipe(h, sizeof h);
    return s;
}

+ (int)currentAPIID
{
    char h[TGL_API_HASH_LEN + 1];
    int i = 0;
    TGLApiKeySource s = [self resolveAPIID:&i hash:h];
    tgl_wipe(h, sizeof h);
    return (s == TGLApiKeySourceStored || s == TGLApiKeySourceEmbedded) ? i : 0;
}

+ (NSString *)storedHashSuffix
{
    char h[TGL_API_HASH_LEN + 1];
    int i = 0;
    NSString *r = nil;
    if (TGLStoredPair(&i, h) == 1) r = [NSString stringWithUTF8String:h + TGL_API_HASH_LEN - 4];
    tgl_wipe(h, sizeof h);
    return r;
}

+ (BOOL)saveAPIID:(int)apiID hash:(const char *)hash
{
    tgl_storage st = [TGLKeychain storage];
    uint8_t blob[TGL_KEYS_BLOB];
    int ok;
    if (!tgl_api_pair_valid(apiID, hash)) return NO;
    blob[0] = (uint8_t)((uint32_t)apiID >> 24); blob[1] = (uint8_t)((uint32_t)apiID >> 16);
    blob[2] = (uint8_t)((uint32_t)apiID >> 8);  blob[3] = (uint8_t)apiID;
    memcpy(blob + 4, hash, TGL_API_HASH_LEN);
    ok = st.save(st.ctx, kTGLKeysItem, blob, sizeof blob);
    tgl_wipe(blob, sizeof blob);
    return ok == 1;
}

+ (BOOL)removeStored
{
    tgl_storage st = [TGLKeychain storage];
    return st.remove(st.ctx, kTGLKeysItem) == 1;
}

+ (NSString *)cleanedText:(NSString *)raw
{
    NSMutableString *s = [NSMutableString string];
    NSCharacterSet *ws = [NSCharacterSet whitespaceAndNewlineCharacterSet];
    NSUInteger i, n = [raw length];
    for (i = 0; i < n; i++) {
        unichar ch = [raw characterAtIndex:i];
        if (![ws characterIsMember:ch] && ch != 0x200B && ch != 0xFEFF && ch != 0x00A0)    /* zero-width and no-break spaces from a paste */
            [s appendFormat:@"%C", ch];
    }
    return [s lowercaseString];
}

+ (NSString *)validateIDText:(NSString *)idText hashText:(NSString *)hashText apiID:(int *)apiID
{
    NSString *i = [self cleanedText:idText], *h = [self cleanedText:hashText];
    NSUInteger k;
    long long v = 0;
    if (![i length]) return NSLocalizedString(@"keys.err.id_empty", nil);
    if ([i length] > 10) return NSLocalizedString(@"keys.err.id_digits", nil);
    for (k = 0; k < [i length]; k++) {
        unichar ch = [i characterAtIndex:k];
        if (ch < '0' || ch > '9') return NSLocalizedString(@"keys.err.id_digits", nil);
        v = v * 10 + (ch - '0');
    }
    if (v <= 0 || v > 2147483647LL) return NSLocalizedString(@"keys.err.id_digits", nil);
    if (![h length]) return NSLocalizedString(@"keys.err.hash_empty", nil);
    if ([h length] != TGL_API_HASH_LEN)
        return [NSString stringWithFormat:NSLocalizedString(@"keys.err.hash_length", nil), (long)[h length], (long)TGL_API_HASH_LEN];
    for (k = 0; k < [h length]; k++) {
        unichar ch = [h characterAtIndex:k];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return NSLocalizedString(@"keys.err.hash_hex", nil);
    }
    if (apiID) *apiID = (int)v;
    return nil;
}

@end
