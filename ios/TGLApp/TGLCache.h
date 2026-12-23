/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLCache: the encrypted chat cache on disk (core/tgl_cache.h around the snapshot of core/tgl_chats.h).
 *
 * Client thread only. The AES-256-GCM key is made by tgl_random and lives in the Keychain ("cache.key", "test.cache.key"
 * on the test environment), never next to the file. The file is in Library/Caches (rebuildable data: not backed up, and
 * iOS may drop it under storage pressure, which is harmless), one per environment, written atomically, protected until
 * the first unlock after boot, and explicitly excluded from iCloud and iTunes backups. Nothing is logged. */
#import <Foundation/Foundation.h>
#include "tgl_chats.h"
#include "tgl_stickers.h"

@interface TGLCache : NSObject
- (id)initWithStorage:(tgl_storage)storage testEnvironment:(BOOL)test;
/* Imports the file into the EMPTY store. 1: imported. 0: nothing to import (no file, store not empty, or a file that did
 * not open or import: it is deleted). -1: the key cannot be read right now (Keychain locked): the file stays, try later. */
- (int)loadInto:(tgl_chats *)chats userID:(int64_t)userID;
/* Exports, encrypts and writes. NO (and nothing written) when the key cannot be read or stored, or on any error. */
- (BOOL)saveFrom:(const tgl_chats *)chats userID:(int64_t)userID;
/* The cache key for TGLImages (any thread; it only reads the Keychain). 1: key in `key` (32 bytes). 0: none stored (nothing is
 * created here). -1: cannot be read right now. */
- (int)copyKeyInto:(uint8_t *)key;
/* The sealed address book state (core/tgl_book.h) lives next to it, sealed with the same key, one file per environment, same
 * protection. Raw bytes only: sealing is done by the core. */
- (NSData *)readBookFile;
- (BOOL)bookFileExists;       /* tells "no file" from "there, but not readable now" (device not unlocked yet) */
- (BOOL)writeBookFile:(NSData *)data;
- (void)removeBookFile;
/* The sticker lists (core/tgl_stickers.h), sealed with the same key in a file of their own. load: into an empty library; 1 imported,
 * 0 nothing to import, -1 the key cannot be read right now. */
- (int)loadStickers:(tgl_stickers *)stickers userID:(int64_t)userID;
- (BOOL)saveStickers:(const tgl_stickers *)stickers userID:(int64_t)userID;
/* Deletes the file and the key (logout, reset, logged out); also the address book and sticker files. */
- (void)deleteAll;
@end
