/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLAudio.h"
#import <AVFoundation/AVFoundation.h>
#import <objc/message.h>
#include <sys/sysctl.h>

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

BOOL TGLAudioHasEarpiece(void)
{
    static BOOL has;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        char name[64];
        size_t n = sizeof name - 1;
        memset(name, 0, sizeof name);
        has = sysctlbyname("hw.machine", name, &n, NULL, 0) == 0 && strncmp(name, "iPhone", 6) == 0;
    });
    return has;
}

int TGLAudioRouteCode(void)
{
    int code = 0;
    for (AVAudioSessionPortDescription *p in [[[AVAudioSession sharedInstance] currentRoute] outputs]) {
        if ([p.portType isEqualToString:AVAudioSessionPortBuiltInReceiver]) code = 1;
        else if ([p.portType isEqualToString:AVAudioSessionPortBuiltInSpeaker]) code = 2;
        else return 3;
    }
    return code;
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
