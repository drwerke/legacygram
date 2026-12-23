/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLSeenViewController.h. Nothing is kept: every visit asks again. */
#import "TGLSeenViewController.h"
#import "TGLClient.h"
#import "TGLEmojiText.h"
#import "TGLErrorText.h"
#import "TGLFormat.h"
#import "TGLImages.h"
#import "TGLPlural.h"
#import "TGLRich.h"
#import "TGLProfileViewController.h"
#import "TGLSplitViewController.h"
#import "TGLTheme.h"

#define kAvatarSize 40
#define kRowHeight 52

/* ---- row content: drawn, so the name can carry emoji ---- */

@interface TGLSeenRowContent : UIView
@property (nonatomic, strong) TGLSeenReader *reader;
@property (nonatomic) BOOL highlightedRow;
@end

@implementation TGLSeenRowContent {
    TGLAvatarSource *_source;
}
@synthesize reader = _reader, highlightedRow;

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        __weak TGLSeenRowContent *weak = self;
        self.backgroundColor = [UIColor clearColor];
        self.opaque = NO;
        self.contentMode = UIViewContentModeRedraw;
        self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        _source = [[TGLAvatarSource alloc] init];
        _source.changed = ^{ [weak setNeedsDisplay]; };
    }
    return self;
}

- (void)setReader:(TGLSeenReader *)r
{
    _reader = r;
    if (r) [_source setPeerType:r.peerType > 0 ? (TGLPeerType)r.peerType : TGLPeerTypeUser peerID:r.userID photoID:r.info.photoID points:kAvatarSize];
    else [_source reset];
    [self setNeedsDisplay];
}

- (void)setHighlightedRow:(BOOL)h
{
    if (h == highlightedRow) return;
    highlightedRow = h;
    [self setNeedsDisplay];
}

- (void)drawRect:(CGRect)rect
{
    CGRect b = self.bounds;
    CGFloat x = 10 + kAvatarSize + 10, avail = b.size.width - x - 10;
    BOOL hi = highlightedRow;
    NSString *name;
    UIImage *avatar;
    if (!_reader) return;
    name = _reader.info ? _reader.info.title : NSLocalizedString(@"seen.unknown", nil);
    avatar = _source.image ? _source.image
                           : [TGLTheme avatarWithInitials:_reader.info ? _reader.info.initials : @"?" userID:_reader.userID size:kAvatarSize];
    [avatar drawAtPoint:CGPointMake(10, floor((b.size.height - kAvatarSize) / 2))];
    if (_reader.reaction) {
        avail -= 34;
        [TGLEmojiText drawText:_reader.reaction inRect:CGRectMake(x + avail + 6, floor((b.size.height - 26) / 2), 28, 26)
                          font:[UIFont systemFontOfSize:20] color:hi ? [UIColor whiteColor] : [UIColor blackColor] maxLines:1];
    }
    [TGLEmojiText drawText:name inRect:CGRectMake(x, 6, avail, 22) font:[UIFont boldSystemFontOfSize:17]
                     color:hi ? [UIColor whiteColor] : [UIColor blackColor] maxLines:1];
    [TGLEmojiText drawText:_reader.date > 0 ? [TGLFormat readDate:_reader.date] : @"" inRect:CGRectMake(x, 29, avail, 18)
                      font:[UIFont systemFontOfSize:14] color:hi ? [UIColor whiteColor] : [UIColor colorWithWhite:0.5 alpha:1] maxLines:1];
}
@end

@interface TGLSeenCell : UITableViewCell
- (void)setReader:(TGLSeenReader *)r;
@end

@implementation TGLSeenCell {
    TGLSeenRowContent *_content;
}
- (id)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(NSString *)rid
{
    self = [super initWithStyle:style reuseIdentifier:rid];
    if (self) {
        _content = [[TGLSeenRowContent alloc] initWithFrame:self.contentView.bounds];
        [self.contentView addSubview:_content];
    }
    return self;
}
- (void)setReader:(TGLSeenReader *)r
{
    _content.reader = r;
    self.selectionStyle = r.info ? UITableViewCellSelectionStyleBlue : UITableViewCellSelectionStyleNone;
}
- (void)setSelected:(BOOL)s animated:(BOOL)a { [super setSelected:s animated:a]; _content.highlightedRow = s && _content.reader.info; }
- (void)setHighlighted:(BOOL)h animated:(BOOL)a { [super setHighlighted:h animated:a]; _content.highlightedRow = (h || self.selected) && _content.reader.info; }
@end

/* ---- the screen ---- */

@implementation TGLSeenViewController {
    TGLPeer *_peer;
    int32_t _messageID;
    tgl_seen_offer_kind _kind;
    TGLSeenResult *_result;
    NSError *_error;
    BOOL _loading, _reactions;
    UIActivityIndicatorView *_spinner;
    CGFloat _laidWidth;
}

- (id)initWithPeer:(TGLPeer *)peer messageID:(int32_t)messageID kind:(tgl_seen_offer_kind)kind
{
    self = [super initWithStyle:UITableViewStylePlain];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _peer = peer;
        _messageID = messageID;
        _kind = kind;
        [self updateTitle];
        [nc addObserver:self selector:@selector(ended) name:TGLClientLoggedOutNotification object:nil];
        [nc addObserver:self selector:@selector(reconnected) name:TGLImagesRetryNotification object:nil];
    }
    return self;
}

- (id)initReactionsWithPeer:(TGLPeer *)peer messageID:(int32_t)messageID
{
    self = [self initWithPeer:peer messageID:messageID kind:TGL_SEEN_OFFER_NONE];
    if (self) {
        _reactions = YES;
        [self updateTitle];
    }
    return self;
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return TGLIsPad() ? YES : o == UIInterfaceOrientationPortrait;
}

- (void)ended { [self.navigationController popToRootViewControllerAnimated:NO]; }

- (void)reconnected
{
    if (_error && [self isViewLoaded]) [self load];
}

- (void)updateTitle
{
    NSInteger n = (NSInteger)[_result.readers count];
    BOOL heard = _kind == TGL_SEEN_OFFER_LISTENED;
    if (_reactions) self.title = NSLocalizedString(@"react.title", nil);
    else if (_kind == TGL_SEEN_OFFER_READ_DATE) self.title = NSLocalizedString(@"seen.read.title", nil);
    else if (n == 0) self.title = heard ? NSLocalizedString(@"seen.listened.title", nil) : NSLocalizedString(@"seen.title", nil);
    else {
        NSString *format = heard ? [TGLPlural formatForKey:@"seen.listened.title.count" count:n]
                                 : [TGLPlural formatForKey:@"seen.title.count" count:n];
        self.title = [NSString stringWithFormat:format, (long)n];
    }
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.tableView.rowHeight = kRowHeight;
    _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
    _spinner.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin;
    _spinner.center = CGPointMake(floor(self.view.bounds.size.width / 2), 40);
    [self.view addSubview:_spinner];
    [self load];
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [self.tableView deselectRowAtIndexPath:[self.tableView indexPathForSelectedRow] animated:animated];
}

- (void)viewDidLayoutSubviews
{
    [super viewDidLayoutSubviews];
    if (self.tableView.bounds.size.width != _laidWidth) {
        _laidWidth = self.tableView.bounds.size.width;
        [self updateFooter];
    }
}

- (void)load
{
    __weak TGLSeenViewController *weak = self;
    if (_loading) return;
    _loading = YES;
    _error = nil;
    [_spinner startAnimating];
    [self updateFooter];
    if (_reactions) TGLReactWhoLoad(_peer, _messageID, ^(TGLSeenResult *r, NSError *e) { [weak took:r error:e]; });
    else TGLSeenLoad(_peer, _messageID, ^(TGLSeenResult *r, NSError *e) { [weak took:r error:e]; });
}

- (void)took:(TGLSeenResult *)r error:(NSError *)e
{
    _loading = NO;
    _result = e ? nil : r;
    _error = e;
    [_spinner stopAnimating];
    [self updateTitle];
    [self.tableView reloadData];
    [self updateFooter];
}

/* The sentence below the rows when there is nothing to list. */
- (NSString *)note
{
    if (_loading) return nil;
    if (_error) return [NSString stringWithFormat:@"%@\n%@", [TGLErrorText messageForError:_error], NSLocalizedString(@"seen.retry", nil)];
    if (!_result) return nil;
    switch (_result.status) {
    case TGL_SEEN_TOO_BIG:       return NSLocalizedString(@"seen.too_big", nil);
    case TGL_SEEN_TOO_OLD:       return NSLocalizedString(@"seen.too_old", nil);
    case TGL_SEEN_NOT_READ:      return NSLocalizedString(@"seen.not_read", nil);
    case TGL_SEEN_YOUR_PRIVACY:  return NSLocalizedString(@"seen.privacy.yours", nil);
    case TGL_SEEN_THEIR_PRIVACY: return NSLocalizedString(@"seen.privacy.theirs", nil);
    case TGL_SEEN_OK:            break;
    }
    if ([_result.readers count]) return nil;
    if (_reactions) return NSLocalizedString(@"react.none", nil);
    return _kind == TGL_SEEN_OFFER_LISTENED ? NSLocalizedString(@"seen.listened.empty", nil) : NSLocalizedString(@"seen.empty", nil);
}

- (void)updateFooter
{
    NSString *text = [self note];
    CGFloat w = self.tableView.bounds.size.width;
    UIView *v;
    UILabel *l;
    if (!text) {
        self.tableView.tableFooterView = [[UIView alloc] initWithFrame:CGRectZero];
        return;
    }
    v = [[UIView alloc] initWithFrame:CGRectMake(0, 0, w, 130)];
    l = [TGLTheme explanationLabelWithFrame:CGRectMake(20, 15, w - 40, 100)];
    l.numberOfLines = 0;
    l.text = text;
    [v addSubview:l];
    [v addGestureRecognizer:[[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(footerTapped)]];
    self.tableView.tableFooterView = v;
}

- (void)footerTapped { if (_error) [self load]; }

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)section { return (NSInteger)[_result.readers count]; }

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    TGLSeenCell *c = [tv dequeueReusableCellWithIdentifier:@"seen"];
    if (!c) c = [[TGLSeenCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"seen"];
    [c setReader:[_result.readers objectAtIndex:(NSUInteger)ip.row]];
    return c;
}

- (NSIndexPath *)tableView:(UITableView *)tv willSelectRowAtIndexPath:(NSIndexPath *)ip
{
    TGLSeenReader *r = [_result.readers objectAtIndex:(NSUInteger)ip.row];
    return r.info && r.peerType <= TGLPeerTypeUser ? ip : nil;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    TGLSeenReader *r = [_result.readers objectAtIndex:(NSUInteger)ip.row];
    TGLPeer *peer = [TGLPeer peerWithType:TGLPeerTypeUser peerID:r.userID];
    [self.navigationController pushViewController:[[TGLProfileViewController alloc] initWithPeer:peer] animated:YES];
}

@end
