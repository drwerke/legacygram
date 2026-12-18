/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLDiagnostics.m */
#import "TGLDiagnostics.h"
#import <UIKit/UIKit.h>
#import "TGLClient.h"
#import "TGLKeepAlive.h"
#import "TGLNotifySettings.h"
#include "tgl_wakebudget.h"

static NSString *const kStore = @"org.legacygram.diagnostics";

@implementation TGLDiagnostics {
    NSLock *_lock;
    NSMutableDictionary *_d;          /* "n.<key>" count, "t.<key>" last time (since 1970), "v.<key>" number */
    NSTimeInterval _lastWrite;
    BOOL _dirty;
}

+ (TGLDiagnostics *)shared
{
    static TGLDiagnostics *shared;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ shared = [[TGLDiagnostics alloc] init]; });
    return shared;
}

- (id)init
{
    self = [super init];
    if (self) {
        NSDictionary *saved = [[NSUserDefaults standardUserDefaults] dictionaryForKey:kStore];
        _lock = [[NSLock alloc] init];
        _d = saved ? [saved mutableCopy] : [NSMutableDictionary dictionary];
    }
    return self;
}

/* Called with the lock held. Writes at most every 5 s: a burst of events costs one write. */
- (void)touchLocked
{
    NSTimeInterval now = [[NSDate date] timeIntervalSince1970];
    _dirty = YES;
    if (now - _lastWrite < 5) return;
    _lastWrite = now;
    _dirty = NO;
    [[NSUserDefaults standardUserDefaults] setObject:[_d copy] forKey:kStore];
}

- (void)count:(NSString *)key { [self count:key by:1]; }

- (void)count:(NSString *)key by:(NSInteger)n
{
    NSString *nk = [@"n." stringByAppendingString:key];
    if (n <= 0) return;
    [_lock lock];
    [_d setObject:[NSNumber numberWithLongLong:[[_d objectForKey:nk] longLongValue] + n] forKey:nk];
    [_d setObject:[NSNumber numberWithDouble:[[NSDate date] timeIntervalSince1970]] forKey:[@"t." stringByAppendingString:key]];
    [self touchLocked];
    [_lock unlock];
}

- (void)setNumber:(double)value forKey:(NSString *)key
{
    [_lock lock];
    [_d setObject:[NSNumber numberWithDouble:value] forKey:[@"v." stringByAppendingString:key]];
    [_d setObject:[NSNumber numberWithDouble:[[NSDate date] timeIntervalSince1970]] forKey:[@"t." stringByAppendingString:key]];
    [self touchLocked];
    [_lock unlock];
}

- (double)numberForKey:(NSString *)key
{
    double v;
    [_lock lock];
    v = [[_d objectForKey:[@"v." stringByAppendingString:key]] doubleValue];
    [_lock unlock];
    return v;
}

- (long long)countFor:(NSString *)key
{
    long long v;
    [_lock lock];
    v = [[_d objectForKey:[@"n." stringByAppendingString:key]] longLongValue];
    [_lock unlock];
    return v;
}

- (NSTimeInterval)timeFor:(NSString *)key
{
    NSTimeInterval v;
    [_lock lock];
    v = [[_d objectForKey:[@"t." stringByAppendingString:key]] doubleValue];
    [_lock unlock];
    return v;
}

- (void)setWatcherState:(TGLWatcherState)state { [self setNumber:state forKey:@"watcher"]; }

- (void)flush
{
    [_lock lock];
    _lastWrite = [[NSDate date] timeIntervalSince1970];
    _dirty = NO;
    [[NSUserDefaults standardUserDefaults] setObject:[_d copy] forKey:kStore];
    [_lock unlock];
    [[NSUserDefaults standardUserDefaults] synchronize];
}

- (void)reset
{
    [_lock lock];
    [_d removeAllObjects];
    [_lock unlock];
    [self flush];
}

/* ---- the report ---- */

- (NSString *)timeText:(NSTimeInterval)t
{
    static NSDateFormatter *f;
    NSInteger ago;
    if (t <= 0) return NSLocalizedString(@"diag.never", nil);
    if (!f) { f = [[NSDateFormatter alloc] init]; [f setDateFormat:@"dd/MM HH:mm:ss"]; }
    ago = (NSInteger)([[NSDate date] timeIntervalSince1970] - t);
    if (ago < 0) ago = 0;
    return [NSString stringWithFormat:NSLocalizedString(@"diag.timeago", nil), [f stringFromDate:[NSDate dateWithTimeIntervalSince1970:t]],
            (long)(ago / 60), (long)(ago % 60)];
}

- (NSString *)line:(NSString *)label count:(NSString *)key
{
    return [NSString stringWithFormat:@"%@: %lld (%@)\n", label, [self countFor:key], [self timeText:[self timeFor:key]]];
}

/* Literal keys on purpose: the localization lint finds keys by reading the source. */
static NSString *TGLWatcherText(NSInteger c)
{
    switch (c) {
    case TGLWatcherActive:         return NSLocalizedString(@"diag.ws.0", nil);
    case TGLWatcherNoSocket:       return NSLocalizedString(@"diag.ws.1", nil);
    case TGLWatcherSettingsOff:    return NSLocalizedString(@"diag.ws.2", nil);
    case TGLWatcherNotReady:       return NSLocalizedString(@"diag.ws.3", nil);
    case TGLWatcherPairFailed:     return NSLocalizedString(@"diag.ws.4", nil);
    case TGLWatcherPropertyFailed: return NSLocalizedString(@"diag.ws.5", nil);
    case TGLWatcherOpenFailed:     return NSLocalizedString(@"diag.ws.6", nil);
    default:                       return NSLocalizedString(@"diag.ws.7", nil);
    }
}

static NSString *TGLResultText(NSInteger c)
{
    switch (c) {
    case TGLBgResultOK:           return NSLocalizedString(@"diag.res.1", nil);
    case TGLBgResultNoWatcher:    return NSLocalizedString(@"diag.res.2", nil);
    case TGLBgResultNoConnection: return NSLocalizedString(@"diag.res.3", nil);
    case TGLBgResultPingFailed:   return NSLocalizedString(@"diag.res.4", nil);
    case TGLBgResultSettingsOff:  return NSLocalizedString(@"diag.res.5", nil);
    case TGLBgResultNotLoggedIn:  return NSLocalizedString(@"diag.res.6", nil);
    default:                      return NSLocalizedString(@"diag.res.0", nil);
    }
}

static NSString *TGLEndText(NSInteger c)
{
    switch (c) {
    case TGLActiveEndTime:       return NSLocalizedString(@"diag.end.1", nil);
    case TGLActiveEndExpired:    return NSLocalizedString(@"diag.end.2", nil);
    case TGLActiveEndForeground: return NSLocalizedString(@"diag.end.3", nil);
    case TGLActiveEndLinkLost:   return NSLocalizedString(@"diag.end.4", nil);
    case TGLActiveEndSettings:   return NSLocalizedString(@"diag.end.5", nil);
    default:                     return NSLocalizedString(@"diag.end.0", nil);
    }
}

- (NSString *)report
{
    NSMutableString *r = [NSMutableString string];
    UIApplication *app = [UIApplication sharedApplication];
    NSInteger ws = (NSInteger)[self numberForKey:@"watcher"];
    NSTimeInterval rem;
    NSUInteger types;
    NSString *ks;
    [r appendFormat:@"%@\n", NSLocalizedString(@"diag.title", nil)];
    [r appendFormat:@"%@: %@\n", NSLocalizedString(@"diag.settings", nil),
        [NSString stringWithFormat:@"%@ / %@",
         [TGLNotifySettings enabled] ? NSLocalizedString(@"diag.on", nil) : NSLocalizedString(@"diag.off", nil),
         [TGLNotifySettings stayConnected] ? NSLocalizedString(@"diag.on", nil) : NSLocalizedString(@"diag.off", nil)]];
    ks = [[TGLKeepAlive shared] active] ? NSLocalizedString(@"diag.watcher.active", nil) :
         [NSString stringWithFormat:NSLocalizedString(@"diag.watcher.inactive", nil), TGLWatcherText(ws)];
    [r appendFormat:@"%@: %@ (%@)\n", NSLocalizedString(@"diag.watcher", nil), ks, [self timeText:[self timeFor:@"watcher"]]];
    [r appendFormat:@"%@: %@\n", NSLocalizedString(@"diag.runloop", nil),
        [[TGLKeepAlive shared] usesMainRunLoop] ? NSLocalizedString(@"diag.runloop.main", nil) : NSLocalizedString(@"diag.runloop.thread", nil)];
    [r appendString:@"\n"];
    [r appendString:[self line:NSLocalizedString(@"diag.bgenter", nil) count:@"bgenter"]];
    [r appendFormat:@"%@: %@\n", NSLocalizedString(@"diag.bgresult", nil), TGLResultText((NSInteger)[self numberForKey:@"bgresult"])];
    [r appendFormat:@"%@: %.0f s\n", NSLocalizedString(@"diag.remaining", nil), [self numberForKey:@"bgremaining"]];
    [r appendFormat:@"%@: %.0f s, %@\n", NSLocalizedString(@"diag.active", nil), [self numberForKey:@"activesecs"],
        TGLEndText((NSInteger)[self numberForKey:@"activeend"])];
    [r appendString:[self line:NSLocalizedString(@"diag.activephases", nil) count:@"activephase"]];
    [r appendString:[self line:NSLocalizedString(@"diag.wakedata", nil) count:@"wake.data"]];
    [r appendString:[self line:NSLocalizedString(@"diag.waketimer", nil) count:@"wake.timer"]];
    [r appendString:[self line:NSLocalizedString(@"diag.wakenet", nil) count:@"wake.net"]];
    [r appendFormat:@"%@: %lu / %d\n", NSLocalizedString(@"diag.wakes300", nil),
        (unsigned long)[[TGLClient sharedClient] wakesInWindow], TGL_WB_LIMIT];
    [r appendFormat:@"%@: %.0f\n", NSLocalizedString(@"diag.wbpeak", nil), [self numberForKey:@"wb.peak"]];
    [r appendString:[self line:NSLocalizedString(@"diag.wbhold", nil) count:@"wb.hold"]];
    [r appendString:[self line:NSLocalizedString(@"diag.wbdisarmed", nil) count:@"wb.disarmed"]];
    [r appendString:[self line:NSLocalizedString(@"diag.reconnect", nil) count:@"bgreconnect"]];
    [r appendString:[self line:NSLocalizedString(@"diag.arm", nil) count:@"arm"]];
    [r appendString:@"\n"];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.received", nil) count:@"ev.received"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.silent", nil) count:@"ev.silent"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.muted", nil) count:@"ev.muted"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.read", nil) count:@"ev.read"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.own", nil) count:@"ev.own"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.early", nil) count:@"ev.early"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.other", nil) count:@"ev.other"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.dup", nil) count:@"ev.dup"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.disabled", nil) count:@"ev.disabled"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.chatopen", nil) count:@"ev.chatopen"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.login", nil) count:@"ev.login"]];
    [r appendString:[self line:NSLocalizedString(@"diag.presented", nil) count:@"presented"]];
    [r appendString:[self line:NSLocalizedString(@"diag.banners", nil) count:@"banner"]];
    [r appendString:[self line:NSLocalizedString(@"diag.test", nil) count:@"test"]];
    [r appendString:@"\n"];
    {
        SEL sel = NSSelectorFromString(@"enabledRemoteNotificationTypes");       /* through the runtime: deprecated in newer SDKs */
        types = 0;
        if ([app respondsToSelector:sel]) types = ((NSUInteger (*)(id, SEL))[app methodForSelector:sel])(app, sel);
    }
    [r appendFormat:@"%@: %lu (%@)\n", NSLocalizedString(@"diag.types", nil), (unsigned long)types, NSLocalizedString(@"diag.types.help", nil)];
    [r appendString:[self line:NSLocalizedString(@"diag.pushok", nil) count:@"push.ok"]];
    [r appendString:[self line:NSLocalizedString(@"diag.pushfail", nil) count:@"push.fail"]];
    [r appendFormat:@"%@: %.0f\n", NSLocalizedString(@"diag.pushcode", nil), [self numberForKey:@"pushcode"]];
    rem = [app applicationState] == UIApplicationStateBackground ? [app backgroundTimeRemaining] : -1;
    [r appendFormat:@"%@: %@\n", NSLocalizedString(@"diag.state", nil),
        [app applicationState] == UIApplicationStateBackground ? [NSString stringWithFormat:NSLocalizedString(@"diag.state.bg", nil), rem > 100000 ? 0 : rem] :
                                                                  NSLocalizedString(@"diag.state.fg", nil)];
    return r;
}

@end
