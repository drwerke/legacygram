/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLDialogsViewController.m
 *
 * The rows are drawn by one custom view per cell (no subviews): cheap to scroll on 400 MHz CPUs. All data comes from the
 * immutable TGLDialog objects of TGLChats; nothing is cached here except the date string of the visible rows. */
#import "TGLPlural.h"
#import "TGLDialogsViewController.h"
#import "TGLChats.h"
#import "TGLChatsExtras.h"
#import "TGLClient.h"
#import "TGLConversationViewController.h"
#import "TGLFormat.h"
#import "TGLStatusTitleView.h"
#import "TGLContactsViewController.h"
#import "TGLNewChatViewController.h"
#import "TGLTheme.h"
#import "TGLImages.h"
#import "TGLEmojiText.h"
#import "TGLErrorText.h"
#import "TGLSplitViewController.h"
#import "TGLMore.h"
#import "TGLShared.h"
#import "TGLSecretChats.h"
#import "TGLSecretViews.h"
#include "tgl_e2e_ui.h"

#define TGL_ROW_HEIGHT 73.0
#define TGL_AVATAR 56.0
#define TGL_TEXT_X 76.0
#define TGL_ARCHIVE_ROW_HEIGHT 60.0
#define TGL_SEARCH_HEIGHT 44.0
#define TGL_PULL_THRESHOLD 60.0       /* points of overscroll above the top that reveal the archive row on release */

static NSString *const kDialogCell = @"dialog";
static NSString *const kArchiveCell = @"archive";
static NSString *const kSecretRowCell = @"secretrow";
enum { kSheetSecretEnd = 71 };
/* NSUserDefaults key: the user pulled the "Archived chats" row into view (YES) or scrolled it away (NO). Absent = never chosen. */
static NSString *const kArchiveShownKey = @"TGLArchiveRowShown";

/* ---- row content ---------------------------------------------------------------------------------------- */

@interface TGLDialogContent : UIView
@property (nonatomic, strong) TGLDialog *dialog;
@property (nonatomic) BOOL highlightedRow;
@end

@implementation TGLDialogContent {
    TGLDialog *_dialog;
    NSString *_date;
    BOOL _highlightedRow;
    TGLAvatarSource *_avatarSource;
}
@synthesize dialog = _dialog, highlightedRow = _highlightedRow;

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.opaque = NO;
        self.contentMode = UIViewContentModeRedraw;
        self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        __weak TGLDialogContent *weak = self;
        _avatarSource = [[TGLAvatarSource alloc] init];
        _avatarSource.changed = ^{ [weak setNeedsDisplay]; };       /* only this row redraws when its picture arrives */
    }
    return self;
}

- (void)setDialog:(TGLDialog *)d
{
    _dialog = d;
    if (d) [_avatarSource setPeerType:d.peer.type peerID:d.peer.peerID photoID:d.photoID points:TGL_AVATAR];
    else [_avatarSource reset];
    _date = d.last ? [TGLFormat dialogDate:d.last.timestamp] : nil;
    [self setNeedsDisplay];
}

- (void)setHighlightedRow:(BOOL)h
{
    if (h == _highlightedRow) return;
    _highlightedRow = h;
    [self setNeedsDisplay];
}

/* Preview on one line of text: line breaks become spaces. */
static NSString *TGLFlatten(NSString *s)
{
    if ([s rangeOfCharacterFromSet:[NSCharacterSet newlineCharacterSet]].location == NSNotFound) return s;
    return [[s componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]] componentsJoinedByString:@" "];
}

- (UIImage *)statusImage
{
    TGLMessage *m = _dialog.last;
    if (!m || !m.outgoing || m.service) return nil;
    if (m.sendState == TGLSendStateFailed) return [UIImage imageNamed:@"TGLFailed"];
    if (m.sendState == TGLSendStatePending) return [UIImage imageNamed:@"TGLClockGrey"];
    return [UIImage imageNamed:m.read ? @"TGLCheckReadBlue" : @"TGLCheckSentBlue"];
}

- (void)drawRect:(CGRect)rect
{
    TGLDialog *d = _dialog;
    TGLMessage *last;
    CGRect b = self.bounds;
    CGFloat right = b.size.width - 10, titleRight, previewRight, y;
    BOOL hi = _highlightedRow;
    UIColor *titleColor = hi ? [UIColor whiteColor] : [UIColor blackColor];
    UIColor *grey = hi ? [UIColor whiteColor] : [UIColor colorWithWhite:0.50 alpha:1];
    UIImage *avatar, *status;
    NSString *title;
    UIFont *titleFont = [UIFont boldSystemFontOfSize:17], *textFont = [UIFont systemFontOfSize:15];
    CGSize ts;
    if (!d) return;
    last = d.last;

    avatar = _avatarSource.image ? _avatarSource.image : [TGLTheme avatarWithInitials:d.initials userID:d.peer.peerID size:TGL_AVATAR];
    [avatar drawAtPoint:CGPointMake(10, floor((b.size.height - TGL_AVATAR) / 2))];

    /* date and status at the right of the first line */
    titleRight = right;
    if (_date) {
        UIFont *df = [UIFont systemFontOfSize:14];
        CGSize ds = [_date sizeWithFont:df];
        UIColor *dc = hi ? [UIColor whiteColor] : (d.unread > 0 && !d.muted ? [TGLTheme accentColor] : [UIColor colorWithWhite:0.55 alpha:1]);
        [dc set];
        [_date drawAtPoint:CGPointMake(right - ds.width, 12) withFont:df];
        titleRight = right - ds.width - 6;
        if ((status = [self statusImage])) {
            CGFloat sw = status.size.width;
            [status drawAtPoint:CGPointMake(titleRight - sw, 12 + floor((17 - status.size.height) / 2))];
            titleRight -= sw + 4;
        }
    }

    /* title (+ muted hint) */
    title = d.title;
    {
        CGFloat avail = titleRight - TGL_TEXT_X - 6 - (d.muted ? 16 : 0);
        ts = CGSizeMake(MIN(avail, [TGLEmojiText widthOfText:title font:titleFont]), 21);
        [TGLEmojiText drawText:title inRect:CGRectMake(TGL_TEXT_X, 9, avail, 21) font:titleFont color:titleColor maxLines:1];
        if (d.muted) [[UIImage imageNamed:@"TGLMuted"] drawAtPoint:CGPointMake(TGL_TEXT_X + ts.width + 5, 13)];
    }

    /* unread badge or pinned hint at the right of the preview */
    previewRight = right;
    if (d.unread > 0 || d.unreadMark) {
        NSString *num = d.unread > 0 ? [NSString stringWithFormat:@"%ld", (long)d.unread] : nil;
        UIFont *bf = [UIFont boldSystemFontOfSize:14];
        CGFloat bw = 22, bh = 22;
        UIImage *img = [TGLTheme stretchableImageNamed:d.muted ? @"TGLBadgeGrey" : @"TGLBadgeBlue" caps:UIEdgeInsetsMake(0, 11, 0, 11)];
        if (num) {
            CGSize ns = [num sizeWithFont:bf];
            if (ns.width + 14 > bw) bw = ceil(ns.width + 14);
        } else {
            bw = 14; bh = 14;
        }
        CGRect br = CGRectMake(right - bw, 38 + (22 - bh) / 2, bw, bh);
        if (img) [img drawInRect:br];
        else {
            [(d.muted ? [UIColor grayColor] : [TGLTheme accentColor]) set];
            [[UIBezierPath bezierPathWithRoundedRect:br cornerRadius:bh / 2] fill];
        }
        if (num) {
            [[UIColor whiteColor] set];
            [num drawInRect:CGRectMake(br.origin.x, br.origin.y + 2, bw, 18) withFont:bf lineBreakMode:NSLineBreakByClipping
                  alignment:NSTextAlignmentCenter];
        }
        previewRight = right - bw - 6;
    } else if (d.pinned) {
        UIImage *pin = [UIImage imageNamed:@"TGLPinned"];
        [pin drawAtPoint:CGPointMake(right - pin.size.width, 44)];
        previewRight = right - pin.size.width - 6;
    }
    if (d.mentions > 0) {                                  /* someone mentioned us: "@", left of the count */
        CGFloat x = previewRight - 22;
        [[TGLTheme accentColor] set];
        [[UIBezierPath bezierPathWithOvalInRect:CGRectMake(x, 38, 22, 22)] fill];
        [[UIColor whiteColor] set];
        [@"@" drawInRect:CGRectMake(x, 39, 22, 18) withFont:[UIFont boldSystemFontOfSize:14] lineBreakMode:NSLineBreakByClipping
              alignment:NSTextAlignmentCenter];
        previewRight = x - 6;
    }

    if (d.reactions > 0) {                                 /* somebody reacted to us: a heart, left of the rest */
        CGFloat x = previewRight - 22;
        [[UIColor colorWithRed:0.88 green:0.30 blue:0.36 alpha:1] set];
        [[UIBezierPath bezierPathWithOvalInRect:CGRectMake(x, 38, 22, 22)] fill];
        [[UIColor whiteColor] set];
        [@"\u2665" drawInRect:CGRectMake(x, 40, 22, 18) withFont:[UIFont boldSystemFontOfSize:14] lineBreakMode:NSLineBreakByClipping
                   alignment:NSTextAlignmentCenter];
        previewRight = x - 6;
    }

    /* preview: somebody typing takes its place; group chats show the sender's name on its own line, other chats two lines of
     * text */
    NSString *busy = [[TGLMore shared] typingTextForPeer:d.peer];
    if (busy) {
        [TGLEmojiText drawText:busy inRect:CGRectMake(TGL_TEXT_X, 32, MAX(10, previewRight - TGL_TEXT_X), 18) font:textFont
                         color:(hi ? [UIColor whiteColor] : [TGLTheme accentColor]) maxLines:1];
    } else if ([[TGLMore shared] draftForPeer:d.peer].text.length) {
        /* an unsent text: "Draft:" in red, then the text */
        NSString *head = NSLocalizedString(@"draft.prefix", nil);
        CGFloat w = MAX(10, previewRight - TGL_TEXT_X), hw = MIN(w, ceil([head sizeWithFont:textFont].width + 4));
        [(hi ? [UIColor whiteColor] : [UIColor colorWithRed:0.80 green:0.16 blue:0.13 alpha:1]) set];
        [head drawInRect:CGRectMake(TGL_TEXT_X, 32, hw, 18) withFont:textFont lineBreakMode:NSLineBreakByClipping];
        [TGLEmojiText drawText:TGLFlatten([[TGLMore shared] draftForPeer:d.peer].text) inRect:CGRectMake(TGL_TEXT_X + hw, 32, MAX(10, w - hw), 18)
                          font:textFont color:grey maxLines:1];
    } else if (last) {
        CGFloat w = previewRight - TGL_TEXT_X;
        NSString *text = TGLFlatten(last.maskedText);
        BOOL group = d.peer.type != TGLPeerTypeUser && !last.service && !d.broadcast;
        NSString *who = last.outgoing ? NSLocalizedString(@"chat.you", nil) : last.fromName;
        if (w < 10) w = 10;
        if (group && [who length]) {
            [TGLEmojiText drawText:who inRect:CGRectMake(TGL_TEXT_X, 32, w, 18) font:textFont
                             color:(hi ? [UIColor whiteColor] : [UIColor colorWithWhite:0.15 alpha:1]) maxLines:1];
            y = 50;
            [TGLEmojiText drawText:text inRect:CGRectMake(TGL_TEXT_X, y, w, 18) font:textFont color:grey maxLines:1];
        } else {
            [TGLEmojiText drawText:text inRect:CGRectMake(TGL_TEXT_X, 32, w, 38) font:textFont color:grey maxLines:2];
        }
    }
}
@end

/* ---- cell ---------------------------------------------------------------------------------------------- */

@interface TGLDialogCell : UITableViewCell
- (void)setDialog:(TGLDialog *)d;
- (void)redraw;
@end

@implementation TGLDialogCell {
    TGLDialogContent *_content;
}

- (id)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(NSString *)rid
{
    self = [super initWithStyle:UITableViewCellStyleDefault reuseIdentifier:rid];
    if (self) {
        UIImageView *sel = [[UIImageView alloc] initWithImage:[TGLTheme stretchableImageNamed:@"TGLRowSelection" caps:UIEdgeInsetsZero]];
        self.backgroundColor = [UIColor whiteColor];
        _content = [[TGLDialogContent alloc] initWithFrame:self.contentView.bounds];
        [self.contentView addSubview:_content];
        if (sel.image) self.selectedBackgroundView = sel;
        else {
            self.selectedBackgroundView = [[UIView alloc] init];
            self.selectedBackgroundView.backgroundColor = [TGLTheme accentColor];
        }
        self.isAccessibilityElement = YES;
        self.accessibilityTraits = UIAccessibilityTraitButton;
    }
    return self;
}

- (void)redraw { [_content setNeedsDisplay]; }

- (void)layoutSubviews
{
    [super layoutSubviews];
    _content.frame = self.contentView.bounds;
}

- (void)setSelected:(BOOL)s animated:(BOOL)a
{
    [super setSelected:s animated:a];
    _content.highlightedRow = s || self.highlighted;
}

- (void)setHighlighted:(BOOL)h animated:(BOOL)a
{
    [super setHighlighted:h animated:a];
    _content.highlightedRow = h || self.selected;
}

- (void)setDialog:(TGLDialog *)d
{
    NSMutableArray *parts = [NSMutableArray array];
    TGLMessage *m = d.last;
    _content.dialog = d;
    [parts addObject:d.title];
    if (d.unread > 0) [parts addObject:[TGLPlural stringForKey:@"a11y.unread.count" count:d.unread]];
    else if (d.unreadMark) [parts addObject:NSLocalizedString(@"a11y.marked_unread", nil)];
    if (d.mentions > 0) [parts addObject:NSLocalizedString(@"a11y.mentions", nil)];
    if (d.reactions > 0) [parts addObject:NSLocalizedString(@"a11y.reactions", nil)];
    if (d.muted) [parts addObject:NSLocalizedString(@"a11y.muted", nil)];
    if (d.pinned) [parts addObject:NSLocalizedString(@"a11y.pinned", nil)];
    if ([[TGLMore shared] draftForPeer:d.peer].text.length)
        [parts addObject:[NSString stringWithFormat:@"%@ %@", NSLocalizedString(@"draft.prefix", nil), [[TGLMore shared] draftForPeer:d.peer].text]];
    if (m) {
        if (m.outgoing && !m.service) {
            if (m.sendState == TGLSendStateFailed) [parts addObject:NSLocalizedString(@"a11y.failed", nil)];
            else if (m.sendState == TGLSendStatePending) [parts addObject:NSLocalizedString(@"a11y.sending", nil)];
            else [parts addObject:(m.read ? NSLocalizedString(@"a11y.read", nil) : NSLocalizedString(@"a11y.sent", nil))];
        }
        if (m.fromName.length && d.peer.type != TGLPeerTypeUser && !m.service) [parts addObject:m.fromName];
        [parts addObject:m.maskedText];
        [parts addObject:[TGLFormat dialogDate:m.timestamp]];
    }
    self.accessibilityLabel = [parts componentsJoinedByString:@", "];
}
@end


/* ---- the "Archived chats" row --------------------------------------------------------------------------- */

/* A round, grey-blue badge with a white archive box, drawn in code in the 2013 style: vertical gradient, a light top edge, an
 * embossed glyph with a 1 px shadow below it. No image asset: the picture scales to any size. */
static void TGLDrawArchiveIcon(CGRect r)
{
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    CGFloat cx = CGRectGetMidX(r), cy = CGRectGetMidY(r), u = r.size.width / 56.0;
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGFloat comps[8] = { 0.66, 0.73, 0.82, 1,   0.47, 0.56, 0.69, 1 };        /* top, bottom */
    CGGradientRef grad = CGGradientCreateWithColorComponents(cs, comps, NULL, 2);
    CGContextSaveGState(ctx);
    CGContextAddEllipseInRect(ctx, r);
    CGContextClip(ctx);
    CGContextDrawLinearGradient(ctx, grad, CGPointMake(cx, r.origin.y), CGPointMake(cx, CGRectGetMaxY(r)), 0);
    CGContextRestoreGState(ctx);
    CGGradientRelease(grad);
    CGColorSpaceRelease(cs);
    [[UIColor colorWithWhite:1 alpha:0.35] set];                               /* inner top highlight */
    CGContextSetLineWidth(ctx, 1);
    CGContextStrokeEllipseInRect(ctx, CGRectInset(r, 0.5, 0.5));
    [[UIColor colorWithRed:0.33 green:0.42 blue:0.55 alpha:0.9] set];
    CGContextStrokeEllipseInRect(ctx, CGRectMake(r.origin.x + 0.5, r.origin.y + 1.5, r.size.width - 1, r.size.height - 1));
    {   /* the box: a lid wider than the body, a body with a slot */
        CGRect lid = CGRectMake(cx - 14 * u, cy - 12 * u, 28 * u, 8 * u);
        CGRect body = CGRectMake(cx - 11.5 * u, cy - 5 * u, 23 * u, 16 * u);
        CGRect slot = CGRectMake(cx - 5 * u, cy - 1 * u, 10 * u, 3.5 * u);
        CGContextSaveGState(ctx);
        CGContextSetShadowWithColor(ctx, CGSizeMake(0, 1), 0, [[UIColor colorWithWhite:0 alpha:0.28] CGColor]);
        [[UIColor whiteColor] set];
        [[UIBezierPath bezierPathWithRoundedRect:lid cornerRadius:2 * u] fill];
        [[UIBezierPath bezierPathWithRoundedRect:body byRoundingCorners:UIRectCornerBottomLeft | UIRectCornerBottomRight
                                    cornerRadii:CGSizeMake(2.5 * u, 2.5 * u)] fill];
        CGContextRestoreGState(ctx);
        [[UIColor colorWithRed:0.50 green:0.58 blue:0.70 alpha:1] set];
        [[UIBezierPath bezierPathWithRoundedRect:slot cornerRadius:1.5 * u] fill];
    }
}

@interface TGLArchiveContent : UIView
@property (nonatomic, copy) NSString *subtitle;
@property (nonatomic) NSInteger unread;
@property (nonatomic) BOOL highlightedRow;
@end

@implementation TGLArchiveContent
@synthesize subtitle = _subtitle, unread = _unread, highlightedRow = _highlightedRow;

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.opaque = NO;
        self.contentMode = UIViewContentModeRedraw;
        self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    }
    return self;
}

- (void)setSubtitle:(NSString *)t { if (t == _subtitle || [t isEqualToString:_subtitle]) return; _subtitle = [t copy]; [self setNeedsDisplay]; }
- (void)setUnread:(NSInteger)n { if (n == _unread) return; _unread = n; [self setNeedsDisplay]; }
- (void)setHighlightedRow:(BOOL)h { if (h == _highlightedRow) return; _highlightedRow = h; [self setNeedsDisplay]; }

- (void)drawRect:(CGRect)rect
{
    CGRect b = self.bounds;
    CGFloat right = b.size.width - 10, textRight = right;
    BOOL hi = _highlightedRow;
    UIFont *titleFont = [UIFont boldSystemFontOfSize:17], *subFont = [UIFont systemFontOfSize:14];
    TGLDrawArchiveIcon(CGRectMake(10, floor((b.size.height - 44) / 2), 44, 44));
    if (_unread > 0) {                        /* grey: muted chats count, and an archive never asks for attention */
        NSString *num = [NSString stringWithFormat:@"%ld", (long)_unread];
        UIFont *bf = [UIFont boldSystemFontOfSize:14];
        CGFloat bw = MAX(22, ceil([num sizeWithFont:bf].width + 14));
        CGRect br = CGRectMake(right - bw, floor((b.size.height - 22) / 2), bw, 22);
        UIImage *img = [TGLTheme stretchableImageNamed:@"TGLBadgeGrey" caps:UIEdgeInsetsMake(0, 11, 0, 11)];
        if (img) [img drawInRect:br];
        else {
            [[UIColor grayColor] set];
            [[UIBezierPath bezierPathWithRoundedRect:br cornerRadius:11] fill];
        }
        [[UIColor whiteColor] set];
        [num drawInRect:CGRectMake(br.origin.x, br.origin.y + 2, bw, 18) withFont:bf lineBreakMode:NSLineBreakByClipping
              alignment:NSTextAlignmentCenter];
        textRight = right - bw - 8;
    }
    [TGLEmojiText drawText:NSLocalizedString(@"archive.title", nil) inRect:CGRectMake(TGL_TEXT_X - 6, b.size.height / 2 - (_subtitle.length ? 21 : 10), textRight - TGL_TEXT_X + 6, 21)
                      font:titleFont color:(hi ? [UIColor whiteColor] : [UIColor blackColor]) maxLines:1];
    if (_subtitle.length)
        [TGLEmojiText drawText:_subtitle inRect:CGRectMake(TGL_TEXT_X - 6, b.size.height / 2 + 1, textRight - TGL_TEXT_X + 6, 19) font:subFont
                         color:(hi ? [UIColor whiteColor] : [UIColor colorWithWhite:0.50 alpha:1]) maxLines:1];
}
@end

@interface TGLArchiveCell : UITableViewCell
- (void)setUnread:(NSInteger)unread subtitle:(NSString *)subtitle;
@end

@implementation TGLArchiveCell {
    TGLArchiveContent *_content;
}

- (id)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(NSString *)rid
{
    self = [super initWithStyle:UITableViewCellStyleDefault reuseIdentifier:rid];
    if (self) {
        self.backgroundColor = [UIColor colorWithWhite:0.96 alpha:1];
        self.clipsToBounds = YES;                      /* the row is 0 points high while hidden */
        self.contentView.clipsToBounds = YES;
        _content = [[TGLArchiveContent alloc] initWithFrame:self.contentView.bounds];
        [self.contentView addSubview:_content];
        self.selectedBackgroundView = [[UIView alloc] init];
        self.selectedBackgroundView.backgroundColor = [TGLTheme accentColor];
        self.isAccessibilityElement = YES;
        self.accessibilityTraits = UIAccessibilityTraitButton;
    }
    return self;
}

- (void)layoutSubviews
{
    [super layoutSubviews];
    _content.frame = self.contentView.bounds;
}

- (void)setSelected:(BOOL)s animated:(BOOL)a { [super setSelected:s animated:a]; _content.highlightedRow = s || self.highlighted; }
- (void)setHighlighted:(BOOL)h animated:(BOOL)a { [super setHighlighted:h animated:a]; _content.highlightedRow = h || self.selected; }

- (void)setUnread:(NSInteger)unread subtitle:(NSString *)subtitle
{
    _content.unread = unread;
    _content.subtitle = subtitle;
    self.accessibilityLabel = unread > 0 ? [NSString stringWithFormat:@"%@, %@", NSLocalizedString(@"archive.title", nil),
                                            [TGLPlural stringForKey:@"a11y.unread.count" count:unread]]
                                         : NSLocalizedString(@"archive.title", nil);
}
@end

/* ---- controller ---------------------------------------------------------------------------------------- */

@implementation TGLDialogsViewController {
    UITableView *_table;
    UIActivityIndicatorView *_firstSpinner, *_footerSpinner;
    UILabel *_emptyLabel;
    UISearchBar *_searchBar;
    TGLDialog *_held;                              /* the chat of the long-press sheet */
    int32_t _endingSecret;                         /* the secret chat of the swipe confirmation */
    UIActionSheet *_heldSheet;
    UISearchDisplayController *_searchController;
    TGLStatusTitleView *_titleView;
    NSArray *_dialogs, *_filtered;
    NSArray *_hits;                                /* TGLHit: the messages section of the search table */
    NSString *_searchedText;
    BOOL _searchingMore;
    BOOL _loading, _loadFailed, _scrolledPastSearch, _footerShown;
    BOOL _archive;                 /* this instance lists the archive (folder 1) instead of the main list */
    BOOL _archiveShown;            /* main list: the "Archived chats" row is out of its hidden state (remembered) */
}

- (id)init
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        self.title = NSLocalizedString(@"tab.chats", nil);
        _dialogs = [NSArray array];
        _archiveShown = [[NSUserDefaults standardUserDefaults] boolForKey:kArchiveShownKey];
        [nc addObserver:self selector:@selector(dialogsChanged) name:TGLChatsDialogsDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(connectionChanged) name:TGLClientConnectionDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(syncSelection) name:TGLSplitSelectionDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(extrasChanged) name:TGLMoreDidChangeNotification object:nil];
    }
    return self;
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

/* The archive screen: the same controller and cells, fed by the archive rows. */
- (id)initArchive
{
    self = [self init];
    if (self) {
        _archive = YES;
        self.title = NSLocalizedString(@"archive.title", nil);
        _dialogs = [[TGLChats sharedChats] archiveDialogs];
    }
    return self;
}

/* ---- which list is this? ---- */

- (NSArray *)sourceDialogs { return _archive ? [[TGLChats sharedChats] archiveDialogs] : [[TGLChats sharedChats] dialogs]; }
- (BOOL)sourceLoaded { return _archive ? [[TGLChats sharedChats] archiveLoaded] : [[TGLChats sharedChats] dialogsLoaded]; }
- (BOOL)sourceComplete { return _archive ? [[TGLChats sharedChats] archiveComplete] : [[TGLChats sharedChats] dialogsComplete]; }
/* The first row of the main list is the "Archived chats" row while an archive exists (0 points high until the user pulled it in). */
- (BOOL)hasArchiveRow { return !_archive && [[TGLChats sharedChats] archivePresent]; }
/* What the table shows: the dialogs and, in the main list, the secret chats among them by date (never archived, pinned or
 * found by a search). */
- (NSArray *)listRows
{
    NSArray *dialogs = [self sourceDialogs], *secret = _archive ? nil : [TGLSecretChats shared].chats;
    NSUInteger i, na = [dialogs count], nb = [secret count];
    NSMutableArray *rows;
    int64_t *a, *b;
    uint8_t *pin;
    int32_t *order;
    if (!nb) return dialogs;
    a = malloc((na + 1) * sizeof *a); b = malloc(nb * sizeof *b); pin = malloc(na + 1); order = malloc((na + nb) * sizeof *order);
    if (!a || !b || !pin || !order) { free(a); free(b); free(pin); free(order); return dialogs; }
    for (i = 0; i < na; i++) {
        TGLDialog *d = [dialogs objectAtIndex:i];
        a[i] = (int64_t)d.last.timestamp;
        pin[i] = d.pinned;
    }
    for (i = 0; i < nb; i++) b[i] = ((TGLSecretChat *)[secret objectAtIndex:i]).date;
    tgl_merge_rows(a, pin, na, b, nb, order);
    rows = [NSMutableArray arrayWithCapacity:na + nb];
    for (i = 0; i < na + nb; i++)
        [rows addObject:order[i] >= 0 ? [dialogs objectAtIndex:order[i]] : [secret objectAtIndex:-order[i] - 1]];
    free(a); free(b); free(pin); free(order);
    return rows;
}

- (BOOL)isSecretRow:(NSIndexPath *)ip table:(UITableView *)tv
{
    NSArray *list = [self listForTable:tv];
    NSInteger idx = ip.row - [self offsetForTable:tv];
    return idx >= 0 && (NSUInteger)idx < [list count] && ![self isHit:ip table:tv] && [[list objectAtIndex:idx] isKindOfClass:[TGLSecretChat class]];
}

- (NSInteger)archiveRowCount { return [self hasArchiveRow] ? 1 : 0; }

- (void)loadView
{
    UIView *v = [[UIView alloc] initWithFrame:[[UIScreen mainScreen] applicationFrame]];
    v.backgroundColor = [UIColor whiteColor];
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.view = v;
}

- (void)viewDidLoad
{
    CGRect b = self.view.bounds;
    [super viewDidLoad];
    _table = [[UITableView alloc] initWithFrame:b style:UITableViewStylePlain];
    _table.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _table.dataSource = self;
    _table.delegate = self;
    _table.rowHeight = TGL_ROW_HEIGHT;
    _table.backgroundColor = [UIColor whiteColor];
    _table.separatorColor = [UIColor colorWithWhite:0.82 alpha:1];
    [_table registerClass:[TGLDialogCell class] forCellReuseIdentifier:kDialogCell];
    [self.view addSubview:_table];
    [_table addGestureRecognizer:[[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(rowHeld:)]];

    _searchBar = [[UISearchBar alloc] initWithFrame:CGRectMake(0, 0, b.size.width, 44)];
    _searchBar.placeholder = NSLocalizedString(@"chats.search", nil);
    _searchBar.tintColor = [UIColor colorWithRed:0.31 green:0.46 blue:0.63 alpha:1];
    _searchBar.autocorrectionType = UITextAutocorrectionTypeNo;
    _table.tableHeaderView = _searchBar;
    _searchController = [[UISearchDisplayController alloc] initWithSearchBar:_searchBar contentsController:self];
    _searchController.delegate = self;
    _searchController.searchResultsDataSource = self;
    _searchController.searchResultsDelegate = self;

    _firstSpinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
    _firstSpinner.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
                                     UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
    [self.view addSubview:_firstSpinner];

    _emptyLabel = [[UILabel alloc] init];
    _emptyLabel.backgroundColor = [UIColor clearColor];
    _emptyLabel.textColor = [UIColor colorWithWhite:0.55 alpha:1];
    _emptyLabel.font = [UIFont systemFontOfSize:17];
    _emptyLabel.textAlignment = NSTextAlignmentCenter;
    _emptyLabel.numberOfLines = 0;
    _emptyLabel.text = NSLocalizedString(@"chats.empty", nil);
    _emptyLabel.hidden = YES;
    _emptyLabel.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
    [self.view addSubview:_emptyLabel];

    _footerSpinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
    _footerSpinner.frame = CGRectMake(0, 12, b.size.width, 20);
    _footerSpinner.autoresizingMask = UIViewAutoresizingFlexibleWidth;

    _titleView = [[TGLStatusTitleView alloc] initWithFrame:CGRectMake(0, 0, 220, 44)];
    self.navigationItem.titleView = _titleView;
    if (!_archive) {
        self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemCompose
                                                                                               target:self action:@selector(composeTapped)];
        self.navigationItem.rightBarButtonItem.accessibilityLabel = NSLocalizedString(@"a11y.compose", nil);
    }
    _dialogs = [self listRows];
    [self updateTitle];
    [self refresh];
}

- (void)viewDidUnload
{
    _table = nil; _firstSpinner = nil; _footerSpinner = nil; _emptyLabel = nil; _searchBar = nil;
    _searchController = nil; _titleView = nil; _filtered = nil;
    _scrolledPastSearch = NO; _footerShown = NO;
    [super viewDidUnload];
}

- (void)viewWillAppear:(BOOL)animated
{
    NSIndexPath *sel = [_table indexPathForSelectedRow];
    [super viewWillAppear:animated];
    if (TGLIsPad()) [self syncSelection];
    else if (sel) [_table deselectRowAtIndexPath:sel animated:animated];
    [self updateTitle];
    if (![self sourceLoaded]) { _loadFailed = NO; [self loadMore]; }
}

- (void)viewDidLayoutSubviews
{
    CGRect b = self.view.bounds;
    [super viewDidLayoutSubviews];
    _firstSpinner.center = CGPointMake(floor(b.size.width / 2), floor(b.size.height / 2) - 30);
    _emptyLabel.frame = CGRectMake(30, floor(b.size.height / 2) - 70, b.size.width - 60, 60);
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

/* ---- state ---- */

- (void)updateTitle
{
    if (![self isViewLoaded]) return;
    [_titleView showConnectionStateWithTitle:_archive ? NSLocalizedString(@"archive.title", nil) : NSLocalizedString(@"tab.chats", nil)];
}

/* New message: the contact list as a picker, with Saved Messages on top. */
- (void)composeTapped
{
    __weak TGLDialogsViewController *weakSelf = self;
    TGLContactsViewController *picker = [[TGLContactsViewController alloc] initPickerWithHandler:^(TGLPeer *peer) {
        TGLDialogsViewController *s = weakSelf;
        if (!s || !peer) return;
        [s dismissViewControllerAnimated:YES completion:nil];
        if (![TGLSplitViewController showPeer:peer])
            [s.navigationController pushViewController:[[TGLConversationViewController alloc] initWithPeer:peer] animated:NO];
    }];
    [picker setNewChatHandler:[TGLNewChatFlow handlerFrom:self picker:picker]];
    if (TGLIsPad()) { [TGLSheetNavigationController presentScreen:picker from:self]; return; }
    UINavigationController *nav = [[UINavigationController alloc] initWithRootViewController:picker];
    [self presentViewController:nav animated:YES completion:nil];
}

- (void)connectionChanged
{
    [self updateTitle];
    [self updateChrome];
    if ([[TGLClient sharedClient] connectionState] == TGLConnectionStateConnected) {
        _loadFailed = NO;
        if (![self sourceLoaded]) [self loadMore];
    }
}

- (void)loadMore
{
    __weak TGLDialogsViewController *weakSelf = self;
    TGLChats *c = [TGLChats sharedChats];
    TGLChatsCompletion done = ^(NSError *error) {
        TGLDialogsViewController *s = weakSelf;
        if (!s) return;
        s->_loading = NO;
        s->_loadFailed = (error != nil);
        [s updateChrome];
    };
    if (_loading || [self sourceComplete]) return;
    if (_archive && !c.dialogsLoaded) return;            /* the archive's first page follows the main list's: wait for it */
    _loading = YES;
    if (_archive) [c loadMoreArchiveWithCompletion:done]; else [c loadMoreDialogsWithCompletion:done];
    [self updateChrome];
}

- (void)dialogsChanged
{
    _dialogs = [self listRows];
    if (![self isViewLoaded]) return;
    if (_archive && ![self sourceLoaded] && !_loadFailed) [self loadMore];
    if (_searchController.active) {
        [self filterForString:_searchBar.text];
        [_searchController.searchResultsTableView reloadData];
    }
    [self refresh];
}

/* "typing...": only the rows on screen draw again. */
- (void)extrasChanged
{
    UITableView *results = _searchController.active ? _searchController.searchResultsTableView : nil;
    if (results && _searchedText && ![[TGLMore shared] searchPeer]) {
        NSArray *hits = [[TGLMore shared] searchHits];
        if (hits != _hits) {
            _hits = hits;
            [results reloadData];
        }
    }
    for (UITableViewCell *cell in [[_table visibleCells] arrayByAddingObjectsFromArray:results ? [results visibleCells] : [NSArray array]])
        if ([cell isKindOfClass:[TGLDialogCell class]]) [(TGLDialogCell *)cell redraw];
}

/* Reloads the table, then the chrome. Never call this from a table delegate method. */
- (void)refresh
{
    if (![self isViewLoaded]) return;
    [_table reloadData];
    [self syncSelection];
    [self updateChrome];
    if (!_scrolledPastSearch && [_dialogs count] > 0) {          /* the search bar starts hidden above the first row */
        _scrolledPastSearch = YES;
        _table.contentOffset = CGPointMake(0, TGL_SEARCH_HEIGHT);
    }
}

/* iPad: the row of the chat on the right stays highlighted. On iPhone there is no split and nothing happens. */
- (void)syncSelection
{
    TGLPeer *open = [TGLSplitViewController current].shownPeer;
    NSIndexPath *sel;
    NSUInteger i;
    if (!TGLIsPad() || ![self isViewLoaded]) return;
    sel = [_table indexPathForSelectedRow];
    int32_t secret = [TGLSplitViewController current].shownSecretID;
    for (i = 0; (open || secret) && i < [_dialogs count]; i++) {
        id row = [_dialogs objectAtIndex:i];
        if ([row isKindOfClass:[TGLSecretChat class]] ? [row chatID] != secret : !open || ![[(TGLDialog *)row peer] isEqual:open]) continue;
        [_table selectRowAtIndexPath:[NSIndexPath indexPathForRow:(NSInteger)i + [self archiveRowCount] inSection:0]
                            animated:NO scrollPosition:UITableViewScrollPositionNone];
        return;
    }
    if (sel) [_table deselectRowAtIndexPath:sel animated:NO];
}

/* Spinners, footer and empty state; safe to call at any time. */
- (void)updateChrome
{
    BOOL loaded = [self sourceLoaded], wantFooter = loaded && ![self sourceComplete];
    if (![self isViewLoaded]) return;
    if (wantFooter != _footerShown) {
        _footerShown = wantFooter;
        _table.tableFooterView = wantFooter ? [self footerView] : [[UIView alloc] initWithFrame:CGRectZero];
    }
    if (_loading && loaded) [_footerSpinner startAnimating]; else [_footerSpinner stopAnimating];
    /* Nothing to show: a spinner only while the content can still arrive; offline, an explanation. */
    BOOL nothing = !loaded && [_dialogs count] == 0;
    BOOL offline = nothing && (![[TGLClient sharedClient] networkPossible] || _loadFailed);
    if (nothing && !offline) [_firstSpinner startAnimating]; else [_firstSpinner stopAnimating];
    if (offline) _emptyLabel.text = NSLocalizedString(@"chats.offline", nil);
    else if (loaded && [_dialogs count] == 0) _emptyLabel.text = _archive ? NSLocalizedString(@"archive.empty", nil) : NSLocalizedString(@"chats.empty", nil);
    _emptyLabel.hidden = !(offline || (loaded && [_dialogs count] == 0));
}

- (UIView *)footerView
{
    UIView *f = [[UIView alloc] initWithFrame:CGRectMake(0, 0, _table.bounds.size.width, 44)];
    f.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    [f addSubview:_footerSpinner];
    return f;
}

/* ---- table ---- */

- (BOOL)isSearchTable:(UITableView *)tv { return tv != _table; }

- (NSArray *)listForTable:(UITableView *)tv { return [self isSearchTable:tv] ? _filtered : _dialogs; }

/* Rows of the main table: the archive row (when there is an archive) and then the dialogs. The search table has dialogs only. */
- (NSInteger)offsetForTable:(UITableView *)tv { return [self isSearchTable:tv] ? 0 : [self archiveRowCount]; }
- (BOOL)isArchiveRow:(NSIndexPath *)ip table:(UITableView *)tv { return ![self isSearchTable:tv] && [self hasArchiveRow] && ip.row == 0; }

/* The search table has a second section: the messages found in all chats. */
- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return [self isSearchTable:tv] && [_hits count] ? 2 : 1; }

- (BOOL)isHit:(NSIndexPath *)ip table:(UITableView *)tv { return [self isSearchTable:tv] && ip.section == 1; }

- (NSString *)tableView:(UITableView *)tv titleForHeaderInSection:(NSInteger)s
{
    if (![self isSearchTable:tv] || ![_hits count]) return nil;
    if (s == 1) return NSLocalizedString(@"search.messages", nil);
    return [_filtered count] ? NSLocalizedString(@"search.chats", nil) : nil;
}

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s
{
    if (s == 1) return [_hits count];
    return [[self listForTable:tv] count] + [self offsetForTable:tv];
}

- (UITableViewCell *)hitCell:(UITableView *)tv at:(NSIndexPath *)ip
{
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:@"hit"];
    TGLHit *h;
    UILabel *date;
    NSString *who;
    if (!cell) {
        cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:@"hit"];
        cell.textLabel.font = [UIFont boldSystemFontOfSize:16];
        cell.detailTextLabel.font = [UIFont systemFontOfSize:14];
        date = [[UILabel alloc] initWithFrame:CGRectMake(0, 0, 70, 18)];
        date.font = [UIFont systemFontOfSize:12];
        date.textColor = [UIColor grayColor];
        date.textAlignment = NSTextAlignmentRight;
        date.backgroundColor = [UIColor clearColor];
        cell.accessoryView = date;
    }
    if ((NSUInteger)ip.row >= [_hits count]) return cell;
    h = [_hits objectAtIndex:ip.row];
    who = h.outgoing ? NSLocalizedString(@"chat.you", nil) : h.peer.type == TGLPeerTypeUser ? nil : h.senderName;
    cell.textLabel.text = h.chatTitle;
    cell.detailTextLabel.text = [who length] ? [NSString stringWithFormat:@"%@: %@", who, h.text] : h.text;
    ((UILabel *)cell.accessoryView).text = [TGLFormat dialogDate:h.date];
    return cell;
}

/* Messages are asked for a moment after the typing stops. */
- (void)runMessageSearch
{
    NSString *q = [_searchBar.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    __weak TGLDialogsViewController *weakSelf = self;
    if (!_searchController.active || [q length] < 2 || [q isEqualToString:_searchedText]) return;
    _searchedText = [q copy];
    [[TGLMore shared] search:q inPeer:nil completion:^(NSError *error) {
        TGLDialogsViewController *s = weakSelf;
        if (s && error) s->_searchedText = nil;                /* offline or asked to wait: the next change tries again */
    }];
}

- (void)forgetMessageSearch
{
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(runMessageSearch) object:nil];
    if (_searchedText) [[TGLMore shared] clearSearch];
    _searchedText = nil;
    _hits = nil;
}

- (void)openHit:(TGLHit *)h
{
    if (![TGLSplitViewController showPeer:h.peer])
        [self.navigationController pushViewController:[[TGLConversationViewController alloc] initWithPeer:h.peer] animated:YES];
    TGLSharedShowInChat(h.peer, h.messageID);
}

/* Names of the first archived chats, as the row's second line (what the official clients show). */
- (NSString *)archiveSubtitle
{
    NSMutableArray *names = [NSMutableArray array];
    for (TGLDialog *d in [[TGLChats sharedChats] archiveDialogs]) {
        [names addObject:d.title];
        if ([names count] >= 4) break;
    }
    return [names componentsJoinedByString:@", "];
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    NSArray *list = [self listForTable:tv];
    NSInteger idx = ip.row - [self offsetForTable:tv];
    TGLDialogCell *cell;
    if ([self isHit:ip table:tv]) return [self hitCell:tv at:ip];
    if ([self isArchiveRow:ip table:tv]) {
        TGLArchiveCell *ac = [tv dequeueReusableCellWithIdentifier:kArchiveCell];
        if (!ac) ac = [[TGLArchiveCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:kArchiveCell];
        [ac setUnread:[[TGLChats sharedChats] archiveUnread] subtitle:[self archiveSubtitle]];
        ac.accessibilityElementsHidden = !_archiveShown;
        return ac;
    }
    if ([self isSecretRow:ip table:tv]) {
        TGLSecretListCell *sc = [tv dequeueReusableCellWithIdentifier:kSecretRowCell];
        if (!sc) sc = [[TGLSecretListCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:kSecretRowCell];
        [sc setChat:[list objectAtIndex:idx]];
        return sc;
    }
    cell = [tv dequeueReusableCellWithIdentifier:kDialogCell];
    if (!cell) cell = [[TGLDialogCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:kDialogCell];
    if (idx >= 0 && (NSUInteger)idx < [list count]) [cell setDialog:[list objectAtIndex:idx]];
    return cell;
}

- (CGFloat)tableView:(UITableView *)tv heightForRowAtIndexPath:(NSIndexPath *)ip
{
    if ([self isArchiveRow:ip table:tv]) return _archiveShown ? TGL_ARCHIVE_ROW_HEIGHT : 0;
    return TGL_ROW_HEIGHT;
}

- (void)tableView:(UITableView *)tv willDisplayCell:(UITableViewCell *)cell forRowAtIndexPath:(NSIndexPath *)ip
{
    if ([self isHit:ip table:tv] && (NSUInteger)ip.row + 1 == [_hits count] && !_searchingMore && [[TGLMore shared] searchHasMore]) {
        __weak TGLDialogsViewController *weakSelf = self;
        _searchingMore = YES;
        [[TGLMore shared] searchMoreWithCompletion:^(NSError *error) {
            TGLDialogsViewController *s = weakSelf;
            if (s) s->_searchingMore = NO;
        }];
    }
    if (![self isSearchTable:tv] && !_loadFailed && ip.row - [self offsetForTable:tv] >= (NSInteger)[_dialogs count] - 10) [self loadMore];
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    NSArray *list = [self listForTable:tv];
    NSInteger idx = ip.row - [self offsetForTable:tv];
    TGLDialog *d;
    if ([self isHit:ip table:tv]) {
        if ((NSUInteger)ip.row < [_hits count]) [self openHit:[_hits objectAtIndex:ip.row]];
        [tv deselectRowAtIndexPath:ip animated:YES];
        return;
    }
    if ([self isArchiveRow:ip table:tv]) {
        if (_archiveShown) [self.navigationController pushViewController:[[TGLDialogsViewController alloc] initArchive] animated:YES];
        [tv deselectRowAtIndexPath:ip animated:YES];
        return;
    }
    if (idx < 0 || (NSUInteger)idx >= [list count]) return;
    if ([self isSecretRow:ip table:tv]) {
        TGLSecretOpen([[list objectAtIndex:idx] chatID], self.navigationController);
        return;
    }
    d = [list objectAtIndex:idx];
    if (![TGLSplitViewController showPeer:d.peer])
        [self.navigationController pushViewController:[[TGLConversationViewController alloc] initWithPeer:d.peer] animated:YES];
}

/* ---- archive / unarchive: the iOS 6 swipe-to-delete gesture with another word on the red button ---- */

- (BOOL)tableView:(UITableView *)tv canEditRowAtIndexPath:(NSIndexPath *)ip { return ![self isArchiveRow:ip table:tv] && ![self isHit:ip table:tv]; }

- (UITableViewCellEditingStyle)tableView:(UITableView *)tv editingStyleForRowAtIndexPath:(NSIndexPath *)ip
{
    return [self isArchiveRow:ip table:tv] || [self isHit:ip table:tv] ? UITableViewCellEditingStyleNone : UITableViewCellEditingStyleDelete;
}

- (NSString *)tableView:(UITableView *)tv titleForDeleteConfirmationButtonForRowAtIndexPath:(NSIndexPath *)ip
{
    if ([self isSecretRow:ip table:tv]) return NSLocalizedString(@"chat.menu.delete", nil);
    return _archive ? NSLocalizedString(@"archive.unarchive", nil) : NSLocalizedString(@"archive.archive", nil);
}

- (void)tableView:(UITableView *)tv commitEditingStyle:(UITableViewCellEditingStyle)style forRowAtIndexPath:(NSIndexPath *)ip
{
    NSArray *list = [self listForTable:tv];
    NSInteger idx = ip.row - [self offsetForTable:tv];
    if (style != UITableViewCellEditingStyleDelete || idx < 0 || (NSUInteger)idx >= [list count]) return;
    if ([self isSecretRow:ip table:tv]) { [self confirmEndSecret:[list objectAtIndex:idx] table:tv at:ip]; return; }
    [self archiveDialog:[list objectAtIndex:idx]];
}

- (void)confirmEndSecret:(TGLSecretChat *)c table:(UITableView *)tv at:(NSIndexPath *)ip
{
    UIActionSheet *s = [[UIActionSheet alloc] initWithTitle:NSLocalizedString(@"secret.end.explain", nil) delegate:self
                                          cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                                     destructiveButtonTitle:NSLocalizedString(@"secret.end", nil) otherButtonTitles:nil];
    _endingSecret = c.chatID;
    s.tag = kSheetSecretEnd;
    if (TGLIsPad()) [s showFromRect:[tv rectForRowAtIndexPath:ip] inView:tv animated:YES];
    else [s showInView:self.view.window];
}

/* ---- long press: pin, read or unread, archive ---- */

- (void)rowHeld:(UILongPressGestureRecognizer *)g
{
    NSIndexPath *ip;
    NSInteger idx;
    UIActionSheet *s;
    if (g.state != UIGestureRecognizerStateBegan || _heldSheet) return;
    ip = [_table indexPathForRowAtPoint:[g locationInView:_table]];
    if (!ip || [self isArchiveRow:ip table:_table]) return;
    idx = ip.row - [self offsetForTable:_table];
    if (idx < 0 || (NSUInteger)idx >= [_dialogs count] || [[_dialogs objectAtIndex:idx] isKindOfClass:[TGLSecretChat class]]) return;
    _held = [_dialogs objectAtIndex:idx];                          /* the row may move before the answer */
    s = [[UIActionSheet alloc] initWithTitle:_held.title delegate:self cancelButtonTitle:nil destructiveButtonTitle:nil
                           otherButtonTitles:
         _held.pinned ? NSLocalizedString(@"chats.unpin", nil) : NSLocalizedString(@"chats.pin", nil),
         (_held.unread > 0 || _held.unreadMark) ? NSLocalizedString(@"chats.mark_read", nil) : NSLocalizedString(@"chats.mark_unread", nil),
         _archive ? NSLocalizedString(@"archive.unarchive", nil) : NSLocalizedString(@"archive.archive", nil), nil];
    s.cancelButtonIndex = [s addButtonWithTitle:NSLocalizedString(@"alert.cancel", nil)];
    _heldSheet = s;
    if (TGLIsPad()) [s showFromRect:[_table rectForRowAtIndexPath:ip] inView:_table animated:YES];
    else [s showInView:self.tabBarController ? self.tabBarController.view : self.view];
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    TGLDialog *d = _held;
    if (sheet.tag == kSheetSecretEnd) {
        if (index >= 0 && index != sheet.cancelButtonIndex)
            [[TGLSecretChats shared] discard:_endingSecret history:NO completion:nil];
        else
            [_table reloadData];                      /* the swiped row goes back */
        return;
    }
    __weak TGLDialogsViewController *weakSelf = self;
    void (^report)(NSError *) = ^(NSError *error) {
        TGLDialogsViewController *s = weakSelf;
        if (s && error && ![TGLErrorText isHandledGlobally:error] && [error code] != TGLClientErrorInterrupted)
            [s showActionError:[TGLMore pinErrorText:error]];
    };
    _held = nil;
    _heldSheet = nil;
    if (!d || index < 0 || index == sheet.cancelButtonIndex) return;
    index -= sheet.firstOtherButtonIndex;
    if (index == 0) [[TGLMore shared] setChatPinned:!d.pinned peer:d.peer completion:report];
    else if (index == 1) [[TGLMore shared] setChatUnread:!(d.unread > 0 || d.unreadMark) peer:d.peer completion:report];
    else if (index == 2) [self archiveDialog:d];
}

- (void)showActionError:(NSString *)text
{
    UIAlertView *a = [[UIAlertView alloc] initWithTitle:nil message:text delegate:nil
                                      cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
    [a show];
}

- (void)archiveDialog:(TGLDialog *)d
{
    __weak TGLDialogsViewController *weakSelf = self;
    BOOL archive = !_archive;
    /* Nothing leaves the screen before the server confirmed: the lists change when the snapshot arrives. */
    [[TGLChats sharedChats] setArchived:archive forPeer:d.peer completion:^(NSError *error) {
        TGLDialogsViewController *s = weakSelf;
        if (!s) return;
        if (error) {
            [s->_table reloadData];                      /* the swiped row goes back to its normal look */
            [s->_searchController.searchResultsTableView reloadData];
            if (![TGLErrorText isHandledGlobally:error]) {
                UIAlertView *a = [[UIAlertView alloc] initWithTitle:nil message:[TGLErrorText messageForError:error] delegate:nil
                                                  cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
                [a show];
            }
        } else if (archive && ![[NSUserDefaults standardUserDefaults] objectForKey:kArchiveShownKey]) {
            [s setArchiveShown:YES animated:YES];        /* the first archived chat: show where it went */
        }
    }];
}

/* ---- the "Archived chats" row: pull down past the top to bring it in, scroll up to put it away ---- */

- (void)setArchiveShown:(BOOL)shown animated:(BOOL)animated
{
    if (_archive) return;
    [[NSUserDefaults standardUserDefaults] setBool:shown forKey:kArchiveShownKey];
    if (shown == _archiveShown) return;
    _archiveShown = shown;
    if (![self isViewLoaded] || ![self hasArchiveRow]) return;
    [UIView setAnimationsEnabled:animated];
    [_table beginUpdates];                               /* the row's height changes: the table animates it */
    [_table endUpdates];
    [UIView setAnimationsEnabled:YES];
    if (shown) [_table setContentOffset:CGPointMake(0, TGL_SEARCH_HEIGHT) animated:animated];   /* the search bar goes, the row stays */
}

- (void)scrollViewDidEndDragging:(UIScrollView *)sv willDecelerate:(BOOL)decelerate
{
    if (sv != _table || _archive || ![self hasArchiveRow]) return;
    if (!_archiveShown && sv.contentOffset.y < -TGL_PULL_THRESHOLD)
        [self setArchiveShown:YES animated:YES];
    else if (!decelerate)
        [self hideArchiveIfScrolledAway];
}

- (void)scrollViewDidEndDecelerating:(UIScrollView *)sv
{
    if (sv == _table && !_archive) [self hideArchiveIfScrolledAway];
}

/* The row is completely above the viewport: the user scrolled up, away from it. Put it back into its hidden state without a
 * visible jump (the content above shrinks by the row height, so the offset shrinks with it). */
- (void)hideArchiveIfScrolledAway
{
    CGFloat y = _table.contentOffset.y;
    if (!_archiveShown || ![self hasArchiveRow] || y < TGL_SEARCH_HEIGHT + TGL_ARCHIVE_ROW_HEIGHT - 1) return;
    [[NSUserDefaults standardUserDefaults] setBool:NO forKey:kArchiveShownKey];
    _archiveShown = NO;
    [UIView setAnimationsEnabled:NO];
    [_table beginUpdates];
    [_table endUpdates];
    [UIView setAnimationsEnabled:YES];
    _table.contentOffset = CGPointMake(0, MAX(TGL_SEARCH_HEIGHT, y - TGL_ARCHIVE_ROW_HEIGHT));
}

/* ---- search over the loaded dialogs ---- */

- (void)filterForString:(NSString *)q
{
    NSMutableArray *r = [NSMutableArray array];
    q = [q stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if ([q length]) {
        for (TGLDialog *d in [self sourceDialogs])
            if ([d.title rangeOfString:q options:NSCaseInsensitiveSearch | NSDiacriticInsensitiveSearch].location != NSNotFound) [r addObject:d];
    }
    _filtered = r;
}

- (BOOL)searchDisplayController:(UISearchDisplayController *)c shouldReloadTableForSearchString:(NSString *)s
{
    [self filterForString:s];
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(runMessageSearch) object:nil];
    if ([s length] < 2) [self forgetMessageSearch];
    else [self performSelector:@selector(runMessageSearch) withObject:nil afterDelay:0.7];
    return YES;
}

- (void)searchDisplayController:(UISearchDisplayController *)c didLoadSearchResultsTableView:(UITableView *)tv
{
    tv.rowHeight = TGL_ROW_HEIGHT;
    tv.separatorColor = _table.separatorColor;
    [tv registerClass:[TGLDialogCell class] forCellReuseIdentifier:kDialogCell];
}

- (void)searchDisplayControllerDidEndSearch:(UISearchDisplayController *)c
{
    _filtered = nil;
    [self forgetMessageSearch];
}

- (void)didReceiveMemoryWarning { [super didReceiveMemoryWarning]; }

@end
