/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLGifView.h"
#import "TGLGifPlayer.h"
#import "TGLVideoPlayer.h"
#import "TGLImages.h"
#import <QuartzCore/QuartzCore.h>
#include "tgl_gif.h"

@implementation TGLGifView {
    UIImageView *_thumbView, *_sharpView, *_frameView, *_glyph;
    UIActivityIndicatorView *_spinner;
    TGLPhotoPill *_pill;
    TGLUploadRing *_ring;
    TGLVideoTag *_badge;
    TGLImageToken *_thumbToken, *_sharpToken;
    AVPlayerLayer *_layer;
    NSUInteger _generation;
    NSString *_key;
    BOOL _full, _tapOnly;            /* tapOnly: too big to start by itself */
}

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        self.userInteractionEnabled = NO;               /* taps are handled by the table's recognizer or the screen */
        self.isAccessibilityElement = NO;
        self.clipsToBounds = YES;
        _thumbView = [[UIImageView alloc] initWithFrame:CGRectZero];
        _sharpView = [[UIImageView alloc] initWithFrame:CGRectZero];
        _frameView = [[UIImageView alloc] initWithFrame:CGRectZero];
        _glyph = [[UIImageView alloc] initWithFrame:CGRectMake(0, 0, 44, 44)];
        _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhite];
        _pill = [[TGLPhotoPill alloc] initWithFrame:CGRectZero];
        _ring = [[TGLUploadRing alloc] initWithFrame:CGRectMake(0, 0, 44, 44)];
        _badge = [[TGLVideoTag alloc] initWithFrame:CGRectMake(6, 6, 38, 18)];
        _badge.text = @"GIF";
        for (UIView *v in [NSArray arrayWithObjects:_thumbView, _sharpView, _frameView, _pill, _badge, _glyph, _ring, _spinner, nil])
            [self addSubview:v];
        [nc addObserver:self selector:@selector(refresh) name:TGLGifDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(nextFrame) name:TGLGifFrameNotification object:nil];
    }
    return self;
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [[TGLImages sharedImages] cancel:_thumbToken];
    [[TGLImages sharedImages] cancel:_sharpToken];
}

- (void)reset
{
    _generation++;
    [[TGLImages sharedImages] cancel:_thumbToken];
    [[TGLImages sharedImages] cancel:_sharpToken];
    _thumbToken = _sharpToken = nil;
    _thumbView.image = _sharpView.image = _frameView.image = nil;
    [_spinner stopAnimating];
    [_layer removeFromSuperlayer];
    _layer = nil;
    _key = nil;
}

- (void)layoutSubviews
{
    CGPoint c = CGPointMake(floor(self.bounds.size.width / 2), floor(self.bounds.size.height / 2));
    [super layoutSubviews];
    _thumbView.frame = _sharpView.frame = _frameView.frame = self.bounds;
    _glyph.center = _ring.center = _spinner.center = c;
    _layer.frame = self.bounds;
}

- (void)requestThumbs:(TGLMessage *)m peer:(TGLPeer *)peer
{
    CGFloat scale = [UIScreen mainScreen].scale;
    CGSize px = CGSizeMake(self.bounds.size.width * scale, self.bounds.size.height * scale);
    CGFloat corner = self.layer.cornerRadius * scale;
    __weak TGLGifView *weak = self;
    NSUInteger gen = _generation;
    if ([m.gifThumb length]) {
        TGLImageSpec *thumb = [[TGLImageSpec alloc] init];
        thumb.kind = TGLImageKindInline;
        thumb.mode = TGLImageModeFill;
        thumb.photoID = -(int64_t)(peer.peerID * 41 + (m.messageID > 0 ? m.messageID : m.localID)) - 1;   /* only a memory key */
        thumb.inlineData = m.gifThumb;
        thumb.pixels = CGSizeMake(MAX(floor(px.width / 4), 8), MAX(floor(px.height / 4), 8));
        thumb.corner = corner / 4;
        _thumbToken = [[TGLImages sharedImages] requestSpec:thumb force:NO completion:^(UIImage *img, TGLImageState st) {
            TGLGifView *s = weak;
            if (!s || s->_generation != gen) return;
            s->_thumbToken = nil;
            if (img) s->_thumbView.image = img;
        }];
    }
    if (m.gifThumbDownload) {
        TGLImageSpec *sharp = [[TGLImageSpec alloc] init];
        sharp.kind = TGLImageKindVideoThumb;                                  /* any document thumbnail */
        sharp.mode = TGLImageModeFill;
        sharp.peerType = peer.type;
        sharp.peerID = peer.peerID;
        sharp.messageID = m.messageID;
        sharp.pixels = px;
        sharp.corner = corner;
        _sharpToken = [[TGLImages sharedImages] requestSpec:sharp force:NO completion:^(UIImage *img, TGLImageState st) {
            TGLGifView *s = weak;
            if (!s || s->_generation != gen) return;
            s->_sharpToken = nil;
            if (img) s->_sharpView.image = img;
        }];
    }
}

- (void)showMessage:(TGLMessage *)m peer:(TGLPeer *)peer fullScreen:(BOOL)full
{
    UIViewContentMode mode = full ? UIViewContentModeScaleAspectFit : UIViewContentModeScaleAspectFill;
    [self reset];
    _full = full;
    _tapOnly = !tgl_gif_auto_download(m.gifSize);
    _key = (peer && m.messageID > 0) ? [TGLVideoPlayer keyForPeer:peer messageID:m.messageID] : nil;
    self.layer.cornerRadius = full ? 0 : 11;
    self.backgroundColor = full ? [UIColor blackColor] : [UIColor colorWithWhite:0.80 alpha:1];
    _thumbView.contentMode = _sharpView.contentMode = _frameView.contentMode = mode;
    _badge.hidden = full;
    if (full) _pill.hidden = YES;
    [self layoutIfNeeded];
    _ring.hidden = _glyph.hidden = YES;
    if (_key || m.messageID <= 0) [self requestThumbs:m peer:peer];      /* also one still being sent */
    [self refresh];
}

- (void)configureForRow:(TGLChatRow *)row
{
    CGRect p = row.photoRect, t = row.timePillRect;
    self.frame = p;
    [self setNeedsLayout];
    if (row.timeOnPhoto) {
        _pill.frame = CGRectMake(t.origin.x - p.origin.x, t.origin.y - p.origin.y, t.size.width, t.size.height);
        _pill.time = row.timeString;
        _pill.status = row.statusImage;
        [_pill setNeedsDisplay];
    }
    [self showMessage:row.message peer:[TGLChats sharedChats].openPeer fullScreen:NO];
    _pill.hidden = !row.timeOnPhoto;
}

- (void)nextFrame
{
    TGLGifPlayer *p = [TGLGifPlayer sharedPlayer];
    if (_key && [p stateForKey:_key] == TGLGifStatePlaying && p.frame) _frameView.image = p.frame;
}

- (void)refresh
{
    TGLGifPlayer *p = [TGLGifPlayer sharedPlayer];
    TGLGifState st;
    BOOL movie;
    float f;
    if (!_key) return;
    st = [p stateForKey:_key];
    movie = st == TGLGifStatePlaying && p.player;
    if (movie && !_layer) {
        _layer = [AVPlayerLayer playerLayerWithPlayer:p.player];
        _layer.videoGravity = _full ? AVLayerVideoGravityResizeAspect : AVLayerVideoGravityResizeAspectFill;
        _layer.frame = self.bounds;
        [self.layer insertSublayer:_layer above:_sharpView.layer];
    } else if (!movie && _layer) {
        [_layer removeFromSuperlayer];
        _layer = nil;
    }
    if (st != TGLGifStatePlaying) _frameView.image = nil; else [self nextFrame];
    f = [p fractionForKey:_key];
    _ring.hidden = f < 0;
    if (f >= 0) _ring.fraction = f < 0.05f ? 0.05f : f;
    if (st == TGLGifStateLoading && f < 0) [_spinner startAnimating]; else [_spinner stopAnimating];
    /* a play disc where nothing starts by itself (and, crossed out, where nothing can) */
    _glyph.hidden = !(st == TGLGifStateIdle && ([p isUnplayableKey:_key] || _tapOnly || ![TGLGifPlayer autoplay]));
    if (!_glyph.hidden) _glyph.image = TGLVideoGlyph([p isUnplayableKey:_key]);
}
@end

@implementation TGLGifViewController {
    TGLMessage *_message;
    TGLPeer *_peer;
    TGLGifView *_view;
}

- (id)initWithMessage:(TGLMessage *)message peer:(TGLPeer *)peer
{
    self = [super init];
    if (self) {
        _message = message;
        _peer = peer;
        self.wantsFullScreenLayout = YES;
    }
    return self;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor blackColor];
    _view = [[TGLGifView alloc] initWithFrame:self.view.bounds];
    _view.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [self.view addSubview:_view];
    [self.view addGestureRecognizer:[[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(close)]];
    self.view.isAccessibilityElement = YES;
    self.view.accessibilityLabel = _message.maskedText;
    self.view.accessibilityTraits = UIAccessibilityTraitButton;
}

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    [_view showMessage:_message peer:_peer fullScreen:YES];
    [[TGLGifPlayer sharedPlayer] playFullScreenMessage:_message peer:_peer];
}

- (void)viewWillDisappear:(BOOL)animated
{
    [super viewWillDisappear:animated];
    [[TGLGifPlayer sharedPlayer] stop];
}

- (void)close { [self dismissViewControllerAnimated:YES completion:nil]; }
- (UIInterfaceOrientationMask)supportedInterfaceOrientations
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? UIInterfaceOrientationMaskAll : UIInterfaceOrientationMaskAllButUpsideDown;
}
@end

/* The share of a row's picture that is on screen, 0..1. */
static CGFloat TGLGifVisible(TGLChatCell *cell, UITableView *table)
{
    TGLChatRow *r = cell.chatView.row;
    CGRect pic, seen;
    if (!r.hasGif || r.photoRect.size.height <= 0) return 0;
    pic = [cell.chatView convertRect:r.photoRect toView:table];
    seen = CGRectIntersection(pic, UIEdgeInsetsInsetRect(table.bounds, table.contentInset));
    return CGRectIsNull(seen) ? 0 : seen.size.height / pic.size.height;
}

void TGLGifCheckOnScreen(UITableView *table)
{
    TGLGifPlayer *p = [TGLGifPlayer sharedPlayer];
    TGLPeer *peer = [TGLChats sharedChats].openPeer;
    if (!p.currentKey || !peer) return;
    for (TGLChatCell *cell in [table visibleCells]) {
        TGLMessage *m = cell.chatView.row.message;
        if (m.hasGif && [[TGLVideoPlayer keyForPeer:peer messageID:m.messageID] isEqualToString:p.currentKey] &&
            TGLGifVisible(cell, table) > 0.15f) return;
    }
    [p stop];
}

void TGLGifPickInTable(UITableView *table, TGLPeer *peer)
{
    TGLGifPlayer *p = [TGLGifPlayer sharedPlayer];
    NSMutableSet *keys = [NSMutableSet set];
    TGLMessage *best = nil;
    CGFloat most = 0.5f, current = 0;
    for (TGLChatCell *cell in [table visibleCells]) {
        TGLMessage *m = cell.chatView.row.message;
        CGFloat v = TGLGifVisible(cell, table);
        NSString *k;
        if (v <= 0.15f) continue;
        k = [TGLVideoPlayer keyForPeer:peer messageID:m.messageID];
        [keys addObject:k];
        if (p.currentKey && [k isEqualToString:p.currentKey]) current = v;
        if (v > most || (v == most && m.messageID > best.messageID)) { most = v; best = m; }
    }
    TGLGifCheckOnScreen(table);
    [p noteVisibleKeys:keys];
    if (best && (!p.currentKey || most > current + 0.05f)) [p autoplayMessage:best peer:peer];
}
