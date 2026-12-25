/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLVideoPreviewViewController.h"
#import "TGLOnceButton.h"
#import "TGLSendFiles.h"
#import "TGLFormat.h"
#import <AVFoundation/AVFoundation.h>
#import <QuartzCore/QuartzCore.h>

#define TGL_CAPTION_MAX 1024

@implementation TGLVideoPreviewViewController {
    NSURL *_url;
    NSString *_caption;
    UIImage *_still;
    UIImageView *_imageView;
    UIButton *_play;
    UILabel *_info;
    UITextField *_field;
    UIView *_bar;
    UIProgressView *_progress;
    AVPlayer *_player;
    AVPlayerLayer *_layer;
    TGLVideoPrep *_prep;
    NSTimer *_timer;
    NSString *_infoText;
    CGFloat _kbHeight;
    BOOL _done;
    TGLOnceButton *_once;
    NSInteger _ttl;                               /* kept while the view is unloaded */
}
@synthesize delegate, allowsOnce;

- (id)initWithURL:(NSURL *)url
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        double secs = 0;
        CGSize size = CGSizeZero;
        unsigned long long bytes = 0;
        _url = url;
        _caption = @"";
        self.title = NSLocalizedString(@"video.preview.title", nil);
        self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"alert.cancel", nil)
                                                                                 style:UIBarButtonItemStyleBordered target:self action:@selector(cancelTapped)];
        self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"chat.send", nil)
                                                                                  style:UIBarButtonItemStyleDone target:self action:@selector(sendTapped)];
        if ([TGLVideoPrep inspect:url seconds:&secs size:&size bytes:&bytes]) {
            unsigned long long e = [TGLVideoPrep estimateForSeconds:secs size:size bytes:bytes];
            NSInteger t = (NSInteger)(secs + 0.5);
            _infoText = [NSString stringWithFormat:@"%ld:%02ld  \u00b7  \u2248 %.1f MB", (long)(t / 60), (long)(t % 60), e / 1048576.0];
        } else {
            self.navigationItem.rightBarButtonItem.enabled = NO;
            _infoText = NSLocalizedString(@"video.unreadable", nil);
        }
    }
    return self;
}

- (void)loadView
{
    UIView *v = [[UIView alloc] initWithFrame:[[UIScreen mainScreen] applicationFrame]];
    v.backgroundColor = [UIColor blackColor];
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _imageView = [[UIImageView alloc] initWithFrame:CGRectZero];
    _imageView.contentMode = UIViewContentModeScaleAspectFit;
    [v addSubview:_imageView];
    _play = [UIButton buttonWithType:UIButtonTypeCustom];
    _play.backgroundColor = [UIColor colorWithWhite:0 alpha:0.6];
    _play.layer.cornerRadius = 30;
    _play.titleLabel.font = [UIFont systemFontOfSize:24];
    [_play setTitle:@"\u25b6" forState:UIControlStateNormal];
    _play.accessibilityLabel = NSLocalizedString(@"a11y.video.preview", nil);
    [_play addTarget:self action:@selector(playTapped) forControlEvents:UIControlEventTouchUpInside];
    [v addSubview:_play];
    _info = [[UILabel alloc] initWithFrame:CGRectZero];
    _info.backgroundColor = [UIColor colorWithWhite:0 alpha:0.6];
    _info.textColor = [UIColor whiteColor];
    _info.font = [UIFont systemFontOfSize:13];
    _info.textAlignment = NSTextAlignmentCenter;
    _info.text = _infoText;
    [v addSubview:_info];
    _progress = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
    _progress.hidden = YES;
    [v addSubview:_progress];
    _bar = [[UIView alloc] initWithFrame:CGRectZero];
    _bar.backgroundColor = [UIColor colorWithWhite:0.1 alpha:0.92];
    _field = [[UITextField alloc] initWithFrame:CGRectZero];
    _field.borderStyle = UITextBorderStyleRoundedRect;
    _field.font = [UIFont systemFontOfSize:16];
    _field.placeholder = NSLocalizedString(@"photo.preview.caption", nil);
    _field.returnKeyType = UIReturnKeyDone;
    _field.delegate = self;
    _field.text = _caption;
    [_bar addSubview:_field];
    if (allowsOnce) {
        _once = [[TGLOnceButton alloc] initWithFrame:CGRectZero];
        _once.ttl = _ttl;
        _once.enabled = !_prep;
        [_bar addSubview:_once];
    }
    [v addSubview:_bar];
    self.view = v;
    _imageView.image = _still;
    if (!_still) [self makeStill];
}

- (void)viewDidUnload
{
    if (_once) _ttl = _once.ttl;
    [_once dismissChoices];
    _once = nil;
    _imageView = nil; _play = nil; _info = nil; _field = nil; _bar = nil; _progress = nil; _layer = nil;
    [super viewDidUnload];
}

- (void)makeStill
{
    NSURL *url = _url;
    __weak TGLVideoPreviewViewController *weak = self;
    dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
        AVAssetImageGenerator *g = [AVAssetImageGenerator assetImageGeneratorWithAsset:[AVURLAsset URLAssetWithURL:url options:nil]];
        CGImageRef img;
        UIImage *ui;
        g.appliesPreferredTrackTransform = YES;
        g.maximumSize = CGSizeMake(640, 640);
        img = [g copyCGImageAtTime:kCMTimeZero actualTime:NULL error:NULL];
        ui = img ? [UIImage imageWithCGImage:img] : nil;
        CGImageRelease(img);
        dispatch_async(dispatch_get_main_queue(), ^{
            TGLVideoPreviewViewController *s = weak;
            if (!s) return;
            s->_still = ui;
            s->_imageView.image = ui;
        });
    });
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (void)viewWillAppear:(BOOL)animated
{
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [super viewWillAppear:animated];
    [nc addObserver:self selector:@selector(keyboardChanged:) name:UIKeyboardWillShowNotification object:nil];
    [nc addObserver:self selector:@selector(keyboardChanged:) name:UIKeyboardWillHideNotification object:nil];
    [nc addObserver:self selector:@selector(stopPlaying) name:UIApplicationWillResignActiveNotification object:nil];
    [nc addObserver:self selector:@selector(stopPlaying) name:AVPlayerItemDidPlayToEndTimeNotification object:nil];
}

- (void)viewWillDisappear:(BOOL)animated
{
    [super viewWillDisappear:animated];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [_field resignFirstResponder];
    [self stopPlaying];
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [self discard];
}

- (void)viewDidLayoutSubviews
{
    CGRect b = self.view.bounds;
    CGFloat bottom = b.size.height - _kbHeight, h = bottom - 48;
    [super viewDidLayoutSubviews];
    _bar.frame = CGRectMake(0, bottom - 48, b.size.width, 48);
    _field.frame = CGRectMake(8, 8, b.size.width - 16 - (_once ? TGL_ONCE_SIDE + 8 : 0), 32);
    _once.frame = CGRectMake(b.size.width - 8 - TGL_ONCE_SIDE, 8, TGL_ONCE_SIDE, TGL_ONCE_SIDE);
    _imageView.frame = CGRectMake(0, 0, b.size.width, h);
    _layer.frame = _imageView.frame;
    _play.frame = CGRectMake(floor(b.size.width / 2 - 30), floor(h / 2 - 30), 60, 60);
    _info.frame = CGRectMake(0, h - 24, b.size.width, 24);
    _progress.frame = CGRectMake(20, h - 40, b.size.width - 40, 10);
}

- (void)keyboardChanged:(NSNotification *)n
{
    CGRect kb = [[[n userInfo] objectForKey:UIKeyboardFrameEndUserInfoKey] CGRectValue];
    CGRect inView = [self.view convertRect:[self.view.window convertRect:kb fromWindow:nil] fromView:nil];
    BOOL show = [[n name] isEqualToString:UIKeyboardWillShowNotification];
    _kbHeight = show ? MAX(0, self.view.bounds.size.height - inView.origin.y) : 0;
    [self.view setNeedsLayout];
}

- (BOOL)textFieldShouldReturn:(UITextField *)tf { [tf resignFirstResponder]; return NO; }

- (BOOL)textField:(UITextField *)tf shouldChangeCharactersInRange:(NSRange)range replacementString:(NSString *)s
{
    if ([tf.text length] - range.length + [s length] > TGL_CAPTION_MAX) return NO;
    _caption = [[tf.text stringByReplacingCharactersInRange:range withString:s] copy];
    return YES;
}

- (void)playTapped
{
    if (_player || _prep || !_url) return;
    [[AVAudioSession sharedInstance] setCategory:AVAudioSessionCategoryPlayback error:NULL];
    _player = [AVPlayer playerWithURL:_url];
    _layer = [AVPlayerLayer playerLayerWithPlayer:_player];
    _layer.frame = _imageView.frame;
    [self.view.layer insertSublayer:_layer above:_imageView.layer];
    _play.hidden = YES;
    [_player play];
}

- (void)stopPlaying
{
    [_player pause];
    [_layer removeFromSuperlayer];
    _layer = nil;
    _player = nil;
    _play.hidden = NO;
}

- (void)endCompressing
{
    [_timer invalidate];
    _timer = nil;
    _prep = nil;
    _progress.hidden = YES;
    _play.hidden = NO;
    _field.enabled = YES;
    _once.enabled = YES;
    _info.text = _infoText;
    self.navigationItem.rightBarButtonItem.enabled = YES;
}

- (void)tick
{
    _progress.progress = _prep.progress;
}

- (void)sendTapped
{
    __weak TGLVideoPreviewViewController *weak = self;
    if (_done || _prep) return;
    [_field resignFirstResponder];
    if (_field) _caption = [_field.text copy];
    [self stopPlaying];
    _play.hidden = YES;
    _field.enabled = NO;
    if (_once) _ttl = _once.ttl;                   /* the choice as it was when Send was tapped */
    [_once dismissChoices];
    _once.enabled = NO;
    self.navigationItem.rightBarButtonItem.enabled = NO;
    _info.text = NSLocalizedString(@"video.compressing", nil);
    _progress.progress = 0;
    _progress.hidden = NO;
    _prep = [[TGLVideoPrep alloc] init];
    _timer = [NSTimer scheduledTimerWithTimeInterval:0.25 target:self selector:@selector(tick) userInfo:nil repeats:YES];
    [_prep exportURL:_url completion:^(TGLOutVideo *video, BOOL tooBig) {
        TGLVideoPreviewViewController *s = weak;
        NSString *why;
        if (!s || s->_done) { [TGLSendFiles remove:video.path]; return; }
        [s endCompressing];
        if (!video) {
            why = tooBig ? NSLocalizedString(@"video.toobig", nil) : NSLocalizedString(@"video.failed", nil);
            [[[UIAlertView alloc] initWithTitle:nil message:why delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil)
                              otherButtonTitles:nil] show];
            return;
        }
        NSString *c = [(s->_caption ? s->_caption : @"") stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
        [s discard];
        [s->delegate videoPreview:s didPrepare:video caption:c ttl:s->_ttl];
    }];
}

- (void)discard
{
    _done = YES;
    [_once dismissChoices];
    [_prep cancel];
    _prep = nil;
    [_timer invalidate];
    _timer = nil;
    [self stopPlaying];
    if (_url) [TGLSendFiles remove:[_url path]];
    _url = nil;
    _caption = @"";
}

- (void)cancelTapped
{
    if (_done) return;
    [self discard];
    [delegate videoPreviewDidCancel:self];
}

@end
