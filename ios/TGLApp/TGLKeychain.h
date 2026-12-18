/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLKeychain: generic named-blob store in the iOS Keychain, exposed to the C core as a tgl_storage.
 * Items are kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly (no iCloud, no backup restore to another device),
 * service org.legacygram.app, one item per blob name. Safe from any thread. Blob contents are never logged. */
#import <Foundation/Foundation.h>
#include "tgl_client.h"

@interface TGLKeychain : NSObject
/* Storage callbacks for tgl_client_config.storage (ctx unused). */
+ (tgl_storage)storage;
@end
