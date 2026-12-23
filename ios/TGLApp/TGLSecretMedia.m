/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLSecretMedia.m */
#import "TGLSecretMedia.h"
#import <AVFoundation/AVFoundation.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#import "TGLImagesInternal.h"
#import "TGLCalls.h"
#import "TGLVideoPlayer.h"
#import "TGLVoicePlayer.h"
#include "tgl_chats.h"
#include "tgl_crypto.h"
#include "tgl_mp4.h"
#include "tgl_voice.h"
#include <stdlib.h>

static NSString *const kTmpPrefix = @"tgl-once-";
#define TGL_SECRET_VOICE_MAX_MS (10 * 60 * 1000)     /* decoded at once: 19 MB of PCM */
#define TGL_SECRET_MAX_SIDE 1280

NSString *TGLSecretLabel(NSInteger kind, BOOL outgoing, BOOL expired)
{
    switch (kind) {
    case TGL_MSG_PHOTO:
        return expired ? NSLocalizedString(@"secret.photo.expired", nil)
             : outgoing ? NSLocalizedString(@"secret.photo.sent", nil) : NSLocalizedString(@"secret.photo.in", nil);
    case TGL_MSG_VIDEO:
        return expired ? NSLocalizedString(@"secret.video.expired", nil)
             : outgoing ? NSLocalizedString(@"secret.video.sent", nil) : NSLocalizedString(@"secret.video.in", nil);
    case TGL_MSG_VOICE:
        return expired ? NSLocalizedString(@"secret.voice.expired", nil)
             : outgoing ? NSLocalizedString(@"secret.voice.sent", nil) : NSLocalizedString(@"secret.voice.in", nil);
    case TGL_MSG_ROUND_VIDEO:
        return expired ? NSLocalizedString(@"secret.round.expired", nil)
             : outgoing ? NSLocalizedString(@"secret.round.sent", nil) : NSLocalizedString(@"secret.round.in", nil);
    default:
        return expired ? NSLocalizedString(@"secret.media.expired", nil)
             : outgoing ? NSLocalizedString(@"secret.media.sent", nil) : NSLocalizedString(@"secret.media.in", nil);
    }
}

NSString *TGLSecretDurationText(NSInteger ttl)
{
    if (ttl == TGL_TTL_ONCE) return NSLocalizedString(@"secret.once", nil);
    if (ttl >= 60 && ttl % 60 == 0) return [NSString stringWithFormat:NSLocalizedString(@"secret.minutes", nil), (long)(ttl / 60)];
    return [NSString stringWithFormat:NSLocalizedString(@"secret.seconds", nil), (long)ttl];
}

/* A flame in the unit square of `r`: two curves outside, a smaller tongue inside. */
static void TGLDrawFlame(CGRect r, UIColor *outer, UIColor *inner)
{
    CGFloat x = r.origin.x, y = r.origin.y, w = r.size.width, h = r.size.height;
    int pass;
    for (pass = 0; pass < 2; pass++) {
        UIBezierPath *p = [UIBezierPath bezierPath];
        CGFloat k = pass ? 0.5f : 1, ox = x + w * (1 - k) / 2, oy = y + h * (1 - k), ww = w * k, hh = h * k;
        [p moveToPoint:CGPointMake(ox + ww * 0.55f, oy)];
        [p addCurveToPoint:CGPointMake(ox + ww * 0.95f, oy + hh * 0.65f)
             controlPoint1:CGPointMake(ox + ww * 0.6f, oy + hh * 0.3f) controlPoint2:CGPointMake(ox + ww * 0.95f, oy + hh * 0.4f)];
        [p addCurveToPoint:CGPointMake(ox + ww * 0.5f, oy + hh)
             controlPoint1:CGPointMake(ox + ww * 0.95f, oy + hh * 0.87f) controlPoint2:CGPointMake(ox + ww * 0.76f, oy + hh)];
        [p addCurveToPoint:CGPointMake(ox + ww * 0.05f, oy + hh * 0.65f)
             controlPoint1:CGPointMake(ox + ww * 0.24f, oy + hh) controlPoint2:CGPointMake(ox + ww * 0.05f, oy + hh * 0.87f)];
        [p addCurveToPoint:CGPointMake(ox + ww * 0.3f, oy + hh * 0.3f)
             controlPoint1:CGPointMake(ox + ww * 0.05f, oy + hh * 0.48f) controlPoint2:CGPointMake(ox + ww * 0.2f, oy + hh * 0.38f)];
        [p addCurveToPoint:CGPointMake(ox + ww * 0.55f, oy)
             controlPoint1:CGPointMake(ox + ww * 0.45f, oy + hh * 0.42f) controlPoint2:CGPointMake(ox + ww * 0.62f, oy + hh * 0.22f)];
        [pass ? inner : outer setFill];
        [p fill];
    }
}

void TGLSecretDraw(CGRect rect, TGLMessage *m, NSString *time, UIImage *status)
{
    BOOL gone = m.secretExpired;
    UIColor *cover = gone ? [UIColor colorWithWhite:0.55f alpha:1] : [UIColor colorWithRed:0.23f green:0.27f blue:0.34f alpha:1];
    NSString *title = TGLSecretLabel(m.secretKind, m.outgoing, gone);
    NSString *line = gone || !m.secretTTL ? @"" : TGLSecretDurationText(m.secretTTL);
    UIFont *tf = [UIFont boldSystemFontOfSize:13], *lf = [UIFont systemFontOfSize:12], *mf = [UIFont systemFontOfSize:11];
    CGFloat w = rect.size.width, top = rect.origin.y + 10, tw;
    CGRect pill;
    [cover setFill];
    [[UIBezierPath bezierPathWithRoundedRect:rect cornerRadius:12] fill];
    if (!gone) {
        TGLDrawFlame(CGRectMake(rect.origin.x + (w - 30) / 2, top, 30, 40), [UIColor colorWithRed:1 green:0.55f blue:0.2f alpha:1],
                     [UIColor colorWithRed:1 green:0.85f blue:0.35f alpha:1]);
        top += 46;
    }
    [[UIColor whiteColor] set];
    [title drawInRect:CGRectMake(rect.origin.x + 6, top, w - 12, 32) withFont:tf lineBreakMode:NSLineBreakByWordWrapping
            alignment:NSTextAlignmentCenter];
    [[UIColor colorWithWhite:1 alpha:0.75f] set];
    [line drawInRect:CGRectMake(rect.origin.x + 6, top + [title sizeWithFont:tf constrainedToSize:CGSizeMake(w - 12, 32)].height + 1, w - 12, 16)
            withFont:lf lineBreakMode:NSLineBreakByTruncatingTail alignment:NSTextAlignmentCenter];
    if (![time length]) return;
    tw = ceil([time sizeWithFont:mf].width) + (status ? status.size.width + 3 : 0);
    pill = CGRectMake(CGRectGetMaxX(rect) - tw - 14, CGRectGetMaxY(rect) - 20, tw + 10, 16);
    [[UIColor colorWithWhite:0 alpha:0.4f] setFill];
    [[UIBezierPath bezierPathWithRoundedRect:pill cornerRadius:8] fill];
    [[UIColor whiteColor] set];
    [time drawAtPoint:CGPointMake(pill.origin.x + 5, pill.origin.y + 1) withFont:mf];
    if (status) [status drawAtPoint:CGPointMake(CGRectGetMaxX(pill) - 5 - status.size.width, pill.origin.y + (16 - status.size.height) / 2)];
}

/* ---- the picture: decoded into memory we own, wiped when the last user of it lets go --------------------- */

static void TGLWipeFree(void *info, const void *data, size_t size)
{
    tgl_wipe((void *)data, size);
    free((void *)data);
}

static UIImage *TGLDecodeOwned(NSData *jpeg)
{
    CGImageSourceRef src = CGImageSourceCreateWithData((__bridge CFDataRef)jpeg, NULL);
    NSDictionary *opt = [NSDictionary dictionaryWithObject:[NSNumber numberWithBool:NO] forKey:(__bridge id)kCGImageSourceShouldCache];
    CGImageRef in = src ? CGImageSourceCreateImageAtIndex(src, 0, (__bridge CFDictionaryRef)opt) : NULL, out = NULL;
    UIImage *img = nil;
    size_t w = in ? CGImageGetWidth(in) : 0, h = in ? CGImageGetHeight(in) : 0, n;
    void *px;
    if (w && h && w <= 2 * TGL_SECRET_MAX_SIDE && h <= 2 * TGL_SECRET_MAX_SIDE && (px = calloc(h, w * 4)) != NULL) {
        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CGBitmapInfo bi = (CGBitmapInfo)kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little;
        CGContextRef ctx = CGBitmapContextCreate(px, w, h, 8, w * 4, cs, bi);
        CGDataProviderRef dp;
        n = h * w * 4;
        if (ctx) CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), in);
        if (ctx) CGContextRelease(ctx);
        dp = CGDataProviderCreateWithData(NULL, px, n, TGLWipeFree);
        if (dp) {
            out = CGImageCreate(w, h, 8, 32, w * 4, cs, bi, dp, NULL, false, kCGRenderingIntentDefault);
            CGDataProviderRelease(dp);
        } else {
            TGLWipeFree(NULL, px, n);
        }
        CGColorSpaceRelease(cs);
    }
    if (out) { img = [UIImage imageWithCGImage:out]; CGImageRelease(out); }
    if (in) CGImageRelease(in);
    if (src) CFRelease(src);
    return img;
}

static void TGLWipeMutable(NSMutableData *d)
{
    if ([d length]) tgl_wipe([d mutableBytes], [d length]);
}

/* The whole OGG file as a mono WAV in memory, for AVAudioPlayer. */
static NSMutableData *TGLVoiceWAV(NSData *ogg)
{
    tgl_voice_dec *d = NULL;
    NSMutableData *w = nil;
    int16_t pcm[1600];
    int n;
    if (tgl_voice_dec_open([ogg bytes], [ogg length], 16000, &d) != 0) return nil;
    if (tgl_voice_dec_duration_ms(d) <= TGL_SECRET_VOICE_MAX_MS) {
        uint32_t cap = (uint32_t)(tgl_voice_dec_duration_ms(d) / 1000 + 2) * 32000u, got = 0;
        uint8_t *p;
        uint32_t i, head[11];
        w = [NSMutableData dataWithLength:44 + cap];           /* one allocation: growing would leave copies behind */
        p = [w mutableBytes];
        while (p && (n = tgl_voice_dec_read(d, pcm, 1600)) > 0 && got + (uint32_t)n * 2 <= cap) {
            memcpy(p + 44 + got, pcm, (size_t)n * 2);
            got += (uint32_t)n * 2;
        }
        tgl_wipe(pcm, sizeof pcm);
        if (p && got) {
            const uint32_t h[11] = { 0x46464952, 36 + got, 0x45564157, 0x20746d66, 16, 0x00010001, 16000, 32000, 0x00100002,
                                     0x61746164, got };
            for (i = 0; i < 11; i++) head[i] = CFSwapInt32HostToLittle(h[i]);
            memcpy(p, head, sizeof head);
            [w setLength:44 + got];
        } else {
            TGLWipeMutable(w);
            w = nil;
        }
    }
    tgl_voice_dec_free(d);
    return w;
}

/* ---- the screen ------------------------------------------------------------------------------------------ */

@interface TGLSecretViewController : UIViewController <AVAudioPlayerDelegate>
- (id)initWithMessage:(TGLMessage *)message peer:(TGLPeer *)peer;
@end

static __weak TGLSecretViewController *sCurrent;

@implementation TGLSecretViewController {
    TGLPeer *_peer;
    int32_t _messageID;
    NSInteger _kind, _ttl;
    NSString *_jobKey;
    NSMutableData *_data;                  /* the downloaded file or the WAV */
    UIImageView *_imageView;
    UILabel *_status, *_clock;
    UIActivityIndicatorView *_spinner;
    UIButton *_close;
    AVPlayer *_player;
    AVPlayerLayer *_layer;
    AVAudioPlayer *_audio;
    NSString *_tmpPath;
    NSTimer *_timer;
    CFTimeInterval _deadline, _started;
    BOOL _appeared, _shown, _closed, _dismissed, _sessionOn;
}

- (id)initWithMessage:(TGLMessage *)m peer:(TGLPeer *)peer
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        static unsigned seq;
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _peer = peer;
        _messageID = m.messageID;
        _kind = m.secretKind;
        _ttl = m.secretTTL;
        _jobKey = [NSString stringWithFormat:@"secret:%u", ++seq];
        self.wantsFullScreenLayout = YES;
        [nc addObserver:self selector:@selector(resigned:) name:UIApplicationWillResignActiveNotification object:nil];
        [nc addObserver:self selector:@selector(resigned:) name:UIApplicationDidEnterBackgroundNotification object:nil];
        [nc addObserver:self selector:@selector(becameActive:) name:UIApplicationDidBecomeActiveNotification object:nil];
        [nc addObserver:self selector:@selector(callChanged:) name:TGLCallDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(worldChanged:) name:TGLClientLoggedOutNotification object:nil];
        [nc addObserver:self selector:@selector(worldChanged:) name:TGLClientEnvironmentDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(chatChanged:) name:TGLChatsMessagesDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(worldChanged:) name:AVAudioSessionInterruptionNotification object:nil];
        [nc addObserver:self selector:@selector(itemEnded:) name:AVPlayerItemDidPlayToEndTimeNotification object:nil];
    }
    return self;
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [self wipe];
}

- (void)viewDidLoad
{
    CGRect b;
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor blackColor];
    b = self.view.bounds;
    _imageView = [[UIImageView alloc] initWithFrame:b];
    _imageView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _imageView.contentMode = UIViewContentModeScaleAspectFit;
    [self.view addSubview:_imageView];
    _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhiteLarge];
    _spinner.center = CGPointMake(CGRectGetMidX(b), CGRectGetMidY(b));
    _spinner.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
                                UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
    [_spinner startAnimating];
    [self.view addSubview:_spinner];
    _status = [[UILabel alloc] initWithFrame:CGRectMake(20, floor(b.size.height / 2) - 60, b.size.width - 40, 120)];
    _status.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
    _status.backgroundColor = [UIColor clearColor];
    _status.textColor = [UIColor whiteColor];
    _status.textAlignment = NSTextAlignmentCenter;
    _status.numberOfLines = 0;
    _status.font = [UIFont systemFontOfSize:15];
    [self.view addSubview:_status];
    _clock = [[UILabel alloc] initWithFrame:CGRectMake(b.size.width - 130, 28, 118, 24)];
    _clock.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleBottomMargin;
    _clock.backgroundColor = [UIColor clearColor];
    _clock.textColor = [UIColor whiteColor];
    _clock.textAlignment = NSTextAlignmentRight;
    _clock.font = [UIFont boldSystemFontOfSize:15];
    [self.view addSubview:_clock];
    _close = [UIButton buttonWithType:UIButtonTypeCustom];
    _close.frame = CGRectMake(8, 24, 90, 34);
    _close.titleLabel.font = [UIFont boldSystemFontOfSize:15];
    [_close setTitle:NSLocalizedString(@"secret.close", nil) forState:UIControlStateNormal];
    _close.backgroundColor = [UIColor colorWithWhite:0.2f alpha:0.8f];
    _close.layer.cornerRadius = 6;
    [_close addTarget:self action:@selector(close) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:_close];
}

- (UIInterfaceOrientationMask)supportedInterfaceOrientations { return UIInterfaceOrientationMaskAllButUpsideDown; }
- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o { return o != UIInterfaceOrientationPortraitUpsideDown; }

- (void)viewDidLayoutSubviews
{
    [super viewDidLayoutSubviews];
    [self layoutVideo];
}

- (void)layoutVideo
{
    CGRect b = self.view.bounds;
    if (!_layer) return;
    if (_kind == TGL_MSG_ROUND_VIDEO) {
        CGFloat side = MIN(b.size.width, b.size.height) - 40;
        _layer.frame = CGRectMake((b.size.width - side) / 2, (b.size.height - side) / 2, side, side);
        _layer.cornerRadius = side / 2;
        _layer.masksToBounds = YES;
    } else {
        _layer.frame = b;
    }
}

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    if (_closed) { [self dismiss]; return; }
    if (_appeared) return;
    _appeared = YES;
    [self download];
}

/* Whoever takes the screen away (the dismissal, a call screen on top, a new root): nothing stays behind, nor does the timer keep us. */
- (void)viewDidDisappear:(BOOL)animated
{
    [super viewDidDisappear:animated];
    [self wipe];
}

/* ---- download ---- */

- (void)download
{
    TGLMediaJob *job = [[TGLMediaJob alloc] init];
    __weak TGLSecretViewController *weak = self;
    job.key = _jobKey;
    job.secret = YES;
    job.peerType = _peer.type;
    job.peerID = _peer.peerID;
    job.messageID = _messageID;
    job.priority = 2;
    job.completion = ^(NSData *file, TGLMediaStatus st) {          /* client thread */
        NSMutableData *own = nil;
        if (file) {
            own = [NSMutableData dataWithData:file];
            tgl_wipe((void *)[file bytes], [file length]);         /* the loader's buffer, ours alone */
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            TGLSecretViewController *s = weak;
            if (!s || s->_closed) { TGLWipeMutable(own); return; }
            [s arrived:own status:st];
        });
    };
    [[TGLClient sharedClient] submitMediaJob:job];
}

- (void)fail:(NSString *)text
{
    [_spinner stopAnimating];
    [self stopPlayback];
    _status.text = text;
}

- (void)arrived:(NSMutableData *)file status:(TGLMediaStatus)st
{
    _jobKey = nil;
    if (st == TGLMediaStatusAborted) { [self close]; return; }
    if (!file) { [self fail:st == TGLMediaStatusNet ? NSLocalizedString(@"secret.err.net", nil) : NSLocalizedString(@"secret.err.fail", nil)]; return; }
    if ([UIApplication sharedApplication].applicationState != UIApplicationStateActive) { TGLWipeMutable(file); [self close]; return; }
    if (_kind == TGL_MSG_PHOTO) {
        UIImage *img = TGLDecodeOwned(file);
        TGLWipeMutable(file);
        if (!img) { [self fail:NSLocalizedString(@"secret.err.fail", nil)]; return; }
        [_spinner stopAnimating];
        _imageView.image = img;
        [CATransaction flush];                                     /* on screen before the sender is told */
        [self shown];
    } else if (_kind == TGL_MSG_VOICE) {
        NSMutableData *wav = TGLVoiceWAV(file);
        TGLWipeMutable(file);
        _data = wav;
        [self startSession];
        _audio = wav ? [[AVAudioPlayer alloc] initWithData:wav error:NULL] : nil;
        _audio.delegate = self;
        if (![_audio play]) { [self fail:NSLocalizedString(@"secret.err.fail", nil)]; return; }
        [_spinner stopAnimating];
        _status.text = TGLSecretLabel(_kind, NO, NO);
        [self shown];
    } else {
        _data = file;
        [self playVideo];
    }
}

- (void)startSession
{
    [[TGLVoicePlayer sharedPlayer] stop];
    [[TGLVideoPlayer sharedPlayer] stop];
    [[AVAudioSession sharedInstance] setCategory:AVAudioSessionCategoryPlayback error:NULL];
    _sessionOn = [[AVAudioSession sharedInstance] setActive:YES error:NULL];
}

/* The file is hostile until the box reader and the device policy say otherwise, as for every video. */
- (void)playVideo
{
    tgl_mp4_info info;
    tgl_vmem mem;
    NSString *path;
    memset(&mem, 0, sizeof mem);
    if (tgl_mp4_probe([_data bytes], [_data length], &info) != 0 || tgl_video_decide(&info, TGLVideoDevice(), &mem) == TGL_VTRY_NEVER) {
        [self fail:NSLocalizedString(@"video.err.device", nil)];
        return;
    }
    path = [NSTemporaryDirectory() stringByAppendingPathComponent:
            [NSString stringWithFormat:@"%@%08x%08x.mp4", kTmpPrefix, arc4random(), arc4random()]];
    _tmpPath = path;
    if (![_data writeToFile:path options:NSDataWritingFileProtectionComplete error:NULL]) { [self fail:NSLocalizedString(@"secret.err.fail", nil)]; return; }
    (void)[[NSURL fileURLWithPath:path] setResourceValue:[NSNumber numberWithBool:YES] forKey:NSURLIsExcludedFromBackupKey error:NULL];
    TGLWipeMutable(_data);
    _data = nil;
    [self startSession];
    _player = [AVPlayer playerWithURL:[NSURL fileURLWithPath:path]];
    _player.actionAtItemEnd = AVPlayerActionAtItemEndPause;
    _layer = [AVPlayerLayer playerLayerWithPlayer:_player];
    [self.view.layer insertSublayer:_layer above:_imageView.layer];
    [self layoutVideo];
    _started = CACurrentMediaTime();
    [_player play];
    [self startTimer];
}

/* ---- shown, countdown, end ---- */

- (void)shown
{
    if (_shown || _closed) return;
    _shown = YES;
    [[TGLClient sharedClient] secretShownPeerType:_peer.type peerID:_peer.peerID messageID:_messageID];
    if (_ttl != TGL_TTL_ONCE) {
        _deadline = CACurrentMediaTime() + _ttl;
        [self startTimer];
        [self tick:nil];
    } else {
        _clock.text = NSLocalizedString(@"secret.once", nil);
    }
}

- (void)startTimer
{
    if (!_timer) _timer = [NSTimer scheduledTimerWithTimeInterval:0.1 target:self selector:@selector(tick:) userInfo:nil repeats:YES];
}

- (void)tick:(NSTimer *)t
{
    if (_closed) return;
    if (_player && !_shown) {
        if (_layer.readyForDisplay) {
            [_spinner stopAnimating];
            [self shown];
        } else if (_player.currentItem.status == AVPlayerItemStatusFailed || CACurrentMediaTime() - _started > 12) {
            [self fail:NSLocalizedString(@"video.err.device", nil)];                        /* never shown: not consumed */
            [_timer invalidate];
            _timer = nil;
        }
        return;
    }
    if (_shown && _ttl != TGL_TTL_ONCE) {
        double left = _deadline - CACurrentMediaTime();
        if (left <= 0) { [self close]; return; }
        _clock.text = TGLSecretDurationText((NSInteger)ceil(left));
    }
}

- (void)itemEnded:(NSNotification *)n
{
    if (n.object != _player.currentItem) return;
    if (![NSThread isMainThread]) { dispatch_async(dispatch_get_main_queue(), ^{ [self itemEnded:n]; }); return; }
    if (_ttl == TGL_TTL_ONCE) [self close];
}

- (void)audioPlayerDidFinishPlaying:(AVAudioPlayer *)p successfully:(BOOL)ok
{
    if (_ttl == TGL_TTL_ONCE) [self close];
}

/* ---- going away ---- */

- (void)stopPlayback
{
    [_player pause];
    [_layer removeFromSuperlayer];
    _layer = nil;
    _player = nil;
    _audio.delegate = nil;
    [_audio stop];
    _audio = nil;
    if (_tmpPath) {
        [[NSFileManager defaultManager] removeItemAtPath:_tmpPath error:NULL];
        _tmpPath = nil;
    }
    TGLWipeMutable(_data);
    _data = nil;
    if (_sessionOn) {
        _sessionOn = NO;
        [[AVAudioSession sharedInstance] setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:NULL];
    }
}

- (void)wipe
{
    _closed = YES;
    if (_jobKey) { [[TGLClient sharedClient] cancelMediaJobKey:_jobKey]; _jobKey = nil; }
    [_timer invalidate];
    _timer = nil;
    [self stopPlayback];
    _imageView.image = nil;                                        /* the last reference: the pixels are wiped */
    _status.text = nil;
}

- (void)dismiss
{
    if (_dismissed || !_appeared) return;
    if ([UIApplication sharedApplication].applicationState != UIApplicationStateActive) return;   /* would uncover the snapshot */
    _dismissed = YES;
    [self dismissViewControllerAnimated:YES completion:nil];
}

- (void)close
{
    [self wipe];
    if (!_appeared) _appeared = YES;                                /* closed before it was up: viewDidAppear does the rest */
    if (self.isBeingPresented) return;
    [self dismiss];
}

/* A call, the lock button, the home button: the content goes at once; the empty black screen is dismissed on return, so that the
 * privacy cover of the app delegate stays on top of the system's snapshot. */
- (void)resigned:(NSNotification *)n
{
    [self wipe];
    _spinner.hidden = YES;
}

- (void)becameActive:(NSNotification *)n { if (_closed) { _appeared = YES; [self dismiss]; } }
- (void)callChanged:(NSNotification *)n { if ([TGLCalls shared].current) [self close]; }
- (void)worldChanged:(NSNotification *)n
{
    if (![NSThread isMainThread]) { dispatch_async(dispatch_get_main_queue(), ^{ [self close]; }); return; }
    [self close];
}

/* The sender deleted it, or the chat is no longer the open one. An expiry is not a reason: our own "shown" causes one. */
- (void)chatChanged:(NSNotification *)n
{
    TGLChats *c = [TGLChats sharedChats];
    if (_closed) return;
    if (![c.openPeer isEqual:_peer] || ![c messageWithID:_messageID]) [self close];
}
@end

@implementation TGLSecretMedia

+ (void)tapMessage:(TGLMessage *)m peer:(TGLPeer *)peer presenter:(UIViewController *)presenter
{
    TGLSecretViewController *v;
    if (!m || !peer || !m.secret || m.secretExpired || m.outgoing || m.messageID <= 0) return;
    if (m.secretKind != TGL_MSG_PHOTO && m.secretKind != TGL_MSG_VIDEO && m.secretKind != TGL_MSG_VOICE &&
        m.secretKind != TGL_MSG_ROUND_VIDEO) return;
    if (sCurrent || presenter.presentedViewController) return;     /* a second quick tap */
    v = [[TGLSecretViewController alloc] initWithMessage:m peer:peer];
    v.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
    sCurrent = v;
    [presenter presentViewController:v animated:YES completion:nil];
}

+ (BOOL)holdsTemporaryFile { return sCurrent != nil; }

+ (void)removeTemporaryFiles
{
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *dir = NSTemporaryDirectory();
    for (NSString *n in [fm contentsOfDirectoryAtPath:dir error:NULL])
        if ([n hasPrefix:kTmpPrefix]) [fm removeItemAtPath:[dir stringByAppendingPathComponent:n] error:NULL];
}
@end
