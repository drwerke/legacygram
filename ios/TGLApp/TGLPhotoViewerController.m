/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLPhotoViewerController.m */
#import "TGLPhotoViewerController.h"
#import "TGLRich.h"
#import "TGLClient.h"
#import "TGLImages.h"
#import "TGLSplitViewController.h"
#import "TGLImageFile.h"
#import "TGLFileOpener.h"
#import "TGLShared.h"
#import "TGLVideoPlayer.h"
#import <AssetsLibrary/AssetsLibrary.h>
#include "tgl_webp.h"
#include "tgl_heic.h"
#include "tgl_heif.h"
#import <QuartzCore/QuartzCore.h>

enum { kSheetActions = 1 };

/* Lets the main thread stop a decode that runs for seconds; the callbacks run on the decoding queue. */
@interface TGLDecodeStop : NSObject {
@public
    volatile int stopped;
    int percent;
}
@property (nonatomic, copy) void (^progress)(int percent);
@end
@implementation TGLDecodeStop
@synthesize progress;
@end

static int TGLDecodeStopped(void *ctx) { return ((__bridge TGLDecodeStop *)ctx)->stopped; }

static void TGLDecodeProgress(void *ctx, int done, int total)
{
    TGLDecodeStop *stop = (__bridge TGLDecodeStop *)ctx;
    int percent = done * 100 / total;
    void (^b)(int) = stop.progress;
    if (percent == stop->percent) return;
    stop->percent = percent;
    if (b) dispatch_async(dispatch_get_main_queue(), ^{ b(percent); });
}

/* One large decode at a time, behind everything else: a stopped one ends before the next begins. */
static dispatch_queue_t TGLDecodeQueue(void)
{
    static dispatch_queue_t q;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        q = dispatch_queue_create("org.legacygram.decode", DISPATCH_QUEUE_SERIAL);
        dispatch_set_target_queue(q, dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_LOW, 0));
    });
    return q;
}

@implementation TGLPhotoViewerController {
    TGLMessage *_message;
    TGLPeer *_peer;
    UIScrollView *_scroll;
    UIImageView *_imageView;
    UIToolbar *_toolbar;
    UIView *_captionBar;
    UILabel *_captionLabel, *_messageLabel, *_toast;
    UIActivityIndicatorView *_spinner;
    UIImage *_image;
    NSData *_file;                      /* a photo sent as a file: the original */
    TGLImageToken *_smallToken, *_bigToken, *_thumbToken;
    BOOL _haveBig, _haveSmall, _chromeHidden, _bigFailed, _bigOffline;
    UIActionSheet *_sheet;
    NSUInteger _gen;
    /* profile mode: a list of pictures of one peer instead of one message */
    NSArray *_photos;
    NSUInteger _index;
    NSInteger _total;
    BOOL _loadingMore;
    void (^_loadMore)(void (^done)(NSArray *, NSInteger));
    UIBarButtonItem *_counterItem, *_actionItem;
    CGSize _laidSize;
    /* shared media mode: _photos then holds TGLMessage and _message is the one on screen */
    BOOL _gallery;
    UIButton *_playButton;
    TGLImageToken *_aheadToken;
    NSUInteger _ahead;                  /* neighbours fetched since the last picture change */
    NSInteger _showInChatIndex;         /* button of the action sheet, -1: not offered */
    NSInteger _saveIndex, _copyIndex, _openInIndex;
    TGLDecodeStop *_decodeStop;         /* the HEIC decode under way */
    BOOL _previewOnly;                  /* what is on screen is the thumbnail of a HEIC still being decoded */
}

- (id)initWithMessage:(TGLMessage *)message peer:(TGLPeer *)peer
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _message = message;
        _peer = peer;
        self.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
        [nc addObserver:self selector:@selector(leavingForeground) name:UIApplicationWillResignActiveNotification object:nil];
        [nc addObserver:self selector:@selector(sessionEnded) name:TGLClientLoggedOutNotification object:nil];
        [nc addObserver:self selector:@selector(retryNotification) name:TGLImagesRetryNotification object:nil];
    }
    return self;
}

- (id)initWithImageFile:(NSData *)file message:(TGLMessage *)message peer:(TGLPeer *)peer
{
    self = [self initWithMessage:message peer:peer];
    if (self) _file = file;
    return self;
}

/* The server's thumbnail at once, while a HEIC picture is decoded. */
- (void)showFileThumbnail
{
    __weak TGLPhotoViewerController *weak = self;
    TGLImages *images = [TGLImages sharedImages];
    NSUInteger gen = _gen;
    TGLImageSpec *s;
    if ([_message.imageThumb length]) {
        s = [[TGLImageSpec alloc] init];
        s.kind = TGLImageKindInline;
        s.mode = TGLImageModeFit;
        s.photoID = -(_peer.peerID * 37 + _message.messageID) - 1;          /* only a memory key */
        s.inlineData = _message.imageThumb;
        s.pixels = CGSizeMake(320, 320);
        _thumbToken = [images requestSpec:s force:NO completion:^(UIImage *img, TGLImageState st) {
            TGLPhotoViewerController *v = weak;
            if (v && v->_gen == gen && img && v->_previewOnly && !v->_haveSmall) [v showImage:img animated:NO];
        }];
    }
    if (_message.imageThumbDownload) {
        s = [[TGLImageSpec alloc] init];
        s.kind = TGLImageKindVideoThumb;                                    /* any document thumbnail */
        s.mode = TGLImageModeFit;
        s.peerType = _peer.type;
        s.peerID = _peer.peerID;
        s.messageID = _message.messageID;
        s.pixels = CGSizeMake(640, 640);
        _bigToken = [images requestSpec:s force:NO completion:^(UIImage *img, TGLImageState st) {
            TGLPhotoViewerController *v = weak;
            if (v && v->_gen == gen && img && v->_previewOnly) { v->_haveSmall = YES; [v showImage:img animated:YES]; }
        }];
    }
}

/* Off the main thread: a large original takes seconds on these devices. */
- (void)decodeFile
{
    __weak TGLPhotoViewerController *weak = self;
    NSData *file = _file;
    NSUInteger gen = ++_gen;
    CGFloat maxPixel = [UIScreen mainScreen].scale < 1.5 && UI_USER_INTERFACE_IDIOM() != UIUserInterfaceIdiomPad ? 1600 : 2048;
    BOOL heic = tgl_heif_sniff((const uint8_t *)[file bytes], [file length]) != 0;
    TGLDecodeStop *stop = [[TGLDecodeStop alloc] init];
    if (_decodeStop) _decodeStop->stopped = 1;
    _decodeStop = stop;
    _previewOnly = heic;
    _messageLabel.hidden = YES;
    _spinner.center = CGPointMake(self.view.bounds.size.width / 2, self.view.bounds.size.height / 2);
    [_spinner startAnimating];
    if (heic) {
        stop.progress = ^(int percent) {
            TGLPhotoViewerController *s = weak;
            if (!s || s->_gen != gen || !s->_previewOnly) return;
            s->_messageLabel.text = [NSString stringWithFormat:NSLocalizedString(@"viewer.decoding", nil), percent];
            s->_messageLabel.hidden = NO;
        };
        [self showFileThumbnail];
    }
    dispatch_async(TGLDecodeQueue(), ^{
        BOOL tooLarge = NO;
        UIImage *img = nil;
        tgl_heic_ctl ctl = { TGLDecodeStopped, TGLDecodeProgress, (__bridge void *)stop };
        if (!stop->stopped) img = TGLImageFileDecodeControlled(file, maxPixel, &tooLarge, &ctl);
        dispatch_async(dispatch_get_main_queue(), ^{
            TGLPhotoViewerController *s = weak;
            if (!s || s->_gen != gen || stop->stopped) return;
            [s->_spinner stopAnimating];
            s->_messageLabel.hidden = YES;
            if (img) {
                BOOL animated = s->_previewOnly;
                s->_previewOnly = NO;
                s->_haveBig = YES;
                [s showImage:img animated:animated];
            } else {
                s->_messageLabel.text = tooLarge ? NSLocalizedString(@"file.image.too_big", nil) : NSLocalizedString(@"file.image.failed", nil);
                s->_messageLabel.hidden = NO;
            }
        });
    });
}

- (id)initWithProfilePhotos:(NSArray *)photos index:(NSUInteger)index peer:(TGLPeer *)peer total:(NSInteger)total
                   loadMore:(void (^)(void (^done)(NSArray *photos, NSInteger total)))loadMore
{
    self = [self initWithMessage:nil peer:peer];
    if (self) {
        _photos = [photos copy];
        _index = index < [photos count] ? index : 0;
        _total = total;
        _loadMore = [loadMore copy];
    }
    return self;
}

- (id)initWithSharedMessages:(NSArray *)messages index:(NSUInteger)index peer:(TGLPeer *)peer total:(NSInteger)total
                    loadMore:(void (^)(void (^done)(NSArray *messages, NSInteger total)))loadMore
{
    self = [self initWithProfilePhotos:messages index:index peer:peer total:total loadMore:loadMore];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _gallery = YES;
        if ([_photos count]) _message = [_photos objectAtIndex:_index];
        [nc addObserver:self selector:@selector(videoChanged) name:TGLVideoPlayerDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(videoFailed:) name:TGLVideoPlayerFailedNotification object:nil];
    }
    return self;
}

- (void)dealloc
{
    TGLImages *images = [TGLImages sharedImages];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [images cancel:_smallToken];
    [images cancel:_bigToken];
    [images cancel:_thumbToken];
    [images cancel:_aheadToken];
    _sheet.delegate = nil;
    if (_decodeStop) _decodeStop->stopped = 1;
}

/* The app-switcher snapshot is covered by the app delegate's window cover; an action sheet must not stay open under it. */
- (void)leavingForeground
{
    [_sheet dismissWithClickedButtonIndex:[_sheet cancelButtonIndex] animated:NO];
    _sheet = nil;
}

- (void)sessionEnded
{
    [self leavingForeground];
    if (self.presentingViewController) [self dismissViewControllerAnimated:NO completion:nil];
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

/* ---- view ---- */

- (void)loadView
{
    UIView *v = [[UIView alloc] initWithFrame:[[UIScreen mainScreen] bounds]];
    v.backgroundColor = [UIColor blackColor];
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.view = v;
}

- (void)viewDidLoad
{
    CGRect b = self.view.bounds;
    UITapGestureRecognizer *single, *dbl;
    UISwipeGestureRecognizer *swipe;
    UIBarButtonItem *done, *space, *action;
    [super viewDidLoad];

    _scroll = [[UIScrollView alloc] initWithFrame:b];
    _scroll.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _scroll.delegate = self;
    _scroll.minimumZoomScale = 1;
    _scroll.maximumZoomScale = 4;
    _scroll.showsHorizontalScrollIndicator = NO;
    _scroll.showsVerticalScrollIndicator = NO;
    _scroll.bounces = YES;
    [self.view addSubview:_scroll];
    _imageView = [[UIImageView alloc] initWithFrame:CGRectZero];
    _imageView.isAccessibilityElement = YES;
    _imageView.accessibilityLabel = NSLocalizedString(@"a11y.photo", nil);
    [_scroll addSubview:_imageView];

    dbl = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(doubleTapped:)];
    dbl.numberOfTapsRequired = 2;
    [_scroll addGestureRecognizer:dbl];
    single = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(singleTapped:)];
    [single requireGestureRecognizerToFail:dbl];
    [_scroll addGestureRecognizer:single];
    swipe = [[UISwipeGestureRecognizer alloc] initWithTarget:self action:@selector(swiped:)];
    swipe.direction = UISwipeGestureRecognizerDirectionDown;
    swipe.delegate = self;
    [_scroll addGestureRecognizer:swipe];
    if (_photos) {                                                       /* older / newer picture */
        int k;
        for (k = 0; k < 2; k++) {
            UISwipeGestureRecognizer *h = [[UISwipeGestureRecognizer alloc] initWithTarget:self action:@selector(swipedSideways:)];
            h.direction = k ? UISwipeGestureRecognizerDirectionRight : UISwipeGestureRecognizerDirectionLeft;
            h.delegate = self;
            [_scroll addGestureRecognizer:h];
        }
    }

    _captionBar = [[UIView alloc] initWithFrame:CGRectZero];
    _captionBar.backgroundColor = [UIColor colorWithWhite:0 alpha:0.6];
    _captionBar.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleTopMargin;
    _captionLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    _captionLabel.backgroundColor = [UIColor clearColor];
    _captionLabel.textColor = [UIColor whiteColor];
    _captionLabel.font = [UIFont systemFontOfSize:15];
    _captionLabel.numberOfLines = 0;
    _captionLabel.text = TGLMaskSpoilers(_message.caption, _message.entities);
    [_captionBar addSubview:_captionLabel];
    _captionBar.hidden = [_message.caption length] == 0;
    [self.view addSubview:_captionBar];

    if (_gallery) {
        _playButton = [UIButton buttonWithType:UIButtonTypeCustom];
        _playButton.frame = CGRectMake(floor(b.size.width / 2) - 40, floor(b.size.height / 2) - 40, 80, 80);
        _playButton.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
                                       UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
        _playButton.backgroundColor = [UIColor colorWithWhite:0 alpha:0.6];
        _playButton.layer.cornerRadius = 40;
        _playButton.titleLabel.font = [UIFont boldSystemFontOfSize:22];
        _playButton.accessibilityLabel = NSLocalizedString(@"a11y.video.play", nil);
        [_playButton addTarget:self action:@selector(playTapped) forControlEvents:UIControlEventTouchUpInside];
        _playButton.hidden = YES;
        [self.view addSubview:_playButton];
    }

    _toolbar = [[UIToolbar alloc] initWithFrame:CGRectMake(0, 0, b.size.width, 44)];
    _toolbar.barStyle = UIBarStyleBlackTranslucent;
    _toolbar.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    done = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemDone target:self action:@selector(doneTapped)];
    space = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemFlexibleSpace target:nil action:NULL];
    action = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemAction target:self action:@selector(actionTapped)];
    action.accessibilityLabel = NSLocalizedString(@"a11y.viewer_actions", nil);
    _actionItem = action;
    if (_photos) {
        UIBarButtonItem *space2 = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemFlexibleSpace target:nil action:NULL];
        _counterItem = [[UIBarButtonItem alloc] initWithTitle:@"" style:UIBarButtonItemStylePlain target:nil action:NULL];
        _counterItem.enabled = NO;
        [_toolbar setItems:[NSArray arrayWithObjects:done, space, _counterItem, space2, action, nil]];
        [self updateCounter];
    } else {
        [_toolbar setItems:[NSArray arrayWithObjects:done, space, action, nil]];
    }
    [self.view addSubview:_toolbar];

    _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhiteLarge];
    _spinner.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
                                UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
    _spinner.center = CGPointMake(b.size.width / 2, b.size.height / 2);
    _spinner.hidesWhenStopped = YES;
    [self.view addSubview:_spinner];

    _messageLabel = [[UILabel alloc] initWithFrame:CGRectMake(20, b.size.height / 2 - 40, b.size.width - 40, 80)];
    _messageLabel.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
    _messageLabel.backgroundColor = [UIColor clearColor];
    _messageLabel.textColor = [UIColor colorWithWhite:0.8 alpha:1];
    _messageLabel.textAlignment = NSTextAlignmentCenter;
    _messageLabel.numberOfLines = 3;
    _messageLabel.font = [UIFont systemFontOfSize:16];
    _messageLabel.hidden = YES;
    [self.view addSubview:_messageLabel];

    _toast = [[UILabel alloc] initWithFrame:CGRectZero];
    _toast.backgroundColor = [UIColor colorWithWhite:0 alpha:0.75];
    _toast.textColor = [UIColor whiteColor];
    _toast.textAlignment = NSTextAlignmentCenter;
    _toast.font = [UIFont boldSystemFontOfSize:15];
    _toast.alpha = 0;
    _toast.layer.cornerRadius = 8;
    [self.view addSubview:_toast];
    [self startLoading];
}

- (void)viewDidUnload
{
    _scroll = nil; _imageView = nil; _toolbar = nil; _captionBar = nil; _captionLabel = nil; _playButton = nil; _spinner = nil; _messageLabel = nil; _toast = nil;
    [super viewDidUnload];
}

/* ---- loading ---- */

/* The picture on screen in profile mode, nil otherwise. */
- (TGLProfilePhoto *)currentProfilePhoto { return _photos && !_gallery && _index < [_photos count] ? [_photos objectAtIndex:_index] : nil; }

- (void)updateCounter
{
    if (!_counterItem) return;
    _counterItem.title = [NSString stringWithFormat:NSLocalizedString(@"viewer.counter", nil), (long)_index + 1,
                          (long)MAX(_total, (NSInteger)[_photos count])];
}

- (void)swipedSideways:(UISwipeGestureRecognizer *)g
{
    NSInteger step = g.direction == UISwipeGestureRecognizerDirectionLeft ? 1 : -1, to = (NSInteger)_index + step;
    if (!_photos || to < 0 || to >= (NSInteger)[_photos count]) {
        if (to >= (NSInteger)[_photos count]) [self maybeLoadMore];
        return;
    }
    _index = (NSUInteger)to;
    _image = nil;
    _imageView.image = nil;
    _haveSmall = _haveBig = NO;
    _scroll.zoomScale = 1;
    if (_gallery) {
        [[TGLVideoPlayer sharedPlayer] stopForPeer:_peer];          /* a video on its way belongs to the picture left */
        _message = [_photos objectAtIndex:_index];
        _captionLabel.text = TGLMaskSpoilers(_message.caption, _message.entities);
        _captionBar.hidden = [_message.caption length] == 0;
        [self.view setNeedsLayout];
    }
    [self updateCounter];
    [self startLoading];
    [self maybeLoadMore];
}

/* Near the end of the list: ask for the next page. The picture on screen is followed by id when the list is replaced. */
- (void)maybeLoadMore
{
    __weak TGLPhotoViewerController *weak = self;
    if (!_loadMore || _loadingMore || _total <= (NSInteger)[_photos count] || _index + 3 < [_photos count]) return;
    _loadingMore = YES;
    _loadMore(^(NSArray *photos, NSInteger total) {
        TGLPhotoViewerController *s = weak;
        int64_t cur;
        int32_t mid;
        NSUInteger i;
        if (!s) return;
        s->_loadingMore = NO;
        if (!photos) return;
        cur = [[s currentProfilePhoto] photoID];
        mid = s->_message.messageID;
        for (i = 0; i < [photos count]; i++)
            if (s->_gallery ? [(TGLMessage *)[photos objectAtIndex:i] messageID] == mid
                            : [(TGLProfilePhoto *)[photos objectAtIndex:i] photoID] == cur) break;
        if (i == [photos count]) return;                                   /* the list changed under us: keep the old one */
        s->_photos = [photos copy];
        s->_index = i;
        s->_total = total;
        [s updateCounter];
    });
}

- (TGLImageSpec *)photoSpecFull:(BOOL)full
{
    CGFloat scale = [UIScreen mainScreen].scale;
    CGSize sc = [UIScreen mainScreen].bounds.size;
    TGLImageSpec *s = [[TGLImageSpec alloc] init];
    s.kind = _photos && !_gallery ? TGLImageKindProfile : TGLImageKindPhoto;
    s.mode = TGLImageModeFit;
    s.peerType = _peer.type;
    s.peerID = _peer.peerID;
    s.messageID = _message.messageID;
    s.photoID = _photos && !_gallery ? [[self currentProfilePhoto] photoID] : _message.photoID;
    s.full = full;
    s.pixels = full ? CGSizeMake(1280, 1280) : CGSizeMake(sc.width * scale, sc.height * scale);
    return s;
}

- (void)showImage:(UIImage *)img animated:(BOOL)animated
{
    if (!img || !_imageView) return;
    _image = img;
    if (animated && _imageView.image) {
        [UIView transitionWithView:_imageView duration:0.2 options:UIViewAnimationOptionTransitionCrossDissolve
                        animations:^{ _imageView.image = img; } completion:nil];
    } else {
        _imageView.image = img;
    }
    _scroll.zoomScale = 1;
    [self layoutImage];
}

- (void)startLoading
{
    __weak TGLPhotoViewerController *weak = self;
    TGLImages *images = [TGLImages sharedImages];
    NSUInteger gen = ++_gen;
    __block BOOL sync = YES;
    TGLImageSpec *thumb = nil;
    [images cancel:_smallToken];
    [images cancel:_bigToken];
    [images cancel:_thumbToken];
    [images cancel:_aheadToken];
    _smallToken = _bigToken = _thumbToken = _aheadToken = nil;
    _ahead = 0;
    _bigFailed = _bigOffline = NO;
    _messageLabel.hidden = YES;
    if (_decodeStop) _decodeStop->stopped = 1;                  /* a HEIC decode of the page that was left */
    _previewOnly = NO;
    _playButton.hidden = !(_gallery && _message.hasVideo);
    if (_file) {
        [self decodeFile];
        return;
    }
    if (_gallery && _message.hasVideo) {
        [self loadVideoPicture];
        return;
    }
    if (_photos && !_gallery ? [self currentProfilePhoto] == nil : (_message.messageID <= 0 || !_message.photoID)) {
        _bigFailed = YES;
        [self updateStatus];
        return;
    }
    if ((!_photos || _gallery) && [_message.photoThumb length] && !_image) {                    /* blurred placeholder, scaled up */
        thumb = [[TGLImageSpec alloc] init];
        thumb.kind = TGLImageKindInline;
        thumb.mode = TGLImageModeFit;
        thumb.photoID = _message.photoID;
        thumb.inlineData = _message.photoThumb;
        thumb.pixels = CGSizeMake(128, 128);
        _thumbToken = [images requestSpec:thumb force:NO completion:^(UIImage *img, TGLImageState st) {
            TGLPhotoViewerController *s = weak;
            if (!s || s->_gen != gen) return;
            s->_thumbToken = nil;
            if (img && !s->_haveSmall && !s->_haveBig) [s showImage:img animated:NO];
        }];
    }
    _smallToken = [images requestSpec:[self photoSpecFull:NO] force:NO completion:^(UIImage *img, TGLImageState st) {
        TGLPhotoViewerController *s = weak;
        if (!s || s->_gen != gen) return;
        s->_smallToken = nil;
        if (img && !s->_haveBig) {
            s->_haveSmall = YES;
            [s showImage:img animated:!sync];
        }
    }];
    sync = NO;
    _bigToken = [images requestSpec:[self photoSpecFull:YES] force:NO completion:^(UIImage *img, TGLImageState st) {
        TGLPhotoViewerController *s = weak;
        if (!s || s->_gen != gen) return;
        s->_bigToken = nil;
        if (img) {
            s->_haveBig = YES;
            [s showImage:img animated:YES];
        } else {
            s->_bigFailed = YES;
            s->_bigOffline = st == TGLImageStateOffline;
        }
        [s updateStatus];
        [s fetchAhead];
    }];
    [self updateStatus];
}

/* The thumbnail of a shared video: the blurred one at once, the real one on top of it. */
- (void)loadVideoPicture
{
    __weak TGLPhotoViewerController *weak = self;
    TGLImages *images = [TGLImages sharedImages];
    NSUInteger gen = _gen;
    TGLImageSpec *s;
    [_spinner stopAnimating];
    [self videoChanged];
    if ([_message.videoThumb length]) {
        s = [[TGLImageSpec alloc] init];
        s.kind = TGLImageKindInline;
        s.mode = TGLImageModeFit;
        s.photoID = -(_peer.peerID * 31 + _message.messageID) - 1;          /* only a memory key */
        s.inlineData = _message.videoThumb;
        s.pixels = CGSizeMake(320, 320);
        _thumbToken = [images requestSpec:s force:NO completion:^(UIImage *img, TGLImageState st) {
            TGLPhotoViewerController *v = weak;
            if (!v || v->_gen != gen) return;
            v->_thumbToken = nil;
            if (img && !v->_haveBig) [v showImage:img animated:NO];
        }];
    }
    if (_message.videoThumbDownload) {
        s = [[TGLImageSpec alloc] init];
        s.kind = TGLImageKindVideoThumb;
        s.mode = TGLImageModeFit;
        s.peerType = _peer.type;
        s.peerID = _peer.peerID;
        s.messageID = _message.messageID;
        s.pixels = CGSizeMake(640, 640);
        _bigToken = [images requestSpec:s force:NO completion:^(UIImage *img, TGLImageState st) {
            TGLPhotoViewerController *v = weak;
            if (!v || v->_gen != gen) return;
            v->_bigToken = nil;
            if (img) { v->_haveBig = YES; [v showImage:img animated:YES]; }
            [v fetchAhead];
        }];
    } else {
        [self fetchAhead];
    }
}

/* The next older and the next newer photo, one at a time, at the size shown first. */
- (void)fetchAhead
{
    __weak TGLPhotoViewerController *weak = self;
    NSUInteger gen = _gen;
    __block BOOL sync = YES, again = NO;
    if (!_gallery || _aheadToken || !_message) return;
    while (_ahead < 2) {
        NSInteger to = (NSInteger)_index + (_ahead++ ? -1 : 1);
        TGLMessage *m;
        TGLImageSpec *s;
        if (to < 0 || to >= (NSInteger)[_photos count]) continue;
        m = [_photos objectAtIndex:to];
        if (!m.hasPhoto || !m.photoID) continue;
        s = [self photoSpecFull:NO];
        s.messageID = m.messageID;
        s.photoID = m.photoID;
        s.prefetch = YES;
        sync = YES;
        again = NO;
        _aheadToken = [[TGLImages sharedImages] requestSpec:s force:NO completion:^(UIImage *img, TGLImageState st) {
            TGLPhotoViewerController *v = weak;
            if (sync) { again = YES; return; }                     /* it was in memory: go on here */
            if (!v || v->_gen != gen) return;
            v->_aheadToken = nil;
            [v fetchAhead];
        }];
        sync = NO;
        if (!again) return;
        _aheadToken = nil;
    }
}

/* ---- shared videos ---- */

- (void)playTapped
{
    [[TGLVideoPlayer sharedPlayer] tapMessage:_message peer:_peer presenter:self];
}

- (void)videoChanged
{
    TGLVideoPlayer *p = [TGLVideoPlayer sharedPlayer];
    NSString *key = [TGLVideoPlayer keyForPeer:_peer messageID:_message.messageID];
    TGLVideoState st = [p stateForKey:key];
    float f = [p downloadFractionForKey:key];
    NSString *t = @"\u25B6\uFE0E";
    if (!_message.hasVideo) return;
    if (st == TGLVideoStateDownloading) t = f >= 0 ? [NSString stringWithFormat:@"%d%%", (int)(f * 100)] : @"\u2026";
    else if (st == TGLVideoStatePreparing) t = @"\u2026";
    [_playButton setTitle:t forState:UIControlStateNormal];
}

- (void)videoFailed:(NSNotification *)n
{
    NSString *text = [[n userInfo] objectForKey:@"text"];
    UIAlertView *a;
    if (!text || self.presentedViewController) return;
    a = [[UIAlertView alloc] initWithTitle:nil message:text delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil)
                         otherButtonTitles:nil];
    [a show];
}

/* Spinner while the big picture is on its way; a plain message (no spinner) when nothing can be shown. */
- (void)updateStatus
{
    BOOL loading = _bigToken != nil;
    if (_haveBig) {
        [_spinner stopAnimating];
        _messageLabel.hidden = YES;
        return;
    }
    if (loading) {
        _messageLabel.hidden = YES;
        _spinner.center = _image ? CGPointMake(self.view.bounds.size.width / 2, self.view.bounds.size.height - 60) : CGPointMake(self.view.bounds.size.width / 2, self.view.bounds.size.height / 2);
        [_spinner startAnimating];
        return;
    }
    [_spinner stopAnimating];
    if (_bigFailed && !_image) {
        _messageLabel.text = _bigOffline ? NSLocalizedString(@"viewer.offline", nil) : NSLocalizedString(@"viewer.load_failed", nil);
        _messageLabel.hidden = NO;
    } else {
        _messageLabel.hidden = YES;
    }
}

- (void)retryNotification
{
    if (_bigFailed && !_haveBig) [self startLoading];
}

/* ---- layout and zoom ---- */

- (void)layoutImage
{
    CGSize b = _scroll.bounds.size, is = _image ? _image.size : CGSizeZero;
    CGFloat k;
    if (is.width < 1 || is.height < 1) return;
    k = MIN(b.width / is.width, b.height / is.height);
    _imageView.frame = CGRectMake(0, 0, floor(is.width * k), floor(is.height * k));
    _scroll.contentSize = _imageView.frame.size;
    [self centerImage];
}

- (void)centerImage
{
    CGSize b = _scroll.bounds.size, c = _scroll.contentSize;
    CGRect f = _imageView.frame;
    f.origin.x = c.width < b.width ? floor((b.width - c.width) / 2) : 0;
    f.origin.y = c.height < b.height ? floor((b.height - c.height) / 2) : 0;
    _imageView.frame = f;
}

- (void)viewWillLayoutSubviews
{
    CGRect b = self.view.bounds;
    CGFloat w = b.size.width - 20, h = 0;
    [super viewWillLayoutSubviews];
    _toolbar.frame = CGRectMake(0, 0, b.size.width, 44);
    if ([_message.caption length]) {
        CGSize s = [TGLMaskSpoilers(_message.caption, _message.entities) sizeWithFont:_captionLabel.font constrainedToSize:CGSizeMake(w, b.size.height * 0.4)
                                    lineBreakMode:NSLineBreakByTruncatingTail];
        h = ceil(s.height) + 20;
        _captionLabel.frame = CGRectMake(10, 10, w, ceil(s.height));
        _captionBar.frame = CGRectMake(0, b.size.height - h, b.size.width, h);
    }
    if (!CGSizeEqualToSize(b.size, _laidSize)) {                /* a rotation (iPad): a zoomed picture would be left off centre */
        _laidSize = b.size;
        _scroll.zoomScale = 1;
    }
    if (_scroll.zoomScale <= 1.01) [self layoutImage];
}

- (UIView *)viewForZoomingInScrollView:(UIScrollView *)sv { return _imageView; }
- (void)scrollViewDidZoom:(UIScrollView *)sv { [self centerImage]; }

- (void)doubleTapped:(UITapGestureRecognizer *)g
{
    if (_scroll.zoomScale > 1.01) {
        [_scroll setZoomScale:1 animated:YES];
    } else {
        CGPoint p = [g locationInView:_imageView];
        CGFloat z = 2.5, w = _scroll.bounds.size.width / z, h = _scroll.bounds.size.height / z;
        [_scroll zoomToRect:CGRectMake(p.x - w / 2, p.y - h / 2, w, h) animated:YES];
    }
}

- (void)setChromeHidden:(BOOL)hidden
{
    _chromeHidden = hidden;
    [UIView animateWithDuration:0.2 animations:^{
        _toolbar.alpha = hidden ? 0 : 1;
        _captionBar.alpha = hidden ? 0 : 1;
    }];
}

- (void)singleTapped:(UITapGestureRecognizer *)g
{
    if (!_image && (_bigFailed || _bigOffline)) {                       /* nothing to see: the tap asks again */
        _bigToken = nil;
        [self startLoadingForced];
        return;
    }
    [self setChromeHidden:!_chromeHidden];
}

- (void)startLoadingForced
{
    __weak TGLPhotoViewerController *weak = self;
    NSUInteger gen = ++_gen;
    TGLImages *images = [TGLImages sharedImages];
    if (_gallery && _message.hasVideo) {
        [self startLoading];
        return;
    }
    [images cancel:_smallToken];
    [images cancel:_bigToken];
    _bigFailed = _bigOffline = NO;
    _smallToken = [images requestSpec:[self photoSpecFull:NO] force:YES completion:^(UIImage *img, TGLImageState st) {
        TGLPhotoViewerController *s = weak;
        if (!s || s->_gen != gen) return;
        s->_smallToken = nil;
        if (img && !s->_haveBig) { s->_haveSmall = YES; [s showImage:img animated:YES]; }
    }];
    _bigToken = [images requestSpec:[self photoSpecFull:YES] force:YES completion:^(UIImage *img, TGLImageState st) {
        TGLPhotoViewerController *s = weak;
        if (!s || s->_gen != gen) return;
        s->_bigToken = nil;
        if (img) { s->_haveBig = YES; [s showImage:img animated:YES]; }
        else { s->_bigFailed = YES; s->_bigOffline = st == TGLImageStateOffline; }
        [s updateStatus];
    }];
    [self updateStatus];
}

- (BOOL)gestureRecognizerShouldBegin:(UIGestureRecognizer *)g
{    if ([g isKindOfClass:[UISwipeGestureRecognizer class]] && ((UISwipeGestureRecognizer *)g).direction != UISwipeGestureRecognizerDirectionDown)
        return _scroll.zoomScale <= 1.01 && [_photos count] > 1;
    return _scroll.zoomScale <= 1.01;                                    /* the swipe only closes when not zoomed */
}

- (void)swiped:(UISwipeGestureRecognizer *)g { [self doneTapped]; }

- (void)doneTapped
{
    [self leavingForeground];
    if (_decodeStop) _decodeStop->stopped = 1;
    if (_file) [[TGLFileOpener shared] close];
    if (_gallery) [[TGLVideoPlayer sharedPlayer] stopForPeer:_peer];       /* a download still running: nobody to show it to */
    [self dismissViewControllerAnimated:YES completion:nil];
}

/* ---- actions ---- */

- (void)actionTapped
{
    BOOL chat = _gallery && TGLSharedCanShowInChat(_peer, _message.messageID);
    BOOL picture = _image != nil && !_previewOnly && !(_gallery && _message.hasVideo);      /* a thumbnail is not offered for saving */
    if (!picture && !chat && !_file) return;
    [self leavingForeground];
    _sheet = [[UIActionSheet alloc] init];
    _sheet.delegate = self;
    _saveIndex = picture ? [_sheet addButtonWithTitle:NSLocalizedString(@"viewer.save", nil)] : -1;
    _copyIndex = picture ? [_sheet addButtonWithTitle:NSLocalizedString(@"viewer.copy", nil)] : -1;
    _openInIndex = _file ? [_sheet addButtonWithTitle:NSLocalizedString(@"file.open_in", nil)] : -1;
    _showInChatIndex = chat ? [_sheet addButtonWithTitle:NSLocalizedString(@"shared.show", nil)] : -1;
    _sheet.cancelButtonIndex = [_sheet addButtonWithTitle:NSLocalizedString(@"alert.cancel", nil)];
    _sheet.tag = kSheetActions;
    _sheet.actionSheetStyle = UIActionSheetStyleBlackTranslucent;
    if (TGLIsPad()) [_sheet showFromBarButtonItem:_actionItem animated:YES];
    else [_sheet showInView:self.view];
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    if (index < 0 || index == [sheet cancelButtonIndex]) return;
    if (_gallery && index == _showInChatIndex) {
        TGLPeer *peer = _peer;
        int32_t mid = _message.messageID;
        [self dismissViewControllerAnimated:NO completion:^{ TGLSharedShowInChat(peer, mid); }];
        return;
    }
    if (index == _openInIndex) {
        [self performSelector:@selector(openFileElsewhere) withObject:nil afterDelay:0];      /* after the sheet has left */
        return;
    }
    if (!_image) return;
    /* The original goes to Photos when Photos can read it; a WebP or HEIC is saved as the picture we decoded. */
    if (index == _saveIndex && _file && !tgl_webp_sniff((const uint8_t *)[_file bytes], [_file length]) &&
        !tgl_heif_sniff((const uint8_t *)[_file bytes], [_file length])) [self saveFile];
    else if (index == _saveIndex) UIImageWriteToSavedPhotosAlbum(_image, self, @selector(image:didFinishSavingWithError:contextInfo:), NULL);
    else if (index == _copyIndex) [UIPasteboard generalPasteboard].image = _image;      /* the picture only, nothing else is copied */
}

- (void)openFileElsewhere
{
    if (self.view.window) [[TGLFileOpener shared] openData:_file name:_message.fileName mime:_message.fileMime fromItem:_actionItem view:self.view];
}

- (void)saveFile
{
    ALAssetsLibrary *library = [[ALAssetsLibrary alloc] init];
    __weak TGLPhotoViewerController *weak = self;
    [library writeImageDataToSavedPhotosAlbum:_file metadata:nil completionBlock:^(NSURL *url, NSError *error) {
        (void)library;                                      /* must live until here */
        dispatch_async(dispatch_get_main_queue(), ^{ [weak image:nil didFinishSavingWithError:error contextInfo:NULL]; });
    }];
}

- (void)actionSheet:(UIActionSheet *)sheet didDismissWithButtonIndex:(NSInteger)index { if (sheet == _sheet) _sheet = nil; }

- (void)showToast:(NSString *)text
{
    CGRect b = self.view.bounds;
    CGSize s = [text sizeWithFont:_toast.font];
    _toast.text = text;
    _toast.frame = CGRectMake(floor((b.size.width - s.width - 32) / 2), floor(b.size.height / 2 - 20), ceil(s.width) + 32, 40);
    _toast.alpha = 1;
    [UIView animateWithDuration:0.4 delay:1.0 options:0 animations:^{ _toast.alpha = 0; } completion:nil];
}

/* Denied access (or any other error) comes back here: the picture is not saved, the user is told where to change it. */
- (void)image:(UIImage *)image didFinishSavingWithError:(NSError *)error contextInfo:(void *)ctx
{
    if (!error) {
        [self showToast:NSLocalizedString(@"viewer.saved", nil)];
        return;
    }
    {
        BOOL denied = [[error domain] isEqualToString:@"ALAssetsLibraryErrorDomain"] && ([error code] == -3310 || [error code] == -3311);   /* access denied (globally or by the user) */
        UIAlertView *a = [[UIAlertView alloc] initWithTitle:(denied ? NSLocalizedString(@"viewer.denied.title", nil) : NSLocalizedString(@"viewer.save_failed.title", nil))
                                                    message:(denied ? NSLocalizedString(@"viewer.denied.body", nil) : NSLocalizedString(@"viewer.save_failed.body", nil))
                                                   delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
        [a show];
    }
}

@end
