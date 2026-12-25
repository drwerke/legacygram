/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLDiagnostics.m */
#import "TGLDiagnostics.h"
#import <UIKit/UIKit.h>
#import "TGLClient.h"
#import "TGLKeepAlive.h"
#import "TGLNotifySettings.h"
#import "TGLVideoPlayer.h"
#include "tgl_wakebudget.h"
#include <sys/sysctl.h>

static NSString *const kStore = @"org.legacygram.diagnostics";
static NSString *const kOff = @"org.legacygram.diagnostics.off";

@implementation TGLDiagnostics {
    NSLock *_lock;
    NSMutableDictionary *_d;          /* "n.<key>" count, "t.<key>" last time (since 1970), "v.<key>" number */
    NSTimeInterval _lastWrite;
    BOOL _dirty;
    BOOL _off;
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
        _off = [[NSUserDefaults standardUserDefaults] boolForKey:kOff];
        _d = saved && !_off ? [saved mutableCopy] : [NSMutableDictionary dictionary];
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
    if (_off) { [_lock unlock]; return; }
    [_d setObject:[NSNumber numberWithLongLong:[[_d objectForKey:nk] longLongValue] + n] forKey:nk];
    [_d setObject:[NSNumber numberWithDouble:[[NSDate date] timeIntervalSince1970]] forKey:[@"t." stringByAppendingString:key]];
    [self touchLocked];
    [_lock unlock];
}

- (void)setNumber:(double)value forKey:(NSString *)key
{
    [_lock lock];
    if (_off) { [_lock unlock]; return; }
    [_d setObject:[NSNumber numberWithDouble:value] forKey:[@"v." stringByAppendingString:key]];
    [_d setObject:[NSNumber numberWithDouble:[[NSDate date] timeIntervalSince1970]] forKey:[@"t." stringByAppendingString:key]];
    [self touchLocked];
    [_lock unlock];
}

- (void)setText:(NSString *)text forKey:(NSString *)key
{
    [_lock lock];
    if (_off || !text) { [_lock unlock]; return; }
    [_d setObject:[text copy] forKey:[@"s." stringByAppendingString:key]];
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

- (BOOL)enabled
{
    BOOL on;
    [_lock lock];
    on = !_off;
    [_lock unlock];
    return on;
}

- (void)setEnabled:(BOOL)on
{
    [_lock lock];
    _off = !on;
    if (_off) [_d removeAllObjects];
    [_lock unlock];
    [[NSUserDefaults standardUserDefaults] setBool:!on forKey:kOff];
    [self flush];
}

- (void)reset
{
    [_lock lock];
    [_d removeAllObjects];
    [_lock unlock];
    [TGLVideoPlayer forgetClasses];                /* also the way to make the app try a video class again */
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

/* The counters of the last call, under their technical names (docs/CALLS.md explains them): a report for the developers. */
- (NSString *)callReport
{
    NSMutableString *r = [NSMutableString string];
    NSDictionary *d;
    [_lock lock];
    d = [_d copy];
    [_lock unlock];
    [r appendFormat:@"%@: %@\n", NSLocalizedString(@"diag.call", nil), [self timeText:[[d objectForKey:@"t.call.seconds"] doubleValue]]];
    for (NSString *k in [[d allKeys] sortedArrayUsingSelector:@selector(compare:)])
        if ([k hasPrefix:@"v.call."]) [r appendFormat:@"  %@ %.0f\n", [k substringFromIndex:7], [[d objectForKey:k] doubleValue]];
    if ([d objectForKey:@"s.call.load"]) [r appendFormat:@"  load %@\n", [d objectForKey:@"s.call.load"]];
    if ([d objectForKey:@"s.call.diary"]) [r appendFormat:@"  diary %@\n", [d objectForKey:@"s.call.diary"]];
    return r;
}

- (NSString *)report
{
    NSMutableString *r = [NSMutableString string];
    UIApplication *app = [UIApplication sharedApplication];
    NSInteger ws = (NSInteger)[self numberForKey:@"watcher"];
    NSTimeInterval rem;
    NSUInteger types;
    NSString *ks;
    if (![self enabled]) return NSLocalizedString(@"diag.disabled", nil);
    [r appendFormat:@"%@\n", NSLocalizedString(@"diag.title", nil)];
    {
        char model[64];
        size_t n = sizeof model - 1;
        memset(model, 0, sizeof model);
        if (sysctlbyname("hw.machine", model, &n, NULL, 0) != 0) model[0] = 0;
        [r appendFormat:@"%@, iOS %@, %@\n", [[[NSBundle mainBundle] infoDictionary] objectForKey:@"CFBundleShortVersionString"],
            [[UIDevice currentDevice] systemVersion], [NSString stringWithUTF8String:model]];
    }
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
    [r appendFormat:@"%@: %lld / %lld / %lld / %lld (%@)\n", NSLocalizedString(@"diag.key404", nil), [self countFor:@"key404.connect"],
        [self countFor:@"key404.session"], [self countFor:@"key404.media"], [self countFor:@"key404.shown"],
        [self timeText:MAX(MAX([self timeFor:@"key404.connect"], [self timeFor:@"key404.session"]), [self timeFor:@"key404.media"])]];
    [r appendString:@"\n"];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.received", nil) count:@"ev.received"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.silent", nil) count:@"ev.silent"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.muted", nil) count:@"ev.muted"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.read", nil) count:@"ev.read"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.own", nil) count:@"ev.own"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.early", nil) count:@"ev.early"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.other", nil) count:@"ev.other"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.dup", nil) count:@"ev.dup"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.reaction", nil) count:@"ev.reaction"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.reaction.skip", nil) count:@"ev.reaction.skip"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.reaction.muted", nil) count:@"ev.reaction.muted"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.reaction.update", nil) count:@"ev.reaction.update"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.reaction.nolist", nil) count:@"ev.reaction.nolist"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.reaction.mine", nil) count:@"ev.reaction.mine"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.reaction.seen", nil) count:@"ev.reaction.seen"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.reaction.old", nil) count:@"ev.reaction.old"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.reaction.edit", nil) count:@"ev.reaction.edit"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.disabled", nil) count:@"ev.disabled"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.chatopen", nil) count:@"ev.chatopen"]];
    [r appendString:[self line:NSLocalizedString(@"diag.ev.login", nil) count:@"ev.login"]];
    [r appendString:[self line:NSLocalizedString(@"diag.presented", nil) count:@"presented"]];
    {
        /* Secret chats: packets refused, by reason (0 length, 1 unknown key, 2 msg_key, 3 MTProto 1.0, 4 inner, 5 padding,
         * 6 TL, 7 duplicate, 8 unknown chat, 9 gap, 10 aborted; our endings: 11 confirmed by the server, 12 refused, 13 already ended;
         * 14: of the aborted, those the server refused), and the ended chats of this device by reason. Numbers only. */
        unsigned i;
        [r appendFormat:@"%@:", NSLocalizedString(@"diag.e2e", nil)];
        for (i = 0; i <= 14; i++) [r appendFormat:@" %lld", [self countFor:[NSString stringWithFormat:@"e2e.%u", i]]];
        [r appendFormat:@"\n%@:", NSLocalizedString(@"diag.e2e.ended", nil)];
        for (i = 1; i <= 11; i++) [r appendFormat:@" %.0f", [self numberForKey:[NSString stringWithFormat:@"e2e.end%u", i]]];
        [r appendString:@"\n"];
    }
    [r appendString:[self line:NSLocalizedString(@"diag.banners", nil) count:@"banner"]];
    [r appendString:[self line:NSLocalizedString(@"diag.test", nil) count:@"test"]];
    [r appendString:@"\n"];
    {
        int works = 0, fails = 0;
        [TGLVideoPlayer knownClassesWorking:&works failing:&fails];
        [r appendString:[self line:NSLocalizedString(@"diag.video.try", nil) count:@"video.try"]];
        [r appendString:[self line:NSLocalizedString(@"diag.video.ok", nil) count:@"video.ok"]];
        [r appendString:[self line:NSLocalizedString(@"diag.video.fail", nil) count:@"video.fail"]];
        [r appendString:[self line:NSLocalizedString(@"diag.video.hw", nil) count:@"video.hw"]];
        [r appendString:[self line:NSLocalizedString(@"diag.video.sw", nil) count:@"video.sw"]];
        [r appendFormat:@"%@: %lld ms\n", NSLocalizedString(@"diag.video.swtime", nil),
                        [self countFor:@"video.sw.ms"] / MAX([self countFor:@"video.sw.frames"], 1)];
        [r appendFormat:@"%@: %lld / %lld\n", NSLocalizedString(@"diag.video.swdrop", nil),
                        [self countFor:@"video.sw.drop"], [self countFor:@"video.sw.frames"]];
        [r appendFormat:@"%@: %d / %d\n", NSLocalizedString(@"diag.video.classes", nil), works, fails];
        [r appendString:@"\n"];
    }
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
    [r appendString:@"\n"];
    [r appendString:[self callReport]];
    return r;
}

@end
