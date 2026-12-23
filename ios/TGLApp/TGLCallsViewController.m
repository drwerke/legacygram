/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLCallsViewController.m: see TGLCallsViewController.h. Frames, no Auto Layout (iOS 6). */
#import "TGLCallsViewController.h"
#import "TGLCalls.h"
#import "TGLChats.h"
#import "TGLClient.h"
#import "TGLEmojiText.h"
#import "TGLFormat.h"
#import "TGLImages.h"
#import "TGLTheme.h"

#define kRowHeight 58.0
#define kAvatarSize 40.0

/* ---- row content: drawn, so the name can carry emoji ---- */

@interface TGLCallRowContent : UIView
@property (nonatomic, strong) TGLCallLogEntry *entry;
@property (nonatomic) BOOL highlightedRow;
@end

@implementation TGLCallRowContent {
    TGLAvatarSource *_source;
}
@synthesize entry, highlightedRow;

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        __weak TGLCallRowContent *weak = self;
        self.backgroundColor = [UIColor clearColor];
        self.opaque = NO;
        self.contentMode = UIViewContentModeRedraw;
        self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        _source = [[TGLAvatarSource alloc] init];
        _source.changed = ^{ [weak setNeedsDisplay]; };
    }
    return self;
}

- (void)setEntry:(TGLCallLogEntry *)e
{
    entry = e;
    if (e) [_source setPeerType:TGLPeerTypeUser peerID:e.userID photoID:e.photoID points:kAvatarSize];
    else [_source reset];
    [self setNeedsDisplay];
}

- (void)setHighlightedRow:(BOOL)h
{
    if (h == highlightedRow) return;
    highlightedRow = h;
    [self setNeedsDisplay];
}

/* A small arrow: up and to the right for a call we placed, down and to the left for one we received. */
static void TGLDrawDirection(CGContextRef c, CGPoint o, BOOL outgoing, UIColor *colour)
{
    CGFloat s = outgoing ? 1 : -1;
    CGPoint centre = CGPointMake(o.x + 6, o.y + 6);
    CGContextSaveGState(c);
    [colour setStroke];
    [colour setFill];
    CGContextSetLineWidth(c, 1.8);
    CGContextSetLineCap(c, kCGLineCapRound);
    CGContextMoveToPoint(c, centre.x - 4 * s, centre.y + 4 * s);
    CGContextAddLineToPoint(c, centre.x + 3 * s, centre.y - 3 * s);
    CGContextStrokePath(c);
    CGContextMoveToPoint(c, centre.x + 4.5 * s, centre.y - 4.5 * s);
    CGContextAddLineToPoint(c, centre.x - 1 * s, centre.y - 3.5 * s);
    CGContextAddLineToPoint(c, centre.x + 3.5 * s, centre.y + 1 * s);
    CGContextClosePath(c);
    CGContextFillPath(c);
    CGContextRestoreGState(c);
}

- (void)drawRect:(CGRect)rect
{
    CGRect b = self.bounds;
    BOOL hi = highlightedRow;
    UIImage *avatar;
    UIColor *red = [UIColor colorWithRed:0.82 green:0.12 blue:0.10 alpha:1], *grey = [UIColor colorWithWhite:0.5 alpha:1];
    UIFont *nameFont = [UIFont boldSystemFontOfSize:17], *small = [UIFont systemFontOfSize:14];
    CGFloat x = 10 + kAvatarSize + 10, dateW = 74, avail = b.size.width - x - dateW - 24;
    NSString *what, *date;
    if (!entry) return;
    avatar = _source.image ? _source.image : [TGLTheme avatarWithInitials:entry.initials userID:entry.userID size:kAvatarSize];
    [avatar drawAtPoint:CGPointMake(10, floor((b.size.height - kAvatarSize) / 2))];
    [TGLEmojiText drawText:[entry.name length] ? entry.name : NSLocalizedString(@"call.unknown", nil)
                    inRect:CGRectMake(x, 9, avail, 22) font:nameFont
                     color:hi ? [UIColor whiteColor] : (entry.missed ? red : [UIColor blackColor]) maxLines:1];
    what = entry.missed ? NSLocalizedString(@"calls.missed", nil) : entry.outgoing ? NSLocalizedString(@"calls.outgoing", nil) : NSLocalizedString(@"calls.incoming", nil);
    TGLDrawDirection(UIGraphicsGetCurrentContext(), CGPointMake(x, 33), entry.outgoing, hi ? [UIColor whiteColor] : (entry.missed ? red : grey));
    [TGLEmojiText drawText:what inRect:CGRectMake(x + 17, 32, avail - 17, 18) font:small color:hi ? [UIColor whiteColor] : (entry.missed ? red : grey) maxLines:1];
    date = [TGLFormat dialogDate:[entry.date timeIntervalSince1970]];
    /* time and duration end at the same right edge, on the baselines of the name and of the line below it */
    [hi ? [UIColor whiteColor] : (entry.missed ? red : [TGLTheme accentColor]) set];
    [date drawInRect:CGRectMake(b.size.width - dateW - 10, 9 + nameFont.ascender - small.ascender, dateW, 18) withFont:small
       lineBreakMode:NSLineBreakByTruncatingTail alignment:NSTextAlignmentRight];
    if (entry.duration > 0) {
        NSInteger t = entry.duration;
        NSString *d = t >= 3600 ? [NSString stringWithFormat:@"%ld:%02ld:%02ld", (long)(t / 3600), (long)(t / 60 % 60), (long)(t % 60)]
                                : [NSString stringWithFormat:@"%ld:%02ld", (long)(t / 60), (long)(t % 60)];
        [hi ? [UIColor whiteColor] : grey set];
        [d drawInRect:CGRectMake(b.size.width - dateW - 10, 32, dateW, 18) withFont:small lineBreakMode:NSLineBreakByTruncatingTail alignment:NSTextAlignmentRight];
    }
}
@end

@interface TGLCallRowCell : UITableViewCell
- (void)setEntry:(TGLCallLogEntry *)e;
@end

@implementation TGLCallRowCell {
    TGLCallRowContent *_content;
}
- (id)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(NSString *)rid
{
    self = [super initWithStyle:style reuseIdentifier:rid];
    if (self) {
        _content = [[TGLCallRowContent alloc] initWithFrame:self.contentView.bounds];
        [self.contentView addSubview:_content];
        self.selectionStyle = UITableViewCellSelectionStyleBlue;
    }
    return self;
}
- (void)setEntry:(TGLCallLogEntry *)e { _content.entry = e; }
- (void)setSelected:(BOOL)s animated:(BOOL)a { [super setSelected:s animated:a]; _content.highlightedRow = s; }
- (void)setHighlighted:(BOOL)h animated:(BOOL)a { [super setHighlighted:h animated:a]; _content.highlightedRow = h; }
@end

/* ---- the screen ---- */

@implementation TGLCallsViewController {
    UITableView *_table;
    UISegmentedControl *_filter;
    UILabel *_empty;
    NSArray *_rows;                     /* the entries that pass the filter */
}

- (id)init
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) self.title = NSLocalizedString(@"tab.calls", nil);
    return self;
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor whiteColor];
    _table = [[UITableView alloc] initWithFrame:self.view.bounds style:UITableViewStylePlain];
    _table.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _table.dataSource = self;
    _table.delegate = self;
    _table.rowHeight = kRowHeight;
    [self.view addSubview:_table];
    _empty = [[UILabel alloc] initWithFrame:CGRectMake(20, 60, self.view.bounds.size.width - 40, 60)];
    _empty.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleBottomMargin;
    _empty.backgroundColor = [UIColor clearColor];
    _empty.textColor = [UIColor colorWithWhite:0.5 alpha:1];
    _empty.textAlignment = NSTextAlignmentCenter;
    _empty.numberOfLines = 2;
    _empty.font = [UIFont systemFontOfSize:17];
    [self.view addSubview:_empty];
    _filter = [[UISegmentedControl alloc] initWithItems:[NSArray arrayWithObjects:NSLocalizedString(@"calls.all", nil), NSLocalizedString(@"calls.missed.tab", nil), nil]];
    _filter.segmentedControlStyle = UISegmentedControlStyleBar;
    _filter.selectedSegmentIndex = 0;
    _filter.frame = CGRectMake(0, 0, 170, 30);
    [_filter addTarget:self action:@selector(filterChanged) forControlEvents:UIControlEventValueChanged];
    self.navigationItem.titleView = _filter;
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(logChanged) name:TGLCallLogDidChangeNotification object:nil];
    [self rebuild];
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [[TGLCalls shared] reloadLog];
    [[TGLCalls shared] markLogSeen];
    [self rebuild];
}

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    [[TGLCalls shared] markLogSeen];
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (void)filterChanged { [self rebuild]; }

- (void)logChanged
{
    [self rebuild];
    if (self.isViewLoaded && self.view.window && [TGLCalls shared].missedUnseen > 0) [[TGLCalls shared] markLogSeen];      /* what arrives while it is on screen is seen */
}

- (void)rebuild
{
    TGLCalls *calls = [TGLCalls shared];
    BOOL missedOnly = _filter.selectedSegmentIndex == 1;
    if (missedOnly) {
        NSMutableArray *m = [NSMutableArray array];
        for (TGLCallLogEntry *e in calls.log) if (e.missed) [m addObject:e];
        _rows = m;
    } else {
        _rows = calls.log;
    }
    [_table reloadData];
    _empty.hidden = [_rows count] > 0;
    _empty.text = !calls.logLoaded ? @"" : missedOnly ? NSLocalizedString(@"calls.empty.missed", nil) : NSLocalizedString(@"calls.empty", nil);
}

/* ---- table ---- */

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)section { return (NSInteger)[_rows count]; }

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    TGLCallRowCell *cell = (TGLCallRowCell *)[tv dequeueReusableCellWithIdentifier:@"call"];
    if (!cell) cell = [[TGLCallRowCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"call"];
    [cell setEntry:[_rows objectAtIndex:(NSUInteger)ip.row]];
    return cell;
}

- (void)tableView:(UITableView *)tv willDisplayCell:(UITableViewCell *)cell forRowAtIndexPath:(NSIndexPath *)ip
{
    if ((NSUInteger)ip.row + 4 >= [_rows count]) [[TGLCalls shared] loadMoreLog];        /* the next older page, a few rows before the end */
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    TGLCallLogEntry *e = [_rows objectAtIndex:(NSUInteger)ip.row];
    TGLPeer *p = [TGLPeer peerWithType:TGLPeerTypeUser peerID:e.userID];
    [tv deselectRowAtIndexPath:ip animated:YES];
    if ([[TGLCalls shared] canCallPeer:p]) [[TGLCalls shared] startCallToPeer:p];
}

- (UITableViewCellEditingStyle)tableView:(UITableView *)tv editingStyleForRowAtIndexPath:(NSIndexPath *)ip { return UITableViewCellEditingStyleDelete; }

- (void)tableView:(UITableView *)tv commitEditingStyle:(UITableViewCellEditingStyle)style forRowAtIndexPath:(NSIndexPath *)ip
{
    TGLCallLogEntry *e;
    if (style != UITableViewCellEditingStyleDelete || (NSUInteger)ip.row >= [_rows count]) return;
    e = [_rows objectAtIndex:(NSUInteger)ip.row];
    [[TGLCalls shared] deleteLogEntry:e];                  /* posts the change: the list rebuilds */
}

@end
