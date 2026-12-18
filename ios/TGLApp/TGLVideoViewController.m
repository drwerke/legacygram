/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLVideoViewController.h"
#import "TGLVideoPlayer.h"
#import "TGLClient.h"
#import <QuartzCore/QuartzCore.h>

@implementation TGLVideoViewController {
    AVPlayerLayer *_layer;
    UIView *_bar;
    UIButton *_playButton, *_doneButton;
    UISlider *_slider;
    UILabel *_elapsed, *_remaining;
    BOOL _scrubbing, _chromeHidden;
}

- (id)init
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        self.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
        [nc addObserver:self selector:@selector(refresh) name:TGLVideoPlayerDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(tick) name:TGLVideoPlayerTickNotification object:nil];
    }
    return self;
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o { return YES; }

- (void)loadView
{
    UIView *v = [[UIView alloc] initWithFrame:[[UIScreen mainScreen] bounds]];
    v.backgroundColor = [UIColor blackColor];
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.view = v;
}

static NSString *TGLClock(NSTimeInterval t)
{
    NSInteger s = t < 0 ? 0 : (NSInteger)(t + 0.5);
    return [NSString stringWithFormat:@"%ld:%02ld", (long)(s / 60), (long)(s % 60)];
}

- (void)viewDidLoad
{
    CGRect b = self.view.bounds;
    UITapGestureRecognizer *tap;
    [super viewDidLoad];
    _layer = [AVPlayerLayer playerLayerWithPlayer:[TGLVideoPlayer sharedPlayer].player];
    _layer.videoGravity = AVLayerVideoGravityResizeAspect;
    _layer.frame = b;
    [self.view.layer addSublayer:_layer];
    tap = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(tapped)];
    [self.view addGestureRecognizer:tap];

    _bar = [[UIView alloc] initWithFrame:CGRectMake(0, b.size.height - 64, b.size.width, 64)];
    _bar.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleTopMargin;
    _bar.backgroundColor = [UIColor colorWithWhite:0 alpha:0.55];
    _playButton = [UIButton buttonWithType:UIButtonTypeCustom];
    _playButton.frame = CGRectMake(4, 10, 44, 44);
    _playButton.titleLabel.font = [UIFont boldSystemFontOfSize:22];
    [_playButton addTarget:self action:@selector(playTapped) forControlEvents:UIControlEventTouchUpInside];
    _elapsed = [[UILabel alloc] initWithFrame:CGRectMake(50, 22, 44, 20)];
    _remaining = [[UILabel alloc] initWithFrame:CGRectMake(b.size.width - 52, 22, 48, 20)];
    _remaining.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin;
    for (UILabel *l in [NSArray arrayWithObjects:_elapsed, _remaining, nil]) {
        l.backgroundColor = [UIColor clearColor];
        l.textColor = [UIColor whiteColor];
        l.font = [UIFont systemFontOfSize:12];
        [_bar addSubview:l];
    }
    _elapsed.textAlignment = NSTextAlignmentRight;
    _slider = [[UISlider alloc] initWithFrame:CGRectMake(98, 20, b.size.width - 98 - 56, 24)];
    _slider.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    [_slider addTarget:self action:@selector(scrubBegan) forControlEvents:UIControlEventTouchDown];
    [_slider addTarget:self action:@selector(scrubMoved) forControlEvents:UIControlEventValueChanged];
    [_slider addTarget:self action:@selector(scrubEnded) forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside | UIControlEventTouchCancel];
    [_bar addSubview:_playButton];
    [_bar addSubview:_slider];
    [self.view addSubview:_bar];

    _doneButton = [UIButton buttonWithType:UIButtonTypeCustom];
    _doneButton.frame = CGRectMake(8, 24, 70, 34);
    _doneButton.backgroundColor = [UIColor colorWithWhite:0 alpha:0.55];
    _doneButton.layer.cornerRadius = 8;
    _doneButton.titleLabel.font = [UIFont boldSystemFontOfSize:15];
    [_doneButton setTitle:NSLocalizedString(@"video.done", nil) forState:UIControlStateNormal];
    [_doneButton addTarget:self action:@selector(doneTapped) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:_doneButton];
    [self refresh];
}

- (void)viewWillLayoutSubviews { [super viewWillLayoutSubviews]; _layer.frame = self.view.bounds; }

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [[UIApplication sharedApplication] setStatusBarHidden:YES withAnimation:UIStatusBarAnimationFade];
}

- (void)viewWillDisappear:(BOOL)animated
{
    [super viewWillDisappear:animated];
    [[UIApplication sharedApplication] setStatusBarHidden:NO withAnimation:UIStatusBarAnimationFade];
}

- (void)tapped
{
    _chromeHidden = !_chromeHidden;
    [UIView animateWithDuration:0.2 animations:^{ _bar.alpha = _chromeHidden ? 0 : 1; _doneButton.alpha = _bar.alpha; }];
}

- (void)doneTapped { [[TGLVideoPlayer sharedPlayer] stop]; }       /* stop() dismisses this controller */

- (void)playTapped { [[TGLVideoPlayer sharedPlayer] togglePause]; }

- (void)scrubBegan { _scrubbing = YES; }
- (void)scrubMoved { [[TGLVideoPlayer sharedPlayer] seekToFraction:_slider.value]; }
- (void)scrubEnded { _scrubbing = NO; }

- (void)refresh
{
    TGLVideoPlayer *p = [TGLVideoPlayer sharedPlayer];
    BOOL playing = [p stateForKey:p.currentKey] == TGLVideoStatePlaying;
    [_playButton setTitle:playing ? @"||" : @"▶" forState:UIControlStateNormal];
    _playButton.accessibilityLabel = playing ? NSLocalizedString(@"a11y.video.pause", nil) : NSLocalizedString(@"a11y.video.play", nil);
    if (p.player && _layer.player != p.player) _layer.player = p.player;
    [self tick];
}

- (void)tick
{
    TGLVideoPlayer *p = [TGLVideoPlayer sharedPlayer];
    NSTimeInterval pos = [p positionForKey:p.currentKey], dur = [p durationForKey:p.currentKey];
    _elapsed.text = TGLClock(pos);
    _remaining.text = [@"-" stringByAppendingString:TGLClock(dur - pos)];
    if (!_scrubbing && dur > 0) _slider.value = (float)(pos / dur);
}
@end
