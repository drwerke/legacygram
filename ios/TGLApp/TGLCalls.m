/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLCalls.m: see TGLCalls.h. Main thread only. */
#import "TGLCalls.h"
#import "TGLCallsInternal.h"
#import "TGLCallViewController.h"
#import "TGLClient.h"
#import "TGLAudio.h"
#import "TGLCallAudio.h"
#import "TGLCallCamera.h"
#import "TGLVoicePlayer.h"
#import "TGLSplitViewController.h"
#include "tgl_layout.h"
#include "tgl_callseen.h"
#include "tgl_video.h"
#import <AudioToolbox/AudioToolbox.h>
#import <QuartzCore/QuartzCore.h>

NSString *const TGLCallDidChangeNotification = @"TGLCallDidChange";
NSString *const TGLCallLogDidChangeNotification = @"TGLCallLogDidChange";
static NSString *const kSeenKey = @"tgl.calls.seenDate";

/* userInfo key of every local notification of a call. The chat notifications of TGLNotifier have no such key and ignore these. */
static NSString *const kTGLCallNoteKey = @"org.legacygram.call";
static NSString *const kTGLRingFile = @"ring.wav";
#define TGL_RING_NOTES 12            /* one every 5 s: a minute of ringing, then the call is over anyway (ring timeout 90 s at most) */
#define TGL_RING_NOTE_GAP 5.0
#define TGL_RING_LOOP 3.4            /* the bundled ring is 2.2 s long; the foreground repeats it with a pause */
#define TGL_ENDED_SHOWN 2.2

@implementation TGLCallLogEntry
@synthesize messageID, date, duration, userID, photoID, name, initials, outgoing, missed;
@end

@implementation TGLCallSnapshot
@synthesize phase, outgoing, muted, peerMuted, lowBattery, peerLowBattery, peerID, photoID, callID, name, initials, emoji, cause, duration, published, revision, net, video, camera, peerCamera;
@end

@implementation TGLCalls {
    NSMutableArray *_log;
    BOOL _logLoaded, _logComplete, _logBusy, _logAgain;
    NSInteger _missedUnseen;
    TGLCallSnapshot *_current;
    TGLCallViewController *_vc;
    BOOL _placeholder;                /* the snapshot is our own until the client thread answers */
    int64_t _staleID;                 /* id of the call that ended just before this one: a late snapshot of it is dropped */
    BOOL _ringing;
    int64_t _ringCallID;
    NSString *_ringName;
    NSTimer *_ringTimer;
    SystemSoundID _ringSound;
    BOOL _ringSoundReady;
    NSMutableArray *_notes;           /* scheduled notifications of the ringing call */
    BOOL _needsPresent;
    BOOL _live;                       /* a call exists whose audio belongs to us (calling, ringing out, connecting, talking) */
    BOOL _minimized;                  /* the user left the call screen: only the banner brings it back */
    BOOL _hold, _holdWasMuted;
    NSTimer *_holdTimer;
    UIWindow *_banner;
    UILabel *_bannerLabel;
    BOOL _lowBatterySent, _micAlerted;
    NSTimer *_watch;                  /* once a second during a call: the microphone check and the banner clock */
    BOOL _cameraWish;                 /* the user wants our picture sent; it is, while the app is in front */
    BOOL _cameraSent;                 /* what the call was last told */
    BOOL _videoCamOnly;               /* the notice is about our camera only: the other side is still shown */
    BOOL _videoPaused;
    BOOL _videoSeen, _videoOffNotice;  /* a picture arrived in this call; the governor turned video off */
}

+ (TGLCalls *)shared
{
    static TGLCalls *c;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ c = [[TGLCalls alloc] init]; });
    return c;
}

- (id)init
{
    self = [super init];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _notes = [NSMutableArray array];
        [nc addObserver:self selector:@selector(connectionChanged) name:TGLClientConnectionDidChangeNotification object:nil];
        /* the camera stops in the background and comes back with the app */
        [nc addObserver:self selector:@selector(appStateChanged) name:UIApplicationDidEnterBackgroundNotification object:nil];
        [nc addObserver:self selector:@selector(appStateChanged) name:UIApplicationDidBecomeActiveNotification object:nil];
        [nc addObserver:self selector:@selector(audioEvent:) name:TGLCallAudioDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(batteryChanged) name:UIDeviceBatteryLevelDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(batteryChanged) name:UIDeviceBatteryStateDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(interfaceOrientationChanged) name:UIApplicationDidChangeStatusBarFrameNotification object:nil];
        if (TGLIsPad()) [nc addObserver:self selector:@selector(interfaceOrientationChanged) name:UIApplicationDidChangeStatusBarOrientationNotification object:nil];
    }
    return self;
}

- (TGLCallSnapshot *)current { return _current; }

/* ---- the call log ---- */

- (NSArray *)log { return _log ? [_log copy] : [NSArray array]; }
- (BOOL)logLoaded { return _logLoaded; }
- (BOOL)logComplete { return _logComplete; }
- (NSInteger)missedUnseen { return _missedUnseen; }

- (void)connectionChanged
{
    if ([TGLClient sharedClient].connectionState == TGLConnectionStateConnected && !_logLoaded) [self reloadLog];
}

- (void)reloadLog
{
    if (_logBusy) { _logAgain = YES; return; }                    /* one request at a time; the newest state is asked once more afterwards */
    _logBusy = YES;
    [[TGLClient sharedClient] callCommand:TGLCallCmdLogLoad userID:0 flag:NO];
}

- (void)loadMoreLog
{
    if (_logBusy || !_logLoaded || _logComplete) return;
    _logBusy = YES;
    [[TGLClient sharedClient] callCommand:TGLCallCmdLogLoad userID:0 flag:YES];
}

- (void)deleteLogEntry:(TGLCallLogEntry *)e
{
    if (!e) return;
    [_log removeObject:e];
    [self recountMissed];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallLogDidChangeNotification object:self];
    [[TGLClient sharedClient] callCommand:TGLCallCmdLogDelete userID:e.messageID flag:NO];
}

/* The log as the C bookkeeping wants it (tgl_callseen.h); the seen date lives in the preferences. */
- (tgl_callseen)seenState
{
    NSDate *seen = [[NSUserDefaults standardUserDefaults] objectForKey:kSeenKey];
    tgl_callseen st;
    st.seen = seen ? (int64_t)[seen timeIntervalSince1970] : 0;
    st.unseen = (int)_missedUnseen;
    return st;
}

- (tgl_callseen_entry *)seenEntries:(size_t *)n
{
    NSUInteger i, c = [_log count];
    tgl_callseen_entry *a = (tgl_callseen_entry *)calloc(c ? c : 1, sizeof *a);
    for (i = 0; a && i < c; i++) {
        TGLCallLogEntry *e = [_log objectAtIndex:i];
        a[i].date = (int64_t)[e.date timeIntervalSince1970]; a[i].missed = e.missed ? 1 : 0;
    }
    *n = a ? c : 0;
    return a;
}

- (BOOL)recountMissed        /* YES when the badge changed */
{
    size_t n;
    tgl_callseen st = [self seenState];
    tgl_callseen_entry *a = [self seenEntries:&n];
    BOOL changed = tgl_callseen_recount(&st, a, n) != 0;
    free(a);
    _missedUnseen = st.unseen;
    return changed;
}

- (void)markLogSeen
{
    size_t n;
    tgl_callseen st = [self seenState];
    tgl_callseen_entry *a = [self seenEntries:&n];
    BOOL changed = tgl_callseen_mark(&st, a, n, (int64_t)[[NSDate date] timeIntervalSince1970]) != 0;
    free(a);
    [[NSUserDefaults standardUserDefaults] setObject:[NSDate dateWithTimeIntervalSince1970:(NSTimeInterval)st.seen] forKey:kSeenKey];
    _missedUnseen = st.unseen;
    /* Tell the listeners only when the badge changed: the Calls tab itself listens and marks again. */
    if (changed) [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallLogDidChangeNotification object:self];
}

- (void)clientPublishedLog:(NSArray *)entries complete:(BOOL)complete append:(BOOL)append
{
    if (!_log) _log = [NSMutableArray array];
    _logBusy = NO;
    if (entries) {
        if (!append) [_log removeAllObjects];
        [_log addObjectsFromArray:entries];
        _logLoaded = YES; _logComplete = complete;
    }
    [self recountMissed];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallLogDidChangeNotification object:self];
    if (_logAgain) { _logAgain = NO; [self reloadLog]; }
}
- (BOOL)inCall { return _current && _current.phase != TGLCallPhaseIdle && _current.phase != TGLCallPhaseEnded; }
- (BOOL)appActive { return [UIApplication sharedApplication].applicationState == UIApplicationStateActive; }
- (void)appStateChanged
{
    if (!_live) return;
    [self updateDeviceState];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallDidChangeNotification object:self];
}

/* ---- what the UI may ask ---- */

- (BOOL)canCallPeer:(TGLPeer *)peer
{
    TGLLoginInfo *li = [[TGLClient sharedClient] loginInfo];
    TGLDialog *d;
    if (!peer || peer.type != TGLPeerTypeUser || !li || li.state != TGLLoginStateReady || peer.peerID == li.userID) return NO;
    d = [[TGLChats sharedChats] dialogForPeer:peer];
    return !(d && (d.bot || d.isSelf));
}

- (void)startCallToPeer:(TGLPeer *)peer { [self startCallToPeer:peer video:NO]; }
- (void)startVideoCallToPeer:(TGLPeer *)peer { [self startCallToPeer:peer video:YES]; }

- (void)startCallToPeer:(TGLPeer *)peer video:(BOOL)video
{
    TGLDialog *d;
    TGLCallSnapshot *s;
    if (![self canCallPeer:peer]) return;
    [[TGLVoicePlayer sharedPlayer] stop];                      /* a voice message must not play into a call */
    if ([self inCall]) { [self presentIfNeeded]; return; }
    d = [[TGLChats sharedChats] dialogForPeer:peer];
    s = [[TGLCallSnapshot alloc] init];
    s.phase = TGLCallPhaseCalling; s.outgoing = YES; s.peerID = peer.peerID;
    s.name = d.title ? d.title : @""; s.initials = d.initials ? d.initials : @""; s.photoID = d.photoID;
    s.published = [NSDate date];
    s.video = video; s.camera = video;
    TGLAudioRequestRecordPermission(^(BOOL granted) {
        if (!granted) { [self microphoneDenied]; return; }
        if ([self inCall]) return;                                      /* a call came in while the question was on screen */
        _staleID = _current ? _current.callID : 0;
        _placeholder = YES;
        [self setCurrent:s];
        if (video) { _cameraWish = _cameraSent = YES; [TGLCallAudio shared].speakerOn = YES; [self updateDeviceState]; }
        [[TGLClient sharedClient] callCommand:TGLCallCmdStart userID:peer.peerID flag:video];
    });
}

- (void)accept { [self acceptWithVideo:NO]; }
- (void)acceptWithVideo { [self acceptWithVideo:YES]; }

- (void)acceptWithVideo:(BOOL)video
{
    if (!_current || _current.phase != TGLCallPhaseRingingIn) return;
    TGLAudioRequestRecordPermission(^(BOOL granted) {
        if (!_current || _current.phase != TGLCallPhaseRingingIn) return;
        if (!granted) { [[TGLClient sharedClient] callCommand:TGLCallCmdHangup userID:0 flag:NO]; [self microphoneDenied]; return; }
        if (video) { _cameraWish = _cameraSent = YES; [TGLCallAudio shared].speakerOn = YES; }
        [[TGLClient sharedClient] callCommand:TGLCallCmdAccept userID:0 flag:video];
    });
}

- (void)hangup
{
    if (!_current || _current.phase == TGLCallPhaseEnded) return;
    [[TGLClient sharedClient] callCommand:TGLCallCmdHangup userID:0 flag:NO];
}

- (void)setMuted:(BOOL)muted
{
    if (_hold) _holdWasMuted = muted;                          /* the user's own choice survives the hold */
    if ([self inCall] && !(_hold && !muted)) [[TGLClient sharedClient] callCommand:TGLCallCmdMute userID:0 flag:muted];
}

- (BOOL)speakerOn { return [TGLCallAudio shared].speakerOn; }

- (void)setSpeakerOn:(BOOL)on
{
    [TGLCallAudio shared].speakerOn = on;
    [self updateDeviceState];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallDidChangeNotification object:self];
}

- (BOOL)onHold { return _hold; }

/* ---- video ---- */

- (BOOL)cameraOn { return _cameraWish; }

- (void)setCameraOn:(BOOL)on
{
    if (![self inCall]) return;
    _cameraWish = on;
    if (on) {
        _videoOffNotice = NO;
        _cameraSent = NO;                 /* told again even if it thinks it is on: that is the retry after the governor */
        if (![TGLCallAudio shared].speakerOn) [TGLCallAudio shared].speakerOn = YES;
    }
    [self updateDeviceState];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallDidChangeNotification object:self];
}

- (BOOL)canSwitchCamera { return [TGLCallCamera cameraCount] > 1; }
- (void)switchCamera { [[TGLCallCamera shared] switchCamera]; [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallDidChangeNotification object:self]; }
- (UIView *)localPreview { return [TGLCallCamera shared].preview; }

- (tgl_video_stats)videoStats
{
    __block tgl_video_stats st;
    memset(&st, 0, sizeof st);
    if (_live) [[TGLClient sharedClient] withCallVideo:^(void *v) { tgl_video_stats_get((tgl_video *)v, &st); }];
    return st;
}

- (BOOL)remoteVideo { tgl_video_stats st = [self videoStats]; return st.receiving != 0; }
- (BOOL)videoOff { return _live && _videoOffNotice; }
- (BOOL)videoOffCameraOnly { return _videoCamOnly; }
- (BOOL)videoPaused { return _live && _videoPaused; }

/* The camera runs while the user wants it, the call is being placed or running, and the app is in front. */
- (void)updateCamera
{
    TGLCallCamera *cam = [TGLCallCamera shared];
    BOOL want = _live && _cameraWish && _current.phase != TGLCallPhaseRingingIn && [self appActive];
    if (want && !cam.running) {
        __weak TGLCalls *weak = self;
        cam.rotationChanged = ^(int r) { [weak cameraTurned:r]; };
        [cam start];
        if (!cam.running) { _cameraWish = NO; want = NO; }                      /* no camera could be opened */
        [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallDidChangeNotification object:self];
    } else if (!want && cam.running) {
        [cam stop];
    }
    /* before the call exists (our own placeholder) the start command carries the wish */
    if (_live && !_placeholder && want != _cameraSent) {
        _cameraSent = want;
        [[TGLClient sharedClient] callCommand:TGLCallCmdVideo userID:cam.rotation flag:want];
    }
}

- (void)cameraTurned:(int)rotation
{
    if (_live && !_placeholder && _cameraSent) [[TGLClient sharedClient] callCommand:TGLCallCmdVideo userID:rotation flag:YES];
}

- (void)minimize
{
    if (!_live) return;
    _minimized = YES;
    [self dismissScreen];
    [self updateDeviceState];
}

- (void)microphoneDenied
{
    UIAlertView *a = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:NSLocalizedString(@"chat.voice.denied", nil)
                                               delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
    [a show];
}

/* ---- what the client thread says ---- */

- (void)setCurrent:(TGLCallSnapshot *)s
{
    TGLCallSnapshot *old = _current;
    BOOL wasLive = _live;
    _current = s;
    _live = s && (s.phase == TGLCallPhaseCalling || s.phase == TGLCallPhaseRingingOut || s.phase == TGLCallPhaseConnecting || s.phase == TGLCallPhaseActive);
    if (!wasLive && _live) {                                       /* a new call: earpiece, screen up, nothing sent yet */
        [TGLCallAudio shared].speakerOn = NO;
        _minimized = NO; _micAlerted = NO; _lowBatterySent = NO;
        _cameraWish = _cameraSent = _videoSeen = _videoOffNotice = _videoPaused = NO;
        [self endHold];
    }
    if (s && s.phase == TGLCallPhaseRingingIn) _minimized = NO;
    if (!_live && wasLive) { [self endHold]; _cameraWish = _cameraSent = NO; }
    [self updateRingingFrom:old];
    [self presentIfNeeded];
    [self updateDeviceState];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallDidChangeNotification object:self];
    if (s && s.phase == TGLCallPhaseEnded && (!old || old.phase != TGLCallPhaseEnded)) {      /* the server writes the call into the chat a moment later */
        [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(reloadLog) object:nil];
        [self performSelector:@selector(reloadLog) withObject:nil afterDelay:2.5];
    }
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(dismissEnded) object:nil];
    if (s && s.phase == TGLCallPhaseEnded) [self performSelector:@selector(dismissEnded) withObject:nil afterDelay:_vc ? TGL_ENDED_SHOWN : 0];
}

- (void)clientPublished:(TGLCallSnapshot *)s
{
    if (!s || s.phase == TGLCallPhaseIdle) {                       /* logout or a server switch: nothing of the call is left */
        _placeholder = NO;
        if (!s) { [_log removeAllObjects]; _logLoaded = _logComplete = _logBusy = NO; _missedUnseen = 0; [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallLogDidChangeNotification object:self]; }
        if (_current) { TGLCallSnapshot *old = _current; _current = nil; _live = NO; _cameraWish = _cameraSent = NO; [self endHold]; [self updateRingingFrom:old]; [self dismissScreen]; [self updateDeviceState]; }
        [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallDidChangeNotification object:self];
        return;
    }
    if (_placeholder) {
        if (s.callID != 0 && s.callID == _staleID) return;         /* the end of the previous call, delivered late */
        _placeholder = NO;
    } else if (_current && _current.callID && s.callID && s.callID != _current.callID && _current.phase != TGLCallPhaseEnded) {
        return;                                                    /* a snapshot of another call than the one on screen */
    }
    if (_current && s.callID == _current.callID && s.revision < _current.revision && s.callID) return;
    [self setCurrent:s];
}

- (void)dismissEnded
{
    if (!_current || _current.phase != TGLCallPhaseEnded) return;
    _current = nil;
    _minimized = NO;
    [self dismissScreen];
    [self updateDeviceState];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallDidChangeNotification object:self];
}

/* ---- the screen ---- */

static UIViewController *TGLTopViewController(void)
{
    UIViewController *v = [[[UIApplication sharedApplication] keyWindow] rootViewController];
    while (v.presentedViewController) v = v.presentedViewController;
    return v;
}

- (void)presentIfNeeded
{
    TGLCallViewController *vc;
    UIViewController *top;
    if (!_current) return;
    if (![self appActive]) { _needsPresent = _current.phase != TGLCallPhaseEnded; return; }
    _needsPresent = NO;
    if (_vc) return;                                               /* it listens to TGLCallDidChangeNotification itself */
    if (_minimized && _current.phase != TGLCallPhaseEnded) return; /* the user left it on purpose: the banner brings it back */
    if (_current.phase == TGLCallPhaseEnded && !_minimized) return;/* it ended while nobody looked: no screen for a finished call (after a minimised one: "Call ended" is shown) */
    top = TGLTopViewController();
    if (!top) return;
    _minimized = NO;
    vc = [[TGLCallViewController alloc] init];
    _vc = vc;
    [top presentViewController:vc animated:YES completion:nil];
}

- (void)dismissScreen
{
    TGLCallViewController *vc = _vc;
    _vc = nil;
    if (vc && vc.presentingViewController) [vc.presentingViewController dismissViewControllerAnimated:YES completion:nil];
}

/* ---- ringing: the tone while the app is in front, notifications while it is not ---- */

- (void)updateRingingFrom:(TGLCallSnapshot *)old
{
    BOOL want = _current && _current.phase == TGLCallPhaseRingingIn;
    if (want && !_ringing) {
        _ringing = YES;
        _ringCallID = _current.callID;
        _ringName = [_current.name length] ? _current.name : NSLocalizedString(@"call.unknown", nil);
        [[TGLVoicePlayer sharedPlayer] stop];                      /* a voice message must not talk over the ring */
        [self startRingingNow];
    } else if (!want && _ringing) {
        BOOL unanswered = _current == nil || (_current.phase == TGLCallPhaseEnded && (_current.cause == TGLCallEndMissed || _current.cause == TGLCallEndRemoteHangup));
        _ringing = NO;
        [self stopRingingNow];
        if (unanswered && ![self appActive] && _ringCallID == (old ? old.callID : 0)) [self postMissedNotification];
    }
}

- (void)startRingingNow
{
    if ([self appActive]) {
        [self playRingOnce];
        _ringTimer = [NSTimer scheduledTimerWithTimeInterval:TGL_RING_LOOP target:self selector:@selector(ringTick) userInfo:nil repeats:YES];
    } else {
        [self scheduleRingNotifications];
    }
}

- (void)stopRingingNow
{
    [_ringTimer invalidate];
    _ringTimer = nil;
    [self cancelNotifications];
}

- (void)ringTick { if (_ringing) [self playRingOnce]; else [self stopRingingNow]; }

- (void)playRingOnce
{
    if (!_ringSoundReady) {
        NSURL *url = [[NSBundle mainBundle] URLForResource:@"ring" withExtension:@"wav"];
        if (url && AudioServicesCreateSystemSoundID((__bridge CFURLRef)url, &_ringSound) == kAudioServicesNoError) _ringSoundReady = YES;
    }
    if (_ringSoundReady) AudioServicesPlaySystemSound(_ringSound);
    if (UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPhone) AudioServicesPlaySystemSound(kSystemSoundID_Vibrate);
}

- (UILocalNotification *)noteWithBody:(NSString *)body fire:(NSTimeInterval)delay sound:(NSString *)sound
{
    UILocalNotification *n = [[UILocalNotification alloc] init];
    n.fireDate = delay > 0 ? [NSDate dateWithTimeIntervalSinceNow:delay] : nil;
    n.timeZone = nil;
    n.alertBody = body;
    n.alertAction = NSLocalizedString(@"call.notify.action", nil);
    n.hasAction = YES;
    n.soundName = sound;
    n.userInfo = [NSDictionary dictionaryWithObject:[NSNumber numberWithLongLong:_ringCallID] forKey:kTGLCallNoteKey];
    return n;
}

- (void)scheduleRingNotifications
{
    NSString *body = [NSString stringWithFormat:NSLocalizedString(@"call.notify.incoming", nil), _ringName];
    UIApplication *app = [UIApplication sharedApplication];
    int i;
    [self cancelNotifications];
    for (i = 0; i < TGL_RING_NOTES; i++) {
        UILocalNotification *n = [self noteWithBody:body fire:0.2 + i * TGL_RING_NOTE_GAP sound:kTGLRingFile];
        [app scheduleLocalNotification:n];
        [_notes addObject:n];
    }
}

- (void)cancelNotifications
{
    UIApplication *app = [UIApplication sharedApplication];
    for (UILocalNotification *n in _notes) [app cancelLocalNotification:n];
    [_notes removeAllObjects];
}

- (void)postMissedNotification
{
    NSString *body = [NSString stringWithFormat:NSLocalizedString(@"call.notify.missed", nil), _ringName ? _ringName : @""];
    UILocalNotification *n = [self noteWithBody:body fire:0 sound:UILocalNotificationDefaultSoundName];
    n.hasAction = NO;
    [[UIApplication sharedApplication] presentLocalNotificationNow:n];
}


/* ---- the device around a call ---- */

/* Proximity sensor, auto-lock, battery monitoring, the banner and the once-a-second watch. Main thread; cheap; called after every change. */
- (void)updateDeviceState
{
    UIDevice *d = [UIDevice currentDevice];
    BOOL active = [self appActive], talking = _live && (_current.phase == TGLCallPhaseConnecting || _current.phase == TGLCallPhaseActive);
    BOOL near;
    [self updateCamera];
    near = talking && active && !_cameraWish && !_videoSeen && ![TGLCallAudio shared].speakerOn && ![TGLCallAudio shared].externalRoute && TGLAudioHasEarpiece();
    if (d.proximityMonitoringEnabled != near) d.proximityMonitoringEnabled = near;           /* the system blanks the screen at the ear */
    [UIApplication sharedApplication].idleTimerDisabled = _live && active;                   /* no auto-lock while the call is on screen */
    if (d.batteryMonitoringEnabled != _live) d.batteryMonitoringEnabled = _live;
    if (_live) {
        [self batteryChanged];
        if (!_watch) _watch = [NSTimer scheduledTimerWithTimeInterval:1.0 target:self selector:@selector(watchTick) userInfo:nil repeats:YES];
    } else {
        [_watch invalidate]; _watch = nil;
    }
    [self updateBanner];
}

- (void)batteryChanged
{
    UIDevice *d = [UIDevice currentDevice];
    BOOL low = d.batteryMonitoringEnabled && d.batteryLevel >= 0 && d.batteryLevel < 0.10f && d.batteryState == UIDeviceBatteryStateUnplugged;
    if (!_live || low == _lowBatterySent) return;
    _lowBatterySent = low;
    [[TGLClient sharedClient] callCommand:TGLCallCmdBattery userID:0 flag:low];
}

- (void)watchTick
{
    if (!_live) return;
    [self updateVideoBackground];                               /* a call that began while in the back */
    {
        tgl_video_stats st = [self videoStats];
        if (st.receiving && !_videoSeen) {                      /* the first picture: loudspeaker, as the phone is now held away */
            _videoSeen = YES;
            [TGLCallAudio shared].speakerOn = YES;
            [self updateDeviceState];
            [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallDidChangeNotification object:self];
        }
        if (_videoPaused != (st.paused || st.tx_paused)) {
            _videoPaused = st.paused || st.tx_paused;
            [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallDidChangeNotification object:self];
        }
        if (st.off) _videoCamOnly = NO;
        else if (st.tx_off && !_videoOffNotice) _videoCamOnly = YES;
        if ((st.off || st.tx_off) && !_videoOffNotice) {                       /* the governor gave up: our camera goes off too */
            _videoOffNotice = YES;
            _cameraWish = NO;
            [self updateDeviceState];
            [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallDidChangeNotification object:self];
        }
    }
    if (!_micAlerted && [TGLCallAudio shared].inputLooksDead) {                 /* iOS 6 has no permission API: a refusal looks like silence */
        _micAlerted = YES;
        [self microphoneDenied];
    }
    if (_banner && !_banner.hidden) [self updateBannerText];
}

/* ---- interruptions, routes, failures ---- */

- (void)audioEvent:(NSNotification *)n
{
    TGLCallAudioEvent e = (TGLCallAudioEvent)[[[n userInfo] objectForKey:@"event"] integerValue];
    if (!_live) return;
    switch (e) {
    case TGLCallAudioEventInterruptionBegan:
        if (!_hold) {
            _hold = YES;
            _holdWasMuted = _current.muted;
            [[TGLClient sharedClient] callCommand:TGLCallCmdMute userID:0 flag:YES];     /* the peer hears nothing and is told */
            [_holdTimer invalidate];
            _holdTimer = [NSTimer scheduledTimerWithTimeInterval:60 target:self selector:@selector(holdExpired) userInfo:nil repeats:NO];
        }
        break;
    case TGLCallAudioEventInterruptionEndedResume:
        if (_hold) {
            [[TGLCallAudio shared] resume];
            [self endHold];
            if (!_holdWasMuted) [[TGLClient sharedClient] callCommand:TGLCallCmdMute userID:0 flag:NO];
        }
        break;
    case TGLCallAudioEventInterruptionEndedNoResume:
        break;                                                          /* stay on hold: the timer ends the call if nobody comes back */
    case TGLCallAudioEventRouteChanged:
        break;
    case TGLCallAudioEventFailed: {
        UIAlertView *a = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:NSLocalizedString(@"call.audio.failed", nil)
                                                   delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
        [a show];
        [self hangup];
        break;
    }
    }
    [self updateDeviceState];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallDidChangeNotification object:self];
}

- (void)endHold
{
    [_holdTimer invalidate];
    _holdTimer = nil;
    if (_hold) { _hold = NO; [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallDidChangeNotification object:self]; }
}

- (void)holdExpired
{
    _holdTimer = nil;
    if (_hold) [self hangup];
}

/* ---- the banner over the status bar ---- */

- (void)updateBannerText
{
    NSString *t = NSLocalizedString(@"call.banner", nil);
    if (_current && _current.phase == TGLCallPhaseActive) {
        NSInteger sec = _current.duration + (NSInteger)[[NSDate date] timeIntervalSinceDate:_current.published];
        if (sec < 0) sec = 0;
        t = [NSString stringWithFormat:@"%@ - %02ld:%02ld", t, (long)(sec / 60), (long)(sec % 60)];
    }
    _bannerLabel.text = t;
}

- (void)bannerTapped
{
    _minimized = NO;
    [self presentIfNeeded];
    [self updateDeviceState];
}

- (void)updateBanner
{
    BOOL portrait = UIInterfaceOrientationIsPortrait([UIApplication sharedApplication].statusBarOrientation);
    /* On a phone the overlay is a plain portrait strip (the app is portrait only). On iPad it is turned with the interface. */
    BOOL show = _live && _minimized && !_vc && [self appActive] && (portrait || TGLIsPad());
    if (!show) { if (_banner) _banner.hidden = YES; return; }
    if (!_banner) {
        CGRect f = CGRectMake(0, 0, [UIScreen mainScreen].bounds.size.width, 20);
        UIButton *tap;
        _banner = [[UIWindow alloc] initWithFrame:f];
        _banner.windowLevel = UIWindowLevelStatusBar + 1;
        _banner.backgroundColor = [UIColor colorWithRed:0.20 green:0.67 blue:0.27 alpha:1];
        _bannerLabel = [[UILabel alloc] initWithFrame:f];
        _bannerLabel.backgroundColor = [UIColor clearColor];
        _bannerLabel.textColor = [UIColor whiteColor];
        _bannerLabel.font = [UIFont boldSystemFontOfSize:13];
        _bannerLabel.textAlignment = NSTextAlignmentCenter;
        _bannerLabel.autoresizingMask = UIViewAutoresizingFlexibleWidth;
        [_banner addSubview:_bannerLabel];
        tap = [UIButton buttonWithType:UIButtonTypeCustom];
        tap.frame = f;
        tap.autoresizingMask = UIViewAutoresizingFlexibleWidth;
        [tap addTarget:self action:@selector(bannerTapped) forControlEvents:UIControlEventTouchUpInside];
        [_banner addSubview:tap];
    }
    if (TGLIsPad()) {                                              /* bounds, centre and transform: a turned view has no usable frame */
        CGSize sc = [UIScreen mainScreen].bounds.size;
        tgl_strip s = tgl_layout_top_strip((int)[UIApplication sharedApplication].statusBarOrientation, (int)sc.width, (int)sc.height);
        _banner.transform = CGAffineTransformMakeRotation((CGFloat)(s.quarters * M_PI_2));
        _banner.bounds = CGRectMake(0, 0, s.length, TGL_LAYOUT_STATUS_HEIGHT);
        _banner.center = CGPointMake(s.center_x, s.center_y);
    } else {
        _banner.frame = CGRectMake(0, 0, [UIScreen mainScreen].bounds.size.width, 20);
    }
    [self updateBannerText];
    _banner.hidden = NO;                                           /* visible, but never key: the app's own window keeps the keyboard */
}

- (void)interfaceOrientationChanged { [self updateBanner]; }

/* ---- lifecycle ---- */

- (BOOL)handleLocalNotification:(UILocalNotification *)notification
{
    id v = [[notification userInfo] objectForKey:kTGLCallNoteKey];
    if (![v isKindOfClass:[NSNumber class]]) return NO;
    _needsPresent = YES;
    [self presentIfNeeded];
    return YES;
}

- (void)localNotificationsWereCancelled
{
    [_notes removeAllObjects];
    if (_ringing && ![self appActive]) [self scheduleRingNotifications];
}

/* iOS takes the video hardware away from an app in the background: the sessions are closed and made again on return. */
- (void)updateVideoBackground
{
    int back = [UIApplication sharedApplication].applicationState == UIApplicationStateBackground;
    [[TGLClient sharedClient] withCallVideo:^(void *v) { tgl_video_set_background((tgl_video *)v, back); }];
}

- (void)applicationDidBecomeActive
{
    [self updateVideoBackground];
    if (_ringing) { [self stopRingingNow]; [self startRingingNow]; }       /* from notifications to the tone */
    else [self cancelNotifications];
    [self presentIfNeeded];
    [self updateDeviceState];
}

- (void)applicationDidEnterBackground
{
    [[TGLClient sharedClient] withCallVideo:^(void *v) { tgl_video_set_background((tgl_video *)v, 1); }];
    if (_ringing) { [self stopRingingNow]; [self startRingingNow]; }       /* from the tone to notifications */
    [self updateDeviceState];                                               /* the proximity sensor and the banner are for the screen that is on */
}

/* ---- a drawn camera and receiver ---- */

+ (UIImage *)cameraGlyphWithSize:(CGFloat)s color:(UIColor *)color
{
    UIImage *img;
    UIBezierPath *lens = [UIBezierPath bezierPath];
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(s, s), NO, 0);
    [color setFill];
    [[UIBezierPath bezierPathWithRoundedRect:CGRectMake(s * 0.04, s * 0.28, s * 0.62, s * 0.44) cornerRadius:s * 0.08] fill];
    [lens moveToPoint:CGPointMake(s * 0.70, s * 0.50)];
    [lens addLineToPoint:CGPointMake(s * 0.96, s * 0.30)];
    [lens addLineToPoint:CGPointMake(s * 0.96, s * 0.70)];
    [lens closePath];
    [lens fill];
    img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    return img;
}

/* The outline is designed lying flat, hollow side down, about 2 units wide and centred on x = 0; it is then turned so that the
 * earpiece is at the upper left, as on the classic telephone sign. The dark copy one point higher is the engraved look of
 * iOS 6 bars. */
+ (UIImage *)receiverGlyphWithSize:(CGFloat)s color:(UIColor *)color
{
    static const CGFloat k[7][6] = {                /* right half: two control points and an end point each */
        { 0.38f, -0.44f, 0.74f, -0.33f, 0.93f, -0.08f },    /* back of the handle */
        { 1.01f,  0.03f, 1.02f,  0.14f, 1.00f,  0.27f },    /* shoulder */
        { 0.98f,  0.37f, 0.92f,  0.40f, 0.83f,  0.39f },    /* corner of the pad */
        { 0.83f,  0.39f, 0.53f,  0.34f, 0.53f,  0.34f },    /* face of the pad */
        { 0.44f,  0.32f, 0.40f,  0.27f, 0.40f,  0.18f },
        { 0.40f,  0.06f, 0.36f,  0.02f, 0.27f,  0.00f },    /* neck */
        { 0.18f, -0.02f, 0.09f, -0.03f, 0.00f, -0.03f } };  /* inner side of the handle */
    const CGFloat scale = s * 0.46f / 0.825f;       /* 0.825: half the size of the turned outline */
    UIImage *img;
    CGContextRef c;
    int pass, side, i;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(s, s), NO, 0);
    c = UIGraphicsGetCurrentContext();
    for (pass = 0; pass < 2; pass++) {
        CGContextSaveGState(c);
        CGContextTranslateCTM(c, s / 2, s / 2 - (pass ? 0 : 1));
        CGContextScaleCTM(c, scale, scale);
        CGContextTranslateCTM(c, -0.126f, 0.126f);  /* the middle of the turned outline */
        CGContextRotateCTM(c, (CGFloat)(-M_PI * 0.75));
        CGContextTranslateCTM(c, 0, 0.03f);
        for (side = 1; side >= -1; side -= 2) {
            CGContextMoveToPoint(c, 0, -0.44f);
            for (i = 0; i < 7; i++)
                CGContextAddCurveToPoint(c, side * k[i][0], k[i][1], side * k[i][2], k[i][3], side * k[i][4], k[i][5]);
            CGContextClosePath(c);
        }
        CGContextSetFillColorWithColor(c, pass ? color.CGColor : [UIColor colorWithRed:0.1f green:0.18f blue:0.3f alpha:0.55f].CGColor);
        /* the halves share an edge: a hairline stroke hides the seam antialiasing would leave there */
        CGContextSetStrokeColorWithColor(c, pass ? color.CGColor : [UIColor clearColor].CGColor);
        CGContextSetLineWidth(c, 0.02f);
        CGContextDrawPath(c, pass ? kCGPathFillStroke : kCGPathFill);
        CGContextRestoreGState(c);
    }
    img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    return img;
}

@end
