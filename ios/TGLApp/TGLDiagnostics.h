/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLDiagnostics: counters and times about the background and notification chain, and about the last call, for the Settings >
 * Notifications > Diagnostics screen. We cannot attach a debugger to the phone, so the app keeps its own short record.
 *
 * PRIVACY: numbers and times only. Never a name, a text, a phone number or an id. The last values survive a relaunch
 * (NSUserDefaults). Any thread. */
#import <Foundation/Foundation.h>

/* Why the background entry succeeded or not (a code, localized in the report). */
typedef NS_ENUM(NSInteger, TGLBgResult) {
    TGLBgResultNone = 0, TGLBgResultOK, TGLBgResultNoWatcher, TGLBgResultNoConnection, TGLBgResultPingFailed,
    TGLBgResultSettingsOff, TGLBgResultNotLoggedIn
};
/* Why the active phase (connection served for as long as iOS allows) ended. */
typedef NS_ENUM(NSInteger, TGLActiveEnd) {
    TGLActiveEndNone = 0, TGLActiveEndTime, TGLActiveEndExpired, TGLActiveEndForeground, TGLActiveEndLinkLost, TGLActiveEndSettings
};
/* Why the VoIP watcher is not active (watcher state is one of these, 0 = active). */
typedef NS_ENUM(NSInteger, TGLWatcherState) {
    TGLWatcherActive = 0, TGLWatcherNoSocket, TGLWatcherSettingsOff, TGLWatcherNotReady, TGLWatcherPairFailed,
    TGLWatcherPropertyFailed, TGLWatcherOpenFailed, TGLWatcherUnknown
};

@interface TGLDiagnostics : NSObject
+ (TGLDiagnostics *)shared;
/* Counter + time of the last occurrence. */
- (void)count:(NSString *)key;
- (void)count:(NSString *)key by:(NSInteger)n;
/* A plain number (a code, a duration in seconds); also stamps the time. */
- (void)setNumber:(double)value forKey:(NSString *)key;
- (void)setText:(NSString *)text forKey:(NSString *)key;      /* numbers written out, never content */
- (double)numberForKey:(NSString *)key;
- (void)setWatcherState:(TGLWatcherState)state;
/* Writes to NSUserDefaults now (otherwise within a few seconds). */
- (void)flush;
- (void)reset;
/* Off: nothing is recorded any more, and what was recorded is erased. On by default; the choice survives a relaunch and reset. The
 * record never leaves the device by itself: the user may copy the report. */
@property (nonatomic) BOOL enabled;
/* The whole report as text (main thread: reads the live state of the app). The same text is shown and copied. */
- (NSString *)report;
@end
