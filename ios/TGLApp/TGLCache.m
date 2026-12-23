/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLCache.m */
#import "TGLCache.h"
#include "tgl_cache.h"
#include "tgl_crypto.h"
#include <stdlib.h>
#include <string.h>

@implementation TGLCache {
    tgl_storage _storage;
    BOOL _test;
    NSString *_path, *_bookPath;
    NSString *_stickerPath;
    const char *_keyName;
}

- (id)initWithStorage:(tgl_storage)storage testEnvironment:(BOOL)test
{
    self = [super init];
    if (self) {
        NSArray *dirs = NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES);
        NSString *base = [dirs count] ? [[dirs objectAtIndex:0] stringByAppendingPathComponent:@"org.legacygram"] : nil;
        /* Not in Caches: iOS may empty that folder, and without this file an upload could no longer be undone. */
        NSArray *sup = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
        NSString *keep = [sup count] ? [[sup objectAtIndex:0] stringByAppendingPathComponent:@"org.legacygram"] : nil;
        _storage = storage;
        _test = test;
        _keyName = test ? "test.cache.key" : "cache.key";
        _path = base ? [base stringByAppendingPathComponent:(test ? @"test-chats.lgc" : @"chats.lgc")] : nil;
        _bookPath = keep ? [keep stringByAppendingPathComponent:(test ? @"test-book.lgb" : @"book.lgb")] : nil;
        _stickerPath = _path ? [[_path stringByDeletingLastPathComponent] stringByAppendingPathComponent:(test ? @"test-stickers.lgc" : @"stickers.lgc")] : nil;
    }
    return self;
}

/* "legacygram.cache.v1|prod|<user id>": the file only opens for the same environment and account. */
- (NSString *)contextForUser:(int64_t)uid
{
    return [NSString stringWithFormat:@"legacygram.cache.v1|%@|%lld", _test ? @"test" : @"prod", (long long)uid];
}

/* 1 = key in `key`, 0 = no key stored, -1 = cannot be read now. */
- (int)readKey:(uint8_t *)key
{
    uint8_t b[64];
    size_t n = 0;
    int r = _storage.load ? _storage.load(_storage.ctx, _keyName, b, sizeof b, &n) : -1;
    if (r > 0 && n == TGL_CACHE_KEY_LEN) {
        memcpy(key, b, TGL_CACHE_KEY_LEN);
        r = 1;
    } else if (r > 0) {
        r = 0;                                   /* wrong size: treat as absent, a new key replaces it */
    }
    tgl_wipe(b, sizeof b);
    return r;
}

/* Reads the key, making and storing a new one when there is none. NO when it cannot be had or stored. */
- (BOOL)obtainKey:(uint8_t *)key
{
    int r = [self readKey:key];
    if (r > 0) return YES;
    if (r < 0 || !_storage.save) return NO;
    if (tgl_random(key, TGL_CACHE_KEY_LEN) != TGL_OK) return NO;
    if (!_storage.save(_storage.ctx, _keyName, key, TGL_CACHE_KEY_LEN)) {
        tgl_wipe(key, TGL_CACHE_KEY_LEN);
        return NO;
    }
    return YES;
}

- (int)copyKeyInto:(uint8_t *)key { return [self readKey:key]; }

- (void)removeFile
{
    if (_path) [[NSFileManager defaultManager] removeItemAtPath:_path error:NULL];
}

- (void)deleteAll
{
    [self removeFile];
    [self removeBookFile];                       /* the sealed address book state is useless without the key */
    if (_stickerPath) [[NSFileManager defaultManager] removeItemAtPath:_stickerPath error:NULL];
    if (_storage.remove) (void)_storage.remove(_storage.ctx, _keyName);
}

/* Atomic write, protected until first unlock, excluded from backups. */
- (BOOL)writeData:(NSData *)data toPath:(NSString *)path
{
    BOOL ok;
    NSString *dir = [path stringByDeletingLastPathComponent];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL];
    ok = [data writeToFile:path options:NSDataWritingAtomic | NSDataWritingFileProtectionCompleteUntilFirstUserAuthentication
                     error:NULL];
    if (ok) (void)[[NSURL fileURLWithPath:path] setResourceValue:[NSNumber numberWithBool:YES] forKey:NSURLIsExcludedFromBackupKey error:NULL];
    return ok;
}

- (NSData *)readBookFile { return _bookPath ? [NSData dataWithContentsOfFile:_bookPath options:0 error:NULL] : nil; }
- (BOOL)bookFileExists { return _bookPath && [[NSFileManager defaultManager] fileExistsAtPath:_bookPath]; }
- (BOOL)writeBookFile:(NSData *)data { return _bookPath && data && [self writeData:data toPath:_bookPath]; }
- (void)removeBookFile { if (_bookPath) [[NSFileManager defaultManager] removeItemAtPath:_bookPath error:NULL]; }

- (NSString *)stickerContextForUser:(int64_t)uid
{
    return [NSString stringWithFormat:@"legacygram.stickers.v1|%@|%lld", _test ? @"test" : @"prod", (long long)uid];
}

- (int)loadStickers:(tgl_stickers *)stickers userID:(int64_t)userID
{
    uint8_t key[TGL_CACHE_KEY_LEN];
    NSData *box;
    uint8_t *plain = NULL;
    size_t plainN = 0;
    int r, ok = 0;
    if (!stickers || userID <= 0 || !_stickerPath) return 0;
    box = [NSData dataWithContentsOfFile:_stickerPath options:0 error:NULL];
    if (!box) return 0;
    r = [self readKey:key];
    if (r < 0) return -1;
    if (r > 0 && tgl_cache_open(key, [[self stickerContextForUser:userID] UTF8String], (const uint8_t *)[box bytes], [box length],
                                &plain, &plainN) == TGL_OK && plain)
        ok = tgl_stickers_import(stickers, plain, plainN) == TGL_OK;
    if (plain) {
        tgl_wipe(plain, plainN);
        free(plain);
    }
    tgl_wipe(key, sizeof key);
    if (!ok) [[NSFileManager defaultManager] removeItemAtPath:_stickerPath error:NULL];
    return ok;
}

- (BOOL)saveStickers:(const tgl_stickers *)stickers userID:(int64_t)userID
{
    uint8_t key[TGL_CACHE_KEY_LEN];
    uint8_t *plain = NULL, *box = NULL;
    size_t plainN = 0, boxN = 0;
    BOOL ok = NO;
    if (!stickers || userID <= 0 || !_stickerPath) return NO;
    if (![self obtainKey:key]) return NO;
    if (tgl_stickers_export(stickers, &plain, &plainN) == TGL_OK && plain &&
        tgl_cache_seal(key, [[self stickerContextForUser:userID] UTF8String], plain, plainN, &box, &boxN) == TGL_OK && box)
        ok = [self writeData:[NSData dataWithBytesNoCopy:box length:boxN freeWhenDone:NO] toPath:_stickerPath];
    if (plain) {
        tgl_wipe(plain, plainN);
        free(plain);
    }
    if (box) free(box);
    tgl_wipe(key, sizeof key);
    return ok;
}

- (int)loadInto:(tgl_chats *)chats userID:(int64_t)userID
{
    uint8_t key[TGL_CACHE_KEY_LEN];
    NSData *box;
    uint8_t *plain = NULL;
    size_t plainN = 0;
    int r;
    BOOL ok = NO;
    if (!chats || userID <= 0 || !_path) return 0;
    if (tgl_chats_dialogs_loaded(chats) || tgl_chats_dialog_count(chats) || tgl_chats_contacts_loaded(chats)) return 0;
    box = [NSData dataWithContentsOfFile:_path options:0 error:NULL];
    if (!box) return 0;                                           /* no file: first launch or after an update */
    r = [self readKey:key];
    if (r < 0) return -1;                                         /* locked Keychain: keep the file, try later */
    if (r == 0) {                                                 /* the file is useless without its key */
        [self removeFile];
        return 0;
    }
    if (tgl_cache_open(key, [[self contextForUser:userID] UTF8String], (const uint8_t *)[box bytes], [box length],
                       &plain, &plainN) == TGL_OK && plain) {
        ok = tgl_chats_import(chats, plain, plainN) == TGL_OK;
    }
    if (plain) {
        tgl_wipe(plain, plainN);
        free(plain);
    }
    tgl_wipe(key, sizeof key);
    if (!ok) {
        tgl_chats_clear(chats);                                   /* a failed import must leave the store empty */
        [self removeFile];
    }
    return ok ? 1 : 0;
}

- (BOOL)saveFrom:(const tgl_chats *)chats userID:(int64_t)userID
{
    uint8_t key[TGL_CACHE_KEY_LEN];
    uint8_t *plain = NULL, *box = NULL;
    size_t plainN = 0, boxN = 0;
    BOOL ok = NO;
    if (!chats || userID <= 0 || !_path) return NO;
    if (![self obtainKey:key]) return NO;                         /* no key, no file */
    if (tgl_chats_export(chats, &plain, &plainN) == TGL_OK && plain) {
        if (tgl_cache_seal(key, [[self contextForUser:userID] UTF8String], plain, plainN, &box, &boxN) == TGL_OK && box) {
            NSData *data = [NSData dataWithBytesNoCopy:box length:boxN freeWhenDone:NO];
            ok = [self writeData:data toPath:_path];
        }
    }
    if (plain) {
        tgl_wipe(plain, plainN);
        free(plain);
    }
    if (box) free(box);                                           /* ciphertext: nothing to wipe */
    tgl_wipe(key, sizeof key);
    return ok;
}
@end
