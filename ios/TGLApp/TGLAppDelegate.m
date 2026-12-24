/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLAppDelegate.m */
#import "TGLVideoWriter.h"
#import "TGLAppDelegate.h"
#import "TGLVideoPlayer.h"
#import "TGLFileOpener.h"
#import "TGLFileFlow.h"
#import "TGLSecretMedia.h"
#import "TGLSendFiles.h"
#import "TGLBook.h"
#import "TGLCalls.h"
#import "TGLClient.h"
#import "TGLDiagnostics.h"
#import "TGLKeepAlive.h"
#import "TGLNotifier.h"
#import "TGLNotifySettings.h"
#import "TGLRootViewController.h"
#import "TGLSplitViewController.h"
#include "tgl_layout.h"
#import "TGLTheme.h"
#import <QuartzCore/QuartzCore.h>

@implementation TGLAppDelegate {
    UIBackgroundTaskIdentifier _bgTask;
    UIBackgroundTaskIdentifier _wakeTask;
    UIBackgroundTaskIdentifier _callTask;    /* a call that lives in background, ringing included */
    NSTimer *_wakeWatchdog;
    NSTimeInterval _wakeHardEnd;             /* reference date: the wake task must be over by then (15 s before iOS's limit) */
    NSUInteger _wakeGeneration;              /* a late completion of an older wake must not end the task of a newer one */
    NSUInteger _wakePending;                 /* wakes handed to the client whose completion has not run yet */
    UIView *_privacyCover;
    NSUInteger _bgGeneration;                /* a late completion of an older background entry must not end the task of a newer one */
    BOOL _bgKeeping;                         /* the current background entry asked to keep the connection */
}

@synthesize window;

- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)launchOptions
{
    (void)TGLVideoWriterIO();           /* deletes camera files a crash during a call may have left */
    [TGLSecretMedia removeTemporaryFiles];
    [TGLSendFiles removeAll];                       /* videos that were being recorded or sent */
    [TGLVideoPlayer removeTemporaryFiles];          /* a killed app may have left the fallback file of a video in tmp */
    [TGLFileOpener removeAllFiles];                 /* and a file that was being opened elsewhere */
    [TGLFileFlow cleanInboxExcept:[launchOptions objectForKey:UIApplicationLaunchOptionsURLKey]];
    _bgTask = UIBackgroundTaskInvalid;
    _wakeTask = UIBackgroundTaskInvalid;
    _callTask = UIBackgroundTaskInvalid;
    [TGLNotifySettings registerDefaults];
    [TGLTheme apply];
    (void)[TGLBook sharedBook];       /* registers observers for the daily re-sync (after the user turned it on); reads nothing */
    self.window = [[UIWindow alloc] initWithFrame:[[UIScreen mainScreen] bounds]];
    self.window.rootViewController = [[TGLRootViewController alloc] init];
    [self.window makeKeyAndVisible];
    [[TGLNotifier sharedNotifier] start];
    [[TGLKeepAlive shared] startReachability];     /* network changes: retry at once instead of waiting for the backoff */
    {
        __weak TGLAppDelegate *weak = self;
        [TGLClient sharedClient].wakeHandler = ^(TGLWakeReason reason) { [weak wakeForReason:reason]; };
        [TGLClient sharedClient].wakeExtendHandler = ^(NSTimeInterval until) { [weak extendWakeWatchdogTo:until]; };
        [TGLClient sharedClient].callBackgroundHandler = ^(BOOL begins) { [weak callInBackground:begins]; };
    }
    {
        /* Started by a tap on a notification: iOS 6 passes it only here. The notifier waits until the tabs exist. */
        UILocalNotification *tapped = [launchOptions objectForKey:UIApplicationLaunchOptionsLocalNotificationKey];
        if (tapped && ![[TGLCalls shared] handleLocalNotification:tapped]) [[TGLNotifier sharedNotifier] handleLocalNotification:tapped];
    }
    if ([application applicationState] == UIApplicationStateBackground) [self startedInBackground:application];
    return YES;
}

/* With the "voip" mode iOS starts the app by itself after a reboot or a crash, and applicationDidEnterBackground is not called
 * then. Give the client a few seconds to read the login and connect, then go through the normal background entry, which arms the
 * watcher (or disconnects when there is no login or the Keychain is still locked). */
- (void)startedInBackground:(UIApplication *)application
{
    _bgTask = [application beginBackgroundTaskWithExpirationHandler:^{ [self endBackgroundTaskIfNeeded]; }];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        if ([application applicationState] == UIApplicationStateBackground) [self applicationDidEnterBackground:application];
        else [self endBackgroundTaskIfNeeded];
    });
}

/* "Open in Legacygram" from another app; also the way a launch for that ends up here. */
- (BOOL)application:(UIApplication *)application openURL:(NSURL *)url sourceApplication:(NSString *)source annotation:(id)annotation
{
    return [[TGLFileFlow shared] receiveURL:url];
}

/* A tapped local notification (the app was in background or inactive; while active a notification is never presented). */
- (void)application:(UIApplication *)application didReceiveLocalNotification:(UILocalNotification *)notification
{
    if ([application applicationState] == UIApplicationStateActive) return;
    if ([[TGLCalls shared] handleLocalNotification:notification]) return;       /* a call: the call screen, not a chat */
    [[TGLNotifier sharedNotifier] handleLocalNotification:notification];
}

/* iOS takes the app-switcher snapshot when the app leaves the foreground: cover the window with a plain screen first,
 * so no message text or chat name is left in the snapshot. (Also shown while a call or the notification centre
 * interrupts; removed as soon as the app is active again.) */
- (void)showPrivacyCover
{
    UIImageView *emblem;
    if (_privacyCover || !self.window) return;
    _privacyCover = [[UIView alloc] initWithFrame:self.window.bounds];
    _privacyCover.backgroundColor = [TGLTheme backgroundColor];
    _privacyCover.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    emblem = [[UIImageView alloc] initWithImage:[TGLTheme emblem]];
    emblem.center = CGPointMake(floor(self.window.bounds.size.width / 2), floor(self.window.bounds.size.height / 2));
    emblem.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
                              UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
    if (TGLIsPad())                                  /* the window does not turn with the interface: turn the emblem */
        emblem.transform = CGAffineTransformMakeRotation((CGFloat)(M_PI_2 *
            tgl_layout_top_strip((int)[UIApplication sharedApplication].statusBarOrientation, 768, 1024).quarters));
    [_privacyCover addSubview:emblem];
    [self.window addSubview:_privacyCover];
    [CATransaction flush];
}

- (void)hidePrivacyCover
{
    [_privacyCover removeFromSuperview];
    _privacyCover = nil;
}

- (void)applicationWillResignActive:(UIApplication *)application { [self showPrivacyCover]; }
- (void)applicationDidBecomeActive:(UIApplication *)application
{
    [self hidePrivacyCover];
    [[TGLNotifier sharedNotifier] applicationDidBecomeActive];
    [[TGLCalls shared] applicationDidBecomeActive];
}

- (void)endBackgroundTaskIfNeeded
{
    if (_bgTask != UIBackgroundTaskInvalid) {
        [[UIApplication sharedApplication] endBackgroundTask:_bgTask];
        _bgTask = UIBackgroundTaskInvalid;
    }
}

/* In background iOS suspends the process and its sockets. What we do, in order:
 *   1. ACTIVE PHASE (notifications on, "Stay connected" on, logged in): a UIBackgroundTask keeps the process running (about ten
 *      minutes on iOS 6, we stop 15 s before backgroundTimeRemaining ends) and the client thread keeps serving the connection:
 *      updates are processed and notifications posted at once. This part needs no VoIP at all.
 *   2. Then the client sends a last ping, arms the VoIP watcher (UIBackgroundModes "voip", see TGLKeepAlive.h) and the completion
 *      below ends the task: the app may be suspended; data on the socket or the 10-minute keep-alive handler wake it.
 *   - otherwise (or when that fails): interrupt and close the connection, exactly as before, and keep the process alive only
 *     until the client thread reports that it is done.
 * The task is ended in every case: by the completion, by the expiration handler, or by the return to the foreground. The handler
 * ends the active phase and arms the watcher FIRST (on the main thread, directly), because the task is gone right after it. */
- (void)applicationDidEnterBackground:(UIApplication *)application
{
    BOOL keep = [TGLNotifySettings enabled] && [TGLNotifySettings stayConnected] &&
                [[TGLClient sharedClient] loginInfo].state == TGLLoginStateReady;
    NSTimeInterval remaining, deadline = 0;
    NSUInteger gen;
    [self showPrivacyCover];
    [[TGLNotifier sharedNotifier] applicationDidEnterBackground];
    [[TGLCalls shared] applicationDidEnterBackground];
    [self endBackgroundTaskIfNeeded];
    gen = ++_bgGeneration;
    _bgKeeping = keep;
    _bgTask = [application beginBackgroundTaskWithExpirationHandler:^{ [self backgroundTaskExpired]; }];
    remaining = [application backgroundTimeRemaining];
    if (remaining > 700) remaining = 600;                   /* "unlimited" is not an answer iOS 6 gives to a background task */
    if (remaining < 0) remaining = 0;
    [[TGLDiagnostics shared] setNumber:remaining forKey:@"bgremaining"];
    if (keep && remaining > 20) deadline = [NSDate timeIntervalSinceReferenceDate] + remaining - 15;
    if (keep) {
        /* At least every 10 minutes (the minimum) iOS resumes us for a few seconds to check the connection; set right away so
         * that it also works when the active phase is cut short. Always on the main thread, as here. */
        [application setKeepAliveTimeout:600 handler:^{ [self wakeForReason:TGLWakeTimer]; }];
    }
    [[TGLClient sharedClient] enterBackgroundKeepingConnection:keep activeUntil:deadline completion:^{
        UIApplication *app = [UIApplication sharedApplication];
        if ([[TGLClient sharedClient] keepsConnectionInBackground] && [app applicationState] != UIApplicationStateActive) {
            [app setKeepAliveTimeout:600 handler:^{ [self wakeForReason:TGLWakeTimer]; }];
        } else {
            [app clearKeepAliveTimeout];
        }
        if (gen == _bgGeneration) [self endBackgroundTaskIfNeeded];
    }];
}

/* The system is about to take the background task away. */
- (void)backgroundTaskExpired
{
    if (_bgKeeping) {
        [[TGLClient sharedClient] endActivePhaseExpired];
        [[TGLKeepAlive shared] setWatching:YES];            /* main thread: a direct call, done before the task ends */
    }
    [self endBackgroundTaskIfNeeded];
}

- (void)endCallTask
{
    if (_callTask != UIBackgroundTaskInvalid) {
        [[UIApplication sharedApplication] endBackgroundTask:_callTask];
        _callTask = UIBackgroundTaskInvalid;
    }
}

/* A call takes the client out of the connected background (it polls as in foreground), which ends the tasks that kept us running:
 * while it rings there is no audio yet, so it gets a task of its own. When it is over the background is entered again from the
 * start: new task, new serving time, then the watcher armed. */
- (void)callInBackground:(BOOL)begins
{
    UIApplication *app = [UIApplication sharedApplication];
    BOOL background = [app applicationState] == UIApplicationStateBackground;
    if (begins) {
        if (background && _callTask == UIBackgroundTaskInvalid)
            _callTask = [app beginBackgroundTaskWithExpirationHandler:^{ [self endCallTask]; }];
        return;
    }
    if (background) [self applicationDidEnterBackground:app];
    [self endCallTask];                                     /* after the new task has begun: never a moment without one */
}

- (void)endWakeTask
{
    [[TGLClient sharedClient] wakeTaskEnded];
    [_wakeWatchdog invalidate];
    _wakeWatchdog = nil;
    _wakeGeneration++;                       /* completions of the wakes that were running are void from now on */
    _wakePending = 0;
    if (_wakeTask != UIBackgroundTaskInvalid) {
        [[UIApplication sharedApplication] endBackgroundTask:_wakeTask];
        _wakeTask = UIBackgroundTaskInvalid;
    }
}

/* The client is holding a wake open to stay under the wake budget: move the watchdog to `until` (plus a little), never past the
 * end of the task's own time. The task still always ends: by the client's completion, by this timer, or by iOS's handler. */
- (void)extendWakeWatchdogTo:(NSTimeInterval)until
{
    NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate], fire;
    if (_wakeTask == UIBackgroundTaskInvalid) return;
    fire = until + 4;
    if (fire > _wakeHardEnd) fire = _wakeHardEnd;
    if (fire < now + 2) fire = now + 2;
    [_wakeWatchdog invalidate];
    _wakeWatchdog = [NSTimer scheduledTimerWithTimeInterval:fire - now target:self selector:@selector(endWakeTask) userInfo:nil repeats:NO];
}

/* The system woke the app in background (data on the watched socket, the keep-alive timer, a network change). One bounded piece
 * of work under one background task. Three things end the task: the client's completion, the watchdog, the expiration handler;
 * whichever comes first, and only for the wake that started it. */
- (void)wakeForReason:(TGLWakeReason)reason
{
    UIApplication *app = [UIApplication sharedApplication];
    NSUInteger gen;
    BOOL fresh = NO;
    if ([app applicationState] == UIApplicationStateActive) return;
    [[TGLDiagnostics shared] count:reason == TGLWakeData ? @"wake.data" : reason == TGLWakeTimer ? @"wake.timer" : @"wake.net"];
    if (_wakeTask == UIBackgroundTaskInvalid) {
        /* A new task is a new resume by iOS: the only thing that counts for the wake budget. The watchdog is the usual 25 s,
         * unless the system gives us less; the client may ask to extend it (wake budget) but never past the task's own end. */
        NSTimeInterval remaining, begin = [NSDate timeIntervalSinceReferenceDate], wd;
        fresh = YES;
        _wakeTask = [app beginBackgroundTaskWithExpirationHandler:^{ [self endWakeTask]; }];
        remaining = [app backgroundTimeRemaining];
        if (remaining > 700) remaining = 600;               /* "unlimited" is not an answer iOS 6 gives to a background task */
        if (remaining < 0) remaining = 0;
        _wakeHardEnd = begin + (remaining > 15 ? remaining - 15 : 0);
        wd = remaining - 5 < 25 ? remaining - 5 : 25;
        if (wd < 2) wd = 2;
        _wakeWatchdog = [NSTimer scheduledTimerWithTimeInterval:wd target:self selector:@selector(endWakeTask) userInfo:nil repeats:NO];
    }
    gen = _wakeGeneration;
    _wakePending++;
    [[TGLClient sharedClient] wakeInBackground:reason newWake:fresh taskEnd:_wakeHardEnd completion:^{
        if (gen == _wakeGeneration && _wakePending > 0 && --_wakePending == 0) [self endWakeTask];
    }];
}

- (void)applicationWillEnterForeground:(UIApplication *)application
{
    [application clearKeepAliveTimeout];
    [self endWakeTask];
    [self endCallTask];
    [[TGLClient sharedClient] resume];
    _bgKeeping = NO;
    [self endBackgroundTaskIfNeeded];                       /* the active phase is over: it was only for the background */
}

/* Push registration exists ONLY so that iOS lists the app in Settings > Notifications (a fake signature gets no token, and a
 * token would be useless: nobody could send to it). Nothing is stored or sent, whatever happens. */
- (void)application:(UIApplication *)application didRegisterForRemoteNotificationsWithDeviceToken:(NSData *)deviceToken
{
    (void)deviceToken;
    [[TGLDiagnostics shared] count:@"push.ok"];
}

- (void)application:(UIApplication *)application didFailToRegisterForRemoteNotificationsWithError:(NSError *)error
{
    [[TGLDiagnostics shared] count:@"push.fail"];
    [[TGLDiagnostics shared] setNumber:(double)[error code] forKey:@"pushcode"];     /* the number only, no text */
}

- (void)applicationWillTerminate:(UIApplication *)application
{
    [[TGLClient sharedClient] suspendWithCompletion:nil];
}

@end
