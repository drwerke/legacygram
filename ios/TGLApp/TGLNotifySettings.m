/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLNotifySettings.m */
#import "TGLNotifySettings.h"

NSString *const TGLNotifySettingsDidChangeNotification = @"TGLNotifySettingsDidChange";

static NSString *const kEnabled = @"org.legacygram.notify.enabled";
static NSString *const kStay = @"org.legacygram.notify.stay";
static NSString *const kPreview = @"org.legacygram.notify.preview";
static NSString *const kSound = @"org.legacygram.notify.sound";
static NSString *const kReactions = @"org.legacygram.notify.reactions";

@implementation TGLNotifySettings

+ (void)registerDefaults
{
    [[NSUserDefaults standardUserDefaults] registerDefaults:
        [NSDictionary dictionaryWithObjectsAndKeys:[NSNumber numberWithBool:YES], kEnabled, [NSNumber numberWithBool:YES], kStay,
         [NSNumber numberWithBool:YES], kPreview, [NSNumber numberWithBool:YES], kSound,
         [NSNumber numberWithBool:YES], kReactions, nil]];
}

+ (BOOL)get:(NSString *)key { return [[NSUserDefaults standardUserDefaults] boolForKey:key]; }

+ (void)set:(BOOL)on key:(NSString *)key
{
    if ([self get:key] == on) return;
    [[NSUserDefaults standardUserDefaults] setBool:on forKey:key];
    [[NSUserDefaults standardUserDefaults] synchronize];
    dispatch_async(dispatch_get_main_queue(), ^{
        [[NSNotificationCenter defaultCenter] postNotificationName:TGLNotifySettingsDidChangeNotification object:nil];
    });
}

+ (BOOL)enabled { return [self get:kEnabled]; }
+ (void)setEnabled:(BOOL)on { [self set:on key:kEnabled]; }
+ (BOOL)stayConnected { return [self get:kStay]; }
+ (void)setStayConnected:(BOOL)on { [self set:on key:kStay]; }
+ (BOOL)preview { return [self get:kPreview]; }
+ (void)setPreview:(BOOL)on { [self set:on key:kPreview]; }
+ (BOOL)sound { return [self get:kSound]; }
+ (void)setSound:(BOOL)on { [self set:on key:kSound]; }
+ (BOOL)reactions { return [self get:kReactions]; }
+ (void)setReactions:(BOOL)on { [self set:on key:kReactions]; }

@end
