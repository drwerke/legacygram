/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLPhotoViewerController.m */
#import "TGLPhotoViewerController.h"
#import "TGLClient.h"
#import "TGLImages.h"
#import <QuartzCore/QuartzCore.h>

enum { kSheetActions = 1 };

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
    UIBarButtonItem *_counterItem;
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

- (void)dealloc
{
    TGLImages *images = [TGLImages sharedImages];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [images cancel:_smallToken];
    [images cancel:_bigToken];
    [images cancel:_thumbToken];
    _sheet.delegate = nil;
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
    _captionLabel.text = _message.caption;
    [_captionBar addSubview:_captionLabel];
    _captionBar.hidden = [_message.caption length] == 0;
    [self.view addSubview:_captionBar];

    _toolbar = [[UIToolbar alloc] initWithFrame:CGRectMake(0, 0, b.size.width, 44)];
    _toolbar.barStyle = UIBarStyleBlackTranslucent;
    _toolbar.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    done = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemDone target:self action:@selector(doneTapped)];
    space = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemFlexibleSpace target:nil action:NULL];
    action = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemAction target:self action:@selector(actionTapped)];
    action.accessibilityLabel = NSLocalizedString(@"a11y.viewer_actions", nil);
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
    _scroll = nil; _imageView = nil; _toolbar = nil; _captionBar = nil; _captionLabel = nil; _spinner = nil; _messageLabel = nil; _toast = nil;
    [super viewDidUnload];
}

/* ---- loading ---- */

/* The picture on screen in profile mode, nil otherwise. */
- (TGLProfilePhoto *)currentProfilePhoto { return _photos && _index < [_photos count] ? [_photos objectAtIndex:_index] : nil; }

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
        NSUInteger i;
        if (!s) return;
        s->_loadingMore = NO;
        if (!photos) return;
        cur = [[s currentProfilePhoto] photoID];
        for (i = 0; i < [photos count]; i++)
            if ([(TGLProfilePhoto *)[photos objectAtIndex:i] photoID] == cur) break;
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
    s.kind = _photos ? TGLImageKindProfile : TGLImageKindPhoto;
    s.mode = TGLImageModeFit;
    s.peerType = _peer.type;
    s.peerID = _peer.peerID;
    s.messageID = _message.messageID;
    s.photoID = _photos ? [[self currentProfilePhoto] photoID] : _message.photoID;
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
    _smallToken = _bigToken = _thumbToken = nil;
    _bigFailed = _bigOffline = NO;
    _messageLabel.hidden = YES;
    if (_photos ? [self currentProfilePhoto] == nil : (_message.messageID <= 0 || !_message.photoID)) {
        _bigFailed = YES;
        [self updateStatus];
        return;
    }
    if (!_photos && [_message.photoThumb length] && !_image) {                    /* blurred placeholder, scaled up */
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
    }];
    [self updateStatus];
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
        CGSize s = [_message.caption sizeWithFont:_captionLabel.font constrainedToSize:CGSizeMake(w, b.size.height * 0.4)
                                    lineBreakMode:NSLineBreakByTruncatingTail];
        h = ceil(s.height) + 20;
        _captionLabel.frame = CGRectMake(10, 10, w, ceil(s.height));
        _captionBar.frame = CGRectMake(0, b.size.height - h, b.size.width, h);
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
    [self dismissViewControllerAnimated:YES completion:nil];
}

/* ---- actions ---- */

- (void)actionTapped
{
    if (!_image) return;
    [self leavingForeground];
    _sheet = [[UIActionSheet alloc] initWithTitle:nil delegate:self cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                           destructiveButtonTitle:nil
                                otherButtonTitles:NSLocalizedString(@"viewer.save", nil), NSLocalizedString(@"viewer.copy", nil), nil];
    _sheet.tag = kSheetActions;
    _sheet.actionSheetStyle = UIActionSheetStyleBlackTranslucent;
    [_sheet showInView:self.view];
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    if (index == [sheet cancelButtonIndex] || !_image) return;
    if (index == 0) UIImageWriteToSavedPhotosAlbum(_image, self, @selector(image:didFinishSavingWithError:contextInfo:), NULL);
    else if (index == 1) [UIPasteboard generalPasteboard].image = _image;      /* the picture only, nothing else is copied */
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
