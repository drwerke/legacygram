/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLSecretViews.h. */
#import "TGLSecretViews.h"
#import "TGLSecretChatViewController.h"
#import "TGLSplitViewController.h"
#import "TGLTheme.h"
#import "TGLFormat.h"
#import "TGLImages.h"
#import "TGLEmojiText.h"
#import "TGLPlural.h"
#import "TGLErrorText.h"
#include "tgl_e2e.h"

UIColor *TGLSecretGreen(void) { return [UIColor colorWithRed:0.0 green:0.55 blue:0.10 alpha:1]; }

UIImage *TGLSecretLockImage(UIColor *color, CGFloat h)
{
    CGFloat w = floor(h * 0.8), body = floor(h * 0.58);
    CGContextRef ctx;
    UIBezierPath *arc;
    UIImage *img;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(w, h), NO, 0);
    ctx = UIGraphicsGetCurrentContext();
    [color set];
    arc = [UIBezierPath bezierPath];
    [arc moveToPoint:CGPointMake(w * 0.24, h - body)];
    [arc addLineToPoint:CGPointMake(w * 0.24, h * 0.30)];
    [arc addArcWithCenter:CGPointMake(w / 2, h * 0.30) radius:w * 0.26 startAngle:(CGFloat)M_PI endAngle:0 clockwise:YES];
    [arc addLineToPoint:CGPointMake(w * 0.76, h - body)];
    arc.lineWidth = MAX(1.5, h * 0.12);
    [arc stroke];
    CGContextFillRect(ctx, CGRectMake(0, h - body, w, body));
    img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    return img;
}

/* ---- the chat list row ----------------------------------------------------------------------------------- */

@interface TGLSecretRowContent : UIView
@property (nonatomic, strong) TGLSecretChat *chat;
@property (nonatomic) BOOL highlightedRow;
@end

@implementation TGLSecretRowContent {
    TGLSecretChat *_chat;
    BOOL _highlightedRow;
    TGLAvatarSource *_avatar;
}
@synthesize chat = _chat, highlightedRow = _highlightedRow;

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        __weak TGLSecretRowContent *weak = self;
        self.backgroundColor = [UIColor clearColor];
        self.opaque = NO;
        self.contentMode = UIViewContentModeRedraw;
        self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        _avatar = [[TGLAvatarSource alloc] init];
        _avatar.changed = ^{ [weak setNeedsDisplay]; };
    }
    return self;
}

- (void)setChat:(TGLSecretChat *)c
{
    _chat = c;
    [_avatar setPeerType:TGLPeerTypeUser peerID:c.peerID photoID:c.photoID points:56];
    [self setNeedsDisplay];
}

- (void)setHighlightedRow:(BOOL)h
{
    if (h == _highlightedRow) return;
    _highlightedRow = h;
    [self setNeedsDisplay];
}

- (void)drawRect:(CGRect)rect
{
    TGLSecretChat *c = _chat;
    CGFloat width = self.bounds.size.width, right = width - 10, titleRight = right, previewRight = right, x = 76, avail;
    BOOL hi = _highlightedRow;
    UIColor *green = hi ? [UIColor whiteColor] : TGLSecretGreen();
    UIColor *grey = hi ? [UIColor whiteColor] : [UIColor colorWithWhite:0.50 alpha:1];
    UIImage *lock, *status = nil;
    NSString *date, *text;
    UIFont *titleFont = [UIFont boldSystemFontOfSize:17];
    if (!c) return;
    [(_avatar.image ? _avatar.image : [TGLTheme avatarWithInitials:c.initials userID:c.peerID size:56])
        drawAtPoint:CGPointMake(10, floor((self.bounds.size.height - 56) / 2))];
    date = [TGLFormat dialogDate:c.date];
    {
        UIFont *df = [UIFont systemFontOfSize:14];
        CGSize ds = [date sizeWithFont:df];
        [(hi ? [UIColor whiteColor] : c.unread > 0 ? [TGLTheme accentColor] : [UIColor colorWithWhite:0.55 alpha:1]) set];
        [date drawAtPoint:CGPointMake(right - ds.width, 12) withFont:df];
        titleRight = right - ds.width - 6;
    }
    if (c.lastStatus == TGLSecretStatusFailed) status = [UIImage imageNamed:@"TGLFailed"];
    else if (c.lastStatus == TGLSecretStatusPending) status = [UIImage imageNamed:@"TGLClockGrey"];
    else if (c.lastStatus != TGLSecretStatusNone)
        status = [UIImage imageNamed:c.lastStatus == TGLSecretStatusRead ? @"TGLCheckReadBlue" : @"TGLCheckSentBlue"];
    if (status) {
        [status drawAtPoint:CGPointMake(titleRight - status.size.width, 12 + floor((17 - status.size.height) / 2))];
        titleRight -= status.size.width + 4;
    }
    lock = TGLSecretLockImage(green, 14);
    [lock drawAtPoint:CGPointMake(x, 12)];
    avail = titleRight - x - lock.size.width - 10;
    [TGLEmojiText drawText:c.name inRect:CGRectMake(x + lock.size.width + 4, 9, MAX(10, avail), 21) font:titleFont color:green maxLines:1];
    if (c.unread > 0) {
        NSString *num = [NSString stringWithFormat:@"%ld", (long)c.unread];
        UIFont *bf = [UIFont boldSystemFontOfSize:14];
        CGFloat bw = MAX(22, ceil([num sizeWithFont:bf].width + 14));
        CGRect br = CGRectMake(right - bw, 38, bw, 22);
        UIImage *img = [TGLTheme stretchableImageNamed:@"TGLBadgeBlue" caps:UIEdgeInsetsMake(0, 11, 0, 11)];
        if (img) [img drawInRect:br];
        else { [[TGLTheme accentColor] set]; [[UIBezierPath bezierPathWithRoundedRect:br cornerRadius:11] fill]; }
        [[UIColor whiteColor] set];
        [num drawInRect:CGRectMake(br.origin.x, br.origin.y + 2, bw, 18) withFont:bf lineBreakMode:NSLineBreakByClipping
              alignment:NSTextAlignmentCenter];
        previewRight = right - bw - 6;
    }
    text = c.lastText ? c.lastText : [c stateText];
    text = [[text componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]] componentsJoinedByString:@" "];
    [TGLEmojiText drawText:text inRect:CGRectMake(x, 32, MAX(10, previewRight - x), 38) font:[UIFont systemFontOfSize:15]
                     color:c.lastText ? grey : green maxLines:2];
}
@end

@implementation TGLSecretListCell {
    TGLSecretRowContent *_content;
}

- (id)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(NSString *)rid
{
    self = [super initWithStyle:UITableViewCellStyleDefault reuseIdentifier:rid];
    if (self) {
        UIImage *sel = [TGLTheme stretchableImageNamed:@"TGLRowSelection" caps:UIEdgeInsetsZero];
        self.backgroundColor = [UIColor whiteColor];
        _content = [[TGLSecretRowContent alloc] initWithFrame:self.contentView.bounds];
        [self.contentView addSubview:_content];
        if (sel) self.selectedBackgroundView = [[UIImageView alloc] initWithImage:sel];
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

- (void)setChat:(TGLSecretChat *)c
{
    NSMutableArray *parts = [NSMutableArray arrayWithObjects:NSLocalizedString(@"secret.a11y.chat", nil), c.name, nil];
    _content.chat = c;
    if (c.unread > 0) [parts addObject:[TGLPlural stringForKey:@"a11y.unread.count" count:c.unread]];
    [parts addObject:c.lastText ? c.lastText : [c stateText]];
    [parts addObject:[TGLFormat dialogDate:c.date]];
    self.accessibilityLabel = [parts componentsJoinedByString:@", "];
}
@end

/* ---- the ways in ----------------------------------------------------------------------------------------- */

void TGLSecretOpen(int32_t chatID, UINavigationController *nav)
{
    TGLSplitViewController *split = [TGLSplitViewController current];
    if (split) { [split showSecretChat:chatID]; return; }
    if ([nav.topViewController isKindOfClass:[TGLSecretChatViewController class]] &&
        [(TGLSecretChatViewController *)nav.topViewController chatID] == chatID) return;
    [nav pushViewController:[[TGLSecretChatViewController alloc] initWithChat:chatID] animated:YES];
}

void TGLSecretStart(int64_t userID, UINavigationController *nav)
{
    UIWindow *w = [[UIApplication sharedApplication] keyWindow];
    UIView *cover = [[UIView alloc] initWithFrame:w.bounds];          /* nothing else may be tapped meanwhile */
    UIActivityIndicatorView *spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhiteLarge];
    __weak UINavigationController *weak = nav;
    cover.backgroundColor = [UIColor colorWithWhite:0 alpha:0.4];
    cover.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    cover.accessibilityViewIsModal = YES;
    spinner.center = CGPointMake(w.bounds.size.width / 2, w.bounds.size.height / 2);
    spinner.accessibilityLabel = NSLocalizedString(@"secret.starting", nil);
    [spinner startAnimating];
    [cover addSubview:spinner];
    [w addSubview:cover];
    [[TGLSecretChats shared] requestWithUser:userID completion:^(int32_t chatID, NSError *error) {
        [cover removeFromSuperview];
        if (!error) { TGLSecretOpen(chatID, weak); return; }
        if (![TGLErrorText isHandledGlobally:error])
            [[[UIAlertView alloc] initWithTitle:NSLocalizedString(@"secret.start.failed", nil) message:[TGLErrorText messageForError:error]
                                       delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
    }];
}
