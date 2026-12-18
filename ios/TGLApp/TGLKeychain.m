/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLKeychain.m: tgl_storage implemented on SecItem*. load() distinguishes "absent" (0) from "cannot read" (<0,
 * e.g. errSecInteractionNotAllowed while the device is locked after a reboot) so the core never mistakes a
 * temporary failure for a missing session. */
#import "TGLKeychain.h"
#import <Security/Security.h>
#include "tgl_common.h"
#include <string.h>

static NSString *const kTGLKeychainService = @"org.legacygram.app";

static NSMutableDictionary *TGLQuery(const char *name)
{
    NSMutableDictionary *q = [NSMutableDictionary dictionary];
    NSString *account = name ? [NSString stringWithUTF8String:name] : nil;
    if (!account) return nil;
    [q setObject:(__bridge id)kSecClassGenericPassword forKey:(__bridge id)kSecClass];
    [q setObject:kTGLKeychainService forKey:(__bridge id)kSecAttrService];
    [q setObject:account forKey:(__bridge id)kSecAttrAccount];
    return q;
}

static int kc_load(void *ctx, const char *name, uint8_t *buf, size_t cap, size_t *n)
{
    NSMutableDictionary *q = TGLQuery(name);
    CFTypeRef result = NULL;
    OSStatus st;
    NSData *data;
    int rc = -1;

    (void)ctx;
    if (!q || !buf || !n) return -1;
    [q setObject:(__bridge id)kCFBooleanTrue forKey:(__bridge id)kSecReturnData];
    [q setObject:(__bridge id)kSecMatchLimitOne forKey:(__bridge id)kSecMatchLimit];
    st = SecItemCopyMatching((__bridge CFDictionaryRef)q, &result);
    if (st == errSecItemNotFound) return 0;
    if (st != errSecSuccess || result == NULL) return -1;     /* includes errSecInteractionNotAllowed */
    data = CFBridgingRelease(result);
    if ([data length] <= cap) {
        memcpy(buf, [data bytes], [data length]);
        *n = [data length];
        rc = 1;
    }
    /* Best effort: the returned CFData is our private copy; overwrite it before it is released. */
    if ([data length]) tgl_wipe((void *)[data bytes], [data length]);
    return rc;
}

static int kc_save(void *ctx, const char *name, const uint8_t *buf, size_t n)
{
    NSMutableDictionary *q = TGLQuery(name);
    NSMutableData *data;
    NSMutableDictionary *attrs, *add;
    OSStatus st;

    (void)ctx;
    if (!q || (!buf && n)) return 0;
    data = [NSMutableData dataWithBytes:buf length:n];
    attrs = [NSMutableDictionary dictionary];
    [attrs setObject:data forKey:(__bridge id)kSecValueData];
    [attrs setObject:(__bridge id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly forKey:(__bridge id)kSecAttrAccessible];
    add = [q mutableCopy];
    [add addEntriesFromDictionary:attrs];
    st = SecItemAdd((__bridge CFDictionaryRef)add, NULL);
    if (st == errSecDuplicateItem)
        st = SecItemUpdate((__bridge CFDictionaryRef)q, (__bridge CFDictionaryRef)attrs);
    if ([data length]) tgl_wipe([data mutableBytes], [data length]);
    return st == errSecSuccess ? 1 : 0;
}

static int kc_remove(void *ctx, const char *name)
{
    NSMutableDictionary *q = TGLQuery(name);
    OSStatus st;
    (void)ctx;
    if (!q) return 0;
    st = SecItemDelete((__bridge CFDictionaryRef)q);
    return (st == errSecSuccess || st == errSecItemNotFound) ? 1 : 0;
}

@implementation TGLKeychain
+ (tgl_storage)storage
{
    tgl_storage s;
    s.ctx = NULL;
    s.load = kc_load;
    s.save = kc_save;
    s.remove = kc_remove;
    return s;
}
@end
