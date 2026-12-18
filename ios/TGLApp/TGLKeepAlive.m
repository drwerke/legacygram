/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLKeepAlive.m: see the header for the design and its limits. */
#import "TGLKeepAlive.h"
#import "TGLDiagnostics.h"
#import <CFNetwork/CFNetwork.h>
#import <SystemConfiguration/SystemConfiguration.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <string.h>

static void TGLReadSignal(CFReadStreamRef stream, CFStreamEventType type, void *info);
static void TGLReachSignal(SCNetworkReachabilityRef target, SCNetworkReachabilityFlags flags, void *info);

@implementation TGLKeepAlive {
    NSLock *_stateLock;
    BOOL _active;
    BOOL _parked;                           /* streams deliberately closed by -park, fd still ours (guarded by _stateLock) */
    BOOL _watching;                         /* guarded by _stateLock */
    int _fd;                                /* the socket the pair was made for, -1 none (guarded by _stateLock) */
    /* main thread only */
    CFReadStreamRef _read;
    CFWriteStreamRef _write;
    BOOL _armed;
    SCNetworkReachabilityRef _reach;
    SCNetworkReachabilityFlags _lastFlags;
    BOOL _haveFlags;
}

@synthesize onData = _onData, onNetwork = _onNetwork;

+ (TGLKeepAlive *)shared
{
    static TGLKeepAlive *shared;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ shared = [[TGLKeepAlive alloc] init]; });
    return shared;
}

- (id)init
{
    self = [super init];
    if (self) { _stateLock = [[NSLock alloc] init]; _fd = -1; }
    return self;
}

- (BOOL)usesMainRunLoop { return YES; }

- (BOOL)active
{
    BOOL a;
    [_stateLock lock];
    a = _active || _parked;                 /* a parked watcher still exists: -rearm brings it back, no new socket needed */
    [_stateLock unlock];
    return a;
}

- (void)storeActive:(BOOL)a
{
    [_stateLock lock];
    _active = a;
    [_stateLock unlock];
}

/* Runs the block on the main thread and waits (directly when already there). */
- (void)onMain:(void (^)(void))block
{
    if ([NSThread isMainThread]) block();
    else dispatch_sync(dispatch_get_main_queue(), block);
}

/* ---- streams (main thread) ---- */

- (void)disarm
{
    if (_read && _armed) CFReadStreamSetClient(_read, kCFStreamEventNone, NULL, NULL);
    _armed = NO;
}

- (void)arm
{
    BOOL want;
    CFStreamClientContext cx;
    [_stateLock lock];
    want = _watching;
    [_stateLock unlock];
    if (!_read || _armed || !want) return;
    memset(&cx, 0, sizeof cx);
    cx.info = (__bridge void *)self;                 /* a singleton that is never released */
    if (CFReadStreamSetClient(_read, kCFStreamEventHasBytesAvailable | kCFStreamEventEndEncountered | kCFStreamEventErrorOccurred,
                              TGLReadSignal, &cx)) {
        _armed = YES;
        [[TGLDiagnostics shared] count:@"arm"];
    }
}

- (void)closeStreamsNow
{
    [self disarm];
    if (_read) {
        CFReadStreamUnscheduleFromRunLoop(_read, CFRunLoopGetMain(), kCFRunLoopCommonModes);
        CFReadStreamClose(_read);                    /* ShouldCloseNativeSocket is false: the fd stays open */
        CFRelease(_read);
        _read = NULL;
    }
    if (_write) {
        CFWriteStreamUnscheduleFromRunLoop(_write, CFRunLoopGetMain(), kCFRunLoopCommonModes);
        CFWriteStreamClose(_write);
        CFRelease(_write);
        _write = NULL;
    }
    [self storeActive:NO];
}

/* Both streams are tagged VoIP BEFORE they are opened (iOS ignores the property afterwards), both are scheduled and both opened. */
- (void)openStreamsNow:(int)fd
{
    CFReadStreamRef r = NULL;
    CFWriteStreamRef w = NULL;
    Boolean ok;
    [self closeStreamsNow];                          /* never two pairs */
    CFStreamCreatePairWithSocket(kCFAllocatorDefault, (CFSocketNativeHandle)fd, &r, &w);
    if (!r || !w) {
        if (r) CFRelease(r);
        if (w) CFRelease(w);
        [[TGLDiagnostics shared] setWatcherState:TGLWatcherPairFailed];
        return;
    }
    /* Not closing the fd is also the documented default of CFStreamCreatePairWithSocket; stated twice on purpose. */
    ok = CFReadStreamSetProperty(r, kCFStreamPropertyShouldCloseNativeSocket, kCFBooleanFalse);
    (void)CFWriteStreamSetProperty(w, kCFStreamPropertyShouldCloseNativeSocket, kCFBooleanFalse);
    ok = ok && CFReadStreamSetProperty(r, kCFStreamNetworkServiceType, kCFStreamNetworkServiceTypeVoIP) &&
         CFWriteStreamSetProperty(w, kCFStreamNetworkServiceType, kCFStreamNetworkServiceTypeVoIP);
    if (!ok) {
        CFRelease(r);
        CFRelease(w);
        [[TGLDiagnostics shared] setWatcherState:TGLWatcherPropertyFailed];
        return;
    }
    CFReadStreamScheduleWithRunLoop(r, CFRunLoopGetMain(), kCFRunLoopCommonModes);
    CFWriteStreamScheduleWithRunLoop(w, CFRunLoopGetMain(), kCFRunLoopCommonModes);
    _read = r;
    _write = w;
    if (!(CFReadStreamOpen(r) && CFWriteStreamOpen(w))) {
        [self closeStreamsNow];
        [[TGLDiagnostics shared] setWatcherState:TGLWatcherOpenFailed];
        return;
    }
    [self storeActive:YES];
    [[TGLDiagnostics shared] setWatcherState:TGLWatcherActive];
    [self arm];
}

- (void)signalFired
{
    void (^cb)(void);
    [self disarm];                                   /* once per drain: unread bytes must not make us fire again */
    cb = _onData;
    if (cb) cb();
}

/* ---- public ---- */

- (void)socketUp:(int)fd
{
    if (fd < 0) return;
    [_stateLock lock];
    _fd = fd;
    _parked = NO;
    [_stateLock unlock];
    [self onMain:^{ [self openStreamsNow:fd]; }];
}

- (void)socketDown:(int)fd
{
    (void)fd;
    [_stateLock lock];
    _fd = -1;
    _parked = NO;
    [_stateLock unlock];
    [self onMain:^{ [self closeStreamsNow]; }];
}

- (void)setWatching:(BOOL)watching
{
    [_stateLock lock];
    _watching = watching;
    [_stateLock unlock];
    [self onMain:^{ if (watching) [self arm]; else [self disarm]; }];
}

/* Wake budget exhausted and no time left to stay awake: iOS watches the socket through the open VoIP streams (removing our
 * callback is not enough, the system resumes the app anyway), so the only way not to be woken is to close them. The fd stays
 * open and owned by the core; -rearm opens a fresh pair later. */
- (void)park
{
    [_stateLock lock];
    _watching = NO;
    if (_fd >= 0) _parked = YES;
    [_stateLock unlock];
    [self onMain:^{ [self closeStreamsNow]; }];
}

- (void)rearm
{
    int fd;
    BOOL parked;
    [_stateLock lock];
    fd = _fd;
    parked = _parked;
    _parked = NO;
    [_stateLock unlock];
    if (fd < 0) return;
    [self onMain:^{
        if (_read || parked) [self openStreamsNow:fd];         /* a fresh pair: see the header */
        else [self arm];
    }];
}

- (BOOL)bytesWaiting
{
    int fd;
    char b;
    ssize_t n;
    [_stateLock lock];
    fd = _fd;
    [_stateLock unlock];
    if (fd < 0) return NO;
    n = recv(fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
    return n >= 0;                                   /* 0 = the peer closed: also something to look at */
}

/* ---- reachability (main thread) ---- */

- (void)startReachability
{
    [self onMain:^{
        struct sockaddr_in zero;
        SCNetworkReachabilityContext cx;
        if (_reach) return;
        memset(&zero, 0, sizeof zero);
        zero.sin_len = sizeof zero;
        zero.sin_family = AF_INET;
        _reach = SCNetworkReachabilityCreateWithAddress(kCFAllocatorDefault, (const struct sockaddr *)&zero);
        if (!_reach) return;
        memset(&cx, 0, sizeof cx);
        cx.info = (__bridge void *)self;
        if (!SCNetworkReachabilitySetCallback(_reach, TGLReachSignal, &cx) ||
            !SCNetworkReachabilityScheduleWithRunLoop(_reach, CFRunLoopGetMain(), kCFRunLoopCommonModes)) {
            CFRelease(_reach);
            _reach = NULL;
        }
    }];
}

- (void)reachabilityFlags:(SCNetworkReachabilityFlags)flags
{
    BOOL up = (flags & kSCNetworkReachabilityFlagsReachable) && !(flags & kSCNetworkReachabilityFlagsConnectionRequired);
    void (^cb)(void) = _onNetwork;
    if (!_haveFlags) {                               /* the first callback only reports the state we start in */
        _haveFlags = YES;
        _lastFlags = flags;
        return;
    }
    if (flags == _lastFlags) return;
    _lastFlags = flags;
    if (up && cb) cb();
}

@end

static void TGLReadSignal(CFReadStreamRef stream, CFStreamEventType type, void *info)
{
    [(__bridge TGLKeepAlive *)info signalFired];
}

static void TGLReachSignal(SCNetworkReachabilityRef target, SCNetworkReachabilityFlags flags, void *info)
{
    [(__bridge TGLKeepAlive *)info reachabilityFlags:flags];
}
