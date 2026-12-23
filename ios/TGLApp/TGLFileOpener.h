/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLFileOpener: a received file from a tap to another app, the same from the chat and from the profile's lists. Main thread only
 * (+removeAllFiles: any thread).
 *
 * A tap downloads the file to disk (ring and percentage in the row, a second tap cancels), then offers Preview (the system's, for
 * the kinds it shows) and Open In. Nothing opens by itself; files that can install or run something ask first. The copy lives in a
 * private folder of its own under tmp, protected and never backed up, and is deleted when another app has taken it, when the
 * preview is closed, when the chat is left, at logout and at the next launch. Pictures this app can show go to TGLImageFile. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

extern NSString *const TGLFileOpenerDidChangeNotification;   /* a download started, moved or ended */
extern NSString *const TGLFileOpenerFailedNotification;      /* userInfo "text": what to tell the user */

@interface TGLFileOpener : NSObject
+ (TGLFileOpener *)shared;
+ (void)removeAllFiles;
/* The row of the file is `rect` of `view` (the menus on the iPad point at it). */
- (void)tapMessage:(TGLMessage *)message peer:(TGLPeer *)peer presenter:(UIViewController *)presenter rect:(CGRect)rect view:(UIView *)view;
/* -1: not downloading this message (here or as a picture); else 0..1. */
- (float)downloadFractionForPeer:(TGLPeer *)peer messageID:(int32_t)messageID;
- (void)stopForPeer:(TGLPeer *)peer;                          /* leaving the chat */
/* "Open In" for bytes already in memory (the picture viewer). NO: they could not be written (the notification says why). */
- (BOOL)openData:(NSData *)data name:(NSString *)name mime:(NSString *)mime fromItem:(UIBarButtonItem *)item view:(UIView *)view;
/* The screen that used -openData: goes away. */
- (void)close;
- (BOOL)holdsTemporaryFile;                              /* a file of its own in tmp may be in use (TGLStorage) */
+ (NSString *)badgeForName:(NSString *)name mime:(NSString *)mime;
+ (UIColor *)badgeColorForName:(NSString *)name mime:(NSString *)mime;
@end
