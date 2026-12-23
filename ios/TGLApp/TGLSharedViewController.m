/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLSharedViewController.m */
#import "TGLSharedViewController.h"
#import "TGLImages.h"
#import "TGLImageFile.h"
#import "TGLFileOpener.h"
#import "TGLPhotoViewerController.h"
#import "TGLVoicePlayer.h"
#import "TGLVideoPlayer.h"
#import "TGLVideoSurface.h"
#import "TGLGifPlayer.h"
#import "TGLSplitViewController.h"
#import "TGLFormat.h"
#import "TGLTheme.h"
#import "TGLClient.h"
#import <QuartzCore/QuartzCore.h>

#define TGL_GAP 4
#define TGL_STRIP_MAX 30

NSString *TGLSharedTitle(TGLSharedCategory c)
{
    switch (c) {
    case TGLSharedFiles: return NSLocalizedString(@"shared.files", nil);
    case TGLSharedVoice: return NSLocalizedString(@"shared.voice", nil);
    case TGLSharedMusic: return NSLocalizedString(@"shared.music", nil);
    case TGLSharedLinks: return NSLocalizedString(@"shared.links", nil);
    default:             return NSLocalizedString(@"shared.media", nil);
    }
}

static NSString *TGLSharedClock(NSTimeInterval t)
{
    NSInteger s = t > 0 ? (NSInteger)(t + 0.5) : 0;
    return [NSString stringWithFormat:@"%ld:%02ld", (long)(s / 60), (long)(s % 60)];
}

static NSString *TGLSharedSize(int64_t n)
{
    if (n <= 0) return nil;
    if (n < 1024) return [NSString stringWithFormat:@"%lld B", (long long)n];
    if (n < 1024 * 1024) return [NSString stringWithFormat:@"%lld KB", (long long)((n + 1023) / 1024)];
    return [NSString stringWithFormat:@"%.1f MB", (double)n / (1024 * 1024)];
}

static NSString *TGLSharedDay(TGLMessage *m) { return [TGLFormat dayTitle:[m.date timeIntervalSince1970]]; }

static BOOL TGLSharedScreenLeaving(UIViewController *vc)
{
    return [vc isMovingFromParentViewController] || [vc.navigationController isBeingDismissed];
}

static void TGLSharedAlert(NSString *text)
{
    UIAlertView *a = [[UIAlertView alloc] initWithTitle:nil message:text delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil)
                                      otherButtonTitles:nil];
    [a show];
}

/* The full-screen viewer over the whole list, from item `index`. */
static void TGLSharedPresentGallery(UIViewController *from, TGLSharedSession *session, NSUInteger index)
{
    NSArray *items = [session itemsForCategory:TGLSharedMedia];
    TGLPhotoViewerController *v;
    if (index >= [items count] || from.presentedViewController) return;
    v = [[TGLPhotoViewerController alloc] initWithSharedMessages:[items valueForKey:@"message"] index:index peer:session.peer
                                                           total:[session totalForCategory:TGLSharedMedia]
                                                        loadMore:^(void (^done)(NSArray *, NSInteger)) {
        [session loadCategory:TGLSharedMedia more:YES done:^{
            done([[session itemsForCategory:TGLSharedMedia] valueForKey:@"message"], [session totalForCategory:TGLSharedMedia]);
        }];
    }];
    [from presentViewController:v animated:YES completion:nil];
}

/* ---- "Show in Chat" (and a link's "Open in Safari") ------------------------------------------------------ */

/* The delegate of one action sheet; the screen that shows it keeps it. */
@interface TGLSharedMenu : NSObject <UIActionSheetDelegate>
@end

@implementation TGLSharedMenu {
    TGLPeer *_peer;
    int32_t _messageID;
    NSURL *_url;
    UIActionSheet *_sheet;
}

/* nil when there is nothing to offer. */
+ (TGLSharedMenu *)showForPeer:(TGLPeer *)peer messageID:(int32_t)messageID url:(NSURL *)url rect:(CGRect)rect view:(UIView *)view
{
    BOOL chat = TGLSharedCanShowInChat(peer, messageID);
    TGLSharedMenu *m;
    UIActionSheet *s;
    if (!chat && !url) return nil;
    m = [[TGLSharedMenu alloc] init];
    m->_peer = peer;
    m->_messageID = messageID;
    m->_url = url;
    s = [[UIActionSheet alloc] init];
    s.title = url ? [url absoluteString] : nil;
    s.delegate = m;
    if (url) [s addButtonWithTitle:NSLocalizedString(@"chat.link.open", nil)];
    if (chat) [s addButtonWithTitle:NSLocalizedString(@"shared.show", nil)];
    s.cancelButtonIndex = [s addButtonWithTitle:NSLocalizedString(@"alert.cancel", nil)];
    m->_sheet = s;
    if (TGLIsPad()) [s showFromRect:rect inView:view animated:YES];
    else [s showInView:view.window];
    return m;
}

- (void)dealloc { _sheet.delegate = nil; }

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    if (index < 0 || index == sheet.cancelButtonIndex) return;
    if (_url && index == 0) {
        NSString *scheme = [[_url scheme] lowercaseString];
        if ([scheme isEqualToString:@"http"] || [scheme isEqualToString:@"https"]) [[UIApplication sharedApplication] openURL:_url];
    } else {
        TGLSharedShowInChat(_peer, _messageID);
    }
}
@end

/* ---- one thumbnail -------------------------------------------------------------------------------------- */

@interface TGLSharedTile : UIControl
@property (nonatomic) NSUInteger index;
- (void)setItem:(TGLSharedItem *)item session:(TGLSharedSession *)session side:(CGFloat)side;
- (void)cancel;
@end

@implementation TGLSharedTile {
    UIImageView *_picture;
    UILabel *_duration;
    TGLImageToken *_token, *_blurToken;
    int32_t _messageID;
    BOOL _sharp;
}
@synthesize index = _index;

- (id)initWithFrame:(CGRect)frame
{
    self = [super initWithFrame:frame];
    if (self) {
        self.backgroundColor = [UIColor colorWithWhite:0.82 alpha:1];
        _picture = [[UIImageView alloc] initWithFrame:self.bounds];
        _picture.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        _picture.opaque = YES;
        [self addSubview:_picture];
        _duration = [[UILabel alloc] initWithFrame:CGRectZero];
        _duration.backgroundColor = [UIColor colorWithWhite:0 alpha:0.55];
        _duration.textColor = [UIColor whiteColor];
        _duration.font = [UIFont boldSystemFontOfSize:11];
        _duration.textAlignment = NSTextAlignmentRight;
        [self addSubview:_duration];
        self.isAccessibilityElement = YES;
        self.accessibilityTraits = UIAccessibilityTraitImage | UIAccessibilityTraitButton;
    }
    return self;
}

- (void)dealloc { [self cancel]; }

- (void)layoutSubviews
{
    [super layoutSubviews];
    _duration.frame = CGRectMake(0, self.bounds.size.height - 15, self.bounds.size.width, 15);
}

- (void)setHighlighted:(BOOL)h
{
    [super setHighlighted:h];
    _picture.alpha = h ? 0.6 : 1;
}

- (void)cancel
{
    TGLImages *images = [TGLImages sharedImages];
    if (_token) [images cancel:_token];
    if (_blurToken) [images cancel:_blurToken];
    _token = _blurToken = nil;
    if (!_sharp) _messageID = 0;                        /* nothing to keep: asked again when shown again */
}

- (void)setItem:(TGLSharedItem *)item session:(TGLSharedSession *)session side:(CGFloat)side
{
    __weak TGLSharedTile *weak = self;
    TGLMessage *m = item.message;
    NSNumber *key;
    NSCache *cache = session.thumbnails;
    TGLImages *images = [TGLImages sharedImages];
    CGSize px;
    UIImage *img;
    int32_t mid = m.messageID;
    if (mid == _messageID && (_sharp || _token || _blurToken)) return;
    [self cancel];
    _messageID = mid;
    _sharp = NO;
    _picture.image = nil;
    self.hidden = m == nil;
    if (!m) return;
    _duration.hidden = !m.hasVideo;
    _duration.text = m.hasVideo ? [NSString stringWithFormat:@"%@ ", TGLSharedClock(m.videoDuration)] : nil;
    self.accessibilityLabel = m.hasVideo ? NSLocalizedString(@"a11y.video.play", nil) : NSLocalizedString(@"a11y.photo", nil);
    key = [NSNumber numberWithInt:mid];
    img = [cache objectForKey:key];
    if (img) {
        _picture.image = img;
        _sharp = YES;
        return;
    }
    px = CGSizeMake(side * [UIScreen mainScreen].scale, side * [UIScreen mainScreen].scale);
    {
        NSData *blur = m.hasVideo ? m.videoThumb : m.photoThumb;
        TGLImageSpec *s;
        if ([blur length]) {
            s = [[TGLImageSpec alloc] init];
            s.kind = TGLImageKindInline;
            s.mode = TGLImageModeFill;
            s.photoID = -(session.peer.peerID * 31 + mid) - 1;          /* only a memory key */
            s.inlineData = blur;
            s.pixels = px;
            s.privateCache = YES;
            _blurToken = [images requestSpec:s force:NO completion:^(UIImage *i, TGLImageState st) {
                TGLSharedTile *t = weak;
                if (!t || t->_messageID != mid) return;
                t->_blurToken = nil;
                if (i && !t->_sharp) t->_picture.image = i;
            }];
        }
        if (m.hasVideo ? !m.videoThumbDownload : !m.photoID) return;
        s = [[TGLImageSpec alloc] init];
        s.kind = m.hasVideo ? TGLImageKindVideoThumb : TGLImageKindPhoto;
        s.mode = TGLImageModeFill;
        s.peerType = session.peer.type;
        s.peerID = session.peer.peerID;
        s.messageID = mid;
        s.photoID = m.hasVideo ? 0 : m.photoID;
        s.pixels = px;
        s.thumbnail = YES;
        s.privateCache = YES;
        _token = [images requestSpec:s force:NO completion:^(UIImage *i, TGLImageState st) {
            TGLSharedTile *t = weak;
            if (i) [cache setObject:i forKey:key cost:(NSUInteger)(px.width * px.height * 4)];
            if (!t || t->_messageID != mid) return;
            t->_token = nil;
            if (i) { t->_picture.image = i; t->_sharp = YES; }
        }];
    }
}

@end

/* ---- the strip in the profile --------------------------------------------------------------------------- */

@implementation TGLSharedStripCell {
    TGLSharedSession *_session;
    __weak UIViewController *_screen;
    UIScrollView *_scroll;
    NSMutableDictionary *_tiles;             /* index -> TGLSharedTile, the ones in sight */
    NSArray *_ids;
    TGLSharedMenu *_menu;
}

- (id)initWithSession:(TGLSharedSession *)session screen:(UIViewController *)screen
{
    self = [super initWithStyle:UITableViewCellStyleDefault reuseIdentifier:nil];
    if (self) {
        _session = session;
        _screen = screen;
        _tiles = [NSMutableDictionary dictionary];
        _scroll = [[UIScrollView alloc] initWithFrame:CGRectZero];
        _scroll.showsHorizontalScrollIndicator = NO;
        _scroll.delegate = self;
        _scroll.scrollsToTop = NO;
        [self.contentView addSubview:_scroll];
        self.selectionStyle = UITableViewCellSelectionStyleNone;
    }
    return self;
}

- (NSUInteger)count { return MIN([[_session itemsForCategory:TGLSharedMedia] count], (NSUInteger)TGL_STRIP_MAX); }

- (void)layoutSubviews
{
    [super layoutSubviews];
    _scroll.frame = CGRectInset(self.contentView.bounds, 6, 6);
    [self reload];
}

- (void)reload
{
    NSArray *items = [_session itemsForCategory:TGLSharedMedia];
    NSArray *ids = [[items subarrayWithRange:NSMakeRange(0, [self count])] valueForKeyPath:@"message.messageID"];
    if (![ids isEqual:_ids]) {
        for (TGLSharedTile *t in [_tiles allValues]) { [t cancel]; [t removeFromSuperview]; }
        [_tiles removeAllObjects];
        _ids = ids;
    }
    _scroll.contentSize = CGSizeMake(MAX((CGFloat)[self count] * (75 + TGL_GAP) - TGL_GAP, 0), 75);
    [self fill];
}

- (void)fill
{
    NSArray *items = [_session itemsForCategory:TGLSharedMedia];
    CGFloat x0 = _scroll.contentOffset.x, x1 = x0 + _scroll.bounds.size.width;
    NSUInteger i, n = [self count];
    if (_scroll.bounds.size.width <= 0) return;
    for (i = 0; i < n; i++) {
        CGFloat x = (CGFloat)i * (75 + TGL_GAP);
        NSNumber *k = [NSNumber numberWithUnsignedInteger:i];
        TGLSharedTile *t = [_tiles objectForKey:k];
        if (x + 75 < x0 || x > x1) {
            if (t) { [t cancel]; [t removeFromSuperview]; [_tiles removeObjectForKey:k]; }
            continue;
        }
        if (!t) {
            t = [[TGLSharedTile alloc] initWithFrame:CGRectMake(x, 0, 75, 75)];
            t.index = i;
            [t addTarget:self action:@selector(tileTapped:) forControlEvents:UIControlEventTouchUpInside];
            [t addGestureRecognizer:[[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(tileHeld:)]];
            [_tiles setObject:t forKey:k];
            [_scroll addSubview:t];
        }
        [t setItem:[items objectAtIndex:i] session:_session side:75];
    }
}

- (void)scrollViewDidScroll:(UIScrollView *)sv { [self fill]; }

- (void)tileTapped:(TGLSharedTile *)t
{
    UIViewController *s = _screen;
    if (s) TGLSharedPresentGallery(s, _session, t.index);
}

- (void)tileHeld:(UILongPressGestureRecognizer *)g
{
    TGLSharedTile *t = (TGLSharedTile *)g.view;
    NSArray *items = [_session itemsForCategory:TGLSharedMedia];
    if (g.state != UIGestureRecognizerStateBegan || t.index >= [items count]) return;
    _menu = [TGLSharedMenu showForPeer:_session.peer messageID:[(TGLSharedItem *)[items objectAtIndex:t.index] message].messageID
                                   url:nil rect:t.frame view:_scroll];
}

@end

/* ---- what the two screens share ------------------------------------------------------------------------- */

@interface TGLSharedBaseController : UITableViewController {
@protected
    TGLSharedSession *_session;
    TGLSharedCategory _category;
    TGLSharedMenu *_menu;
}
- (id)initWithSession:(TGLSharedSession *)session category:(TGLSharedCategory)category;
- (void)reload;
@end

@implementation TGLSharedBaseController {
    CGFloat _laidWidth;
}

- (id)initWithSession:(TGLSharedSession *)session category:(TGLSharedCategory)category
{
    self = [super initWithStyle:UITableViewStylePlain];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _session = session;
        _category = category;
        self.title = TGLSharedTitle(category);
        [nc addObserver:self selector:@selector(sessionChanged) name:TGLSharedSessionDidChangeNotification object:session];
        [nc addObserver:self selector:@selector(ended) name:TGLClientLoggedOutNotification object:nil];
    }
    return self;
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return TGLIsPad() ? YES : o == UIInterfaceOrientationPortrait;
}

- (void)ended { [self.navigationController popToRootViewControllerAnimated:NO]; }

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [_session refresh];
    if (![_session loadedCategory:_category]) [_session loadCategory:_category more:NO done:nil];
    [self reload];
    [self updateFooter];
}

- (void)viewDidLayoutSubviews
{
    [super viewDidLayoutSubviews];
    if (self.tableView.bounds.size.width != _laidWidth) {
        _laidWidth = self.tableView.bounds.size.width;
        [self reload];
        [self updateFooter];
    }
}

- (void)reload { [self.tableView reloadData]; }

- (void)sessionChanged
{
    if (![self isViewLoaded]) return;
    [self reload];
    [self updateFooter];
}

- (NSString *)note { return nil; }

/* Loading, empty, failed (a tap tries again) or the screen's own note, below the rows. */
- (void)updateFooter
{
    NSArray *items = [_session itemsForCategory:_category];
    NSString *text = nil;
    CGFloat w = self.tableView.bounds.size.width;
    UIView *v;
    UILabel *l;
    if ([_session loadingCategory:_category]) text = NSLocalizedString(@"shared.loading", nil);
    else if (_session.error && ![_session completeCategory:_category]) text = NSLocalizedString(@"shared.failed", nil);
    else if (![items count] && [_session loadedCategory:_category]) text = NSLocalizedString(@"shared.empty", nil);
    else if ([items count]) text = [self note];
    if (!text) {
        self.tableView.tableFooterView = [[UIView alloc] initWithFrame:CGRectZero];
        return;
    }
    v = [[UIView alloc] initWithFrame:CGRectMake(0, 0, w, 60)];
    l = [TGLTheme explanationLabelWithFrame:CGRectMake(20, 5, w - 40, 50)];
    l.text = text;
    [v addSubview:l];
    [v addGestureRecognizer:[[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(footerTapped)]];
    self.tableView.tableFooterView = v;
}

- (void)footerTapped
{
    if (!_session.error) return;
    [_session loadCategory:_category more:[_session loadedCategory:_category] done:nil];
    [self updateFooter];
}

/* A further page when the end comes near; after a failure only the footer asks again. */
- (void)nearEnd
{
    if (_session.error || [_session completeCategory:_category] || ![_session loadedCategory:_category] ||
        [_session loadingCategory:_category]) return;
    [_session loadCategory:_category more:YES done:nil];
    [self updateFooter];
}

@end

/* ---- the grid of photos and videos ---------------------------------------------------------------------- */

@interface TGLSharedGridCell : UITableViewCell
@property (nonatomic, readonly) NSMutableArray *tiles;
@property (nonatomic) CGFloat side;
@end

@implementation TGLSharedGridCell {
    NSMutableArray *_tiles;
    CGFloat _side;
}
@synthesize tiles = _tiles, side = _side;

- (id)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(NSString *)rid
{
    self = [super initWithStyle:style reuseIdentifier:rid];
    if (self) {
        _tiles = [NSMutableArray array];
        self.selectionStyle = UITableViewCellSelectionStyleNone;
    }
    return self;
}

- (void)layoutSubviews
{
    NSUInteger i;
    [super layoutSubviews];
    for (i = 0; i < [_tiles count]; i++)
        [[_tiles objectAtIndex:i] setFrame:CGRectMake(TGL_GAP + (CGFloat)i * (_side + TGL_GAP), TGL_GAP, _side, _side)];
}
@end

@interface TGLSharedGridController : TGLSharedBaseController
@end

@implementation TGLSharedGridController {
    NSArray *_months;                        /* NSArray of title, first item index, count */
    NSInteger _columns;
    CGFloat _side;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.tableView.separatorStyle = UITableViewCellSeparatorStyleNone;
    self.tableView.allowsSelection = NO;
}

- (void)reload
{
    NSArray *items = [_session itemsForCategory:TGLSharedMedia];
    CGFloat w = self.tableView.bounds.size.width;
    NSMutableArray *months = [NSMutableArray array];
    NSDateFormatter *f = [[NSDateFormatter alloc] init];
    NSString *last = nil;
    NSUInteger i, first = 0;
    f.dateFormat = [NSDateFormatter dateFormatFromTemplate:@"LLLLyyyy" options:0 locale:[NSLocale currentLocale]];
    _columns = TGLIsPad() ? MAX(4, (NSInteger)(w / 100)) : 4;
    _side = floor((w - TGL_GAP * (_columns + 1)) / _columns);
    for (i = 0; i < [items count]; i++) {
        NSString *t = [f stringFromDate:[(TGLSharedItem *)[items objectAtIndex:i] message].date];
        if (last && ![t isEqualToString:last]) {
            [months addObject:[NSArray arrayWithObjects:last, [NSNumber numberWithUnsignedInteger:first],
                               [NSNumber numberWithUnsignedInteger:i - first], nil]];
            first = i;
        }
        last = t;
    }
    if (last) [months addObject:[NSArray arrayWithObjects:last, [NSNumber numberWithUnsignedInteger:first],
                                 [NSNumber numberWithUnsignedInteger:i - first], nil]];
    _months = months;
    [super reload];
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return (NSInteger)[_months count]; }
- (NSString *)tableView:(UITableView *)tv titleForHeaderInSection:(NSInteger)s { return [[_months objectAtIndex:s] objectAtIndex:0]; }
- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s
{
    NSInteger n = [[[_months objectAtIndex:s] objectAtIndex:2] integerValue];
    return _columns > 0 ? (n + _columns - 1) / _columns : 0;
}
- (CGFloat)tableView:(UITableView *)tv heightForRowAtIndexPath:(NSIndexPath *)ip { return _side + TGL_GAP; }

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    TGLSharedGridCell *cell = (TGLSharedGridCell *)[tv dequeueReusableCellWithIdentifier:@"grid"];
    NSArray *month = [_months objectAtIndex:ip.section], *items = [_session itemsForCategory:TGLSharedMedia];
    NSUInteger first = [[month objectAtIndex:1] unsignedIntegerValue], n = [[month objectAtIndex:2] unsignedIntegerValue];
    NSUInteger i;
    if (!cell) cell = [[TGLSharedGridCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"grid"];
    cell.side = _side;
    while ([cell.tiles count] < (NSUInteger)_columns) {
        TGLSharedTile *t = [[TGLSharedTile alloc] initWithFrame:CGRectZero];
        [t addTarget:self action:@selector(tileTapped:) forControlEvents:UIControlEventTouchUpInside];
        [t addGestureRecognizer:[[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(tileHeld:)]];
        [cell.tiles addObject:t];
        [cell.contentView addSubview:t];
    }
    for (i = 0; i < [cell.tiles count]; i++) {
        TGLSharedTile *t = [cell.tiles objectAtIndex:i];
        NSUInteger at = (NSUInteger)ip.row * _columns + i;
        t.index = first + at;
        [t setItem:(i < (NSUInteger)_columns && at < n && first + at < [items count]) ? [items objectAtIndex:first + at] : nil
           session:_session side:_side];
    }
    [cell setNeedsLayout];
    return cell;
}

- (void)tableView:(UITableView *)tv willDisplayCell:(UITableViewCell *)cell forRowAtIndexPath:(NSIndexPath *)ip
{
    if (ip.section + 1 == (NSInteger)[_months count] && ip.row + 4 >= [self tableView:tv numberOfRowsInSection:ip.section]) [self nearEnd];
}

/* Scrolled away: its downloads are dropped. */
- (void)tableView:(UITableView *)tv didEndDisplayingCell:(UITableViewCell *)cell forRowAtIndexPath:(NSIndexPath *)ip
{
    if (![[tv visibleCells] containsObject:cell])
        for (TGLSharedTile *t in [(TGLSharedGridCell *)cell tiles]) [t cancel];
}

- (void)tileTapped:(TGLSharedTile *)t { TGLSharedPresentGallery(self.navigationController, _session, t.index); }

- (void)tileHeld:(UILongPressGestureRecognizer *)g
{
    TGLSharedTile *t = (TGLSharedTile *)g.view;
    NSArray *items = [_session itemsForCategory:TGLSharedMedia];
    if (g.state != UIGestureRecognizerStateBegan || t.index >= [items count]) return;
    _menu = [TGLSharedMenu showForPeer:_session.peer messageID:[(TGLSharedItem *)[items objectAtIndex:t.index] message].messageID
                                   url:nil rect:[t convertRect:t.bounds toView:self.tableView] view:self.tableView];
}

@end

/* ---- the lists ------------------------------------------------------------------------------------------ */

/* The square left of a row: a drawn badge (file type, play, note, link letter); for a round video its picture, and the video
 * itself while it plays. */
@interface TGLSharedBadge : UIView
- (void)setText:(NSString *)text color:(UIColor *)color round:(BOOL)round picture:(UIImage *)picture;
- (void)setPlaying:(BOOL)playing;       /* the current video is this row's: its picture shows here */
@end

@implementation TGLSharedBadge {
    UIImageView *_picture;
    UILabel *_text;
    TGLVideoSurface *_surface;
}

- (id)initWithFrame:(CGRect)frame
{
    self = [super initWithFrame:frame];
    if (self) {
        self.clipsToBounds = YES;
        _picture = [[UIImageView alloc] initWithFrame:self.bounds];
        _picture.contentMode = UIViewContentModeScaleAspectFill;
        [self addSubview:_picture];
        _text = [[UILabel alloc] initWithFrame:self.bounds];
        _text.backgroundColor = [UIColor clearColor];
        _text.textColor = [UIColor whiteColor];
        _text.textAlignment = NSTextAlignmentCenter;
        _text.font = [UIFont boldSystemFontOfSize:13];
        _text.adjustsFontSizeToFitWidth = YES;
        [self addSubview:_text];
    }
    return self;
}

- (void)setText:(NSString *)text color:(UIColor *)color round:(BOOL)round picture:(UIImage *)picture
{
    self.backgroundColor = color;
    self.layer.cornerRadius = round ? self.bounds.size.width / 2 : 4;
    _picture.image = picture;
    _text.text = text;
}

- (void)setPlaying:(BOOL)playing
{
    if (!playing) {
        [_surface removeFromSuperview];
        _surface = nil;
        return;
    }
    if (!_surface) {
        _surface = [[TGLVideoSurface alloc] initWithFrame:self.bounds fill:YES round:YES];
        [self addSubview:_surface];
    }
    [_surface update];
}
@end

@interface TGLSharedRowCell : UITableViewCell
@property (nonatomic, readonly) TGLSharedBadge *badge;
@end

@implementation TGLSharedRowCell {
    TGLSharedBadge *_badge;
}
@synthesize badge = _badge;

- (id)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(NSString *)rid
{
    self = [super initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:rid];
    if (self) {
        _badge = [[TGLSharedBadge alloc] initWithFrame:CGRectMake(8, 6, 44, 44)];
        [self.contentView addSubview:_badge];
        self.textLabel.font = [UIFont boldSystemFontOfSize:15];
        self.detailTextLabel.font = [UIFont systemFontOfSize:13];
        self.detailTextLabel.textColor = [TGLTheme secondaryTextColor];
    }
    return self;
}

- (void)layoutSubviews
{
    CGFloat w;
    [super layoutSubviews];
    w = self.contentView.bounds.size.width - 70;
    self.textLabel.frame = CGRectMake(62, 9, w, 20);
    self.detailTextLabel.frame = CGRectMake(62, 30, w, 17);
}
@end

static NSURL *TGLSharedURL(NSString *address)
{
    NSString *a = [address rangeOfString:@"://"].location == NSNotFound ? [@"http://" stringByAppendingString:address] : address;
    NSURL *u = [NSURL URLWithString:a];
    if (!u) u = [NSURL URLWithString:[a stringByAddingPercentEscapesUsingEncoding:NSUTF8StringEncoding]];
    return u;
}

@interface TGLSharedListController : TGLSharedBaseController
@end

@implementation TGLSharedListController

- (void)viewDidLoad
{
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [super viewDidLoad];
    self.tableView.rowHeight = 56;
    [self.tableView addGestureRecognizer:[[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(held:)]];
    for (NSString *name in [NSArray arrayWithObjects:TGLVoicePlayerDidChangeNotification, TGLVoicePlayerTickNotification,
                            TGLVideoPlayerDidChangeNotification, TGLImageFileDidChangeNotification,
                            TGLFileOpenerDidChangeNotification, nil]) {
        [nc removeObserver:self name:name object:nil];                  /* the view may have been unloaded before */
        [nc addObserver:self selector:@selector(refreshVisible) name:name object:nil];
    }
    for (NSString *name in [NSArray arrayWithObjects:TGLVoicePlayerFailedNotification, TGLVideoPlayerFailedNotification,
                            TGLImageFileFailedNotification, TGLFileOpenerFailedNotification, nil]) {
        [nc removeObserver:self name:name object:nil];
        [nc addObserver:self selector:@selector(failed:) name:name object:nil];
    }
}

- (void)viewWillDisappear:(BOOL)animated
{
    [super viewWillDisappear:animated];
    if (TGLSharedScreenLeaving(self)) {
        [[TGLVoicePlayer sharedPlayer] stopForPeer:_session.peer];
        [[TGLVideoPlayer sharedPlayer] stopForPeer:_session.peer];
        [[TGLImageFile shared] stopForPeer:_session.peer];
        [[TGLFileOpener shared] stopForPeer:_session.peer];
    }
}

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return (NSInteger)[[_session itemsForCategory:_category] count]; }

- (TGLSharedItem *)itemAt:(NSIndexPath *)ip
{
    NSArray *items = [_session itemsForCategory:_category];
    return ip && (NSUInteger)ip.row < [items count] ? [items objectAtIndex:ip.row] : nil;
}

- (void)configure:(TGLSharedRowCell *)cell item:(TGLSharedItem *)item
{
    TGLMessage *m = item.message;
    TGLPeer *peer = _session.peer;
    NSMutableArray *parts = [NSMutableArray array];
    NSString *title = @"", *badge = @"";
    UIColor *color = [TGLTheme accentColor];
    UIImage *picture = nil;
    BOOL live = NO;
    BOOL round = NO;
    if (_category == TGLSharedFiles) {
        NSString *ext = [[item.name pathExtension] uppercaseString];
        float f = [[TGLFileOpener shared] downloadFractionForPeer:peer messageID:m.messageID];
        title = [item.name length] ? item.name : m.maskedText;
        badge = [ext length] && [ext length] <= 4 ? ext : @"\u2022\u2022\u2022";
        color = m.hasImage ? [UIColor colorWithRed:0.30 green:0.65 blue:0.35 alpha:1]
              : m.hasVideo ? [UIColor colorWithRed:0.55 green:0.40 blue:0.75 alpha:1]
              : [ext isEqualToString:@"PDF"] ? [TGLTheme destructiveColor] : [UIColor colorWithWhite:0.55 alpha:1];
        if (f >= 0) [parts addObject:[NSString stringWithFormat:@"%d%%", (int)(f * 100)]];
        else if (TGLSharedSize(item.size)) [parts addObject:TGLSharedSize(item.size)];
        [parts addObject:TGLSharedDay(m)];
    } else if (_category == TGLSharedVoice) {
        NSString *vk = [TGLVoicePlayer keyForPeer:peer messageID:m.messageID];
        NSString *wk = [TGLVideoPlayer keyForPeer:peer messageID:m.messageID];
        TGLVoiceState vs = [[TGLVoicePlayer sharedPlayer] stateForKey:vk];
        TGLVideoState ws = [[TGLVideoPlayer sharedPlayer] stateForKey:wk];
        BOOL playing = vs == TGLVoiceStatePlaying || ws == TGLVideoStatePlaying;
        BOOL loading = vs == TGLVoiceStateLoading || ws == TGLVideoStateDownloading || ws == TGLVideoStatePreparing;
        title = m.outgoing ? NSLocalizedString(@"chat.you", nil) : [m.fromName length] ? m.fromName : NSLocalizedString(@"chat.someone", nil);
        badge = loading ? @"\u2026" : playing ? @"||" : @"\u25B6\uFE0E";
        round = YES;
        if (m.hasVideo) {
            picture = [m.videoThumb length] ? [UIImage imageWithData:m.videoThumb] : nil;       /* a few hundred bytes */
            if (playing) badge = @"";
            live = ws != TGLVideoStateIdle && [TGLVideoPlayer sharedPlayer].hasPicture;
        }
        [parts addObject:TGLSharedDay(m)];
        if (vs == TGLVoiceStatePlaying || vs == TGLVoiceStatePaused)
            [parts addObject:TGLSharedClock([[TGLVoicePlayer sharedPlayer] positionForKey:vk])];
        else if (item.duration > 0)
            [parts addObject:TGLSharedClock(item.duration)];
    } else if (_category == TGLSharedMusic) {
        title = [item.name length] ? item.name : m.maskedText;
        badge = @"\u266B";
        color = [UIColor colorWithRed:0.90 green:0.55 blue:0.20 alpha:1];
        if ([item.info length]) [parts addObject:item.info];
        float f = [[TGLFileOpener shared] downloadFractionForPeer:peer messageID:m.messageID];
        if (f >= 0) [parts addObject:[NSString stringWithFormat:@"%d%%", (int)(f * 100)]];
        else if (item.duration > 0) [parts addObject:TGLSharedClock(item.duration)];
        [parts addObject:TGLSharedDay(m)];
    } else {
        NSString *host = [TGLSharedURL(item.info) host];
        if ([host hasPrefix:@"www."]) host = [host substringFromIndex:4];
        title = [item.name length] ? item.name : item.info;
        badge = [host length] ? [[host substringToIndex:1] uppercaseString] : @"@";
        color = [UIColor colorWithRed:0.45 green:0.55 blue:0.68 alpha:1];
        [parts addObject:TGLSharedDay(m)];
        if ([item.name length]) [parts addObject:item.info];
    }
    cell.textLabel.text = title;
    cell.detailTextLabel.text = [parts componentsJoinedByString:@" \u00B7 "];
    [cell.badge setText:badge color:color round:round picture:picture];
    [cell.badge setPlaying:live];
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    TGLSharedRowCell *cell = (TGLSharedRowCell *)[tv dequeueReusableCellWithIdentifier:@"row"];
    TGLSharedItem *item = [self itemAt:ip];
    if (!cell) cell = [[TGLSharedRowCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:@"row"];
    if (item) [self configure:cell item:item];
    return cell;
}

- (void)tableView:(UITableView *)tv willDisplayCell:(UITableViewCell *)cell forRowAtIndexPath:(NSIndexPath *)ip
{
    if (ip.row + 8 >= [self tableView:tv numberOfRowsInSection:0]) [self nearEnd];
}

- (void)refreshVisible
{
    if (![self isViewLoaded]) return;
    for (NSIndexPath *ip in [self.tableView indexPathsForVisibleRows]) {
        TGLSharedItem *item = [self itemAt:ip];
        TGLSharedRowCell *cell = (TGLSharedRowCell *)[self.tableView cellForRowAtIndexPath:ip];
        if (item && cell) {
            [self configure:cell item:item];
            [cell setNeedsLayout];
        }
    }
}

- (void)failed:(NSNotification *)n
{
    NSString *text = [[n userInfo] objectForKey:@"text"];
    if (text && self.view.window && !self.presentedViewController) TGLSharedAlert(text);
}

- (void)showMenuAt:(NSIndexPath *)ip url:(NSURL *)url
{
    TGLSharedItem *item = [self itemAt:ip];
    if (!item) return;
    _menu = [TGLSharedMenu showForPeer:_session.peer messageID:item.message.messageID url:url
                                  rect:[self.tableView rectForRowAtIndexPath:ip] view:self.tableView];
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    TGLSharedItem *item = [self itemAt:ip];
    TGLMessage *m = item.message;
    TGLPeer *peer = _session.peer;
    [tv deselectRowAtIndexPath:ip animated:YES];
    if (!item) return;
    if (_category == TGLSharedLinks) {
        NSURL *u = TGLSharedURL(item.info);
        if (u) [self showMenuAt:ip url:u];
    } else if (m.hasGif) {
        [[TGLGifPlayer sharedPlayer] openMessage:m peer:peer presenter:self.navigationController];
    } else if (m.hasVoice) {
        [[TGLVoicePlayer sharedPlayer] toggleMessage:m peer:peer];
    } else if (m.hasVideo) {
        [[TGLVideoPlayer sharedPlayer] tapMessage:m peer:peer presenter:self.navigationController];
    } else if (m.hasImage || m.hasFile) {
        [[TGLFileOpener shared] tapMessage:m peer:peer presenter:self.navigationController
                                      rect:[tv rectForRowAtIndexPath:ip] view:tv];
    } else {
        TGLSharedAlert(NSLocalizedString(@"shared.file.unopenable", nil));
    }
}

- (void)held:(UILongPressGestureRecognizer *)g
{
    if (g.state != UIGestureRecognizerStateBegan) return;
    [self showMenuAt:[self.tableView indexPathForRowAtPoint:[g locationInView:self.tableView]] url:nil];
}

@end

UIViewController *TGLSharedScreen(TGLSharedSession *session, TGLSharedCategory category)
{
    Class c = category == TGLSharedMedia ? [TGLSharedGridController class] : [TGLSharedListController class];
    return [[c alloc] initWithSession:session category:category];
}
