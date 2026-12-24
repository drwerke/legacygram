/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLGifPane.h"
#import "TGLImages.h"
#import "TGLTheme.h"
#import "TGLSplitViewController.h"
#import "TGLErrorText.h"

#define TGL_GIF_FIELD_H 36.0
#define TGL_GIF_NOTICE_H 15.0
#define TGL_GIF_PARALLEL 4                       /* thumbnail requests at a time */
#define TGL_GIF_CACHE_BYTES (3u << 20)
#define TGL_GIF_TYPING_PAUSE 0.6

static NSString *const kNoticeShown = @"TGLGifSearchNoticeShown";

@interface TGLGifCell : UICollectionViewCell
@property (nonatomic, readonly, strong) UIImageView *picture;
@property (nonatomic, strong) TGLImageSpec *spec;          /* the real thumbnail, nil: none */
@property (nonatomic, strong) TGLImageToken *token, *blurToken;
@property (nonatomic) BOOL loading, done;                  /* done: the real thumbnail is shown, or failed */
@property (nonatomic) NSUInteger serial;
@end

@implementation TGLGifCell
@synthesize picture = _picture, spec, token, blurToken, loading, done, serial;

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        _picture = [[UIImageView alloc] initWithFrame:self.contentView.bounds];
        _picture.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        _picture.backgroundColor = [UIColor colorWithWhite:0.75 alpha:1];
        _picture.contentMode = UIViewContentModeScaleAspectFill;       /* the pictures already are square */
        _picture.clipsToBounds = YES;
        [self.contentView addSubview:_picture];
        self.isAccessibilityElement = YES;
        self.accessibilityTraits = UIAccessibilityTraitButton;
    }
    return self;
}
@end

@interface TGLGifPane () <UICollectionViewDataSource, UICollectionViewDelegateFlowLayout, UITextFieldDelegate, UIActionSheetDelegate>
@end

@implementation TGLGifPane {
    UITextField *_field;
    UIButton *_cancel;
    UILabel *_notice, *_status;
    UIActivityIndicatorView *_spinner;
    UICollectionView *_grid;
    NSCache *_cache;
    NSArray *_items, *_saved, *_results;
    NSInteger _peerType;
    int64_t _peerID;
    NSUInteger _serial, _inFlight;          /* _serial: one per change of the searched text */
    unsigned _query;
    BOOL _closed, _searching /* a search text is in the field */, _pending, _paging, _complete, _failed, _savedLoaded, _savedFailed, _noticeOn, _isEditing;
    NSString *_bot;
    CGSize _gridSize;
    UIActionSheet *_sheet;
    TGLGif *_sheetGif;
    BOOL _sheetRemoves;
}
@synthesize delegate, allowed = _allowed;

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        UICollectionViewFlowLayout *layout = [[UICollectionViewFlowLayout alloc] init];
        UILongPressGestureRecognizer *lp;
        self.backgroundColor = [UIColor colorWithRed:0.90 green:0.92 blue:0.95 alpha:1];
        self.clipsToBounds = YES;
        layout.minimumInteritemSpacing = 1;
        layout.minimumLineSpacing = 2;
        _grid = [[UICollectionView alloc] initWithFrame:CGRectZero collectionViewLayout:layout];
        _grid.backgroundColor = [UIColor clearColor];
        _grid.alwaysBounceVertical = YES;
        _grid.dataSource = self;
        _grid.delegate = self;
        [_grid registerClass:[TGLGifCell class] forCellWithReuseIdentifier:@"g"];
        [self addSubview:_grid];
        _field = [[UITextField alloc] init];
        _field.borderStyle = UITextBorderStyleRoundedRect;
        _field.font = [UIFont systemFontOfSize:14];
        _field.placeholder = NSLocalizedString(@"gif.search", nil);
        _field.accessibilityLabel = NSLocalizedString(@"gif.search", nil);
        _field.returnKeyType = UIReturnKeySearch;
        _field.clearButtonMode = UITextFieldViewModeWhileEditing;
        _field.contentVerticalAlignment = UIControlContentVerticalAlignmentCenter;
        _field.delegate = self;
        [_field addTarget:self action:@selector(textChanged) forControlEvents:UIControlEventEditingChanged];
        [self addSubview:_field];
        _cancel = [UIButton buttonWithType:UIButtonTypeRoundedRect];
        _cancel.titleLabel.font = [UIFont systemFontOfSize:13];
        [_cancel setTitle:NSLocalizedString(@"alert.cancel", nil) forState:UIControlStateNormal];
        [_cancel addTarget:self action:@selector(cancelSearch) forControlEvents:UIControlEventTouchUpInside];
        _cancel.hidden = YES;
        [self addSubview:_cancel];
        _notice = [[UILabel alloc] init];
        _notice.backgroundColor = [UIColor clearColor];
        _notice.textColor = [TGLTheme secondaryTextColor];
        _notice.font = [UIFont systemFontOfSize:11];
        _notice.textAlignment = NSTextAlignmentCenter;
        _notice.adjustsFontSizeToFitWidth = YES;
        _notice.hidden = YES;
        [self addSubview:_notice];
        _status = [[UILabel alloc] init];
        _status.backgroundColor = [UIColor clearColor];
        _status.textColor = [TGLTheme secondaryTextColor];
        _status.font = [UIFont systemFontOfSize:14];
        _status.textAlignment = NSTextAlignmentCenter;
        _status.numberOfLines = 3;
        [self addSubview:_status];
        _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
        [self addSubview:_spinner];
        lp = [[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(longPressed:)];
        lp.minimumPressDuration = 0.4;
        [_grid addGestureRecognizer:lp];
        _cache = [[NSCache alloc] init];
        _cache.totalCostLimit = TGL_GIF_CACHE_BYTES;
        _items = _saved = _results = [NSArray array];
        _allowed = YES;
        _closed = YES;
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
    _sheet.delegate = nil;
}

- (void)memoryWarning { [_cache removeAllObjects]; }

- (void)setPeerType:(NSInteger)type peerID:(int64_t)peerID
{
    _peerType = type;
    _peerID = peerID;
}

- (BOOL)editing { return _isEditing; }        /* not isFirstResponder: still set inside the callbacks */

- (void)setAllowed:(BOOL)allowed
{
    if (allowed == _allowed) return;
    _allowed = allowed;
    _field.hidden = !allowed;
    if (!allowed) [_field resignFirstResponder];
    [self showItems];
}

/* ---- opening and closing ---- */

- (void)open
{
    __weak TGLGifPane *weakSelf = self;
    _closed = NO;
    _savedFailed = NO;
    [TGLGifs cachedWithCompletion:^(TGLGifLibrary *lib, NSError *error) { [weakSelf take:lib]; }];
    [TGLGifs loadSavedWithCompletion:^(TGLGifLibrary *lib, NSError *error) { [weakSelf savedRead:lib error:error]; }];
    if (_searching && ![_results count]) [self textChanged];       /* the tab was left before the answer came */
    [self showItems];
}

- (void)close
{
    _closed = YES;
    [NSObject cancelPreviousPerformRequestsWithTarget:self];
    [_field resignFirstResponder];
    [_sheet dismissWithClickedButtonIndex:[_sheet cancelButtonIndex] animated:NO];
    _serial++;
    _pending = _paging = NO;
    for (TGLGifCell *c in [_grid visibleCells]) [self stopCell:c];
    [_cache removeAllObjects];
    _items = [NSArray array];
    [_grid reloadData];
}

- (void)take:(TGLGifLibrary *)lib
{
    if (_closed || !lib) return;
    _saved = lib.saved;
    _savedLoaded = lib.savedLoaded;
    _bot = lib.botName;
    [self showItems];
}

- (void)savedRead:(TGLGifLibrary *)lib error:(NSError *)error
{
    _savedFailed = error != nil;
    [self take:lib];
    if (!_closed) [self showItems];
}

/* ---- searching ---- */

- (NSString *)searchText
{
    return [_field.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
}

- (void)textChanged
{
    BOOL search = [[self searchText] length] >= 2;            /* a single letter is not searched */
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(startSearch) object:nil];
    _serial++;
    _failed = _paging = NO;
    _searching = search;
    _pending = search;
    _complete = NO;
    _results = [NSArray array];
    if (search) [self performSelector:@selector(startSearch) withObject:nil afterDelay:TGL_GIF_TYPING_PAUSE];
    [self showItems];
}

- (void)startSearch
{
    __weak TGLGifPane *weakSelf = self;
    NSUInteger serial = _serial;
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(startSearch) object:nil];
    if (_closed || !_searching || !_pending || !_allowed) return;
    if (_noticeOn) [[NSUserDefaults standardUserDefaults] setBool:YES forKey:kNoticeShown];
    [TGLGifs setQuery:[self searchText] peerType:_peerType peerID:_peerID completion:^(TGLGifLibrary *lib, NSError *error) {
        [weakSelf asked:lib serial:serial];
    }];
}

- (void)asked:(TGLGifLibrary *)lib serial:(NSUInteger)serial
{
    __weak TGLGifPane *weakSelf = self;
    if (_closed || serial != _serial) return;
    if (!lib) {
        _pending = NO;
        _failed = YES;
        [self showItems];
        return;
    }
    _query = lib.query;
    if (lib.searched) {                                     /* the same search as before, still fresh */
        [self found:lib error:nil serial:serial];
        return;
    }
    [TGLGifs search:_query more:NO completion:^(TGLGifLibrary *l, NSError *error) { [weakSelf found:l error:error serial:serial]; }];
}

- (void)found:(TGLGifLibrary *)lib error:(NSError *)error serial:(NSUInteger)serial
{
    if (_closed || serial != _serial) return;               /* an answer for an older text */
    _pending = _paging = NO;
    _failed = error != nil && [_results count] == 0;
    if (lib && !error && lib.query == _query) {
        _results = lib.results;
        _complete = lib.complete;
    }
    [self showItems];
}

- (void)nextPage
{
    __weak TGLGifPane *weakSelf = self;
    NSUInteger serial = _serial;
    if (_closed || !_searching || _pending || _paging || _complete || ![_results count]) return;
    if (_grid.contentOffset.y + _grid.bounds.size.height < _grid.contentSize.height - 20) return;
    _paging = YES;
    [TGLGifs search:_query more:YES completion:^(TGLGifLibrary *l, NSError *error) { [weakSelf found:l error:error serial:serial]; }];
}

- (void)scrollViewDidEndDragging:(UIScrollView *)sv willDecelerate:(BOOL)decelerate { if (!decelerate) [self nextPage]; }
- (void)scrollViewDidEndDecelerating:(UIScrollView *)sv { [self nextPage]; }

- (void)cancelSearch
{
    _field.text = @"";
    [self textChanged];
    [_field resignFirstResponder];
}

- (void)textFieldDidBeginEditing:(UITextField *)field
{
    if (!_noticeOn && ![[NSUserDefaults standardUserDefaults] boolForKey:kNoticeShown]) _noticeOn = YES;
    [self showNotice];
    _isEditing = YES;
    _cancel.hidden = NO;
    [self setNeedsLayout];
    [self.delegate gifPaneEditingChanged:self];
}

- (void)textFieldDidEndEditing:(UITextField *)field
{
    _isEditing = NO;
    _cancel.hidden = YES;
    [self setNeedsLayout];
    [self.delegate gifPaneEditingChanged:self];
}

- (BOOL)textFieldShouldReturn:(UITextField *)field
{
    [self startSearch];
    [field resignFirstResponder];
    return NO;
}

- (BOOL)textField:(UITextField *)field shouldChangeCharactersInRange:(NSRange)range replacementString:(NSString *)s
{
    return [field.text length] - range.length + [s length] <= 64;
}

- (void)showNotice
{
    _notice.text = [NSString stringWithFormat:NSLocalizedString(@"gif.notice", nil), [_bot length] ? _bot : @"gif"];
    _notice.hidden = !_noticeOn || !_allowed;
}

/* ---- the grid ---- */

- (void)showItems
{
    NSArray *now = !_allowed ? [NSArray array] : _searching ? _results : _saved;
    BOOL same = [now count] == [_items count];
    NSString *text = nil;
    BOOL spin = NO;
    NSUInteger i;
    for (i = 0; same && i < [now count]; i++) same = [(TGLGif *)[now objectAtIndex:i] docID] == [(TGLGif *)[_items objectAtIndex:i] docID];
    if (!same) {
        BOOL appended = [now count] > [_items count] && [_items count];
        for (TGLGifCell *c in [_grid visibleCells]) [self stopCell:c];
        _items = now;
        [_grid reloadData];
        if (!appended) [_grid setContentOffset:CGPointZero animated:NO];
    }
    if (_noticeOn) [self showNotice];
    if ([_items count] == 0) {
        if (!_allowed) text = NSLocalizedString(@"gif.forbidden", nil);
        else if (_searching) {
            if (_pending) spin = YES;
            else text = _failed ? NSLocalizedString(@"gif.error", nil) : NSLocalizedString(@"gif.no_results", nil);
        } else if (_savedFailed) text = NSLocalizedString(@"gif.error", nil);
        else if (!_savedLoaded) spin = YES;
        else text = NSLocalizedString(@"gif.empty_saved", nil);
    }
    _status.text = text;
    _status.hidden = text == nil;
    if (spin) [_spinner startAnimating]; else [_spinner stopAnimating];
    [self pumpSoon];
}

- (void)layoutSubviews
{
    CGRect b = self.bounds;
    CGFloat w = b.size.width, top = TGL_GIF_FIELD_H, fw = w - 8, gh;
    [super layoutSubviews];
    if (!_cancel.hidden) {
        CGFloat cw = MIN(MAX([_cancel sizeThatFits:CGSizeZero].width + 8, 60), 110);
        _cancel.frame = CGRectMake(w - cw - 4, 3, cw, 30);
        fw -= cw + 4;
    }
    _field.frame = CGRectMake(4, 3, fw, 30);
    if (!_notice.hidden) {
        _notice.frame = CGRectMake(4, top - 2, w - 8, TGL_GIF_NOTICE_H);
        top += TGL_GIF_NOTICE_H - 2;
    }
    if (!_allowed) top = 0;
    gh = MAX(b.size.height - top, 0);
    _grid.frame = CGRectMake(0, top, w, gh);
    _status.frame = CGRectMake(16, top + floor(MAX(gh - 54, 0) / 2), w - 32, MIN(gh, 54));
    _spinner.center = CGPointMake(floor(w / 2), top + floor(gh / 2));
    if (fabs(w - _gridSize.width) > 0.5 || fabs(gh - _gridSize.height) > 0.5) {
        _gridSize = CGSizeMake(w, gh);
        [_grid.collectionViewLayout invalidateLayout];
    }
    [self pumpSoon];
}

- (CGSize)collectionView:(UICollectionView *)cv layout:(UICollectionViewLayout *)layout sizeForItemAtIndexPath:(NSIndexPath *)ip
{
    CGFloat w = cv.bounds.size.width, h = cv.bounds.size.height, n = MAX(floor(w / (TGLIsPad() ? 140 : 105)), 3), side;
    if (h >= 40 && floor((w - (n - 1)) / n) > h) n = ceil((w + 1) / (h + 1));   /* above a landscape keyboard: one whole row */
    side = floor((w - (n - 1)) / n);
    return CGSizeMake(MAX(side, 1), MAX(side, 1));
}

- (NSInteger)collectionView:(UICollectionView *)cv numberOfItemsInSection:(NSInteger)section { return (NSInteger)[_items count]; }

- (TGLImageSpec *)specForGif:(TGLGif *)g blurred:(BOOL)blurred side:(CGFloat)side
{
    TGLImageSpec *s;
    CGFloat px = side * [UIScreen mainScreen].scale;
    if (blurred ? !g.stripped : !g.hasThumb) return nil;
    s = [[TGLImageSpec alloc] init];
    s.kind = blurred ? TGLImageKindInline : TGLImageKindStickerThumb;      /* "the real thumbnail of a document" */
    s.mode = TGLImageModeFill;
    s.photoID = g.docID;
    s.inlineData = blurred ? g.stripped : nil;
    if (blurred) px = MAX(floor(px / 4), 8);
    s.pixels = CGSizeMake(px, px);
    s.privateCache = !blurred;
    return s;
}

- (UICollectionViewCell *)collectionView:(UICollectionView *)cv cellForItemAtIndexPath:(NSIndexPath *)ip
{
    TGLGifCell *c = [cv dequeueReusableCellWithReuseIdentifier:@"g" forIndexPath:ip];
    TGLGif *g = [_items objectAtIndex:(NSUInteger)ip.item];
    CGFloat side = [self collectionView:cv layout:cv.collectionViewLayout sizeForItemAtIndexPath:ip].width;
    TGLImageSpec *blur;
    UIImage *hit;
    [self stopCell:c];
    c.accessibilityLabel = [NSString stringWithFormat:@"GIF %d", (int)ip.item + 1];
    c.spec = [self specForGif:g blurred:NO side:side];
    hit = c.spec ? [_cache objectForKey:[c.spec memoryKey]] : nil;
    c.picture.image = hit;
    c.done = hit != nil;
    if (!hit && (blur = [self specForGif:g blurred:YES side:side]) != nil) {
        __weak TGLGifCell *weakCell = c;
        NSUInteger serial = c.serial;
        TGLImageToken *t = [[TGLImages sharedImages] requestSpec:blur force:NO completion:^(UIImage *img, TGLImageState st) {
            TGLGifCell *cell = weakCell;
            if (cell && cell.serial == serial && !cell.done && img) cell.picture.image = img;
        }];
        c.blurToken = t;
    }
    [self pumpSoon];
    return c;
}

- (void)stopCell:(TGLGifCell *)c
{
    if (c.loading) {
        [[TGLImages sharedImages] cancel:c.token];
        if (_inFlight > 0) _inFlight--;
    }
    [[TGLImages sharedImages] cancel:c.blurToken];
    c.token = c.blurToken = nil;
    c.loading = c.done = NO;
    c.spec = nil;
    c.serial++;
}

- (void)collectionView:(UICollectionView *)cv didEndDisplayingCell:(UICollectionViewCell *)cell forItemAtIndexPath:(NSIndexPath *)ip
{
    if (![[cv visibleCells] containsObject:cell]) [self stopCell:(TGLGifCell *)cell];
    [self pumpSoon];
}

- (void)pumpSoon
{
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(pump) object:nil];
    [self performSelector:@selector(pump) withObject:nil afterDelay:0];
}

- (void)retryPictures
{
    for (TGLGifCell *c in [_grid visibleCells])
        if (c.done && !c.loading && c.spec && ![_cache objectForKey:[c.spec memoryKey]]) c.done = NO;
    [self pumpSoon];
}

- (void)pump
{
    if (_closed) return;
    for (TGLGifCell *c in [_grid visibleCells]) {
        __weak TGLGifPane *weakSelf = self;
        __weak TGLGifCell *weakCell = c;
        NSUInteger serial = c.serial;
        TGLImageSpec *spec = c.spec;
        TGLImageToken *t;
        if (_inFlight >= TGL_GIF_PARALLEL) return;
        if (!spec || c.loading || c.done) continue;
        c.loading = YES;
        _inFlight++;
        t = [[TGLImages sharedImages] requestSpec:spec force:NO completion:^(UIImage *image, TGLImageState state) {
            [weakSelf loaded:image spec:spec cell:weakCell serial:serial];
        }];
        if (c.loading && c.serial == serial) c.token = t;
    }
}

- (void)loaded:(UIImage *)image spec:(TGLImageSpec *)spec cell:(TGLGifCell *)c serial:(NSUInteger)serial
{
    if (_closed) return;
    if (image)
        [_cache setObject:image forKey:[spec memoryKey] cost:(NSUInteger)(image.size.width * image.scale * image.size.height * image.scale * 4)];
    if (!c || c.serial != serial || !c.loading) return;
    c.loading = NO;
    c.token = nil;
    c.done = YES;
    if (_inFlight > 0) _inFlight--;
    if (image) c.picture.image = image;
    [self pumpSoon];
}

/* ---- taps, saving and removing ---- */

- (void)collectionView:(UICollectionView *)cv didSelectItemAtIndexPath:(NSIndexPath *)ip
{
    BOOL results = _searching;
    TGLGif *g;
    if ((NSUInteger)ip.item >= [_items count]) return;
    g = [_items objectAtIndex:(NSUInteger)ip.item];
    [_field resignFirstResponder];
    [self.delegate gifPane:self didPick:g fromResults:results];
}

- (void)longPressed:(UILongPressGestureRecognizer *)gr
{
    NSIndexPath *ip;
    CGRect r;
    if (gr.state != UIGestureRecognizerStateBegan || _sheet) return;
    ip = [_grid indexPathForItemAtPoint:[gr locationInView:_grid]];
    if (!ip || (NSUInteger)ip.item >= [_items count]) return;
    _sheetGif = [_items objectAtIndex:(NSUInteger)ip.item];
    _sheetRemoves = !_searching || [TGLGifs isSaved:_sheetGif.docID];
    r = [_grid convertRect:[_grid layoutAttributesForItemAtIndexPath:ip].frame toView:self];
    [_field resignFirstResponder];
    _sheet = [[UIActionSheet alloc] initWithTitle:nil delegate:self cancelButtonTitle:nil destructiveButtonTitle:nil otherButtonTitles:nil];
    [_sheet addButtonWithTitle:NSLocalizedString(_sheetRemoves ? @"gif.remove" : @"gif.save", nil)];
    if (_sheetRemoves) _sheet.destructiveButtonIndex = 0;
    _sheet.cancelButtonIndex = [_sheet addButtonWithTitle:NSLocalizedString(@"alert.cancel", nil)];
    if (TGLIsPad()) [_sheet showFromRect:r inView:self animated:YES];
    else [_sheet showInView:self.window];
}

- (void)actionSheet:(UIActionSheet *)sheet didDismissWithButtonIndex:(NSInteger)index
{
    __weak TGLGifPane *weakSelf = self;
    TGLGif *g = _sheetGif;
    _sheet = nil;
    _sheetGif = nil;
    if (index != 0 || !g) return;
    [TGLGifs saveDocument:g.docID unsave:_sheetRemoves completion:^(TGLGifLibrary *lib, NSError *error) {
        [weakSelf take:lib];
        if (error)
            [[[UIAlertView alloc] initWithTitle:nil message:[TGLErrorText messageForError:error] delegate:nil
                              cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
    }];
}
@end
