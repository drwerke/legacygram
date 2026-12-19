/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLAudio.h"
#import <AVFoundation/AVFoundation.h>
#import <objc/message.h>

dispatch_queue_t TGLAudioQueue(void)
{
    static dispatch_queue_t q;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ q = dispatch_queue_create("org.legacygram.audio", DISPATCH_QUEUE_SERIAL); });
    return q;
}

BOOL TGLAudioRouteIsExternal(void)
{
    AVAudioSessionRouteDescription *r = [[AVAudioSession sharedInstance] currentRoute];
    for (AVAudioSessionPortDescription *p in r.outputs) {
        NSString *t = p.portType;
        if (![t isEqualToString:AVAudioSessionPortBuiltInSpeaker] && ![t isEqualToString:AVAudioSessionPortBuiltInReceiver]) return YES;
    }
    return NO;
}

void TGLAudioRequestRecordPermission(void (^completion)(BOOL granted))
{
    id session = [AVAudioSession sharedInstance];
    SEL sel = NSSelectorFromString(@"requestRecordPermission:");
    if ([session respondsToSelector:sel]) {
        void (^cb)(BOOL) = ^(BOOL granted) { dispatch_async(dispatch_get_main_queue(), ^{ completion(granted); }); };
        ((void (*)(id, SEL, void (^)(BOOL)))objc_msgSend)(session, sel, cb);
    } else {
        dispatch_async(dispatch_get_main_queue(), ^{ completion(YES); });
    }
}
