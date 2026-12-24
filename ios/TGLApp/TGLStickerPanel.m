/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLStickerPanel.h"
#import "TGLGifPane.h"
#import "TGLImages.h"
#import "TGLTheme.h"
#import <QuartzCore/QuartzCore.h>

#define TGL_STK_STRIP_H 40.0
#define TGL_STK_PARALLEL 6                       /* picture requests at a time: messages and notifications share the thread */
#define TGL_STK_CACHE_BYTES (3u << 20)
#define TGL_STK_TAB_RECENT 0
#define TGL_STK_TAB_FAVED 1                      /* tabs 2... are the sets */
#define TGL_STK_GIF_W 44.0

static BOOL sGifTab;                             /* the GIF tab was the last one used: kept while the app runs */

/* One cell of the grid or of the strip: a picture, or a character while there is none. */
@interface TGLStickerCell : UICollectionViewCell
@property (nonatomic, readonly, strong) UIImageView *picture;
@property (nonatomic, readonly, strong) UILabel *fallback, *mark;
@property (nonatomic, strong) TGLImageSpec *spec;          /* nil: nothing to load */
@property (nonatomic, strong) TGLImageToken *token;
@property (nonatomic) BOOL loading, failed;
@property (nonatomic) NSUInteger serial;                   /* changes with every new content */
@end

@implementation TGLStickerCell
@synthesize picture = _picture, fallback = _fallback, mark = _mark, spec, token, loading, failed, serial;

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        UIView *sel = [[UIView alloc] initWithFrame:self.bounds];
        sel.backgroundColor = [UIColor colorWithWhite:0 alpha:0.10];
        sel.layer.cornerRadius = 6;
        self.selectedBackgroundView = sel;
        _fallback = [[UILabel alloc] initWithFrame:self.contentView.bounds];
        _fallback.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        _fallback.backgroundColor = [UIColor clearColor];
        _fallback.textAlignment = NSTextAlignmentCenter;
        _fallback.textColor = [TGLTheme secondaryTextColor];
        [self.contentView addSubview:_fallback];
        _picture = [[UIImageView alloc] initWithFrame:CGRectInset(self.contentView.bounds, 4, 4)];
        _picture.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        _picture.contentMode = UIViewContentModeScaleAspectFit;
        [self.contentView addSubview:_picture];
        _mark = [[UILabel alloc] initWithFrame:CGRectMake(f.size.width - 17, f.size.height - 17, 15, 15)];
        _mark.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleTopMargin;
        _mark.backgroundColor = [UIColor colorWithWhite:0 alpha:0.55];
        _mark.textColor = [UIColor whiteColor];
        _mark.textAlignment = NSTextAlignmentCenter;
        _mark.font = [UIFont systemFontOfSize:8];
        _mark.text = @"\u25B6";                                    /* an animated or video sticker, shown still */
        _mark.layer.cornerRadius = 3;
        _mark.hidden = YES;
        [self.contentView addSubview:_mark];
        self.isAccessibilityElement = YES;
        self.accessibilityTraits = UIAccessibilityTraitButton;
    }
    return self;
}
@end

@interface TGLStickerPanel () <UICollectionViewDataSource, UICollectionViewDelegateFlowLayout, TGLGifPaneDelegate>
@end

@implementation TGLStickerPanel {
    UICollectionView *_grid, *_strip;
    UILabel *_status;
    UIButton *_retry;
    UIActivityIndicatorView *_spinner;
    NSCache *_cache;
    NSArray *_sets, *_recent, *_faved, *_items;       /* _items: what the grid shows (TGLSticker) */
    NSMutableDictionary *_contents;                   /* set id -> NSArray of TGLSticker */
    NSInteger _tab;
    BOOL _haveData, _tabChosen, _closed, _setsKnown, _failedLists, _failedSet;
    NSUInteger _inFlight, _pendingLists;
    CGFloat _gridWidth;
    UIView *_preview;
    TGLImageToken *_previewToken;
    TGLGifPane *_gifs;                                /* nil until the GIF tab is first shown */
    UIButton *_gifButton;
    BOOL _gifMode, _noStickers, _noGifs;
    NSInteger _peerType;
    int64_t _peerID;
}
@synthesize delegate;

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        UICollectionViewFlowLayout *g = [[UICollectionViewFlowLayout alloc] init], *s = [[UICollectionViewFlowLayout alloc] init];
        UILongPressGestureRecognizer *lp;
        self.backgroundColor = [UIColor colorWithRed:0.90 green:0.92 blue:0.95 alpha:1];
        self.clipsToBounds = YES;
        g.minimumInteritemSpacing = 0;
        g.minimumLineSpacing = 2;
        s.scrollDirection = UICollectionViewScrollDirectionHorizontal;
        s.minimumInteritemSpacing = 0;
        s.minimumLineSpacing = 2;
        _grid = [[UICollectionView alloc] initWithFrame:CGRectZero collectionViewLayout:g];
        _grid.backgroundColor = [UIColor clearColor];
        _grid.alwaysBounceVertical = YES;
        _grid.dataSource = self;
        _grid.delegate = self;
        [_grid registerClass:[TGLStickerCell class] forCellWithReuseIdentifier:@"s"];
        [self addSubview:_grid];
        _strip = [[UICollectionView alloc] initWithFrame:CGRectZero collectionViewLayout:s];
        _strip.backgroundColor = [UIColor colorWithRed:0.82 green:0.85 blue:0.90 alpha:1];
        _strip.showsHorizontalScrollIndicator = NO;
        _strip.scrollsToTop = NO;
        _strip.dataSource = self;
        _strip.delegate = self;
        [_strip registerClass:[TGLStickerCell class] forCellWithReuseIdentifier:@"s"];
        [self addSubview:_strip];
        _status = [[UILabel alloc] init];
        _status.backgroundColor = [UIColor clearColor];
        _status.textColor = [TGLTheme secondaryTextColor];
        _status.font = [UIFont systemFontOfSize:15];
        _status.textAlignment = NSTextAlignmentCenter;
        _status.numberOfLines = 3;
        [self addSubview:_status];
        _retry = [UIButton buttonWithType:UIButtonTypeRoundedRect];
        [_retry setTitle:NSLocalizedString(@"stickers.retry", nil) forState:UIControlStateNormal];
        [_retry addTarget:self action:@selector(retryTapped) forControlEvents:UIControlEventTouchUpInside];
        [self addSubview:_retry];
        _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
        [self addSubview:_spinner];
        _gifButton = [UIButton buttonWithType:UIButtonTypeCustom];
        _gifButton.titleLabel.font = [UIFont boldSystemFontOfSize:14];
        [_gifButton setTitle:@"GIF" forState:UIControlStateNormal];
        [_gifButton setTitleColor:[TGLTheme secondaryTextColor] forState:UIControlStateNormal];
        _gifButton.accessibilityLabel = NSLocalizedString(@"gif.tab", nil);
        [_gifButton addTarget:self action:@selector(gifTapped) forControlEvents:UIControlEventTouchUpInside];
        [self addSubview:_gifButton];
        lp = [[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(longPressed:)];
        lp.minimumPressDuration = 0.3;
        [_grid addGestureRecognizer:lp];
        _cache = [[NSCache alloc] init];
        _cache.totalCostLimit = TGL_STK_CACHE_BYTES;
        _contents = [NSMutableDictionary dictionary];
        _sets = _recent = _faved = _items = [NSArray array];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(memoryWarning)
                                                     name:UIApplicationDidReceiveMemoryWarningNotification object:nil];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(retryPictures) name:TGLImagesRetryNotification object:nil];
    }
    return self;
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    _grid.dataSource = nil;
    _grid.delegate = nil;
    _strip.dataSource = nil;
    _strip.delegate = nil;
}

- (void)memoryWarning
{
    [_cache removeAllObjects];
    [self endPreview];
}

/* ---- the library ---- */

- (void)open
{
    _closed = NO;
    [self request:TGLStickerOpCached setID:0];
    [self loadLists];
    if (_noStickers || sGifTab) [self showGifs];
}

- (void)close
{
    _closed = YES;
    [_gifs close];
    [self endPreview];
    for (TGLStickerCell *c in [_grid visibleCells]) [self stopCell:c];
    for (TGLStickerCell *c in [_strip visibleCells]) [self stopCell:c];
    [_cache removeAllObjects];
}

/* ---- the GIF tab ---- */

- (void)setStickersAllowed:(BOOL)stickers gifsAllowed:(BOOL)gifs peerType:(NSInteger)type peerID:(int64_t)peerID
{
    _noStickers = !stickers;
    _noGifs = !gifs;
    _peerType = type;
    _peerID = peerID;
    _gifs.allowed = gifs;
    if (!_closed) [self showItems];
}

- (BOOL)searching { return _gifMode && _gifs.editing; }

- (void)gifTapped
{
    if (_gifMode) return;
    sGifTab = YES;
    [self showGifs];
}

- (void)showGifs
{
    _gifMode = YES;
    if (!_gifs) {
        _gifs = [[TGLGifPane alloc] initWithFrame:CGRectZero];
        _gifs.delegate = self;
        [_gifs setPeerType:_peerType peerID:_peerID];
        _gifs.allowed = !_noGifs;
        [self addSubview:_gifs];
    }
    _gifs.hidden = NO;
    for (TGLStickerCell *c in [_grid visibleCells]) [self stopCell:c];
    _items = [NSArray array];
    [_grid reloadData];
    [_strip reloadData];
    [self showItems];
    [self setNeedsLayout];
    [_gifs open];
}

- (void)hideGifs
{
    _gifMode = NO;
    sGifTab = NO;
    [_gifs close];
    _gifs.hidden = YES;
    [self setNeedsLayout];
}

- (void)gifPane:(TGLGifPane *)pane didPick:(TGLGif *)gif fromResults:(BOOL)results
{
    [self.delegate stickerPanel:self didPickGif:gif fromResults:results];
}

- (void)gifPaneEditingChanged:(TGLGifPane *)pane
{
    [self setNeedsLayout];
    [self.delegate stickerPanelSearchingChanged:self];
}

- (void)loadLists
{
    _failedLists = NO;
    _pendingLists = 3;
    [self request:TGLStickerOpSets setID:0];
    [self request:TGLStickerOpRecent setID:0];
    [self request:TGLStickerOpFaved setID:0];
    [self updateStatus];
}

- (void)request:(TGLStickerOp)op setID:(int64_t)setID
{
    __weak TGLStickerPanel *weakSelf = self;
    [[TGLClient sharedClient] stickerOp:op setID:setID accessHash:0 messageID:0 peerType:0 peerID:0 completion:^(id result, NSError *error) {
        [weakSelf finished:op setID:setID library:result error:error];
    }];
}

- (void)finished:(TGLStickerOp)op setID:(int64_t)setID library:(TGLStickerLibrary *)lib error:(NSError *)error
{
    BOOL list = op == TGLStickerOpSets || op == TGLStickerOpRecent || op == TGLStickerOpFaved;
    if (_closed) return;
    if (list && _pendingLists > 0) _pendingLists--;
    if (error) {
        if (list) _failedLists = YES;
        else if (op == TGLStickerOpSet && setID == [self tabSetID]) _failedSet = YES;
    }
    if (lib) {
        NSArray *before = _sets;
        BOOL stripChanged;
        _setsKnown = _setsKnown || lib.setsLoaded;
        _sets = lib.sets;
        _recent = lib.recent;
        _faved = lib.faved;
        if (setID && lib.stickers) [_contents setObject:lib.stickers forKey:[NSNumber numberWithLongLong:setID]];
        stripChanged = !_haveData || ![[self idsOfSets:before] isEqual:[self idsOfSets:_sets]];
        _haveData = YES;
        if (_tab >= (NSInteger)[_sets count] + 2) _tab = TGL_STK_TAB_RECENT;      /* a set was removed elsewhere */
        if (stripChanged) [_strip reloadData];
    }
    /* The first tab: recent stickers when there are any, else the first set; decided once there is something to decide on. */
    if (!_tabChosen && _haveData) {
        if ([_recent count]) [self selectTab:TGL_STK_TAB_RECENT];
        else if (_pendingLists == 0 && [_sets count]) [self selectTab:TGL_STK_TAB_FAVED + 1];
        else if (_pendingLists == 0) [self selectTab:TGL_STK_TAB_RECENT];
    }
    [self showItems];
}

- (NSArray *)idsOfSets:(NSArray *)sets
{
    NSMutableArray *a = [NSMutableArray array];
    for (TGLStickerSet *s in sets) [a addObject:[NSString stringWithFormat:@"%lld|%d|%lld", (long long)s.setID, s.hasThumb, (long long)s.coverID]];
    return a;
}

- (int64_t)tabSetID
{
    NSInteger i = _tab - 2;
    return i >= 0 && (NSUInteger)i < [_sets count] ? [(TGLStickerSet *)[_sets objectAtIndex:(NSUInteger)i] setID] : 0;
}

- (void)selectTab:(NSInteger)tab
{
    int64_t set;
    _tab = tab;
    _tabChosen = YES;
    _failedSet = NO;
    set = [self tabSetID];
    if (set) {                                       /* contents are read when their tab is opened, not before */
        [self request:TGLStickerOpCached setID:set];
        [self request:TGLStickerOpSet setID:set];
    } else {
        [self request:TGLStickerOpCached setID:0];   /* what was sent since is in front */
    }
    [_strip reloadData];
    [_grid setContentOffset:CGPointZero animated:NO];
    [self showItems];
}

- (NSArray *)itemsForTab
{
    int64_t set = [self tabSetID];
    NSArray *a = _tab == TGL_STK_TAB_RECENT ? _recent : _tab == TGL_STK_TAB_FAVED ? _faved
               : [_contents objectForKey:[NSNumber numberWithLongLong:set]];
    return a ? a : [NSArray array];
}

/* Reloads only when the stickers really changed, so that a refresh from the server does not make the grid blink. */
- (void)showItems
{
    NSArray *now = _noStickers || _gifMode ? [NSArray array] : [self itemsForTab];
    BOOL same = [now count] == [_items count];
    NSUInteger i;
    for (i = 0; same && i < [now count]; i++)
        same = [(TGLSticker *)[now objectAtIndex:i] docID] == [(TGLSticker *)[_items objectAtIndex:i] docID];
    if (!same) {
        for (TGLStickerCell *c in [_grid visibleCells]) [self stopCell:c];
        _items = now;
        [_grid reloadData];
    }
    [self updateStatus];
    [self pumpSoon];
}

- (void)updateStatus
{
    NSString *text = nil;
    BOOL spin = NO, retry = NO;
    _gifButton.backgroundColor = _gifMode ? [UIColor colorWithWhite:1 alpha:0.85] : [UIColor clearColor];
    _gifButton.accessibilityTraits = UIAccessibilityTraitButton | (_gifMode ? UIAccessibilityTraitSelected : 0);
    if (_gifMode) {
        _status.hidden = _retry.hidden = YES;
        [_spinner stopAnimating];
        return;
    }
    if (_noStickers) {
        _status.text = NSLocalizedString(@"error.stickers_forbidden", nil);
        _status.hidden = NO;
        _retry.hidden = YES;
        [_spinner stopAnimating];
        return;
    }
    if ([_items count] == 0) {
        int64_t set = [self tabSetID];
        BOOL waiting = set ? (![_contents objectForKey:[NSNumber numberWithLongLong:set]] && !_failedSet) : (_pendingLists > 0 || !_tabChosen);
        BOOL failed = set ? _failedSet : _failedLists;
        if (waiting && !(_failedLists && !_haveData)) spin = YES;
        else if (failed && !(set == 0 && _setsKnown && !_failedLists)) { text = NSLocalizedString(@"stickers.offline", nil); retry = YES; }
        else if (_tab == TGL_STK_TAB_RECENT) text = NSLocalizedString(@"stickers.empty_recent", nil);
        else if (_tab == TGL_STK_TAB_FAVED) text = NSLocalizedString(@"stickers.empty_faved", nil);
        else text = NSLocalizedString(@"stickers.empty_set", nil);
        if (_tab == TGL_STK_TAB_RECENT && text && !retry && _setsKnown && [_sets count] == 0) text = NSLocalizedString(@"stickers.empty_sets", nil);
    }
    _status.text = text;
    _status.hidden = text == nil;
    _retry.hidden = !retry;
    if (spin) [_spinner startAnimating]; else [_spinner stopAnimating];
}

- (void)retryTapped
{
    int64_t set = [self tabSetID];
    _failedSet = NO;
    [self loadLists];
    if (set) [self request:TGLStickerOpSet setID:set];
}

/* ---- layout ---- */

- (void)layoutSubviews
{
    CGRect b = self.bounds;
    CGFloat gh = MAX(b.size.height - TGL_STK_STRIP_H, 0);
    [super layoutSubviews];
    _grid.frame = CGRectMake(0, 0, b.size.width, gh);
    _strip.frame = CGRectMake(TGL_STK_GIF_W, gh, MAX(b.size.width - TGL_STK_GIF_W, 0), TGL_STK_STRIP_H);
    _gifButton.frame = CGRectMake(0, gh, TGL_STK_GIF_W, TGL_STK_STRIP_H);
    /* While the search keyboard is up every point counts: no strip. */
    _strip.hidden = _gifButton.hidden = self.searching;
    _grid.hidden = _gifMode;
    _gifs.frame = CGRectMake(0, 0, b.size.width, self.searching ? b.size.height : gh);
    _status.frame = CGRectMake(20, floor(gh / 2) - 50, b.size.width - 40, 60);
    _retry.frame = CGRectMake(floor(b.size.width / 2) - 60, floor(gh / 2) + 14, 120, 34);
    _spinner.center = CGPointMake(floor(b.size.width / 2), floor(gh / 2));
    if (fabs(b.size.width - _gridWidth) > 0.5) {
        _gridWidth = b.size.width;
        [_grid.collectionViewLayout invalidateLayout];
    }
    [self pumpSoon];
}

- (CGSize)collectionView:(UICollectionView *)cv layout:(UICollectionViewLayout *)layout sizeForItemAtIndexPath:(NSIndexPath *)ip
{
    CGFloat w = cv.bounds.size.width, side;
    if (cv == _strip) return CGSizeMake(44, TGL_STK_STRIP_H);
    side = floor(w / MAX(floor(w / 76), 4));
    return CGSizeMake(MAX(side, 1), MAX(side, 1));
}

- (NSInteger)collectionView:(UICollectionView *)cv numberOfItemsInSection:(NSInteger)section
{
    if (cv == _grid) return (NSInteger)[_items count];
    return _haveData ? (NSInteger)[_sets count] + 2 : 0;
}

- (TGLImageSpec *)specForDoc:(int64_t)docID hasThumb:(BOOL)thumb kind:(int)kind points:(CGFloat)points
{
    TGLImageSpec *s;
    CGFloat px = points * [UIScreen mainScreen].scale;
    if (!thumb && kind != 1) return nil;             /* an animation without a thumbnail: its emoji stands for it */
    s = [[TGLImageSpec alloc] init];
    s.kind = thumb ? TGLImageKindStickerThumb : TGLImageKindSticker;
    s.mode = TGLImageModeFit;
    s.photoID = docID;
    s.pixels = CGSizeMake(px, px);
    s.privateCache = YES;
    return s;
}

- (UICollectionViewCell *)collectionView:(UICollectionView *)cv cellForItemAtIndexPath:(NSIndexPath *)ip
{
    TGLStickerCell *c = [cv dequeueReusableCellWithReuseIdentifier:@"s" forIndexPath:ip];
    TGLImageSpec *spec = nil;
    NSString *fallback = @"", *label = @"";
    BOOL animated = NO, chosen = NO;
    [self stopCell:c];
    if (cv == _grid) {
        TGLSticker *s = [_items objectAtIndex:(NSUInteger)ip.item];
        CGFloat side = [self collectionView:cv layout:cv.collectionViewLayout sizeForItemAtIndexPath:ip].width;
        spec = [self specForDoc:s.docID hasThumb:s.hasThumb kind:s.kind points:side - 8];
        fallback = [s.alt length] ? s.alt : @"?";
        animated = s.kind == 2 || s.kind == 3;
        label = [NSString stringWithFormat:@"%@ %@", s.alt, animated ? NSLocalizedString(@"stickers.animated", nil) : NSLocalizedString(@"msg.sticker", nil)];
        c.fallback.font = [UIFont systemFontOfSize:34];
    } else {
        chosen = !_gifMode && ip.item == _tab;
        c.fallback.font = [UIFont systemFontOfSize:20];
        if (ip.item == TGL_STK_TAB_RECENT) { fallback = @"\U0001F552"; label = NSLocalizedString(@"stickers.recent", nil); }
        else if (ip.item == TGL_STK_TAB_FAVED) { fallback = @"\u2B50"; label = NSLocalizedString(@"stickers.favourites", nil); }
        else {
            TGLStickerSet *s = [_sets objectAtIndex:(NSUInteger)ip.item - 2];
            label = s.title;
            fallback = [s.title length] ? [s.title substringWithRange:[s.title rangeOfComposedCharacterSequenceAtIndex:0]] : @"?";
            if (s.hasThumb) {
                spec = [self specForDoc:s.setID hasThumb:YES kind:1 points:32];
                spec.kind = TGLImageKindStickerSet;
            } else if (s.coverID) {
                spec = [self specForDoc:s.coverID hasThumb:YES kind:1 points:32];
            }
        }
    }
    c.backgroundColor = chosen ? [UIColor colorWithWhite:1 alpha:0.85] : [UIColor clearColor];
    c.fallback.text = fallback;
    c.mark.hidden = !animated;
    c.accessibilityLabel = label;
    c.spec = spec;
    if (spec) [self showImage:[_cache objectForKey:[spec memoryKey]] inCell:c];
    else [self showImage:nil inCell:c];
    [self pumpSoon];
    return c;
}

- (void)showImage:(UIImage *)image inCell:(TGLStickerCell *)c
{
    c.picture.image = image;
    c.fallback.hidden = image != nil;
}

- (void)stopCell:(TGLStickerCell *)c
{
    if (c.loading) {
        [[TGLImages sharedImages] cancel:c.token];
        if (_inFlight > 0) _inFlight--;
    }
    c.loading = NO;
    c.failed = NO;
    c.token = nil;
    c.spec = nil;
    c.serial++;
}

- (void)collectionView:(UICollectionView *)cv didEndDisplayingCell:(UICollectionViewCell *)cell forItemAtIndexPath:(NSIndexPath *)ip
{
    /* Its request goes; a cell that is shown again gets a new content first. */
    TGLStickerCell *c = (TGLStickerCell *)cell;
    if (![[cv visibleCells] containsObject:cell]) [self stopCell:c];
    [self pumpSoon];
}

- (void)pumpSoon
{
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(pump) object:nil];
    [self performSelector:@selector(pump) withObject:nil afterDelay:0];
}

- (void)retryPictures
{
    for (TGLStickerCell *c in [_grid visibleCells]) c.failed = NO;
    for (TGLStickerCell *c in [_strip visibleCells]) c.failed = NO;
    [self pumpSoon];
}

/* Starts requests for visible cells that have no picture, up to the limit. */
- (void)pump
{
    NSArray *cells;
    if (_closed) return;
    cells = [[_strip visibleCells] arrayByAddingObjectsFromArray:[_grid visibleCells]];
    for (TGLStickerCell *c in cells) {
        __weak TGLStickerPanel *weakSelf = self;
        __weak TGLStickerCell *weakCell = c;
        NSUInteger serial = c.serial;
        TGLImageToken *t;
        TGLImageSpec *spec = c.spec;
        if (_inFlight >= TGL_STK_PARALLEL) return;
        if (!spec || c.loading || c.failed || c.picture.image) continue;
        c.loading = YES;
        _inFlight++;
        t = [[TGLImages sharedImages] requestSpec:spec force:NO completion:^(UIImage *image, TGLImageState state) {
            [weakSelf loaded:image spec:spec cell:weakCell serial:serial];
        }];
        if (c.loading && c.serial == serial) c.token = t;
    }
}

- (void)loaded:(UIImage *)image spec:(TGLImageSpec *)spec cell:(TGLStickerCell *)c serial:(NSUInteger)serial
{
    if (_closed) return;
    if (image)
        [_cache setObject:image forKey:[spec memoryKey] cost:(NSUInteger)(image.size.width * image.scale * image.size.height * image.scale * 4)];
    if (!c || c.serial != serial || !c.loading) return;
    c.loading = NO;
    c.token = nil;
    c.failed = image == nil;
    if (_inFlight > 0) _inFlight--;
    [self showImage:image inCell:c];
    [self pumpSoon];
}

/* ---- taps and the preview ---- */

- (void)collectionView:(UICollectionView *)cv didSelectItemAtIndexPath:(NSIndexPath *)ip
{
    [cv deselectItemAtIndexPath:ip animated:YES];
    if (cv == _strip) {
        if (_gifMode && !_noStickers) {
            [self hideGifs];
            [self selectTab:ip.item];
        } else if (!_gifMode && ip.item != _tab) [self selectTab:ip.item];
        return;
    }
    if ((NSUInteger)ip.item < [_items count]) [self.delegate stickerPanel:self didPick:[_items objectAtIndex:(NSUInteger)ip.item]];
}

- (void)longPressed:(UILongPressGestureRecognizer *)g
{
    if (g.state == UIGestureRecognizerStateBegan) {
        NSIndexPath *ip = [_grid indexPathForItemAtPoint:[g locationInView:_grid]];
        if (ip && (NSUInteger)ip.item < [_items count]) [self showPreview:[_items objectAtIndex:(NSUInteger)ip.item]];
    } else if (g.state != UIGestureRecognizerStateChanged) {
        [self endPreview];
    }
}

/* Larger, above the panel, while the finger stays down. */
- (void)showPreview:(TGLSticker *)s
{
    UIView *host = self.superview, *v;
    UIImageView *iv;
    UILabel *alt;
    TGLImageSpec *spec;
    CGFloat side, top;
    if (!host) return;
    [self endPreview];
    side = MIN(MIN(host.bounds.size.width - 40, CGRectGetMinY(self.frame) - 40), 220);
    side = MAX(side, 100);
    top = MAX(floor((CGRectGetMinY(self.frame) - side) / 2), 30);
    v = [[UIView alloc] initWithFrame:host.bounds];
    v.backgroundColor = [UIColor colorWithWhite:0 alpha:0.55];
    v.userInteractionEnabled = NO;
    iv = [[UIImageView alloc] initWithFrame:CGRectMake(floor((host.bounds.size.width - side) / 2), top, side, side)];
    iv.contentMode = UIViewContentModeScaleAspectFit;
    alt = [[UILabel alloc] initWithFrame:CGRectMake(0, top - 30, host.bounds.size.width, 30)];
    alt.backgroundColor = [UIColor clearColor];
    alt.textAlignment = NSTextAlignmentCenter;
    alt.textColor = [UIColor whiteColor];
    alt.font = [UIFont systemFontOfSize:24];
    alt.text = s.alt;
    [v addSubview:iv];
    [v addSubview:alt];
    [host addSubview:v];
    _preview = v;
    /* a still sticker in full; an animation has only its thumbnail */
    spec = [self specForDoc:s.docID hasThumb:s.kind == 1 ? NO : s.hasThumb kind:s.kind points:side];
    if (!spec) return;
    if ([_cache objectForKey:[spec memoryKey]]) {
        iv.image = [_cache objectForKey:[spec memoryKey]];
        return;
    }
    {
        TGLImageSpec *small = [self specForDoc:s.docID hasThumb:s.hasThumb kind:s.kind points:[self collectionView:_grid
                               layout:_grid.collectionViewLayout sizeForItemAtIndexPath:[NSIndexPath indexPathForItem:0 inSection:0]].width - 8];
        if (small) iv.image = [_cache objectForKey:[small memoryKey]];          /* at once, until the large one is there */
    }
    _previewToken = [[TGLImages sharedImages] requestSpec:spec force:YES completion:^(UIImage *image, TGLImageState state) {
        if (image) iv.image = image;
    }];
}

- (void)endPreview
{
    if (_previewToken) [[TGLImages sharedImages] cancel:_previewToken];
    _previewToken = nil;
    [_preview removeFromSuperview];
    _preview = nil;
}
@end
