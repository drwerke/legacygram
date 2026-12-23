/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLCallViewController.m: see TGLCallViewController.h. Frames, no Auto Layout (iOS 6). */
#import "TGLCallViewController.h"
#import "TGLAudio.h"
#import "TGLCalls.h"
#import "TGLCallVideoView.h"
#import "TGLSplitViewController.h"
#import "TGLEmojiText.h"
#import "TGLImages.h"
#import "TGLTheme.h"
#import <QuartzCore/QuartzCore.h>

#define kAvatar 90.0
#define kDegradeHoldSeconds 2.0                  /* a weak or reconnecting note must last this long before it is shown (cosmetic: audio is not touched) */

@implementation TGLCallViewController {
    UIImageView *_avatar;
    UILabel *_status, *_note, *_hint;
    TGLEmojiLabel *_emoji, *_name;                              /* the name may hold emoji: drawn with our own glyphs */
    NSDate *_degradedSince;                                     /* when the current weak/reconnecting state began, nil while fine */
    TGLCallNet _degradedKind;
    UIButton *_accept, *_decline, *_hangup, *_mute, *_speaker, *_back;
    TGLAvatarSource *_source;
    NSTimer *_timer;
    TGLCallVideoView *_remote;                                  /* the other side's picture, behind everything; made when first needed */
    UIButton *_camera, *_flip, *_acceptVideo;
    BOOL _videoMode, _visible;
}

- (void)loadView
{
    UIView *v = [[UIView alloc] initWithFrame:[UIScreen mainScreen].bounds];
    v.backgroundColor = [UIColor colorWithRed:0.10 green:0.17 blue:0.27 alpha:1];
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.view = v;
}

- (UILabel *)labelWithSize:(CGFloat)size bold:(BOOL)bold
{
    UILabel *l = [[UILabel alloc] initWithFrame:CGRectZero];
    l.backgroundColor = [UIColor clearColor];
    l.textColor = [UIColor whiteColor];
    l.shadowColor = [UIColor colorWithWhite:0 alpha:0.5];
    l.shadowOffset = CGSizeMake(0, -1);
    l.textAlignment = NSTextAlignmentCenter;
    l.font = bold ? [UIFont boldSystemFontOfSize:size] : [UIFont systemFontOfSize:size];
    l.adjustsFontSizeToFitWidth = YES;
    l.minimumScaleFactor = 0.6;
    [self.view addSubview:l];
    return l;
}

- (void)viewDidLoad
{
    __weak TGLCallViewController *weak = self;
    [super viewDidLoad];
    _avatar = [[UIImageView alloc] initWithFrame:CGRectMake(0, 0, kAvatar, kAvatar)];
    _avatar.layer.cornerRadius = 12;
    _avatar.layer.masksToBounds = YES;
    [self.view addSubview:_avatar];
    _name = [[TGLEmojiLabel alloc] initWithFrame:CGRectZero];
    _name.font = [UIFont boldSystemFontOfSize:26];
    _name.textColor = [UIColor whiteColor];
    _name.shadowColor = [UIColor colorWithWhite:0 alpha:0.5];
    _name.shadowOffset = CGSizeMake(0, -1);
    _name.textAlignment = NSTextAlignmentCenter;
    _name.numberOfLines = 1;
    [self.view addSubview:_name];
    _status = [self labelWithSize:18 bold:NO];
    _status.textColor = [UIColor colorWithWhite:0.85 alpha:1];
    _note = [self labelWithSize:13 bold:YES];
    _hint = [self labelWithSize:12 bold:NO];
    _hint.textColor = [UIColor colorWithWhite:0.7 alpha:1];
    _hint.numberOfLines = 2;
    _hint.adjustsFontSizeToFitWidth = NO;
    _emoji = [[TGLEmojiLabel alloc] initWithFrame:CGRectZero];
    _emoji.font = [UIFont systemFontOfSize:36];
    _emoji.textColor = [UIColor whiteColor];
    _emoji.textAlignment = NSTextAlignmentCenter;
    _emoji.numberOfLines = 1;
    _emoji.userInteractionEnabled = YES;                           /* a tap explains what the four pictures are */
    [_emoji addGestureRecognizer:[[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(emojiTapped)]];
    [self.view addSubview:_emoji];
    _accept = [TGLTheme buttonWithStyle:TGLButtonGreen title:NSLocalizedString(@"call.accept", nil)];
    _decline = [TGLTheme buttonWithStyle:TGLButtonRed title:NSLocalizedString(@"call.decline", nil)];
    _hangup = [TGLTheme buttonWithStyle:TGLButtonRed title:NSLocalizedString(@"call.hangup", nil)];
    _mute = [TGLTheme buttonWithStyle:TGLButtonGrey title:NSLocalizedString(@"call.mute", nil)];
    [_accept addTarget:self action:@selector(acceptTapped) forControlEvents:UIControlEventTouchUpInside];
    [_decline addTarget:self action:@selector(hangupTapped) forControlEvents:UIControlEventTouchUpInside];
    [_hangup addTarget:self action:@selector(hangupTapped) forControlEvents:UIControlEventTouchUpInside];
    [_mute addTarget:self action:@selector(muteTapped) forControlEvents:UIControlEventTouchUpInside];
    _speaker = [TGLTheme buttonWithStyle:TGLButtonGrey title:NSLocalizedString(@"call.speaker", nil)];
    [_speaker addTarget:self action:@selector(speakerTapped) forControlEvents:UIControlEventTouchUpInside];
    _back = [UIButton buttonWithType:UIButtonTypeCustom];
    [_back setTitle:[@"\u2039 " stringByAppendingString:NSLocalizedString(@"call.back", nil)] forState:UIControlStateNormal];
    _back.titleLabel.font = [UIFont boldSystemFontOfSize:15];
    _back.backgroundColor = [UIColor colorWithWhite:0 alpha:0.28];
    _back.layer.cornerRadius = 6;
    [_back addTarget:self action:@selector(backTapped) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:_back];
    [self.view addSubview:_speaker];
    [self.view addSubview:_accept];
    [self.view addSubview:_decline];
    [self.view addSubview:_hangup];
    [self.view addSubview:_mute];
    _camera = [TGLTheme buttonWithStyle:TGLButtonGrey title:NSLocalizedString(@"call.camera", nil)];
    _flip = [TGLTheme buttonWithStyle:TGLButtonGrey title:NSLocalizedString(@"call.switch", nil)];
    _acceptVideo = [TGLTheme buttonWithStyle:TGLButtonGreen title:NSLocalizedString(@"call.accept.video", nil)];
    [_camera addTarget:self action:@selector(cameraTapped) forControlEvents:UIControlEventTouchUpInside];
    [_flip addTarget:self action:@selector(flipTapped) forControlEvents:UIControlEventTouchUpInside];
    [_acceptVideo addTarget:self action:@selector(acceptVideoTapped) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:_camera];
    [self.view addSubview:_flip];
    [self.view addSubview:_acceptVideo];
    _source = [[TGLAvatarSource alloc] init];
    _source.changed = ^{ [weak refresh]; };
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(refresh) name:TGLCallDidChangeNotification object:nil];
    [self refresh];
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [_timer invalidate];
    _timer = [NSTimer scheduledTimerWithTimeInterval:0.5 target:self selector:@selector(refresh) userInfo:nil repeats:YES];
    _visible = YES;
    [self refresh];
}

- (void)viewWillDisappear:(BOOL)animated
{
    [_timer invalidate];
    _timer = nil;
    _visible = NO;
    _remote.drawing = NO;                                       /* the display link would keep the view alive */
    [super viewWillDisappear:animated];
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

/* ---- actions ---- */
- (void)acceptTapped { [[TGLCalls shared] accept]; }
- (void)hangupTapped { [[TGLCalls shared] hangup]; }
- (void)muteTapped { [[TGLCalls shared] setMuted:![TGLCalls shared].current.muted]; }
- (void)speakerTapped { [TGLCalls shared].speakerOn = ![TGLCalls shared].speakerOn; }
- (void)backTapped { [[TGLCalls shared] minimize]; }
- (void)cameraTapped { [TGLCalls shared].cameraOn = ![TGLCalls shared].cameraOn; }
- (void)flipTapped { [[TGLCalls shared] switchCamera]; }
- (void)acceptVideoTapped { [[TGLCalls shared] acceptWithVideo]; }

- (void)emojiTapped
{
    TGLCallSnapshot *s = [TGLCalls shared].current;
    NSString *who = s && [s.name length] ? s.name : NSLocalizedString(@"call.unknown", nil);
    UIAlertView *a;
    if (!s || !s.emoji) return;
    a = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"call.key.title", nil)
                                   message:[NSString stringWithFormat:NSLocalizedString(@"call.key.explain", nil), who]
                                  delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
    [a show];
}

/* ---- texts ---- */

- (NSString *)endText:(TGLCallEnd)cause
{
    switch (cause) {
    case TGLCallEndDeclined:    return NSLocalizedString(@"call.end.declined", nil);
    case TGLCallEndMissed:      return NSLocalizedString(@"call.end.missed", nil);
    case TGLCallEndBusy:        return NSLocalizedString(@"call.end.busy", nil);
    case TGLCallEndFailed:      return NSLocalizedString(@"call.end.failed", nil);
    case TGLCallEndUnsupported: return NSLocalizedString(@"call.end.unsupported", nil);
    case TGLCallEndPrivacy:     return NSLocalizedString(@"call.end.privacy", nil);
    case TGLCallEndNetwork:     return NSLocalizedString(@"call.end.network", nil);
    case TGLCallEndNoMedia:     return NSLocalizedString(@"call.end.network", nil);
    default:                    return NSLocalizedString(@"call.end.ended", nil);
    }
}

- (NSString *)statusFor:(TGLCallSnapshot *)s
{
    switch (s.phase) {
    case TGLCallPhaseCalling:    return NSLocalizedString(@"call.status.calling", nil);
    case TGLCallPhaseRingingOut: return NSLocalizedString(@"call.status.ringing", nil);
    case TGLCallPhaseRingingIn:  return s.video ? NSLocalizedString(@"call.status.incoming.video", nil) : NSLocalizedString(@"call.status.incoming", nil);
    case TGLCallPhaseConnecting: return NSLocalizedString(@"call.status.connecting", nil);
    case TGLCallPhaseActive: {
        NSInteger t = s.duration + (NSInteger)[[NSDate date] timeIntervalSinceDate:s.published];
        if ([TGLCalls shared].onHold) return NSLocalizedString(@"call.status.hold", nil);
        if (t < 0) t = 0;
        return [NSString stringWithFormat:@"%02ld:%02ld", (long)(t / 60), (long)(t % 60)];
    }
    case TGLCallPhaseEnded: {
        BOOL talked = s.duration > 0 && (s.cause == TGLCallEndNone || s.cause == TGLCallEndLocalHangup || s.cause == TGLCallEndRemoteHangup || s.cause == TGLCallEndNetwork);
        if (talked && (s.cause == TGLCallEndNone || s.cause == TGLCallEndLocalHangup || s.cause == TGLCallEndRemoteHangup))
            return [NSString stringWithFormat:NSLocalizedString(@"call.end.duration", nil), [NSString stringWithFormat:@"%ld:%02ld", (long)(s.duration / 60), (long)(s.duration % 60)]];
        return [self endText:s.cause];
    }
    default:                     return @"";
    }
}

/* The small line under the status: how the connection is, what the other side did. Colour says how worried to be. */
- (NSString *)noteFor:(TGLCallSnapshot *)s colour:(UIColor **)colour
{
    *colour = [UIColor colorWithRed:0.62 green:0.92 blue:0.62 alpha:1];
    if (s.phase != TGLCallPhaseActive) { _degradedSince = nil; return @""; }       /* Connecting already says so in the status line */
    {   /* Weak and Reconnecting are shown only when they last: a blink of 1 s changes nothing for the user */
        BOOL bad = s.net == TGLCallNetReconnecting || s.net == TGLCallNetWeak;
        if (!bad) _degradedSince = nil;
        else {
            if (!_degradedSince || _degradedKind != s.net) { _degradedSince = [NSDate date]; _degradedKind = s.net; }
            if ([[NSDate date] timeIntervalSinceDate:_degradedSince] >= kDegradeHoldSeconds) {
                if (s.net == TGLCallNetReconnecting) { *colour = [UIColor colorWithRed:1 green:0.55 blue:0.45 alpha:1]; return NSLocalizedString(@"call.status.reconnecting", nil); }
                *colour = [UIColor colorWithWhite:0.72 alpha:1];                       /* weak: a quiet grey, not an alarm */
                return NSLocalizedString(@"call.status.weak", nil);
            }
        }
    }
    if ([TGLCalls shared].videoOff) { *colour = [UIColor colorWithRed:1 green:0.8 blue:0.4 alpha:1]; return [TGLCalls shared].videoOffCameraOnly ? NSLocalizedString(@"call.video.camera_off", nil) : NSLocalizedString(@"call.video.off", nil); }
    if ([TGLCalls shared].videoPaused) { *colour = [UIColor colorWithRed:1 green:0.8 blue:0.4 alpha:1]; return NSLocalizedString(@"call.video.paused", nil); }
    if (s.peerMuted) { *colour = [UIColor colorWithWhite:0.85 alpha:1]; return NSLocalizedString(@"call.peer.muted", nil); }
    if (s.peerLowBattery) { *colour = [UIColor colorWithRed:1 green:0.8 blue:0.4 alpha:1]; return NSLocalizedString(@"call.peer.battery", nil); }
    return NSLocalizedString(@"call.status.connected", nil);
}

- (void)refresh
{
    TGLCallSnapshot *s = [TGLCalls shared].current;
    BOOL ringingIn, ended, live;
    if (!s) return;                                           /* TGLCalls is about to dismiss us */
    ringingIn = s.phase == TGLCallPhaseRingingIn;
    ended = s.phase == TGLCallPhaseEnded;
    live = !ringingIn && !ended;
    _name.text = [s.name length] ? s.name : NSLocalizedString(@"call.unknown", nil);
    _status.text = [self statusFor:s];
    {
        UIColor *c = nil;
        _note.text = ended ? @"" : [self noteFor:s colour:&c];
        if (c) _note.textColor = c;
    }
    if (s.emoji && !ended) {
        _emoji.text = [s.emoji componentsJoinedByString:@" "];
        _hint.text = NSLocalizedString(@"call.key.hint", nil);
    } else {
        _emoji.text = @"";
        _hint.text = @"";
    }
    _accept.hidden = _decline.hidden = !ringingIn;
    _hangup.hidden = !live || s.phase == TGLCallPhaseIdle;
    _mute.hidden = !(s.phase == TGLCallPhaseConnecting || s.phase == TGLCallPhaseActive);
    _speaker.hidden = _mute.hidden || !TGLAudioHasEarpiece();
    _back.hidden = !live || s.phase == TGLCallPhaseIdle;
    [_mute setTitle:s.muted ? NSLocalizedString(@"call.unmute", nil) : NSLocalizedString(@"call.mute", nil) forState:UIControlStateNormal];
    [_speaker setTitle:[TGLCalls shared].speakerOn ? NSLocalizedString(@"call.earpiece", nil) : NSLocalizedString(@"call.speaker", nil) forState:UIControlStateNormal];
    _acceptVideo.hidden = !(ringingIn && s.video);
    _camera.hidden = _mute.hidden;
    [_camera setTitle:[TGLCalls shared].cameraOn ? NSLocalizedString(@"call.camera.off", nil) : NSLocalizedString(@"call.camera", nil) forState:UIControlStateNormal];
    [self refreshVideoFor:s ended:ended];
    if (s.peerID) {
        [_source setPeerType:TGLPeerTypeUser peerID:s.peerID photoID:s.photoID points:kAvatar];
        _avatar.image = _source.image ? _source.image : [TGLTheme avatarWithInitials:s.initials userID:s.peerID size:kAvatar];
    }
    [self.view setNeedsLayout];
}

/* The pictures: the other side full screen, ours in a corner. */
- (void)refreshVideoFor:(TGLCallSnapshot *)s ended:(BOOL)ended
{
    TGLCalls *calls = [TGLCalls shared];
    BOOL remote = !ended && calls.remoteVideo;
    UIView *mine = ended ? nil : calls.localPreview;
    if (remote && !_remote) {
        _remote = [[TGLCallVideoView alloc] initWithFrame:self.view.bounds];
        _remote.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        [self.view insertSubview:_remote atIndex:0];
    }
    _remote.hidden = !remote;
    _remote.drawing = remote && _visible;
    if (mine && mine.superview != self.view) {
        if (_remote) [self.view insertSubview:mine aboveSubview:_remote]; else [self.view insertSubview:mine atIndex:0];
    }
    _videoMode = remote || mine != nil;
    _avatar.hidden = _videoMode;
    if (_videoMode) _hint.text = @"";
    _flip.hidden = !(mine && calls.canSwitchCamera && !_camera.hidden);
}

/* ---- layout ---- */

- (void)viewDidLayoutSubviews
{
    CGRect b = self.view.bounds;
    CGFloat w = b.size.width, h = b.size.height, col = MIN(w - 40, 420), x = floor((w - col) / 2), y;
    CGFloat bh = 44, by, rowH = 40, gap = 12, bw, extra = MAX(0, MIN(h - 480, 120));
    BOOL compact = h < 400;
    /* bottom up: End, then Mute | Speaker; the rest is stacked from the top and must end above them */
    by = h - bh - (compact ? 12 : 16);
    y = compact ? 20 : 36 + floor(extra * 0.25);
    _back.frame = CGRectMake(12, 24, 78, 32);
    _avatar.frame = CGRectMake(floor((w - kAvatar) / 2), y, kAvatar, kAvatar);
    y += kAvatar + 8 + floor(extra * 0.1);
    if (_videoMode) y = 60;                                      /* no avatar: the words sit at the top, under Back */
    _name.frame = CGRectMake(x, y, col, 32);
    y += 33;
    _status.frame = CGRectMake(x, y, col, 22);
    y += 23;
    _note.frame = CGRectMake(x, y, col, 18);
    y += 24 + floor(extra * 0.1);
    _emoji.frame = CGRectMake(x, y, col, 46);
    y += 48;
    _hint.frame = CGRectMake(x, y, col, 32);
    if (_videoMode) _emoji.frame = CGRectMake(x, by - rowH - gap - 48, col, 40);     /* out of the face of the other side */
    {
        CGFloat pw = TGLIsPad() ? 160 : 72, ph = TGLIsPad() ? (w > h ? 120 : 213) : 96;
        UIView *mine = [TGLCalls shared].localPreview;
        if (mine.superview == self.view) {
            mine.frame = CGRectMake(w - pw - 10, 24, pw, ph);
            [mine setNeedsLayout];                               /* its picture follows the orientation */
        }
        _flip.frame = CGRectMake(w - pw - 10, 24 + ph + 6, pw, 32);
    }
    if (!_accept.hidden) {
        bw = floor((col - gap) / 2);
        _decline.frame = CGRectMake(x, by, bw, bh);
        _accept.frame = CGRectMake(x + bw + gap, by, bw, bh);
    }
    _hangup.frame = CGRectMake(x, by, col, bh);
    bw = floor((col - gap) / 2);
    _acceptVideo.frame = CGRectMake(x, by - bh - gap, col, bh);
    {
        int n = TGLAudioHasEarpiece() ? 3 : 2;                    /* no earpiece: no Speaker button, the other two share the row */
        bw = floor((col - (n - 1) * gap) / n);
        _mute.frame = CGRectMake(x, by - rowH - gap, bw, rowH);
        _speaker.frame = CGRectMake(x + bw + gap, by - rowH - gap, bw, rowH);
        _camera.frame = CGRectMake(x + (n - 1) * (bw + gap), by - rowH - gap, bw, rowH);
    }
}

@end
