/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLStatusTitleView.m */
#import "TGLStatusTitleView.h"
#import "TGLClient.h"
#import "TGLEmojiText.h"

@implementation TGLStatusTitleView {
    TGLEmojiLabel *_label;       /* the title may be a chat name: emoji iOS 6 cannot draw need TGLEmojiText */
    UIActivityIndicatorView *_spinner;
}

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        _label = [[TGLEmojiLabel alloc] init];
        _label.font = [UIFont boldSystemFontOfSize:20];
        _label.textColor = [UIColor whiteColor];
        _label.shadowColor = [UIColor colorWithWhite:0 alpha:0.55];
        _label.shadowOffset = CGSizeMake(0, 1);
        _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhite];
        _spinner.hidesWhenStopped = YES;
        [self addSubview:_label];
        [self addSubview:_spinner];
    }
    return self;
}

- (void)setText:(NSString *)text spinning:(BOOL)spinning
{
    _label.text = text;
    if (spinning) [_spinner startAnimating]; else [_spinner stopAnimating];
    self.isAccessibilityElement = NO;
    [self setNeedsLayout];
}

- (void)layoutSubviews
{
    CGRect b = self.bounds;
    CGFloat sw = _spinner.isAnimating ? 20 + 6 : 0;
    CGSize ts = CGSizeMake(MIN(ceil([TGLEmojiText widthOfText:_label.text ? _label.text : @"" font:_label.font]), MAX(b.size.width - sw, 10)),
                           ceil(_label.font.lineHeight));
    CGFloat total = ts.width + sw, x = floor((b.size.width - total) / 2);
    _spinner.frame = CGRectMake(x, floor((b.size.height - 20) / 2), 20, 20);
    _label.frame = CGRectMake(x + sw, floor((b.size.height - ts.height) / 2), ts.width + 1, ts.height);
}

- (void)showConnectionStateWithTitle:(NSString *)title
{
    switch ([[TGLClient sharedClient] connectionState]) {
    case TGLConnectionStateConnecting: [self setText:NSLocalizedString(@"settings.conn.connecting", nil) spinning:YES]; break;
    case TGLConnectionStateWaiting:    [self setText:NSLocalizedString(@"settings.conn.waiting", nil) spinning:YES]; break;
    default:                           [self setText:title spinning:NO]; break;
    }
}
@end
